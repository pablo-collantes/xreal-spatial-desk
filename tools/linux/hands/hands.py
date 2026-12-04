#!/usr/bin/env python3
"""Hand keypoints on this machine with FAH-S (noahcao/FAH) through onnxruntime: an image or a video file in,
21 joints per hand out (2D pixels, 3D camera-frame metres, handedness, presence), drawn and timed. Later the
XREAL Eye's frames go through the same HandTracker.

    python3 tools/linux/hands/hands.py photo.jpg              # -> /tmp/fah-out/photo.png + joints on stdout
    python3 tools/linux/hands/hands.py clip.mp4 --out /tmp/fah-out/clip.mp4 --track
    python3 tools/linux/hands/hands.py photo.jpg --ep migraphx --bench 300   # timing: detector, pose (median / p95)

Setup: one venv per onnxruntime flavour under /tmp (they all install the module `onnxruntime`), no system packages:

    uv venv /tmp/ort-webgpu --python 3.12
    VIRTUAL_ENV=/tmp/ort-webgpu uv pip install onnxruntime-webgpu numpy opencv-python-headless
    /tmp/ort-webgpu/bin/python tools/linux/hands/hands.py clip.mp4 --ep webgpu --track
    # likewise /tmp/ort-migraphx with onnxruntime-migraphx, /tmp/fah-venv with plain onnxruntime (CPU)

Weights: the ONNX files tools/linux/hands/export_onnx.py writes to $MODELS_DIR/fah/onnx (default ~/models/fah/onnx):
fah-s-pose-j21.onnx (21 joints, the default), fah-s-pose.onnx (all 461 points), detector.onnx and the static
detector-<H>x<W>.onnx. The FAH weights and these exports are research / non-commercial only (FAH's WEIGHTS_LICENSE).

Execution providers (--ep), measured on the Radeon 8060S (docs/research/notes-hand-tracking-fah.md):
  migraphx  fastest (detector 9.6 ms, 1-2 hands 16 ms). Needs libmigraphx_c.so.3 from Arch's `migraphx` package
            (root to install). Without it: curl the package from the mirror, `tar --zstd -xf` it into
            /tmp/migraphx-pkg/root and run with
            LD_LIBRARY_PATH=/tmp/migraphx-pkg/root/opt/rocm/lib:/tmp/migraphx-pkg/root/opt/rocm/lib/migraphx/lib.
            Each input shape compiles once (~100 s), cached in ~/.cache/fah-hands/migraphx.
  webgpu    no root, no compile wait (detector 19.5 ms, 1-2 hands 15-22 ms). Dawn on Vulkan/RADV.
  cpu       detector 40 ms, 1-2 hands 31-54 ms.
  rocm      onnxruntime-rocm 1.22: crashes on gfx1151, and with HSA_OVERRIDE_GFX_VERSION=11.0.0 computes
            LayerNorm wrongly. Kept only to show that.
  migraphx-fp16  NaN outputs; kept only to show that.

Pipeline (FAH's image mode, decoder-free, no mesh fit): the YOLOv8 hand detector on a 640 letterbox -> per hand a
320x320 crop (left hands mirrored into right hands, as FAH does) with its camera-ray grid and CLIFF condition ->
FAH-S -> heatmap soft-argmax 2D joints, root-relative 3D joints, a learned root depth, and presence /
handedness-consistency logits. With --track the detector only runs every --det-every frames or when a hand is lost;
otherwise each hand is cropped where its joints were in the previous frame.
"""
import argparse
import json
import os
import sys
import time

import cv2
import numpy as np

MODELS = os.environ.get("MODELS_DIR", os.path.expanduser("~/models"))
ONNX_DIR = os.path.join(MODELS, "fah", "onnx")
JOINTS = ("wrist", "thumb1", "thumb2", "thumb3", "thumb4", "index1", "index2", "index3", "index4", "middle1", "middle2",
          "middle3", "middle4", "ring1", "ring2", "ring3", "ring4", "pinky1", "pinky2", "pinky3", "pinky4")
PARENTS = (-1, 0, 1, 2, 3, 0, 5, 6, 7, 0, 9, 10, 11, 0, 13, 14, 15, 0, 17, 18, 19)
FINGER_BGR = ((60, 60, 230), (40, 200, 250), (60, 200, 60), (230, 140, 40), (200, 60, 200))  # thumb .. pinky


def default_K(h, w):
    """SAM 3D Body / FAH default intrinsics: focal = image diagonal, centred principal point."""
    f = float(np.hypot(h, w))
    return np.array([[f, 0, w / 2.0], [0, f, h / 2.0], [0, 0, 1]], np.float32)


def fov_K(hfov_deg, h, w):
    f = (w / 2.0) / np.tan(np.radians(hfov_deg) / 2)
    return np.array([[f, 0, w / 2.0], [0, f, h / 2.0], [0, 0, 1]], np.float32)


def providers(ep, cache_dir=None, key="model"):
    ep = ep.lower()
    if ep == "cpu":
        return ["CPUExecutionProvider"]
    if ep == "rocm":
        return [("ROCMExecutionProvider", {"device_id": 0}), "CPUExecutionProvider"]
    if ep in ("migraphx", "migraphx-fp16"):
        o = {"device_id": 0, "migraphx_fp16_enable": "1" if ep.endswith("fp16") else "0"}
        if cache_dir:  # compiled programs reused across runs (MIGraphX compiles each input shape once, which is slow)
            os.makedirs(cache_dir, exist_ok=True)
            o["migraphx_model_cache_dir"] = cache_dir
        return [("MIGraphXExecutionProvider", o), "CPUExecutionProvider"]
    if ep == "webgpu":
        return [("WebGpuExecutionProvider", {}), "CPUExecutionProvider"]
    if ep == "vitisai":  # the Ryzen AI NPU (run through ryzenai.sh); static shapes only, compiled once per model and cached
        cache_dir = cache_dir or os.path.expanduser("~/.cache/fah-hands/vitisai")
        os.makedirs(cache_dir, exist_ok=True)
        return [("VitisAIExecutionProvider", {"cache_dir": cache_dir, "cache_key": key}), "CPUExecutionProvider"]
    raise ValueError(f"unknown --ep {ep}")


def session(path, ep, threads=0, cache_dir=None, batch=0):
    """batch: pin the graph's dynamic batch dimension ("b") to this size, so the provider only ever sees one static
    shape (MIGraphX: see Pose)."""
    import onnxruntime as ort

    so = ort.SessionOptions()
    if batch:
        so.add_free_dimension_override_by_name("b", batch)
    so.graph_optimization_level = ort.GraphOptimizationLevel.ORT_ENABLE_ALL
    if threads:
        so.intra_op_num_threads = threads
    # two sessions run back to back: with spinning on, the idle one's threads spin while the other runs and both
    # take ~2x longer on the CPU (measured: detector 39 -> 80 ms, pose 57 -> 106 ms)
    so.add_session_config_entry("session.intra_op.allow_spinning", "0")
    so.log_severity_level = 3
    t = time.perf_counter()
    s = ort.InferenceSession(path, so, providers=providers(ep, cache_dir, os.path.splitext(os.path.basename(path))[0]))
    return s, time.perf_counter() - t


class Detector:
    """FAH's YOLOv8 hand detector: letterbox (longer side imgsz, pad to a multiple of 32, gray 114, as ultralytics'
    auto letterbox), sigmoid class scores (0 left, 1 right), class-aware NMS."""

    def __init__(self, path, ep="cpu", imgsz=640, conf=0.3, iou=0.5, static=None, **kw):
        """path: detector.onnx (dynamic H, W); a detector-<H>x<W>.onnx next to it (export_onnx.py --det-shapes) is used
        for that letterbox shape when static (default: on any GPU provider)."""
        self.path, self.ep, self.kw = path, ep, kw
        self.static = ep != "cpu" if static is None else static
        self.sessions, self.load_s = {}, 0.0
        self.imgsz, self.conf, self.iou = imgsz, conf, iou

    def sess_for(self, shape):
        if shape not in self.sessions:
            p = os.path.join(os.path.dirname(self.path), f"detector-{shape[0]}x{shape[1]}.onnx")
            p = p if self.static and os.path.exists(p) else self.path
            if p == self.path and "dyn" in self.sessions:
                self.sessions[shape] = self.sessions["dyn"]
            else:
                self.sessions[shape], dt = session(p, self.ep, **self.kw)
                self.load_s += dt
                if p == self.path:
                    self.sessions["dyn"] = self.sessions[shape]
        return self.sessions[shape]

    def letterbox(self, img):
        h, w = img.shape[:2]
        r = min(self.imgsz / h, self.imgsz / w)
        nw, nh = int(round(w * r)), int(round(h * r))
        pw, ph = (self.imgsz - nw) % 32, (self.imgsz - nh) % 32
        if (w, h) != (nw, nh):
            img = cv2.resize(img, (nw, nh), interpolation=cv2.INTER_LINEAR)
        left, top = pw // 2, ph // 2
        img = cv2.copyMakeBorder(img, top, ph - top, left, pw - left, cv2.BORDER_CONSTANT, value=(114, 114, 114))
        return img, r, left, top

    def static_shapes(self):
        import glob
        import re

        if not hasattr(self, "_shapes"):
            self._shapes = sorted((int(m[1]) * int(m[2]), int(m[1]), int(m[2])) for m in (
                re.search(r"detector-(\d+)x(\d+)\.onnx$", f) for f in glob.glob(os.path.join(os.path.dirname(self.path), "detector-*.onnx"))) if m)
        return self._shapes

    def preprocess(self, img_bgr):
        lb, r, px, py = self.letterbox(img_bgr)
        h, w = lb.shape[:2]
        if self.static:  # pad (gray, centred) up to the smallest exported static shape that holds it, as FAH's Core ML path
            fit = [(H, W) for _, H, W in self.static_shapes() if H >= h and W >= w]
            if fit and fit[0] != (h, w):
                H, W = fit[0]
                top, left = (H - h) // 2, (W - w) // 2
                lb = cv2.copyMakeBorder(lb, top, H - h - top, left, W - w - left, cv2.BORDER_CONSTANT, value=(114, 114, 114))
                px, py = px + left, py + top
        return cv2.dnn.blobFromImage(lb, 1 / 255.0, swapRB=True), (r, px, py, img_bgr.shape[:2])

    def infer(self, x):
        return self.sess_for(x.shape[2:]).run(None, {"images": x})[0]

    def postprocess(self, out, meta):
        r, px, py, (h, w) = meta
        p = out[0].T  # (A, 6): cx, cy, w, h, p_left, p_right
        score, cls = p[:, 4:6].max(1), p[:, 4:6].argmax(1)
        k = score > self.conf
        p, score, cls = p[k], score[k], cls[k]
        boxes = np.concatenate([p[:, :2] - p[:, 2:4] / 2, p[:, :2] + p[:, 2:4] / 2], 1)
        keep = nms(boxes + cls[:, None] * 4096.0, score, self.iou)[:20]  # per class (offset trick)
        boxes, score, cls = boxes[keep], score[keep], cls[keep]
        boxes[:, [0, 2]] = ((boxes[:, [0, 2]] - px) / r).clip(0, w)
        boxes[:, [1, 3]] = ((boxes[:, [1, 3]] - py) / r).clip(0, h)
        return boxes.astype(np.float32), score.astype(np.float32), cls.astype(bool)

    def __call__(self, img_bgr):
        x, meta = self.preprocess(img_bgr)
        return self.postprocess(self.infer(x), meta)


def nms(boxes, scores, iou):
    order, keep = np.argsort(-scores), []
    area = (boxes[:, 2] - boxes[:, 0]) * (boxes[:, 3] - boxes[:, 1])
    while len(order):
        i = order[0]
        keep.append(i)
        xx0, yy0 = np.maximum(boxes[i, 0], boxes[order[1:], 0]), np.maximum(boxes[i, 1], boxes[order[1:], 1])
        xx1, yy1 = np.minimum(boxes[i, 2], boxes[order[1:], 2]), np.minimum(boxes[i, 3], boxes[order[1:], 3])
        inter = np.clip(xx1 - xx0, 0, None) * np.clip(yy1 - yy0, 0, None)
        order = order[1:][inter / (area[i] + area[order[1:]] - inter + 1e-9) <= iou]
    return np.array(keep, int)


class Pose:
    """FAH-S, decoder-free: crops + ray grid + CLIFF condition -> joints (FAH's HandEstimator._make_batch_fast,
    _forward_coreml and _kp_only_results, numpy only)."""

    def __init__(self, path, ep="cpu", bbox_padding=0.9, min_crop=1.1, fixed_batch=None, **kw):
        """fixed_batch (default 2 on MIGraphX): the session's batch is pinned to that size, every call zero-padded to it,
        larger batches in chunks. Measured 2026-11-30 with onnxruntime-migraphx 1.27.1 and the graph's batch left dynamic:
        the EP keeps one compiled program per session, so batch 1 -> 2 -> 1 reloaded the program at every change
        (~0.8 s each from the cache; a new batch size compiled for ~110 s); and its model cache stored the first
        program under a key for the unresolved shape, which a later session then ran on a different batch: a GPU
        memory access fault. Pinning the dimension gives one static shape and a cache key per batch size."""
        self.fixed = (2 if ep.startswith("migraphx") else 0) if fixed_batch is None else fixed_batch
        self.sess, self.load_s = session(path, ep, batch=self.fixed, **kw)
        self.S = self.sess.get_inputs()[0].shape[-1]
        self.names = [o.name for o in self.sess.get_outputs()]
        self.pad, self.min_crop = bbox_padding, min_crop

    def preprocess(self, img_bgr, boxes, is_right, K):
        """Crops (n,3,S,S) RGB [0,1], ray (n,4), cond (n,3), crop affines A (n,2,3) in the (mirrored for left) frame."""
        H, W = img_bgr.shape[:2]
        S, n = self.S, len(boxes)
        boxes = boxes.astype(np.float64).copy()
        flip = ~np.asarray(is_right, bool)
        boxes[flip, 0], boxes[flip, 2] = W - boxes[flip, 2] - 1, W - boxes[flip, 0] - 1  # left hands: the mirrored frame
        bw, bh = boxes[:, 2] - boxes[:, 0], boxes[:, 3] - boxes[:, 1]
        need = self.min_crop * bh / (4 / 3 * self.pad)  # tall boxes: widen to min_crop x the long side
        d = np.where((bh > bw) & (bw < need), (need - bw) / 2, 0.0)
        boxes[:, 0] -= d
        boxes[:, 2] += d
        center = (boxes[:, :2] + boxes[:, 2:]) / 2
        scale = (boxes[:, 2:] - boxes[:, :2]) * self.pad
        for ar in (0.75, 1.0):  # TopdownAffine: aspect 0.75, then the square input
            sw, sh = scale[:, 0], scale[:, 1]
            scale = np.where((sw > sh * ar)[:, None], np.stack([sw, sw / ar], 1), np.stack([sh * ar, sh], 1))
        s = S / scale[:, 0]
        A = np.zeros((n, 2, 3))
        A[:, 0, 0] = A[:, 1, 1] = s
        A[:, :, 2] = S / 2 - s[:, None] * center
        Fm = np.array([[-1.0, 0, W - 1], [0, 1, 0], [0, 0, 1]])
        crops = [cv2.warpAffine(img_bgr, (A[i] @ Fm) if flip[i] else A[i], (S, S), flags=cv2.INTER_LINEAR) for i in range(n)]
        x = cv2.dnn.blobFromImages(crops, 1 / 255.0, swapRB=True) if n else np.zeros((0, 3, S, S), np.float32)
        Ks = np.repeat(K[None].astype(np.float64), n, 0)
        Ks[flip, 0, 2] = W - 1 - K[0, 2]
        fx, fy, cx, cy = Ks[:, 0, 0], Ks[:, 1, 1], Ks[:, 0, 2], Ks[:, 1, 2]
        ray = np.stack([1 / (s * fx), (-A[:, 0, 2] / s - cx) / fx, 1 / (s * fy), (-A[:, 1, 2] / s - cy) / fy], 1)
        # CLIFF condition (SAM 3D Body, USE_INTRIN_CENTER off): box centre relative to the image centre and the crop size, / f
        cond = np.stack([(center[:, 0] - W / 2) / fx, (center[:, 1] - H / 2) / fx, scale[:, 0] / fx], 1)
        return x, ray.astype(np.float32), cond.astype(np.float32), A

    def infer(self, x, ray, cond):
        B = self.fixed or len(x)
        outs = []
        for i in range(0, len(x), B):
            xs, rs, cs = x[i:i + B], ray[i:i + B], cond[i:i + B]
            n = len(xs)
            if n < B:  # zero-padded to the fixed batch
                pad = lambda a: np.concatenate([a, np.zeros((B - n, *a.shape[1:]), a.dtype)])
                xs, rs, cs = pad(xs), pad(rs), pad(cs)
            outs.append([o[:n] for o in self.sess.run(self.names, {"img": xs, "ray": rs, "cond": cs})])
        return {name: np.concatenate([o[k] for o in outs]) for k, name in enumerate(self.names)}

    def postprocess(self, out, A, is_right, K, W):
        """Per hand: joints2d (21,2) px, joints3d (21,3) m camera frame (x right, y down, z forward), presence,
        side_score (the claimed handedness is right), conf (21,) heatmap peaks, vis (21,) visibility logits."""
        S, hands = self.S, []
        fx, fy, cx, cy = K[0, 0], K[1, 1], K[0, 2], K[1, 2]
        sig = lambda v: 1 / (1 + np.exp(-v))
        for i in range(len(A)):
            uv = (out["pt_uv"][i].astype(np.float64) * S - A[i][:, 2]) / A[i][0, 0]
            xyz = out["pt_xyz"][i].astype(np.float64)
            if not is_right[i]:
                uv[:, 0] = W - 1 - uv[:, 0]
                xyz[:, 0] *= -1
            tz = float(np.exp(out["pt_depth"][i]) * fx * A[i][0, 0] / S)  # learned root depth
            xy = ((uv - [cx, cy]) * (xyz[:, 2:3] + tz) / [fx, fy] - xyz[:, :2]).mean(0)
            t = np.array([*xy, tz])
            vl = out.get("verify_logits")
            hands.append(dict(
                is_right=bool(is_right[i]), joints2d=uv[:21].astype(np.float32), joints3d=(xyz[:21] + t).astype(np.float32),
                conf=out["pt_conf"][i, :21].astype(np.float32), vis=out["pt_vis"][i, :21].astype(np.float32) if "pt_vis" in out else None,
                presence=float(sig(vl[i, 0])) if vl is not None else 1.0, side_score=float(sig(vl[i, 1])) if vl is not None else 1.0,
                token=out["pt_token"][i] if "pt_token" in out else None))
        return hands

    def __call__(self, img_bgr, boxes, is_right, K):
        x, ray, cond, A = self.preprocess(img_bgr, boxes, is_right, K)
        if not len(A):
            return []
        return self.postprocess(self.infer(x, ray, cond), A, is_right, K, img_bgr.shape[1])


def joints_box(j2d, margin=0.1):
    lo, hi = j2d.min(0), j2d.max(0)
    c, side = (lo + hi) / 2, (hi - lo).max() * (1 + margin)
    return np.array([c[0] - side / 2, c[1] - side / 2, c[0] + side / 2, c[1] + side / 2], np.float32)


def box_iou(a, b):
    x0, y0, x1, y1 = max(a[0], b[0]), max(a[1], b[1]), min(a[2], b[2]), min(a[3], b[3])
    i = max(x1 - x0, 0) * max(y1 - y0, 0)
    return i / ((a[2] - a[0]) * (a[3] - a[1]) + (b[2] - b[0]) * (b[3] - b[1]) - i + 1e-9)


class HandTracker:
    """Detector + FAH-S, with FAH's verification step (a hand whose handedness-consistency is low is re-run
    mirrored, and the more consistent run kept; final score = sqrt(detector score x presence)). track=True: the
    detector runs every det_every frames or when a tracked hand is lost; between, each hand is cropped around its
    previous joints."""

    def __init__(self, onnx_dir=ONNX_DIR, pose="fah-s-pose-j21.onnx", ep="cpu", det_ep=None, track=False, det_every=10,
                 min_score=0.3, presence=0.5, max_hands=2, cache_dir=None, fixed_batch=None, side=None, **det_kw):
        """side: True (right) or False (left) keeps only the detector's boxes of that side, when it found any (one
        hand followed: one crop per frame instead of one per hand)."""
        cache = cache_dir or os.path.join(os.path.expanduser("~/.cache"), "fah-hands", ep)  # MIGraphX's / the NPU's compiled programs
        if ep == "vitisai" and pose == "fah-s-pose-j21.onnx":  # the NPU's compiler wants every shape fixed (export_npu.py)
            pose, fixed_batch = "fah-s-pose-j21-b1.onnx", 1
        self.det = Detector(os.path.join(onnx_dir, "detector.onnx"), det_ep or ep, cache_dir=cache, **det_kw)
        self.pose = Pose(os.path.join(onnx_dir, pose), ep, cache_dir=cache, fixed_batch=fixed_batch)
        self.track, self.det_every, self.min_score, self.presence, self.max_hands = track, det_every, min_score, presence, max_hands
        self.side = side
        self.reset()

    def reset(self):
        self.prev, self.k = [], 0

    def __call__(self, img_bgr, K=None, timing=None):
        H, W = img_bgr.shape[:2]
        K = default_K(H, W) if K is None else np.asarray(K, np.float32)
        tm = timing if timing is not None else {}
        t0 = time.perf_counter()
        use_det = not self.track or not self.prev or self.k % self.det_every == 0
        if use_det:
            x, meta = self.det.preprocess(img_bgr)
            t1 = time.perf_counter()
            o = self.det.infer(x)
            t2 = time.perf_counter()
            boxes, scores, is_right = self.det.postprocess(o, meta)
            t3 = time.perf_counter()
            tm.update(det_pre=t1 - t0, det_infer=t2 - t1, det_post=t3 - t2)
            if self.track and self.prev:  # detections that continue a tracked hand keep its side
                for i, b in enumerate(boxes):
                    m = max(self.prev, key=lambda h: box_iou(b, h["bbox"]))
                    if box_iou(b, m["bbox"]) > 0.3:
                        is_right[i] = m["is_right"]
            if self.side is not None and (is_right == self.side).any():
                k = is_right == self.side
                boxes, scores, is_right = boxes[k], scores[k], is_right[k]
        else:
            boxes = np.stack([joints_box(h["joints2d"]) for h in self.prev])
            scores = np.array([h["score"] for h in self.prev], np.float32)
            is_right = np.array([h["is_right"] for h in self.prev], bool)
            tm.update(det_pre=0.0, det_infer=0.0, det_post=0.0)
        boxes, scores, is_right = boxes[:4], scores[:4], is_right[:4]
        t4 = time.perf_counter()
        x, ray, cond, A = self.pose.preprocess(img_bgr, boxes, is_right, K)
        t5 = time.perf_counter()
        hands = []
        if len(A):
            out = self.pose.infer(x, ray, cond)
            t6 = time.perf_counter()
            hands = self.pose.postprocess(out, A, is_right, K, W)
            low = [i for i, h in enumerate(hands) if h["side_score"] < 0.5]
            if low:  # FAH's verification: try the other handedness for doubtful boxes, keep the more consistent run
                alt = self.pose(img_bgr, boxes[low], ~is_right[low], K)
                for i, h in zip(low, alt):
                    if h["side_score"] > hands[i]["side_score"]:
                        hands[i] = h
            t7 = time.perf_counter()
            tm.update(pose_pre=t5 - t4, pose_infer=t6 - t5, pose_post=t7 - t6, n_crops=len(A) + len(low))
        else:
            tm.update(pose_pre=t5 - t4, pose_infer=0.0, pose_post=0.0, n_crops=0)
        for h, b, s in zip(hands, boxes, scores):
            h["bbox"], h["det_score"] = b, float(s)
            h["score"] = float(np.sqrt(s * h["presence"]))
        hands = [h for h in hands if h["presence"] >= self.presence and h["score"] >= self.min_score]
        hands = sorted(hands, key=lambda h: -h["score"])
        kept = []  # one hand per place (overlapping duplicates: keep the better)
        for h in hands:
            if all(box_iou(joints_box(h["joints2d"]), joints_box(k["joints2d"])) < 0.5 for k in kept):
                kept.append(h)
        hands = kept[:self.max_hands]
        if self.track:
            lost = len(hands) < len(self.prev) and not use_det
            self.prev = hands
            self.k = 0 if lost else self.k + 1  # a lost hand: the detector on the next frame
        tm["total"] = time.perf_counter() - t0
        return hands


def draw(img, hands, timing=None):
    out = img.copy()
    sc = max(1, round(max(img.shape[:2]) / 640))
    for h in hands:
        j = h["joints2d"]
        for k in range(1, 21):
            c = FINGER_BGR[(k - 1) // 4]
            cv2.line(out, tuple(map(int, j[PARENTS[k]])), tuple(map(int, j[k])), c, 2 * sc, cv2.LINE_AA)
        for k in range(21):
            cv2.circle(out, tuple(map(int, j[k])), 3 * sc, (255, 255, 255) if k == 0 else FINGER_BGR[(k - 1) // 4], -1, cv2.LINE_AA)
        b = h["bbox"].astype(int)
        cv2.rectangle(out, tuple(b[:2]), tuple(b[2:]), (200, 200, 200), 1)
        z = h["joints3d"][0, 2]
        cv2.putText(out, f"{'R' if h['is_right'] else 'L'} {h['score']:.2f} z={z:.2f}m", (int(b[0]), max(12, int(b[1]) - 5)),
                    cv2.FONT_HERSHEY_SIMPLEX, 0.45 * sc, (255, 255, 255), sc, cv2.LINE_AA)
    if timing:
        cv2.putText(out, f"{timing['total'] * 1e3:.1f} ms", (8, 18 * sc), cv2.FONT_HERSHEY_SIMPLEX, 0.5 * sc, (0, 255, 255), sc, cv2.LINE_AA)
    return out


def stats(v):
    v = np.asarray(v) * 1e3
    return dict(median=round(float(np.median(v)), 2), p95=round(float(np.percentile(v, 95)), 2), mean=round(float(v.mean()), 2))


def bench(tr, img, n, K=None, warm=20):
    """Per-stage latency (ms) on one image: the detector and the pose network alone at batch 1 (one crop; on MIGraphX
    padded to the fixed batch), then the full image-mode pipeline."""
    H, W = img.shape[:2]
    K = default_K(H, W) if K is None else K
    x, meta = tr.det.preprocess(img)
    boxes, scores, is_right = tr.det.postprocess(tr.det.infer(x), meta)
    if not len(boxes):
        boxes, is_right = np.array([[W * 0.3, H * 0.3, W * 0.6, H * 0.7]], np.float32), np.array([True])
    px, ray, cond, A = tr.pose.preprocess(img, boxes[:1], is_right[:1], K)
    res = {}
    for name, fn in (("det_infer", lambda: tr.det.infer(x)), ("det_pre", lambda: tr.det.preprocess(img)),
                     ("pose_infer_b1", lambda: tr.pose.infer(px, ray, cond)),
                     ("pose_pre_b1", lambda: tr.pose.preprocess(img, boxes[:1], is_right[:1], K))):
        for _ in range(warm):
            fn()
        t = []
        for _ in range(n):
            t0 = time.perf_counter()
            fn()
            t.append(time.perf_counter() - t0)
        res[name] = stats(t)
    if len(boxes) >= 2:
        p2 = tr.pose.preprocess(img, boxes[:2], is_right[:2], K)
        for _ in range(warm):
            tr.pose.infer(*p2[:3])
        t = []
        for _ in range(n):
            t0 = time.perf_counter()
            tr.pose.infer(*p2[:3])
            t.append(time.perf_counter() - t0)
        res["pose_infer_b2"] = stats(t)
    t = []
    for k in range(n + warm):
        t0 = time.perf_counter()
        tr(img, K)
        if k >= warm:
            t.append(time.perf_counter() - t0)
    res["pipeline_image_mode"] = stats(t)
    return res


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("input", nargs="+", help="image(s) or one video file")
    p.add_argument("--ep", default="cpu", help="cpu | rocm | migraphx | migraphx-fp16 | webgpu")
    p.add_argument("--det-ep", default=None, help="the detector's EP (default: --ep)")
    p.add_argument("--onnx", default=ONNX_DIR)
    p.add_argument("--pose", default="fah-s-pose-j21.onnx", help="fah-s-pose-j21.onnx (joints only) or fah-s-pose.onnx")
    p.add_argument("--out", default="/tmp/fah-out", help="output dir (images) or .mp4 path (video)")
    p.add_argument("--track", action="store_true", help="video: detector every --det-every frames, crops from the last joints between")
    p.add_argument("--det-every", type=int, default=10)
    p.add_argument("--conf", type=float, default=0.3, help="detector score threshold")
    p.add_argument("--fov", type=float, default=0, help="the camera's horizontal field of view in degrees (default: FAH's "
                   "focal = image diagonal); the metric 3D depends on it")
    p.add_argument("--fixed-batch", type=int, default=None, help="pose batch (MIGraphX default 2: one compiled shape; 1 = "
                   "11 ms per hand instead of 16 ms for any 1-2 hands)")
    p.add_argument("--bench", type=int, default=0, help="time each stage over N runs (after warm-up) on the first image")
    p.add_argument("--max-frames", type=int, default=0)
    p.add_argument("--json", action="store_true", help="print every hand's joints as JSON lines")
    a = p.parse_args()

    t = time.perf_counter()
    tr = HandTracker(a.onnx, a.pose, a.ep, a.det_ep, track=a.track, det_every=a.det_every, conf=a.conf,
                     fixed_batch=a.fixed_batch)
    camK = lambda img: fov_K(a.fov, *img.shape[:2]) if a.fov else None
    print(f"# pose session {tr.pose.load_s:.2f}s on {tr.pose.sess.get_providers()[0]} (the detector session opens on the first "
          f"frame, one per letterbox shape)", file=sys.stderr)
    src = a.input[0]
    if src.lower().endswith((".mp4", ".mov", ".mkv", ".avi", ".webm")):
        cap = cv2.VideoCapture(src)
        fps = cap.get(cv2.CAP_PROP_FPS) or 30
        out_path = a.out if a.out.endswith(".mp4") else os.path.join(a.out, os.path.splitext(os.path.basename(src))[0] + "_hands.mp4")
        os.makedirs(os.path.dirname(out_path), exist_ok=True)
        vw, times, k = None, [], 0
        while True:
            ok, img = cap.read()
            if not ok or (a.max_frames and k >= a.max_frames):
                break
            tm = {}
            hands = tr(img, camK(img), timing=tm)
            tm["hands"] = len(hands)
            times.append(tm)
            if vw is None:
                vw = cv2.VideoWriter(out_path, cv2.VideoWriter_fourcc(*"mp4v"), fps, (img.shape[1], img.shape[0]))
            vw.write(draw(img, hands, tm))
            if a.json:
                print(json.dumps(dict(frame=k, hands=[dict(side="R" if h["is_right"] else "L", score=round(h["score"], 3),
                                                            joints2d=np.round(h["joints2d"], 1).tolist()) for h in hands])))
            k += 1
        vw.release()
        warm = times[5:] or times
        summ = {key: stats([t[key] for t in warm]) for key in ("det_infer", "pose_infer", "total")}
        dets = sum(1 for t in times if t["det_infer"] > 0)
        n_hands = sum(t["hands"] for t in times) / max(k, 1)
        print(f"# {k} frames -> {out_path}; {n_hands:.2f} hands/frame; detector ran on {dets}; per frame (ms): {summ}",
              file=sys.stderr)
        return
    os.makedirs(a.out, exist_ok=True)
    for path in a.input:
        img = cv2.imread(path)
        tm = {}
        hands = tr(img, camK(img), timing=tm)
        o = os.path.join(a.out, os.path.splitext(os.path.basename(path))[0] + ".png")
        cv2.imwrite(o, draw(img, hands, tm))
        print(f"{os.path.basename(path)} {img.shape[1]}x{img.shape[0]}: {len(hands)} hand(s), "
              f"{tm['total'] * 1e3:.1f} ms first call -> {o}")
        for h in hands:
            print(f"  {'right' if h['is_right'] else 'left '} score {h['score']:.2f} (det {h['det_score']:.2f}, presence {h['presence']:.2f}, "
                  f"side {h['side_score']:.2f}) wrist {h['joints2d'][0].round(1).tolist()} px, z {h['joints3d'][0, 2]:.3f} m, "
                  f"index tip {h['joints2d'][8].round(1).tolist()} px")
            if a.json:
                print(json.dumps(dict(side="R" if h["is_right"] else "L", joints2d=np.round(h["joints2d"], 1).tolist(),
                                      joints3d=np.round(h["joints3d"], 4).tolist())))
    if a.bench:
        img = cv2.imread(a.input[0])
        res = bench(tr, img, a.bench, camK(img))
        print(json.dumps(dict(ep=a.ep, pose=a.pose, image=os.path.basename(a.input[0]), load_s=dict(det=round(tr.det.load_s, 2),
                              pose=round(tr.pose.load_s, 2)), ms=res)))


if __name__ == "__main__":
    main()
