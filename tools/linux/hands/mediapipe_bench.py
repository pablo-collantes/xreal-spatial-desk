#!/usr/bin/env python3
"""MediaPipe Hands (HandLandmarker task) timed on the same inputs as hands.py, as the baseline.

    uv venv /tmp/mp-venv --python 3.12 && VIRTUAL_ENV=/tmp/mp-venv uv pip install mediapipe opencv-python-headless numpy
    curl -o ~/models/mediapipe-hands/hand_landmarker.task \
        https://storage.googleapis.com/mediapipe-models/hand_landmarker/hand_landmarker/float16/latest/hand_landmarker.task
    /tmp/mp-venv/bin/python tools/linux/hands/mediapipe_bench.py clip.mp4 [--delegate gpu] [--out /tmp/fah-out/mp.mp4]

IMAGE mode runs the palm detector + landmark model on every frame; VIDEO mode is MediaPipe's tracker (the palm
detector only when a hand is lost), the configuration MediaPipe is normally used in.
"""
import argparse
import os
import time

import cv2
import mediapipe as mp
import numpy as np
from mediapipe.tasks import python as mpt
from mediapipe.tasks.python import vision

MODEL = os.path.join(os.environ.get("MODELS_DIR", os.path.expanduser("~/models")), "mediapipe-hands", "hand_landmarker.task")
PARENTS = (-1, 0, 1, 2, 3, 0, 5, 6, 7, 0, 9, 10, 11, 0, 13, 14, 15, 0, 17, 18, 19)


def run(path, mode, delegate, out=None, n_max=0):
    d = mpt.BaseOptions.Delegate.GPU if delegate == "gpu" else mpt.BaseOptions.Delegate.CPU
    t = time.perf_counter()
    lm = vision.HandLandmarker.create_from_options(vision.HandLandmarkerOptions(
        base_options=mpt.BaseOptions(model_asset_path=MODEL, delegate=d), num_hands=2,
        running_mode=vision.RunningMode.VIDEO if mode == "video" else vision.RunningMode.IMAGE))
    load = time.perf_counter() - t
    cap, times, found, k, vw = cv2.VideoCapture(path), [], 0, 0, None
    while True:
        ok, img = cap.read()
        if not ok or (n_max and k >= n_max):
            break
        im = mp.Image(image_format=mp.ImageFormat.SRGB, data=cv2.cvtColor(img, cv2.COLOR_BGR2RGB))
        t = time.perf_counter()
        r = lm.detect_for_video(im, int(k * 1000 / 30)) if mode == "video" else lm.detect(im)
        times.append(time.perf_counter() - t)
        found += len(r.hand_landmarks)
        if out:
            for hand in r.hand_landmarks:
                p = np.array([[q.x * img.shape[1], q.y * img.shape[0]] for q in hand])
                for j in range(1, 21):
                    cv2.line(img, tuple(map(int, p[PARENTS[j]])), tuple(map(int, p[j])), (0, 255, 0), 2)
            vw = vw or cv2.VideoWriter(out, cv2.VideoWriter_fourcc(*"mp4v"), 30, (img.shape[1], img.shape[0]))
            vw.write(img)
        k += 1
    if vw:
        vw.release()
    v = np.array(times[10:]) * 1e3
    print(f"mediapipe {mode}/{delegate}: load {load:.2f}s, {k} frames, {found / max(k, 1):.2f} hands/frame, "
          f"per frame median {np.median(v):.2f} ms, p95 {np.percentile(v, 95):.2f} ms")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("video")
    p.add_argument("--delegate", default="cpu", choices=["cpu", "gpu"])
    p.add_argument("--mode", default="both", choices=["image", "video", "both"])
    p.add_argument("--out", default="")
    p.add_argument("--max-frames", type=int, default=0)
    a = p.parse_args()
    for m in (("image", "video") if a.mode == "both" else (a.mode,)):
        run(a.video, m, a.delegate, a.out if m == "video" else None, a.max_frames)
