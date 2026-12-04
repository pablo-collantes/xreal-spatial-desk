// The spatial desk: the monitors and windows around the viewer, the glasses' picture size, and the
// mouse that arranges them. xdesk.c tracks the head and paces the frames; this draws them.
#pragma once
#include <SDL3/SDL.h>

/** After the GL context exists. [state_dir] keeps the layout; [tan_x] until the glasses report theirs. */
void app_init(SDL_Window *win, const char *mirror, float tan_x, const char *state_dir);
/** Before app_init: the glasses hold the picture (xdesk's host render). It spans [tan_x] always, the
 * displays' own angle: the glasses' picture size and distance aren't used, and the zoom scales the
 * space (the items' directions and angles) instead of the view. */
void app_host_render(void);
/** An input event; 1 if the app took it. */
int app_event(const SDL_Event *e);
/** Before the frame's wait: commands, Hyprland's news, new pictures. The pictures taken in. */
int app_prepare(int w, int h);
/** Draw the next frames [px] past the picture on every side (lens.h's margin; 0 for none): app_draw's
 * [w] and [h] stay the picture's, the frame is [px] bigger each way. */
void app_pad(int px);
/** The frame, with the head at [head_to_world] (row-major); [phase] as xdesk's PHASES, [ready] if tracking. */
void app_draw(const float *head_to_world, int ready, int phase, int grid, int w, int h);
/** Where the eyes are in the world (m; x right, y up, z behind), from the middle the items are
 * placed around: 0 0 0 without 6DoF. Before app_draw. */
void app_eye(const float *eye);
/** A line for the app from xdesk's FIFO (any thread). */
void app_command(const char *line);
/** Where the keys from any window go when they reach xdesk's own window (Hyprland didn't take them
 * first): xdesk's FIFO commands (keys.h). */
void app_set_command_handler(void (*handler)(const char *));
/** A message in view for 3 s (main thread). */
void app_toast(const char *text);
/** Degrees the desk sits from level (xdesk's home_pitch): every item's pitch is from there. */
void app_home_pitch(float degrees);
/** The angle the picture spans, half-width tangent, as drawn now (zoom included). */
float app_tan_x(void);
void app_quit(void);
