// Host render (xdesk --host-render): the glasses hold still what xdesk draws, as XREAL's SDK has
// them do (docs/research/notes-lsr-host-render.md). Every frame carries in its top two rows the head
// pose it was drawn from, as the record the X1 reads; the X1 turns each 32-line strip of it from that
// pose to the head's as the strip lights up. The head pose it turns to is xdesk's too: in this mode
// the glasses stop their own trackers and take the poses xdesk streams to their "remote" one, which
// they carry on to each strip with their own IMU. Rotation only (its 3DoF consumer).
#pragma once
#include <stdint.h>

/** The connection for the poses, kept open (and dialled again) on a thread of its own. */
void hr_start(void);
/** A head pose for the glasses: head -> world as x y z w (x right, y up, z back), at [ts] ns on the
 * glasses' clock (the IMU's stamps). Any one thread; never waits. */
void hr_pose(const float q[4], uint64_t ts);
/** 1 if the poses are reaching the glasses: one sent in the last 100 ms. */
int hr_fed(void);
/** After the GL context exists. */
void hr_init(void);
/** The record for the frame just drawn into the [w]x[h] window from the head pose [q] (x y z w) with
 * the half-angle tangents [tan_x] x [tan_y], written over its top two rows. [named]: the glasses warp
 * it with our poses; else with none, and [q] must be no turn. [pose_ns]: when the pose holds, on the
 * glasses' clock (their latency statistics only). */
void hr_draw_record(const float q[4], float tan_x, float tan_y, uint64_t pose_ns, int named, int w, int h);
/** Poses sent and not sent since the last call. */
void hr_stats(unsigned long *sent, unsigned long *failed);
/** The record's warp plane between far away (from the start: the warp turns the picture and nothing
 * else, as XREAL's SDK has it) and 1.6 m ahead (the old way, to compare); its new distance, m. The
 * thread that draws the records. */
float hr_plane_toggle(void);
