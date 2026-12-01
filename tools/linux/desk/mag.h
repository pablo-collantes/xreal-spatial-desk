// Yaw from the glasses' magnetometer (report 0x04 on 52998, 400 a second, microtesla in axes of its
// own). Gravity holds pitch and roll; nothing held yaw, so the room slid slowly with the gyro's
// offset error. The field where the head is stays put in the room, so its heading is a yaw to hold.
//
// The sensor isn't calibrated (the factory's mag_bias is 0): the glasses' own parts add a field that
// turns with the head, as big as the Earth's. It's learned from the head's own turns, with no figure
// eight: over the last minute, the offset and the room's field that best explain what the sensor
// read in each pose the gyro gave. Its axes are the gyro's turned (gyro_q_mag): of the 24 ways a
// sensor can be mounted square, the one that fits. Then, gently: the heading taken when the world is
// set (the start, a recenter) is held, turning the world toward it at most a fraction of a degree a
// second; readings with the wrong strength or dip (a magnet, a speaker, steel) are left out.
#pragma once
#include <stdint.h>

/** The calibration kept from earlier runs at [path], and kept there as it's learned; the fitting
 * thread started. */
void mag_init(const char *path);
/** A reading [m] (its own axes) at [ts] (ns, the glasses' clock), with the head's sensor -> world
 * rotation [r] (row-major) then: the turn about up (rad; + turns the world as a turn to the left)
 * that holds the yaw. 0 until the sensor is calibrated, and while the field looks disturbed. */
float mag_sample(const float *m, const float *r, uint64_t ts);
/** The world was turned [yaw] about up (a recenter; as the turn mag_sample gives): the readings
 * kept are turned with it, and the heading to hold is taken again. */
void mag_turned(float yaw);
/** The world was set afresh (the start, the head's axes learned again): the readings kept are
 * dropped, and the heading to hold is taken again. */
void mag_reset(void);
/** 1 while it holds the yaw: a recenter's turn is then the viewer's, not the gyro's drift. */
int mag_holding(void);
/** For the stats line. */
void mag_status(char *out, int size);
/** Something worth showing in view (it started holding, or stopped), once; 0 if nothing new. */
int mag_news(char *out, int size);
