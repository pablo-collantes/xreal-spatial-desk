#!/usr/bin/env python3
"""Do the camera and the IMU agree? The gyro's rotation between two frames predicts where the room's
features move in the picture (the room is far next to how far the glasses move in 50 ms), so a
recording from record.py shows the IMU's axes against the camera's, the time offset between their
stamps, and the camera's focal lengths and centre, before OpenVINS has to cope with any of them.

    /tmp/nraxr-venv/bin/python tools/linux/vio/check_imu_cam.py /tmp/vio/move2.xvio
    (needs numpy, scipy, opencv-python-headless and av)

It prints, best first: the signed axis permutation S that makes gyro (S @ w) agree with the
picture (identity if the IMU's axes are the camera's, as the calibration says), the camera's time
minus the IMU's that fits best, and fx, fy, cx, cy fitted with those. The errors are the median
pixel distance between where KLT found each feature and where the gyro put it.
"""
import argparse
import itertools
import os
import struct
import sys

import av
import cv2
import numpy as np
from scipy.optimize import least_squares
from scipy.spatial.transform import Rotation

HERE = os.path.dirname(os.path.abspath(__file__))


def read(path):
    imu, frames = [], []
    with open(path, "rb") as f:
        if f.read(6) != b"XVIO1\n":
            raise SystemExit(f"{path} isn't a record.py stream")
        while (h := f.read(13)) and len(h) == 13:
            kind, t, n = struct.unpack("<BQI", h)
            p = f.read(n)
            if kind == 1:
                imu.append((t, *struct.unpack("<6f", p[:24])))
            elif kind == 2:
                frames.append((t, p[12:]))
    imu = np.array(sorted(imu), dtype=np.float64)
    return imu, frames


def decode(frames, w, h):
    """Grey frames with their stamps, decoded one access unit at a time (PyAV), so each frame keeps its
    own stamp: units before the first key frame, or broken ones, give no frame and no stamp."""
    codec = av.CodecContext.create("hevc", "r")
    stamps, pics = [], []
    for i, (t, au) in enumerate(frames):
        packet = av.Packet(au)
        packet.pts = i
        try:
            out = codec.decode(packet)
        except av.error.InvalidDataError:
            continue
        for f in out:
            if f.width == w and f.height == h:
                stamps.append(frames[f.pts][0])
                pics.append(f.to_ndarray(format="gray"))
    return stamps, pics


def gyro_rotation(imu, t0, t1):
    """R_I0I1: the IMU's orientation at t1 in its frame at t0, from the gyro (ns stamps)."""
    t = imu[:, 0]
    a, b = np.searchsorted(t, t0), np.searchsorted(t, t1)
    if a == 0 or b >= len(t):
        return None
    r = Rotation.identity()
    prev = t0
    for k in range(a, b + 1):
        nxt = min(t[k], t1)
        dt = (nxt - prev) * 1e-9
        if dt > 0:
            r = r * Rotation.from_rotvec(imu[k, 1:4] * dt)
        prev = nxt
    return r.as_matrix()


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("session")
    ap.add_argument("--config", default=os.path.join(HERE, "build", "config", "kalibr_imucam_chain.yaml"))
    ap.add_argument("--gap", type=int, default=3, help="frames between the two of each pair")
    ap.add_argument("--pairs", type=int, default=300, help="pairs used, the ones with the most rotation")
    a = ap.parse_args(argv[1:])

    fs = cv2.FileStorage(a.config, cv2.FILE_STORAGE_READ)
    cam = fs.getNode("cam0")
    seq = lambda n: [n.at(i).real() for i in range(n.size())]  # noqa: E731
    fx, fy, cx, cy = seq(cam.getNode("intrinsics"))
    dist = np.array(seq(cam.getNode("xvio_undistort")))
    w, h = [int(v) for v in seq(cam.getNode("resolution"))]
    rows = cam.getNode("T_cam_imu")
    t_cam_imu = np.array([seq(rows.at(i)) for i in range(rows.size())])
    r_ic = t_cam_imu[:3, :3]  # IMU vectors into the camera's frame

    imu, frames = read(a.session)
    stamps, pics = decode(frames, w, h)
    print(f"{len(imu)} IMU, {len(pics)} frames decoded; config fx {fx:.1f} fy {fy:.1f} cx {cx:.1f} cy {cy:.1f}")

    # Candidate pairs, most rotation first (by the gyro, axes don't matter for the size).
    cands = []
    for i in range(0, len(pics) - a.gap, a.gap):
        r = gyro_rotation(imu, stamps[i], stamps[i + a.gap])
        if r is not None:
            cands.append((np.degrees(Rotation.from_matrix(r).magnitude()), i))
    cands.sort(reverse=True)
    pairs = [i for deg, i in cands[:a.pairs] if deg > 0.8]
    print(f"{len(pairs)} pairs of frames {a.gap} apart, rotating {cands[len(pairs) - 1][0]:.1f}-{cands[0][0]:.1f} deg")

    # KLT tracks for each pair, as raw pixels.
    tracks = []
    for i in pairs:
        p0 = cv2.goodFeaturesToTrack(pics[i], 150, 0.01, 20)
        if p0 is None:
            continue
        p1, ok, err = cv2.calcOpticalFlowPyrLK(pics[i], pics[i + a.gap], p0, None, winSize=(21, 21), maxLevel=4)
        back, ok2, _ = cv2.calcOpticalFlowPyrLK(pics[i + a.gap], pics[i], p1, None, winSize=(21, 21), maxLevel=4)
        good = (ok.ravel() == 1) & (ok2.ravel() == 1) & (np.linalg.norm(back - p0, axis=2).ravel() < 0.5)
        if good.sum() >= 15:
            tracks.append((stamps[i], stamps[i + a.gap], p0[good].reshape(-1, 2), p1[good].reshape(-1, 2)))
    print(f"{len(tracks)} pairs tracked, {sum(len(t[2]) for t in tracks)} features")

    def residuals(k, s, offset_ns, rows=None):
        """Pixel errors of every feature: S on the gyro, the camera's time = IMU time + offset."""
        kx, ky, ux, uy = k
        K = np.array([[kx, 0, ux], [0, ky, uy], [0, 0, 1.0]])
        out = []
        for t0, t1, p0, p1 in tracks if rows is None else rows:
            r = rot_cache.get((t0, t1, offset_ns))
            if r is None:
                r = gyro_rotation(imu, t0 - offset_ns, t1 - offset_ns)
                rot_cache[(t0, t1, offset_ns)] = r
            if r is None:
                continue
            r = s @ r @ s.T  # the gyro with its axes changed by S
            rc = r_ic @ r @ r_ic.T  # R_C0C1
            b0 = cv2.undistortPoints(p0.reshape(-1, 1, 2), K, dist).reshape(-1, 2)
            b0 = np.hstack([b0, np.ones((len(b0), 1))])
            c1 = b0 @ rc  # = (rc.T @ b0.T).T: the same direction in the camera's frame at t1
            q = c1[:, :2] / c1[:, 2:3]
            u1 = cv2.undistortPoints(p1.reshape(-1, 1, 2), K, dist).reshape(-1, 2)
            out.append(((q - u1) * [kx, ky]).ravel())
        return np.concatenate(out) if out else np.zeros(0)

    rot_cache = {}
    k0 = np.array([fx, fy, cx, cy])
    med = lambda e: float(np.median(np.hypot(e[0::2], e[1::2])))  # noqa: E731

    # 1. The IMU's axes: every signed permutation, at no time offset.
    results = []
    for perm in itertools.permutations(range(3)):
        for signs in itertools.product((1, -1), repeat=3):
            s = np.zeros((3, 3))
            for row, (col, sign) in enumerate(zip(perm, signs)):
                s[row, col] = sign
            results.append((med(residuals(k0, s, 0, tracks[:60])), s))
    results.sort(key=lambda x: x[0])
    print("axes (gyro used as S @ w), best first:")
    for e, s in results[:4]:
        print(f"  {e:7.2f} px  S = {s.astype(int).tolist()}")
    s = results[0][1]
    ident = next(e for e, m in results if np.array_equal(m, np.eye(3)))
    print(f"  identity: {ident:.2f} px")

    # 2. The time offset, with those axes.
    best = None
    for off_ms in np.arange(-120, 121, 4):
        e = med(residuals(k0, s, int(off_ms * 1e6), tracks[:120]))
        if best is None or e < best[0]:
            best = (e, off_ms)
    fine = []
    for off_ms in np.arange(best[1] - 4, best[1] + 4.01, 0.5):
        fine.append((med(residuals(k0, s, int(off_ms * 1e6), tracks[:120])), off_ms))
    e_off, off_ms = min(fine)
    print(f"time offset: camera stamp = IMU time {off_ms:+.1f} ms ({e_off:.2f} px; at 0: {med(residuals(k0, s, 0, tracks[:120])):.2f} px)")

    # 3. The intrinsics, with those axes and that offset (a robust loss: translation makes outliers).
    off = int(off_ms * 1e6)
    fit = least_squares(lambda k: residuals(k, s, off), k0, loss="soft_l1", f_scale=2.0, x_scale=[100, 100, 50, 50])
    print(f"intrinsics: fx {fit.x[0]:.1f} fy {fit.x[1]:.1f} cx {fit.x[2]:.1f} cy {fit.x[3]:.1f} "
          f"({med(residuals(fit.x, s, off)):.2f} px; with the config's: {med(residuals(k0, s, off)):.2f} px)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
