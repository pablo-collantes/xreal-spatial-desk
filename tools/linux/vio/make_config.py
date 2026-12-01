#!/usr/bin/env python3
"""OpenVINS's three config files for these glasses, from their factory calibration. Standard library only.

    tools/linux/vio/make_config.py                       # reads the calibration from the glasses
    tools/linux/vio/make_config.py --cal cal.json        # or from a saved copy (xreal.calibration)
    tools/linux/vio/make_config.py --frame 1280x720 --crop 0,189,2016,1134

into tools/linux/vio/build/config/ (each pair of glasses has its own calibration, so it isn't in git).

The calibration (0x271F, with the XREAL Eye on) gives the colour camera at 2016x1512: fc, cc and a
five-term radial-tangential distortion, and the camera's pose in the IMU's frame under SLAM_camera
(the same sensor at a quarter of the size: fc and cc are the RGB ones / 4). The stream on 52995 is
1280x720, taken here as the centred 16:9 band of the 2016x1512 picture (2016x1134 from row 189),
scaled by 1280/2016. That is a guess (docs/research/notes-eye-camera-and-pose.md); xvio refines the
intrinsics online, and --crop changes it.

OpenVINS's radtan model has four terms (k1, k2, p1, p2) and folding k3 into them misses by ~5 px in
the corners, so xvio undistorts each frame itself with all five (xvio_undistort in the camera file)
and OpenVINS is given a pinhole camera with no distortion. The IMU noise is the calibration's
own imu_noises: gyro noise density, gyro random walk, accel noise density, accel random walk (the
order the values' sizes say; they are already a few times the sensor's measured spread, as OpenVINS
advises).
"""
import argparse
import json
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
import xreal  # noqa: E402


def jpl_rotation(q):
    """The rotation matrix of a JPL quaternion (x, y, z, w), as OpenVINS's quat_2_Rot."""
    x, y, z, w = q
    n = math.sqrt(x * x + y * y + z * z + w * w)
    x, y, z, w = x / n, y / n, z / n, w / n
    v = (x, y, z)
    skew = ((0, -z, y), (z, 0, -x), (-y, x, 0))
    return [[(2 * w * w - 1) * (i == j) - 2 * w * skew[i][j] + 2 * v[i] * v[j] for j in range(3)] for i in range(3)]


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--cal", help="the calibration JSON; read from the glasses if not given")
    ap.add_argument("--frame", default="1280x720", help="the stream's size")
    ap.add_argument("--crop", default=None, help="x,y,w,h of the 2016x1512 picture the stream shows (default: centred, the stream's shape)")
    ap.add_argument("--out", default=os.path.join(HERE, "build", "config"))
    ap.add_argument("--track-hz", type=float, default=30, help="frames tracked per second (the camera sends ~60)")
    ap.add_argument("--intrinsics", default=None, help="fx,fy,cx,cy measured (check_imu_cam.py) instead of the crop's")
    # check_imu_cam.py on a 1S (2026-11-30): the picture moves as the gyro says 8 ms after the frame's
    # stamp, about half its exposure at 60 fps. OpenVINS refines it, but from 0 it drops the frames
    # of a quick turn as outliers before it gets there, and drifts on the IMU alone.
    ap.add_argument("--time-offset-ms", type=float, default=8.0, help="IMU time minus the frame's stamp")
    a = ap.parse_args(argv[1:])

    if a.cal:
        cal = json.load(open(a.cal))
    else:
        c = xreal.Control()
        try:
            cal = xreal.calibration(c)
        finally:
            c.close()
    rgb = cal["RGB_camera"]["device_1"]
    slam = cal["SLAM_camera"]["device_1"]
    imu = cal["IMU"]["device_1"]
    if rgb.get("camera_model") != "radial":
        raise SystemExit(f"the camera's model is {rgb.get('camera_model')}, not radial")

    full_w, full_h = rgb["resolution"]
    w, h = map(int, a.frame.split("x"))
    if a.crop:
        cx0, cy0, cw, ch = map(float, a.crop.split(","))
    else:
        cw = full_w
        ch = cw * h / w
        cx0, cy0 = 0.0, (full_h - ch) / 2
    s = w / cw
    if abs(h / ch - s) > 1e-3:
        raise SystemExit(f"the crop {cw:.0f}x{ch:.0f} doesn't have the stream's shape {w}x{h}")
    fx, fy = rgb["fc"][0] * s, rgb["fc"][1] * s
    cx, cy = (rgb["cc"][0] - cx0) * s, (rgb["cc"][1] - cy0) * s
    if a.intrinsics:
        fx, fy, cx, cy = map(float, a.intrinsics.split(","))
    k1, k2, p1, p2, k3 = rgb["kc"]

    # The camera's pose in the IMU's frame. imu_q_cam is JPL: R_CtoI, the rotation taking the camera's
    # vectors into the IMU's frame (Trawny's ^I_C q); it is under 0.2 degrees, and xvio refines it.
    r_ci = jpl_rotation(slam["imu_q_cam"])
    p_ci = slam["imu_p_cam"]
    r_ic = [[r_ci[j][i] for j in range(3)] for i in range(3)]
    p_ic = [-sum(r_ic[i][k] * p_ci[k] for k in range(3)) for i in range(3)]
    t_cam_imu = [r_ic[i] + [p_ic[i]] for i in range(3)] + [[0.0, 0.0, 0.0, 1.0]]

    gyro_nd, gyro_rw, accel_nd, accel_rw = imu["imu_noises"]

    os.makedirs(a.out, exist_ok=True)
    fmt = lambda v: f"{v:.10g}"  # noqa: E731
    row = lambda r: "[" + ", ".join(fmt(v) for v in r) + "]"  # noqa: E731
    with open(os.path.join(a.out, "kalibr_imucam_chain.yaml"), "w") as f:
        f.write("%YAML:1.0\n\n")
        f.write(f"# From the XREAL Eye's factory calibration (FSN {cal.get('FSN', '?')}) by make_config.py:\n")
        f.write(f"# the 2016x1512 picture's {cw:.0f}x{ch:.0f} at ({cx0:.0f}, {cy0:.0f}), scaled by {s:.6f};\n")
        f.write("# xvio undistorts each frame with xvio_undistort (k1, k2, p1, p2, k3), so OpenVINS sees no distortion.\n")
        f.write("cam0:\n  T_cam_imu:\n")
        for r in t_cam_imu:
            f.write(f"    - {row(r)}\n")
        f.write("  cam_overlaps: []\n  camera_model: pinhole\n")
        f.write("  distortion_coeffs: [0, 0, 0, 0]\n  distortion_model: radtan\n")
        f.write(f"  xvio_undistort: {row([k1, k2, p1, p2, k3])}\n")
        f.write(f"  intrinsics: {row([fx, fy, cx, cy])}\n  resolution: [{w}, {h}]\n")
        f.write(f"  rostopic: /xreal/eye\n  timeshift_cam_imu: {fmt(a.time_offset_ms / 1000)}\n")
    with open(os.path.join(a.out, "kalibr_imu_chain.yaml"), "w") as f:
        f.write("%YAML:1.0\n\n")
        f.write(f"# The glasses' IMU (ICM-45686 at 1000 Hz), noise from the calibration's imu_noises (FSN {cal.get('FSN', '?')}).\n")
        f.write("imu0:\n  T_i_b:\n")
        for r in ([1.0, 0, 0, 0], [0, 1.0, 0, 0], [0, 0, 1.0, 0], [0, 0, 0, 1.0]):
            f.write(f"    - {row(r)}\n")
        f.write(f"  accelerometer_noise_density: {fmt(accel_nd)}\n  accelerometer_random_walk: {fmt(accel_rw)}\n")
        f.write(f"  gyroscope_noise_density: {fmt(gyro_nd)}\n  gyroscope_random_walk: {fmt(gyro_rw)}\n")
        f.write("  rostopic: /xreal/imu\n  time_offset: 0.0\n  update_rate: 1000\n  model: \"kalibr\"\n")
        eye = ([1.0, 0, 0], [0, 1.0, 0], [0, 0, 1.0])
        for name in ("Tw", "R_IMUtoGYRO", "Ta", "R_IMUtoACC"):
            f.write(f"  {name}:\n" + "".join(f"    - {row(r)}\n" for r in eye))
        f.write("  Tg:\n" + "".join(f"    - {row([0, 0, 0])}\n" for _ in range(3)))
    template = open(os.path.join(HERE, "estimator_config.yaml")).read()
    with open(os.path.join(a.out, "estimator_config.yaml"), "w") as f:
        f.write(template.replace("@TRACK_HZ@", fmt(a.track_hz)))
    print(f"camera  {w}x{h}: fx {fx:.1f} fy {fy:.1f} cx {cx:.1f} cy {cy:.1f}; undistorted by xvio "
          f"(k1 {k1:.4f} k2 {k2:.4f} p1 {p1:.5f} p2 {p2:.5f} k3 {k3:.4f})")
    print(f"time    the IMU's clock is {a.time_offset_ms:+.1f} ms from the frames' stamps")
    print(f"camera in the IMU's frame: {', '.join(f'{v * 100:.1f}' for v in p_ci)} cm")
    print(f"imu     gyro {gyro_nd:g} rad/s/sqrt(Hz), walk {gyro_rw:g}; accel {accel_nd:g} m/s^2/sqrt(Hz), walk {accel_rw:g}")
    print(f"written to {a.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
