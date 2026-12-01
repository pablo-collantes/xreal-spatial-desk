// The glasses' screen size and distance over their control channel (TCP 52999), on a thread of its
// own: read every 2 s, so a change from the glasses' own buttons is seen too, and set on request.
#pragma once

typedef struct {
    int known;
    float size, size_min, size_max; // the flat shape's size factor and its range here
    float distance;                 // metres
    float diagonal;                 // inches, at that size and distance
    float tan_x;                    // half the picture's width over its distance: what xdesk draws with
    float degrees;                  // the picture's width in degrees
    char error[96];                 // the last refusal or failure, "" if none
} GlassesState;

#define GLASSES_MIN_DISTANCE 1.0f
#define GLASSES_MAX_DISTANCE 10.0f

/** The picture's pixels (the shape the glasses show, 1920x1080 on the One unless told): the diagonal
 * they report is its diagonal. Before glasses_start. */
void glasses_picture(int width, int height);
void glasses_start(void);
void glasses_state(GlassesState *out);
/** Queued for the thread; a newer request replaces one not yet sent. */
void glasses_set_size(float factor);
void glasses_set_distance(float metres);
