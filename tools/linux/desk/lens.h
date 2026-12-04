// The lens pass: the frame bent the opposite way to the glasses' optics, from their factory grid
// (desk.py writes it out of the calibration). xdesk draws the frame a margin bigger than the panel into
// a texture, and this pulls every panel pixel from where the grid says it should show.
#pragma once

/** The grid desk.py wrote ([path]), before the GL context. 0, or -1 with why said. */
int lens_load(const char *path);
/** After the GL context: the pass on ([on]) if a grid was loaded. */
void lens_init(int on);
/** Before the frame: 0 if the pass is off (draw straight to the window), else how far the frame must
 * go past the [w]x[h] panel on every side, in pixels; the frame's texture is then bound to draw into. */
int lens_begin(int w, int h);
/** After the frame (and before the host-render record): the frame through the grid onto the window. */
void lens_end(int w, int h);
/** 1 if a grid was loaded. */
int lens_loaded(void);
/** On and off; the new state. */
int lens_toggle(void);
/** The bend's strength a step (0.25) up ([dir] > 0) or down: 1 is the grid as measured, 0 none, below 0
 * the other way round. The new strength. */
float lens_nudge(int dir);
