// The lens pass (lens.h). The glasses' optics bend the picture, least in the middle and most at the
// corners (up to about 35 px on the 1S). Nothing straightens it on the way in host render: what xdesk
// held still in the room swayed as the head turned, its parts sliding at different speeds across the
// view (2026-12-01). The factory calibration measures the bend as a grid (display_distortion, type 1):
// for every 32nd panel pixel, where in the ideal pinhole picture that pixel must show. desk.py writes
// it out averaged over the two eyes, which see the same picture, as the shift from the panel pixel:
//
//   # comment lines
//   cols rows step width height        the grid's nodes, a node every [step] calibration pixels of a
//                                       [width] x [height] panel, from the top left
//   dx dy                               ideal - panel, calibration pixels; rows x cols lines, row-major
//
// XREAL's SDK renders the same way (an ideal picture, then the mesh), as does XRealDesk for the Air.
// The pull is filtered with Catmull-Rom (9 bilinear taps): a bilinear pull at the grid's fractional
// shifts would blur text by up to half a pixel.
#include "lens.h"

#include <GLES3/gl3.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STEP 0.25f
#define STRENGTH_MAX 2.0f

static int cols, rows, step, cal_w, cal_h, on;
static float *shift, most, strength = 1;
static GLuint prog, vao, shift_tex, fbo, frame_tex;
static int frame_w, frame_h, frame_pad;
static GLint u_frame, u_shift, u_size, u_cal, u_grid, u_frame_size, u_spacing, u_strength, u_pad;

int lens_load(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "lens: %s: %s\n", path, strerror(errno));
        return -1;
    }
    char line[256];
    int head = 0, n = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        if (!head) {
            if (sscanf(line, "%d %d %d %d %d", &cols, &rows, &step, &cal_w, &cal_h) != 5 || cols < 2 || rows < 2 || cols > 512 || rows > 512 ||
                step < 1 || cal_w < 1 || cal_h < 1)
                break;
            shift = calloc((size_t)(cols * rows * 2), sizeof *shift);
            head = 1;
            continue;
        }
        if (n == cols * rows || sscanf(line, "%f %f", &shift[n * 2], &shift[n * 2 + 1]) != 2) break;
        most = fmaxf(most, fmaxf(fabsf(shift[n * 2]), fabsf(shift[n * 2 + 1])));
        n++;
    }
    fclose(f);
    if (!head || n != cols * rows || most > 100) {
        fprintf(stderr, "lens: %s isn't a grid xdesk reads (%d of %d nodes, shifts up to %.0f px)\n", path, n, cols * rows, most);
        free(shift), shift = NULL;
        return -1;
    }
    printf("lens grid: %dx%d nodes, every %d px of %dx%d, shifts up to %.1f px\n", cols, rows, step, cal_w, cal_h, most);
    return 0;
}

static const char *VERTEX =
    "#version 300 es\n"
    "void main() {\n"
    "  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
    "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

// [frame] is the picture drawn [pad] pixels past the panel on every side; [shift] the grid's shifts
// (calibration pixels), a texel a node. Panel pixels count from the top left, as the grid's do.
static const char *FRAGMENT =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D frame, shift;\n"
    "uniform vec2 size, cal, grid, frameSize;\n"
    "uniform float spacing, strength, pad;\n"
    "out vec4 color;\n"
    "vec4 cubic(vec2 t) {\n" // Catmull-Rom at [t] (frame pixels): the middle two taps of each axis in one bilinear read
    "  vec2 s = t - 0.5, c = floor(s) + 0.5, f = s - floor(s);\n"
    "  vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f);\n"
    "  vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f), w12 = w1 + w2;\n"
    "  vec2 a = (c - 1.0) / frameSize, b = (c + w2 / w12) / frameSize, e = (c + 2.0) / frameSize;\n"
    "  return (texture(frame, vec2(a.x, a.y)) * w0.x + texture(frame, vec2(b.x, a.y)) * w12.x + texture(frame, vec2(e.x, a.y)) * w3.x) * w0.y\n"
    "       + (texture(frame, vec2(a.x, b.y)) * w0.x + texture(frame, vec2(b.x, b.y)) * w12.x + texture(frame, vec2(e.x, b.y)) * w3.x) * w12.y\n"
    "       + (texture(frame, vec2(a.x, e.y)) * w0.x + texture(frame, vec2(b.x, e.y)) * w12.x + texture(frame, vec2(e.x, e.y)) * w3.x) * w3.y;\n"
    "}\n"
    "void main() {\n"
    "  vec2 c = vec2(gl_FragCoord.x, size.y - gl_FragCoord.y) * cal;\n" // the panel pixel, in calibration pixels
    "  vec2 ideal = (c + strength * texture(shift, (c / spacing + 0.5) / grid).rg) / cal;\n"
    "  color = vec4(clamp(cubic(vec2(ideal.x + pad, size.y + pad - ideal.y)).rgb, 0.0, 1.0), 1.0);\n"
    "}\n";

static GLuint compile(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "lens shader: %s\n", log);
    }
    return s;
}

void lens_init(int want) {
    if (!shift) return;
    prog = glCreateProgram();
    glAttachShader(prog, compile(GL_VERTEX_SHADER, VERTEX));
    glAttachShader(prog, compile(GL_FRAGMENT_SHADER, FRAGMENT));
    glLinkProgram(prog);
    GLint ok;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        fprintf(stderr, "lens: the pass's shaders don't link; no lens pass\n");
        free(shift), shift = NULL;
        return;
    }
    u_frame = glGetUniformLocation(prog, "frame"), u_shift = glGetUniformLocation(prog, "shift");
    u_size = glGetUniformLocation(prog, "size"), u_cal = glGetUniformLocation(prog, "cal"), u_grid = glGetUniformLocation(prog, "grid");
    u_frame_size = glGetUniformLocation(prog, "frameSize"), u_spacing = glGetUniformLocation(prog, "spacing");
    u_strength = glGetUniformLocation(prog, "strength"), u_pad = glGetUniformLocation(prog, "pad");
    glGenVertexArrays(1, &vao);
    // The shifts as half floats (filterable in GLES 3.0; within 1/32 px up to 64 px).
    glGenTextures(1, &shift_tex);
    glBindTexture(GL_TEXTURE_2D, shift_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RG16F, cols, rows, 0, GL_RG, GL_FLOAT, shift);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenTextures(1, &frame_tex);
    glGenFramebuffers(1, &fbo);
    glBindTexture(GL_TEXTURE_2D, 0);
    on = want;
    printf("lens pass %s (lens: on and off; lens+ and lens-: its strength)\n", on ? "on" : "off");
}

int lens_loaded(void) { return shift != NULL; }

int lens_toggle(void) {
    on = shift && !on;
    return on;
}

float lens_nudge(int dir) {
    strength = roundf((strength + (dir > 0 ? STEP : -STEP)) / STEP) * STEP;
    strength = fmaxf(-STRENGTH_MAX, fminf(STRENGTH_MAX, strength));
    return strength;
}

int lens_begin(int w, int h) {
    if (!on || !shift || w < 1 || h < 1) return 0;
    // Far enough out for the biggest shift at this strength, and the filter's reach (2 px).
    float scale = fmaxf((float)w / (float)cal_w, (float)h / (float)cal_h);
    int pad = (int)ceilf(most * fabsf(strength) * scale) + 3;
    if (w + 2 * pad != frame_w || h + 2 * pad != frame_h) {
        frame_w = w + 2 * pad, frame_h = h + 2 * pad;
        glBindTexture(GL_TEXTURE_2D, frame_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, frame_w, frame_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, frame_tex, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            fprintf(stderr, "lens: a %dx%d frame can't be drawn into; no lens pass\n", frame_w, frame_h);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            frame_w = frame_h = 0, on = 0;
            return 0;
        }
    }
    frame_pad = pad;
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    return pad;
}

void lens_end(int w, int h) {
    if (!frame_pad) return;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glUseProgram(prog);
    glBindVertexArray(vao);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, shift_tex);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, frame_tex);
    glUniform1i(u_frame, 0), glUniform1i(u_shift, 1);
    glUniform2f(u_size, (float)w, (float)h);
    glUniform2f(u_cal, (float)cal_w / (float)w, (float)cal_h / (float)h);
    glUniform2f(u_grid, (float)cols, (float)rows);
    glUniform2f(u_frame_size, (float)frame_w, (float)frame_h);
    glUniform1f(u_spacing, (float)step), glUniform1f(u_strength, strength), glUniform1f(u_pad, (float)frame_pad);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, 0);
    frame_pad = 0;
}
