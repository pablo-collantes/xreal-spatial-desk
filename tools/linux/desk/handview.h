// The hand mouse's hand (tools/linux/hands/handmouse.py), for the desk to draw over the real one: with
// the glasses' lenses dimmed the hand is hard to see, and the drawing says what the tracker makes of
// it. handmouse.py sends one datagram a camera frame to UDP 127.0.0.1:47996, little-endian, 276 bytes:
//
//   "XDK1" | state u8 | flags u8 | 0 u16 | pinch_i pinch_m pinch_on pinch_off f32 | joints 21 x 3 f32
//
// state: HAND_*; the pinches are thumb to index and thumb to middle fingertip over the hand's size,
// with the thresholds that press and release; the joints are in xdesk's world axes (x right, y up,
// z behind), metres from the eyes, in FAH's order (wrist, then thumb, index, middle, ring and pinky
// from the knuckle out), valid with HAND_IN_WORLD.
#pragma once
#include <stdint.h>

enum { HAND_NONE, HAND_POINT, HAND_LEFT, HAND_RIGHT, HAND_SCROLL, HAND_LOW, HAND_OFF };
enum { HAND_SEEN = 1, HAND_IN_WORLD = 2, HAND_PRESS_HELD = 4, HAND_DRY_RUN = 8, HAND_IS_RIGHT = 16 };

typedef struct {
    int state, flags;
    float pinch_i, pinch_m, pinch_on, pinch_off;
    float joints[21][3];
    uint64_t at; // when it was taken in (handview_latest's [now])
} HandView;

/** Listens on UDP 127.0.0.1:[port] (0: not). */
void handview_init(int port);
/** Takes in what came; the newest hand, NULL if none came in the last [max_age_ns] or the hand mouse
 * said it stopped. [now]: host monotonic ns. */
const HandView *handview_latest(uint64_t now, uint64_t max_age_ns);
