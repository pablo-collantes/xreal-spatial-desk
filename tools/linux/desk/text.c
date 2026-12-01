#include "text.h"

#include <math.h>
#include <pango/pangocairo.h>
#include <stdlib.h>
#include <string.h>

#define FONT "Sans"

int text_render(const char *markup, float px, int wrap, int box, TextImage *out) {
    memset(out, 0, sizeof *out);
    cairo_surface_t *probe = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *cr = cairo_create(probe);
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *font = pango_font_description_from_string(FONT);
    pango_font_description_set_absolute_size(font, px * PANGO_SCALE);
    pango_layout_set_font_description(layout, font);
    pango_font_description_free(font);
    if (wrap > 0) {
        pango_layout_set_width(layout, wrap * PANGO_SCALE);
        pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    }
    pango_layout_set_markup(layout, markup, -1);
    int tw, th;
    pango_layout_get_pixel_size(layout, &tw, &th);
    int pad = (int)ceilf(px * 0.45f);
    out->w = tw + 2 * pad, out->h = th + 2 * pad;
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, out->w, out->h);
    cairo_t *c = cairo_create(surface);
    // The box: dark, rounded, mostly opaque.
    double r = pad, w = out->w, h = out->h;
    cairo_new_sub_path(c);
    cairo_arc(c, w - r, r, r, -M_PI / 2, 0);
    cairo_arc(c, w - r, h - r, r, 0, M_PI / 2);
    cairo_arc(c, r, h - r, r, M_PI / 2, M_PI);
    cairo_arc(c, r, r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(c);
    cairo_set_source_rgba(c, 0.05, 0.06, 0.09, 0.82);
    if (box) cairo_fill(c);
    else cairo_new_path(c);
    cairo_set_source_rgb(c, 0.93, 0.93, 0.95);
    cairo_move_to(c, pad, pad);
    pango_cairo_update_layout(c, layout);
    pango_cairo_show_layout(c, layout);
    cairo_surface_flush(surface);
    int stride = cairo_image_surface_get_stride(surface);
    out->bgra = malloc((size_t)out->w * out->h * 4);
    const uint8_t *src = cairo_image_surface_get_data(surface);
    for (int y = 0; y < out->h; y++) memcpy(out->bgra + (size_t)y * out->w * 4, src + (size_t)y * stride, (size_t)out->w * 4);
    cairo_destroy(c);
    cairo_surface_destroy(surface);
    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_destroy(probe);
    return 0;
}

void text_free(TextImage *t) {
    free(t->bgra);
    memset(t, 0, sizeof *t);
}
