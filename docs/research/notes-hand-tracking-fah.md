# Hand tracking on the PC with FAH, instead of the glasses' Gesture Control

Research date: 2026-11-30. Measured on this machine (AMD Ryzen AI MAX+ 395, Radeon 8060S iGPU, gfx1151, 62 GB,
Arch, ROCm 7.2.4, Mesa 26.2.5) on recorded video and photos. **Nothing here touched the glasses**; the Eye's own
frames have not been run through it yet.

**What the labels mean** (as in the other notes)
- **CONFIRMED**: measured here (command given), or stated in the source cited (file and line, or the doc).
- **UNVERIFIED**: claimed by one source and not checked here.
- **INFERRED**: my reasoning from the evidence.

Prototype: `tools/linux/hands/` (`export_onnx.py`, `hands.py`, `mediapipe_bench.py`); the phone and tablet bench (§7) is not in this repository. Weights: `~/models/fah/`.
FAH clone: `external/FAH` at `4c0902aab99edc3d2d20f0faa95b255783dd3913` (2026-11-29).

---

## 0. Answer first

- **FAH-S, the lightest FAH model, runs here with onnxruntime, on the iGPU, and gives the same joints as
  PyTorch.** Exported by `tools/linux/hands/export_onnx.py` without FAH's gated SAM 3D Body config (only 29 M of the
  checkpoint's 259 M parameters are used for the joints).
- **Best provider: MIGraphX** (`onnxruntime-migraphx` + the `migraphx` package's libraries). On a 1280x720 frame,
  two hands: detector 9.6 ms, FAH-S 15.9 ms (10.9 ms for one hand), a whole frame with the detector 27 ms; tracked
  (the detector only every 10th frame) **15.9 ms median, 17.1 mean, 25.9 p95** per frame. Catch: ~100 s of
  compilation per input shape the first time (cached after), and two EP bugs worked around (§2).
- **No-root fallback: WebGPU** (`onnxruntime-webgpu`, pip only): 22.8 ms per tracked frame. CPU: 54.6 ms. The ROCm
  EP crashes on gfx1151, and with a gfx override computes LayerNorm wrongly: unusable.
- **Realistic end to end:** ~60 ms from hand motion to a decided gesture (38 ms of it is the glasses' camera
  path, before the PC sees the frame), ~75-95 ms to the cursor on the glasses; **30 fps with two hands comfortably,
  60 fps with one** (§5).
- **Versus the firmware's Gesture Control:** it runs MediaPipe-style detector + keypoint networks on the glasses' NPU,
  reports at 30 Hz, and offers cursor, pinch-click (300 ms hold), fist-to-pause, palm-flip scroll, back-of-hand menu
  and grab-to-recenter, all sent as a HID mouse. Ours has every finger's 3D joints, so right click, drag, scroll,
  window grab/scale and workspace swipes are rules on our side (§4), and it can work in xdesk's world frame.
- **Licence:** FAH's weights (and our ONNX exports) are **research / non-commercial only**. Fine for this desk; for
  anything shipped, MediaPipe Hands (Apache-2.0, 8 ms per frame on the CPU here, but weaker with occlusion) is the
  fallback.
- **Phones (§7, measured 2026-12-01):** on the Galaxy Z Fold 6's NPU, FAH-S takes **11.9 ms a hand** (a rewritten
  fp16 export, every node on the NPU) and MediaPipe's two networks ~1.8 ms. On the Tab S10+ (MediaTek), FAH-S has no
  working NPU route yet (362 ms on the CPU); MediaPipe's landmarks run on its NPU in 3 ms.
- **Recommendation:** build the desk's hand input on FAH-S via the MIGraphX EP at 30 fps tracked (WebGPU if the
  `migraphx` package is not installed), on the Eye's colour stream decoded with VAAPI, with the real intrinsics;
  keep the glasses' Gesture Control off. Next: run it on real Eye frames (§6).

---

## 1. What FAH is

### CONFIRMED (README and code at the commit above)
- **Output per hand:** handedness (`is_right`), a score, a box, **21 joints in 2D (pixels) and 3D (camera frame,
  metres, x right, y down, z forward)** in OpenPose order (wrist, thumb 1-4, index 1-4, middle 1-4, ring 1-4,
  pinky 1-4) with the MANO joint definition; optionally a fitted MANO mesh (778 vertices) or MHR-Hand mesh, 40 bone
  + 400 dense surface points, a part map, an instance mask and hand-object contact (`docs/usage.md`, "Outputs").
- **Input:** one BGR frame and the camera intrinsics K (default: focal = image diagonal, centred). It is a
  two-stage top-down pipeline: a **hand detector** (`shared/detector.pt`, a YOLOv8-seg network with classes
  `left`/`right`, run without ultralytics by `fah/yolo.py`) on a 640 letterbox, then **per hand a square crop**,
  left hands mirrored into right hands (`fah/estimator.py` `_make_batch`, `flip_boxes`). Video mode adds a causal
  refiner, filters and track proposals; world mode adds a camera trajectory.
- **Model zoo** (README):

  | model | encoder | crop | HOT3D PA-MPJPE | fps, RTX 4070 Ti SUPER, TensorRT, with mesh fit |
  |---|---|---|---|---|
  | **FAH-S** | DINOv3 ViT-S/16 | 320 | 5.25 mm | 101 (125 without fit, parts, contact) |
  | FAH-B | DINOv3 ViT-B/16 | 320 | 4.57 mm | 89 |
  | FAH-L (default) | DINOv3 ViT-L/16 | 320 | 4.31 mm | 65 |
  | FAH-H | DINOv3 ViT-H+/16 | 448 | 4.12 mm | 27 |

- **The lightest is FAH-S.** Its `model.pt` is 1037 MB, but **inference uses ~29 M of its 259 M parameters**: the
  student encoder (DINOv3 ViT-S/16 at 320 + adapter, 23.7 M) and the decoder-free heads (ray embedding, keypoint
  head, verification head, 5.4 M). The rest is SAM 3D Body's hand decoder and MHR head, unused by the decoder-free
  (`kp_only`) model (`bench/methods/fah.py` L68-L130, `fah/hand_model.py` L646; counted by
  `tools/linux/hands/export_onnx.py`). The keypoint head predicts 461 points (21 joints + 40 bone + 400 surface) as
  heatmaps on an 80x80 grid (soft-argmax), root-relative 3D per point, a learned root depth, per-point visibility,
  and two verification logits: *a hand is in this crop* and *the claimed handedness is right*.
- **The detector** is 27.2 M parameters (YOLOv8m-seg size).
- **Licence:**
  - Code: Apache-2.0, except files derived from SAM 3D Body (SAM License) and the vendored DINOv3 code (DINOv3
    License) (`NOTICE`).
  - **All weights, the detector and any export (ONNX included): `WEIGHTS_LICENSE` = SAM License + DINOv3 License
    pass-through, plus "research and other non-commercial purposes only"** (Part 3, because MANO, ARCTIC, HOT3D,
    DexYCB, WiLoR outputs etc. forbid commercial use of networks trained on them). The detector also carries
    Ultralytics YOLOv8 (AGPL-3.0 lineage) attribution (Part 4). **Fine for a personal desk; not for anything sold or
    published as a product.** Our ONNX files must carry that licence if shared.
- **Install friction:** FAH's own loader builds the full SAM 3D Body model from `model_config.yaml` of the **gated**
  `facebook/sam-3d-body-dinov3` repo (accept the SAM licence, `hf auth login`) plus `mhr_model.pt` (public, Apache-2.0)
  and MANO (registration) for the mesh fit (README "Install"). The joints alone need none of that, see §2.

---

## 2. Running FAH-S with onnxruntime

### CONFIRMED (this machine)
- **Export without the gated config.** `tools/linux/hands/export_onnx.py` builds the decoder-free modules straight
  from `fah-s/model.pt` (their shapes read from the tensors, as `FAHMethod` does) and traces FAH's own `PoseNet`
  wrapper from `scripts/build_coreml.py` (the graph FAH ships to Core ML). Two fixes were needed:
  - FAH's `FourierPositionEncoding` loops over the batch in Python, so the traced graph only worked at the export
    batch size (onnxruntime: "Gather ... idx=1 must be within [-1,0]" at batch 1). Replaced by the same features
    vectorised (checked equal, 1e-5).
  - The detector's anchor grid computed in-graph (dynamic H, W) is miscomputed by the ROCm EP ("Concat ... 4000 and
    200"); static-shape detector graphs (`detector-<H>x<W>.onnx`, anchors as constants) fix that and suit MIGraphX,
    which compiles per shape anyway.
- **Parity, ONNX (onnxruntime CPU) vs PyTorch**, random input, batch 1/2/3: max |Δ| 4e-6 (uv, crop units), 2e-7 m
  (xyz), 1e-5 overall; detector 1.6e-3 px.
- **Outputs are sane.** The pipeline (detector -> crops -> FAH-S -> joints, FAH's verification re-run for doubtful
  handedness) was run on 8 frames of FAH's own demo videos (`docs/assets/videos/test_video_ego.mp4`, `..._selfie.mp4`,
  the raw "Input" panel, 640x316 / 640x396) and 7 MediaPipe test photos. Every hand was found with the right side,
  and the joints match the FAH-L reference panel of the same frame closely (`/tmp/fah-out/compare_ref.jpg`: ours
  left, FAH-L + MANO right). Fist, pointing, rotated pointing, thumb up, victory and both open-hand photos are right.
- ONNX files (`~/models/fah/onnx/`): `fah-s-pose.onnx` (all 461 points, 114 MB), `fah-s-pose-j21.onnx` (only the 21
  joint queries; the per-point queries are independent, so the joints are identical, 114 MB), `detector.onnx` and
  `detector-{320,384,480,640}x640.onnx` (106 MB each, fp32).

### Execution providers on the Radeon 8060S (gfx1151)

How each was installed: a venv per package under /tmp (`uv venv /tmp/ort-<ep> --python 3.12`, `uv pip install
<package> numpy opencv-python-headless`); no system package installed, no sudo. Accuracy = the same two real hand
crops through each EP, compared with onnxruntime CPU (`/tmp/fah-parity/parity2.py`).

| EP (package) | Loads on gfx1151? | Correct? | Verdict |
|---|---|---|---|
| CPU (`onnxruntime` 1.32.0) | yes | reference | works; ~18 fps tracked (§ Timing) |
| **MIGraphX** (`onnxruntime-migraphx` 1.27.1) | **only with `libmigraphx_c.so.3`**, which is in Arch's `migraphx` 7.2.3 package (not installed; installing it needs root). Tested by extracting that package to `/tmp/migraphx-pkg` and `LD_LIBRARY_PATH` | **yes: 0.0002 px, 0.000 mm** | **works, the fastest correct one.** Compiles each input shape on first use, **80-110 s** per shape, cached to `~/.cache/fah-hands/migraphx/*.mxr` (100-200 MB each); a cached start is ~0.6 s + ~1-1.6 s for the first frame |
| MIGraphX fp16 (`migraphx_fp16_enable`) | yes | **no: NaN outputs** | 9.0 ms / 10.0 ms (1 / 2 crops), but unusable as is |
| **WebGPU** (`onnxruntime-webgpu` 1.27.0; Dawn on Vulkan/RADV) | yes, pip only | **yes: 0.000 px** (verify logits 1.5e-5) | **works, no root, no compile wait** (0.3 s session, 0.2 s first frame); ~1.4-2x slower than MIGraphX |
| ROCm (`onnxruntime-rocm` 1.22.2.post3, against /opt/rocm 7.2.4) | **segfaults on any kernel, even a single Add**; runs only with `HSA_OVERRIDE_GFX_VERSION=11.0.0` (gfx1100 code) | detector exact, **pose wrong** (joints hundreds of px off): `LayerNormalization` (and `ReduceMean`, with LayerNorm decomposed at opset 16) give 28-55 % relative error; found by exposing every intermediate tensor (`/tmp/fah-parity/op_bisect.py`) | **unusable.** Fast (pose 8.8 / 12.1 ms) but wrong; and the last `onnxruntime-rocm` on PyPI is 1.22.2 while `onnxruntime-migraphx` is at 1.27.1 (INFERRED: AMD's maintained path is MIGraphX) |
| Vulkan EP | no such package (not on PyPI); WebGPU is onnxruntime's route to Vulkan | - | - |
| OpenVINO | Intel only; skipped | - | - |
| NPU (XDNA2 `aie2p`, VitisAI EP) | not tried | - | see §6 |

Two MIGraphX EP traps, both found here and worked around in `hands.py`:
- **One compiled program per session.** A session that sees batch 1, then 2, then 1 reloads its program at every
  change: ~0.8 s each (a new batch size compiles for ~110 s). So the pose session's batch is pinned
  (`add_free_dimension_override_by_name("b", 2)`) and every call is zero-padded to 2.
- **Its model cache keyed the first program by the unresolved dynamic shape**, and a later session (batch 1) ran
  that batch-2 program: `Memory access fault by GPU node-1 ... Page not present`, the process killed. Pinning the
  dimension avoids it. A second session of the same model in one process also faulted.
- With the batch pinned, both sizes compile once (b1 96 s, b2 106 s), reload from the cache in **1.4-1.5 s**, give
  the same joints as the CPU (0.0002 px) and no longer fault: **1 crop 10.9 / 11.1 ms (batch 1), 1-2 crops
  15.9 / 16.0 ms (batch 2)**. `--fixed-batch 1` is the better choice when one hand is expected (two hands then cost
  two runs, ~22 ms).

### Timing

All numbers: median / p95 in ms after 20 warm-up runs, 300 timed runs (`hands.py --bench 300`), on a 1280x720
frame (the Eye's colour stream size; letterbox 384x640) with two hands, FAH-S joints-only graph. CPU =
onnxruntime's default 16 threads, with intra-op spinning off (two sessions back to back with spinning on doubled
both: detector 39 -> 80 ms, pose 57 -> 106 ms).

| stage | CPU | MIGraphX | WebGPU |
|---|---|---|---|
| detector (YOLOv8-seg, 384x640) | 40.1 / 43.5 | **9.6 / 9.8** | 19.5 / 20.2 |
| FAH-S, 1 crop (batch 1) | 30.6 / 33.3 | **11.0 / 11.2** (unpinned session) | 15.0 / 15.3 |
| FAH-S, 2 crops (batch 2; MIGraphX also for 1 crop, padded) | 53.7 / 57.5 | **15.8 / 16.0** | 22.2 / 22.9 |
| crop + ray prep (numpy, per crop) / detector letterbox | 0.2 / 0.35 | same | same |
| **whole frame, detector every frame, 2 hands** | 95.8 / 101.4 | **27.0 / 27.9** | 43.2 / 45.4 |
| model load, first start | 0.2 s | 80-110 s per shape (compile, once) | 0.3 s + 0.2 s |
| model load, later starts | 0.2 s | ~0.6 s + ~1-1.6 s first frame | same as first |

- **The full 461-point graph** (dense surface too) costs little more on one crop and ~30 % more on two: WebGPU
  16.7 / 27.4 ms vs 15.0 / 21.4 ms (1 / 2 crops); CPU 37 vs 32 ms (1 crop).
- **On video** (FAH's ego demo, 1321 frames at 640x316, ~1.75 hands per frame), per-frame time for the whole pipeline,
  median / p95 / mean, and the hands found per frame:

  | | detector every frame | tracked (`--track`: detector every 10th frame or when a hand is lost) |
  |---|---|---|
  | MIGraphX (pose batch pinned to 2) | 26.1 / 26.9 / 26.2 (1.77 hands) | **15.9 / 25.9 / 17.1** (1.74 hands; detector on 137 frames) |
  | MIGraphX (pose batch pinned to 1) | - | 22.2 / 32.4 / 20.7 |
  | WebGPU | 39.6 / 41.4 / 38.4 | 22.8 / 39.6 / 23.1 |
  | CPU | 90.0 / 95.8 / 86.1 | 54.6 / 90.1 / 53.5 |

  Output: `/tmp/fah-out/ego_*_track.mp4`; frames checked by eye (`/tmp/fah-out/ego_track_grid.jpg`): the joints
  follow both hands through the camera, the toy and the mouse. Tracking's weakness: a hand that enters between
  detector runs is picked up only at the next one (frame 95: the right hand behind the camera), up to 10 frames.
- **MediaPipe Hands as the baseline** (`mediapipe` 1.2.3, `hand_landmarker.task` float16, CPU, same clip,
  `mediapipe_bench.py`): **VIDEO mode (its tracker) 8.2 / 9.6 ms**, IMAGE mode 12.1 / 13.4 ms, 1.66 / 1.40 hands
  per frame. Its GPU delegate failed to start here ("CalculatorGraph::Run() failed", WebGPU delegate). On the same 8
  frames (`/tmp/fah-out/ego_mediapipe_grid.jpg`) MediaPipe drew wrong fingers on a hand behind the camera (95), a
  spurious hand on the camera body (407) and missed the hand on the mouse (875); FAH-S got 407 and 875 right. **INFERRED:**
  MediaPipe is 2x faster on the CPU than FAH-S is on the GPU, and weaker with objects and occlusion; for bare
  hands raised in the air both should do. MediaPipe's 3D is hand-relative ("world landmarks" around the hand's
  centre), FAH's is placed in the camera frame (root depth), which a push/pull gesture needs.
- **Grey input works.** The Eye's tracking camera is grey (512x378 YUYV on UVC). The 15 test images as grey
  (replicated to 3 channels), and as grey shrunk to 512 wide: the same hands found in all 15, joints on average 1-5
  px from the colour result on 640-wide images (10-20 px on the two hardest, occluded ones).
- **HEVC decode** of a 1280x720 60 fps Annex-B stream (made with x265 from the demo video, 20 Mb/s, no B-frames; the
  Eye's own stream was not touched): **3.1 / 3.8 ms per frame in software on one thread**, + 0.45 ms to BGR (PyAV
  19.0.2); VAAPI (radeonsi) 0.68 ms per frame by throughput (`ffmpeg -hwaccel vaapi -benchmark`), 0.3 ms of CPU.
  PyAV's bundled FFmpeg would not open VAAPI for the raw stream. Frame-threaded software decode is faster per call
  (0.75 ms) but holds frames back, so it adds latency.

---

## 3. The glasses' own Gesture Control (what we would replace)

Sources: the 2.1.0 pilot firmware extracted in `external/xreal-one-fw/extract/pilot/` (`bin/libnr_hand_tracking.so`,
`conf/pilot_default_config.json` `"hand_tracking"` block at L1332-L1620, `resource/osd_language.csv`), and nikryden's
Screen-XREAL-1S notes (`external/nikryden-screen-xreal-1s/docs/`).

### CONFIRMED (firmware files)
- **Where it runs:** `libnr_hand_tracking.so` is an aarch64 MediaPipe graph (`aisdk` calculators) on the glasses:
  `HandDetTrackCalculator` (detector "ArtosynHandDetectV2" + 2D tracker, `det_interval`, `enable_track`) ->
  `DetectBoxSmoothingCalculator` -> `MonoHandKpt3DNimbleCalculator` (keypoints, "ArtosynRTMTinyNimbleDLT"; by its
  name an RTMPose-tiny-style net) -> `ConvertToWorldCalculator` (needs the head pose) -> `HandFilterCalculator` ->
  `GestureRecognitionCalculator` (+ a `hand_held_cls` that overrides the label when the hand holds something) ->
  `BlockHardRulesCalculator` (drops hands by score and root depth). Both networks run on the **Artosyn NPU**
  (`AR_MPI_NPU_*`). It outputs **26 joints** per hand ("hand 3d after converting 26"; the config's joint enum has
  1 = WRIST, 7 = INDEX_FINGER_PROXIMAL, the OpenXR layout). Strings: `strings bin/libnr_hand_tracking.so`.
- **Gesture names in the library:** `Pinch`, `Grab`, `OpenHand`, `ThumbUp`, `Victory`, `Click` (bare strings; the
  enum itself is not readable from `strings`), plus "reverse pinch" logic (palm towards the face, the back-of-hand
  panel), a pinch "re-entry guard" and a "PINCH STRENGTH" log line.
- **What the user gets** (OSD strings, English column): *Gesture Control* (experimental: "may not work reliably";
  needs good light; "hand in front of the glasses and within the detection area"); **cursor**: raise the hand to the
  centre and pinch once to activate, move the hand to move the cursor, **make a fist and hold to pause the cursor**,
  **pinch once to click**; **Back-of-Hand Panel**: look at the palm, pinch and hold, move to choose Voice assistant /
  Play-Pause / Scroll up / Scroll down / Back / Home / Recent apps, release to activate; **scroll**: palm inward,
  fingers down, flip the hand up (or the panel's scroll items); **recenter**: raise the hand, open the palm, then grab
  and hold; **thumbs-up** ("Like", customisable on iOS only, `thumb_up.enable: false` by default); settings for
  scroll direction and cursor speed; separate Android / iOS menu modes (iOS needs AssistiveTouch and Zoom).
- **Rates and thresholds** (`pilot_default_config.json`):
  - "algorithm report frequency, **currently 30 Hz**"; the mouse events are interpolated to **125 Hz** with a
    minimum-jerk model (`mouse_move_event_frequency`, `mouse_interpolation_decay_mode: "jerk"`).
  - **Cursor ray:** `mouse_move_use_poc_ray: true` - a **head-to-hand ray through the index proximal joint**
    (`mouse_move_use_hand_joint: 7`) with an arm model (neck 13 cm below the head, upper arm 12 cm right / 15 cm
    down, forearm 15 cm, weights 0.56/0.33/0.11).
  - **Pinch:** fingertip distance < **22 mm** (or < 28 mm while the distance is shrinking faster than 0.02, units not stated) and held **300 ms**
    before the left button goes down; a drag starts at 3 deg/s or 0.3 deg of ray motion; release > 25 mm after a drag.
  - **Scroll** (`mouse_wheel`): palm towards the head, fingers down, index straight, wrist flip faster than 22.5
    deg/s, 3.6 s timeout; sent as 40 drag steps of 30 or 4 wheel events.
  - **Recenter:** open hand -> grab within 0.5 s, palm within 30 deg (horizontal) / 20 deg (vertical) of the gaze,
    palm-facing-head dot >= 0.7, hand still (3.5 cm, 15 deg), 1.5 s countdown.
  - States: no hand for 3 s -> idle; a still hand for 5 s -> cursor parked; leaves view for 5 s -> control ends.
- **Output to the host:** a USB HID mouse + consumer-control keys (Home 0x223, Back 0x224, Play/Pause 0xCD, ...),
  i.e. the phone or PC only sees mouse events (`consumer_control`). No joints leave the glasses (nothing in the
  protocol notes serves them).

### CONFIRMED by others (1 source each)
- **The glasses' Gesture Control drives the Eye's grey camera at 60 fps** (15 fps with it off), and on 2026-10-31
  turning it on **stopped** the third-party grey feed (nikryden `docs/findings/xreal-eye-camera.md` L21,
  `docs/decisions/ADR-0016-eye-camera-hand-control.md`). So running ours means turning theirs off.
- nikryden ran **MediaPipe Hand Landmarker on the Eye's grey 512x378 feed**: found the hand in 96-100 % of frames
  **only after a 3x3 blur** (0 % without), 10-19 ms per frame on a desktop CPU (same file, L64-L76).

### Not stated anywhere
- The firmware's **latency**, and the networks' input sizes and accuracy. **INFERRED:** 30 Hz output after a 60 fps
  camera, a tracker that skips detection, and an NPU budget mean it is coarser than FAH-S; its 22 mm/300 ms pinch
  (the 300 ms is a deliberate hold, to avoid false clicks) puts every click >= 300 ms after the fingers meet.

---

## 4. Uses in the desk

Everything below is **INFERRED** (design, not measured), built on what the joints give us and on what the
firmware does (§3). Joint indices are FAH's OpenPose order: 0 wrist; thumb 1 CMC, 2 MCP, 3 IP, **4 tip**; index
**5 MCP**, 6 PIP, 7 DIP, **8 tip**; middle 9 MCP .. **12 tip**; ring 13 .. 16; pinky 17 .. 20.

### 4.0 The common machinery
- **Frames.** FAH's 3D is in the Eye's camera frame (metres). The Eye is rigid on the glasses and the factory
  calibration has its pose in the IMU frame (`imu_p_cam`/`imu_q_cam`, notes-eye-camera-and-pose.md), so
  `p_head = R_imu_cam p_cam + t_imu_cam`, and `p_world = head_pose(t_capture) p_head` with xdesk's own head pose
  at the frame's capture time (52995 body +24 is on the IMU clock). **Every velocity and every "the hand moved"
  test must be done in the world frame**, or turning the head reads as a swipe.
- **Intrinsics.** FAH's metric 3D depends on K (its root depth is learned relative to the crop's focal). The default
  (focal = image diagonal) is wrong for the Eye (fx = 960 at 2016x1512, about 93 deg wide): pass the real K for the
  1280x720 stream, or every distance threshold below is off by the focal ratio.
- **Hand scale.** `s = |j0 - j9|` (wrist to middle MCP, ~8-9 cm in adults). Express thresholds as ratios of `s`
  where possible (nikryden found thumb-index / s = 0.1-0.2 closed, ~1.0 open), and keep the firmware's metric ones
  (22 mm) as a cross-check.
- **Finger states.** A finger is *extended* when its tip is farther from the wrist than its PIP and the angle
  MCP-PIP-tip is > 150 deg; *curled* when the tip is closer to the wrist than its MCP. Palm normal:
  `n = (j5 - j0) x (j17 - j0)` (sign flipped for left hands); *palm facing the user* when the unit vectors give `n . (head - j9) > 0.7` (the firmware's own threshold).
- **Quality gates.** Use the per-hand `presence` and `side_score`, the per-joint heatmap peak `pt_conf` and
  visibility `pt_vis`: no click from a frame whose thumb or index tip is invisible or low-confidence (hold the last
  state instead).
- **Engagement (the desk's own problem): hands on the keyboard must do nothing.** Act only on a
  hand that is raised into an *interaction zone* (wrist above ~-25 deg pitch in the head frame, 25-65 cm away, palm
  not facing down onto the desk) and, like the firmware, after an explicit engage (the first pinch). Drop to idle
  when the hand leaves the zone or stays still for 5 s; real keyboard/mouse input pauses hand control (nikryden does
  the same).
- **Smoothing.** A One Euro filter per joint in the world frame (min cutoff ~1 Hz, beta ~0.5 for positions in
  metres; tune), and a second one on the pointer ray's angles. Gesture decisions on the filtered joints, with
  hysteresis and a minimum number of frames (2 frames = 33 ms at 60 fps, versus the firmware's 300 ms hold).
- **Output.** Pointer moves through Hyprland IPC (`hypr_move_cursor`, `tools/linux/desk/hypr.h`), buttons and
  wheel through a uinput device (needs the user in the `input` group or a udev rule: a one-time root step), and the
  space's commands through xdesk's FIFO (`$XDG_RUNTIME_DIR/xdesk.cmd`: `recenter`, `arrange`, `zoom-reset`, ...).
  Moving, sizing and pushing items (yaw, pitch, distance, width on the sphere, `app.c` header) would need a new FIFO
  command, e.g. `item <id> yaw pitch dist width`.

### 4.1 Cursor pointing
- **Ray:** origin at an estimated shoulder (the firmware's arm model puts it at head + (+/-0.12, -0.28, -0.10) m:
  neck 13 cm down, shoulder 12 cm out and 15 cm down from the neck), through
  the **index MCP (j5)** or the midpoint of j5 and j1 ("pinch root"). Not through the fingertip: the tip moves when
  the user pinches, so a fingertip ray jumps on every click. This is what the firmware does (head-hand "POC ray"
  through joint 7, the index proximal) and what Quest does. A shoulder-to-MCP baseline of ~45 cm turns 2 mm of joint
  noise into ~0.25 deg; an index-finger ray (MCP -> tip, ~7 cm) would turn it into ~1.6 deg.
- **Hit:** intersect the world-frame ray with the items' sphere patches (direction, distance, width from `app.c`),
  take the nearest hit, convert to that item's pixel and move the real cursor there (use mode) or xdesk's own (arrange
  mode). With no hit, park the cursor at the nearest item edge.
- **Smoothing:** One Euro on yaw/pitch of the ray (slow = steady, fast = no lag), plus a **pinch freeze**: while the
  thumb-index distance is closing fast, hold the cursor for up to ~120 ms so the click lands where the user aimed.
- **Rate:** the camera gives 60 Hz; render the cursor at the display rate with a short constant-velocity prediction
  (the firmware interpolates 30 -> 125 Hz with a minimum-jerk model).
- An optional **precision mode** (e.g. while the other hand pinches): scale ray motion by 0.3.

### 4.2 Left click
- **Index pinch:** `d = |j4 - j8|` (3D). Pinch *on* when `d < 0.25 s` (~2 cm) for >= 2 frames, or `d < 0.33 s` while
  closing fast (the firmware has the same rule, threshold 0.02 in units it doesn't state; tune ours); *off* when `d > 0.45 s` (hysteresis). Button down at
  pinch-on, up at pinch-off. A click is down+up with the ray moving < 1.5 deg.
- No 300 ms hold: FAH's thumb/index tips are precise enough that the hysteresis and the 2-frame minimum should be
  enough; add a hold only if false clicks appear in testing.

### 4.3 Right click
- **Middle pinch** (`|j4 - j12| < 0.25 s` while the index is not pinched): right button. Distinct finger, so no timing
  ambiguity with the left click. FAH gives each fingertip, which the firmware's gesture classes don't expose.
- Fallback: index pinch held still for 600 ms = right click (long press), off by default because it delays drags.

### 4.4 Click-and-drag
- Index pinch held and the ray moves more than ~1 deg (or faster than ~3 deg/s, the firmware's rule) -> the button
  stays down and the cursor follows the ray; release on pinch-off. Use a slightly lower release threshold during a
  drag (the firmware uses 25 mm after a drag) so a sagging pinch doesn't drop the item.

### 4.5 Scroll
- **Two-finger scroll, touchpad-style:** index and middle extended and together (`|j8 - j12| < 0.3 s`), ring and pinky
  curled, thumb not pinching. The vertical (and horizontal) velocity of the j8/j12 midpoint in the head frame, past a
  ~1 cm dead zone, maps to high-resolution wheel events (REL_WHEEL_HI_RES), with a little inertia after release.
- The firmware's alternative, a palm-in wrist flip (22.5 deg/s, one page per flip), can be added for paging, but it
  is a discrete flick, not smooth scrolling.

### 4.6 Grab-and-move a window
- **Fist** (all four fingers curled, thumb anywhere) while the ray is on an item -> the item is attached to the hand:
  its yaw/pitch follow the ray, and its distance follows the hand's push/pull along the ray (gain ~3, so 10 cm of hand
  is 30 cm of item). Open the hand to drop it. A fist that starts off any item does nothing (the firmware uses a held
  fist to pause the cursor; ours would park it).
- Alternatively a pinch on the item's title strip (an xdesk-drawn handle) moves it, like a window title bar.

### 4.7 Scale a window: pinch-spread
- **Two hands:** both hands index-pinch on the same item -> width scales by the ratio of the current to the initial
  distance between the two pinch points (3D), clamped per frame; the roll of the line between them can rotate or curve
  the item. This is Quest's and visionOS's gesture and has no ambiguity with a click.
- **One hand (thumb-index spread, as on a phone):** only from an explicit start, because opening thumb and index is
  also what ends a pinch. E.g. hold a fist on the item for 300 ms (grab), then extend thumb and index: the item's width
  follows `|j4 - j8|` relative to its value at the start. Simpler to keep the two-hand version.

### 4.8 Swipe to switch workspace / desktop
- **Open hand, palm facing away from the user, moving sideways fast:** world-frame horizontal velocity of j9 > ~0.8
  m/s, covering > 15 cm within 300 ms, the hand not pinching or in a fist, then a 500 ms refractory period. Left/right
  -> `hyprctl dispatch workspace e-1 / e+1` (or xdesk's own "next space" if it gets spaces). Head motion must be
  removed first (world frame), otherwise a head turn with a raised hand is a swipe.
- A vertical swipe up with the open palm could show an overview (all items), down to hide it.

### 4.9 Fast recenter
- Same gesture as the firmware, so the user's habit carries over: **raise an open hand to the centre of view, palm
  facing you, then close it to a fist and hold ~0.5 s** (open -> fist within 0.5 s, hand still within 3.5 cm), with
  a short countdown ring drawn by xdesk. Sends `recenter` to `xdesk.cmd`. Two-hand version for "recenter and
  re-arrange": both fists.

### 4.10 Other useful ones
- **Palm-up menu** (look at your palm, as the firmware's back-of-hand panel): a small panel at the hand with Arrange,
  Add window, Zoom reset, Recenter, Grid, keyboard toggle; pinch to choose. It replaces hotkeys while the hands are up.
- **Pinch-and-twist** (index pinch, rotate the wrist about the forearm): volume or the glasses' brightness.
- **Thumbs-up / thumbs-down** (thumb extended up or down, other fingers curled, held 300 ms): accept / dismiss a
  notification or a dialog.
- **Push/pull with a fist** on empty space: bring the whole desk closer or farther (the glasses' picture distance).
- **Hover highlight:** draw the ray's hit point and highlight the item under it; show a ring that fills as a pinch
  closes, which makes thresholds learnable.
- **Hand occluding the window:** FAH's 400 surface points (or the part map) could mask the hand in front of a window
  so it looks like it is in front; only with `fah-s-pose.onnx` (all points), at extra cost.

---

## 5. Latency budget and frame rate

For the Eye's colour stream (1280x720 HEVC at 59.4 fps, frames timestamped at capture, measured in
notes-eye-camera-and-pose.md), FAH-S on MIGraphX, tracked, two hands:

| stage | ms | status |
|---|---|---|
| capture -> frame on the PC (X1 re-encode, USB network) | ~38 | CONFIRMED (measured earlier, SUMMARY.md) |
| waiting for the next frame (a hand moves at any time) | 0-16.8, avg 8.4 | arithmetic, 59.4 fps |
| HEVC decode + to BGR | 3.6 (software, 1 thread) or ~1 (VAAPI) | CONFIRMED on a synthetic stream (§2) |
| hand detector | 9.6, but only on ~1 frame in 10 (and when a hand is lost) | CONFIRMED |
| FAH-S, 1-2 hands (one padded batch of 2) | 15.8-16.0 | CONFIRMED |
| filters + gesture rules + cursor/uinput | < 1 | INFERRED |
| xdesk draws it: wait for its next frame + the glasses' scanout | ~8 + the display's own latency (xdesk's `predict`) | INFERRED |
| **hand motion -> gesture decided** | **~58 ms** (38 + 3.6 + 16 + 1), ~68 on detector frames, + 8 on average for sampling | sum |
| **hand motion -> cursor on the glasses** | **~75-95 ms** | sum, INFERRED |

- **Frame rate.** At 59.4 fps a frame arrives every 16.8 ms. The tracked pipeline needs 17.1 ms on average (15.9
  median, 25.9 on detector frames) plus 3.6 ms of decode, so **two hands at every frame does not fit** in one serial
  loop on this iGPU; it would run at ~45-50 fps by always taking the newest frame. Realistic settings:
  - **30 fps (every second Eye frame): the default.** The GPU is ~50 % busy, xdesk (which renders on the same iGPU)
    keeps headroom, and it is the rate the firmware's own algorithm reports at (30 Hz).
  - **60 fps with one hand:** a batch-1 session costs 10.9 ms; with decode ~15 ms, inside the 16.8 ms frame.
  - WebGPU: ~43 fps tracked with 2 hands, so 30 fps fits; CPU only: ~18 fps tracked, 10-11 fps untracked.
- **What the user feels:** latency, not rate, dominates: 38 ms of it is spent before the PC sees the frame, the same
  for any PC-side tracker. Compared with the firmware: its click waits for a **300 ms** pinch hold by design; ours can
  click after 2 frames (33-67 ms) once the joints are trusted. Its cursor is reported at 30 Hz and interpolated to
  125 Hz; ours would be drawn at xdesk's frame rate with a short prediction.
- **Contention (not measured):** xdesk's rendering and the capture of mirrored windows use the same GPU; MIGraphX
  inference at 30-60 Hz will compete with them. Measure frame pacing in xdesk with hand tracking running.

---

## 6. Open questions / next steps

- **Run it on the Eye's frames.** Feed `eye_rgb.py`'s 1280x720 HEVC (52995) through `hands.py` (decode with
  VAAPI, pass the stream's real K), with the glasses' own Gesture Control **off** (it competes for the camera and
  clicks by itself). Check detection rate and jitter at arm's length, in the desk's light, with the hands both raised
  and on the keyboard. The Eye's colour image of a hand at 30-60 cm is far easier than FAH's ego demo, but the
  camera's motion blur at 60 fps is untested.
- **Measure the real end-to-end latency** with a hand-on-desk tap and a photodiode or a 240 fps phone video of the
  hand and the cursor together; the budget in §5 is a sum of parts.
- **Install MIGraphX properly:** `sudo -A pacman -S migraphx` (puts `libmigraphx_c.so.3` in /opt/rocm/lib; needs
  root, the user's call). Until then `LD_LIBRARY_PATH` at the copy extracted in /tmp (`curl` the package from the
  mirror, `tar --zstd -x`), which is lost on reboot.
- **fp16:** MIGraphX's whole-graph fp16 gave NaN (§2) though it would cut the pose to 9-10 ms. FAH builds its fp16
  TensorRT engines with mixed precision instead (`scripts/build_pose_engine.py`: modelopt autocast keeps the
  overflow-prone nodes in fp32, calibrated on real crops); the same autocast on our ONNX, then MIGraphX or WebGPU on
  the result, is worth a try. (FAH-S's residual stream needs no rescaling: `rescale_residual` scale 1.)
- **A lighter detector** if the detector ever runs every frame: the desk only needs a box once per hand acquisition;
  between, the previous joints give the crop (MediaPipe's own trick). A 320-wide letterbox or a YOLOv8n-size
  detector would cut its cost further; FAH's detector is 27 M parameters, sized for in-the-wild video.
- **NPU (XDNA2, `aie2p`):** the Ryzen AI NPU could take the pose network (VitisAI EP / FlexML, see
  `live-companion/external/npu-experiment/`); not tried here.
- **Licence check before anything leaves the machine:** the FAH weights are research / non-commercial only. If the
  desk is ever published with hand tracking, ship MediaPipe (Apache-2.0) or an RTMPose-hand model as the default and
  FAH as an optional download.

---

## 7. On the phone and the tablet (2026-12-01)

Tool: a standalone Android app (not the desk, and not in this repository), plus `prep.py` (real inputs, the PC's fp32 CPU
outputs as the reference, and the NPU version of FAH-S) and `run.sh <adb serial> qnn|std` (installs on that one
device, pushes the models, runs as a foreground service with no screen, pulls `build/results-<model>-<date>.txt`).
Inputs: two hand crops from FAH's ego demo (frame 300). Every number is per call, median / p95, screen off, on battery,
thermal status 0 from start to end on both devices.

### CONFIRMED: Galaxy Z Fold 6 (SM-F956N, Snapdragon 8 Gen 3, Hexagon V75 NPU, Android 16)

ONNX Runtime 1.29 with the QNN EP (`onnxruntime-android-qnn`, HTP backend, fp16, burst):

| Model | Where it ran | ms | Against the PC |
|---|---|---|---|
| **FAH-S, 1 hand, NPU version** | NPU, every node | **11.9 / 12.2** | joints 1.2 px in the 320 px crop, 3D 0.5 mm, depth 5 mm at 2 m; no NaN |
| FAH-S, 2 hands in one batch, NPU version | NPU, every node | 37.5 / 38.1 | same |
| FAH-S, 1 / 2 hands, the export as it was | NPU + 2 Einsums on the CPU (3 pieces) | 16.8 / 21.7, 44.9 / 48.2 | same |
| FAH-S, 1 / 2 hands | CPU (fp32) | 305, 611 | exact |
| MediaPipe palm detector (Qualcomm AI Hub's ONNX, Apache-2.0) | NPU, every node | **0.87 / 1.09** | boxes 0.2 px of 256 |
| MediaPipe hand landmarks (same) | NPU, every node | **0.93 / 0.97** | 0.1 px of 256 |
| The same two | CPU | 35.1, 21.1 | exact |
| MediaPipe Tasks `HandLandmarker` 1.2.3, whole pipeline, VIDEO mode, 1280-wide frames | GPU / CPU | 29.0 / 41.7, 46.9 / 67.2 | 1.72 / 0.78 hands per frame |

- **The NPU version of FAH-S** (`prep.py`'s `npu_model()` writes `~/models/fah/onnx/fah-s-pose-j21-mm-fp16.onnx`,
  57 MB): the keypoint head's two Einsums as Reshape + MatMul (QNN: "unsupported equation: bnhw,bchw->bnc"); the 27
  exact GELUs (Div by sqrt 2, Erf, Add, Mul, Mul) as one ONNX `Gelu` each (opset 20); fp16 weights, fp32 inputs and
  outputs. QNN has no Erf and fuses the GELU chain only while its constants are fp32: the fp16 file without the
  `Gelu` rewrite put all 27 Erfs on the CPU (20 pieces, 106 ms a hand). Before fp16 the rewrite changes nothing
  (max |diff| 0 on the CPU).
- **Two hands: run the one-hand graph twice** (2 x 11.9 = ~24 ms, computed, not timed as a pair). The batch-2 graph
  costs 3x one hand on this NPU.
- **First load compiles the graph for the NPU:** 25 s (1 hand), 36 s (2 hands), every new session. ONNX Runtime's EP
  context cache (`ep.context_enable`) stores the compiled graph for later loads; not tried yet.
- **fp16 on this NPU gives no NaN**, unlike MIGraphX's fp16 on the PC (§2).

### CONFIRMED: Galaxy Tab S10+ (SM-X820, MediaTek Dimensity 9300+ MT6989, Android 16)

ONNX Runtime 1.32 (`onnxruntime-android`): NNAPI (the way to MediaTek's NPU), XNNPACK, CPU.

| Model | Where it ran | ms | Against the PC |
|---|---|---|---|
| FAH-S, 1 / 2 hands | NNAPI | **fails to build**: `AddNnapiSplit count [0] does not evenly divide dimension 2 [3]` | - |
| FAH-S, 1 / 2 hands | CPU | 362, 731 | exact |
| FAH-S, 1 / 2 hands | XNNPACK + CPU | 818, 1850 | exact |
| FAH-S NPU version (fp16) | anything here | 364-1369 | **NaN**: it is for Qualcomm's NPU only |
| MediaPipe palm detector | NNAPI + CPU fallback | 10.8 / 12.1 | boxes 0.2 px |
| **MediaPipe hand landmarks** | NNAPI, every node | **2.96 / 3.49** | 0.1 px |
| The same two | CPU | 26.9, 26.9 | exact |
| MediaPipe Tasks, whole pipeline (as above) | CPU / GPU | 29.8 / 40.9, 45.2 / 64.4 | 0.78 / 1.72 hands per frame |

### What it means (INFERRED)

- **Fold 6, FAH-S:** with a palm detector only every ~10th frame (MediaPipe's on the NPU, 0.9 ms), one hand costs
  ~12 ms a frame (60 fps fits) and two ~24 ms (30 fps fits, ~40 at most). Plus the crop, the HEVC decode
  (MediaCodec) and whatever else uses the NPU, none of it measured.
- **MediaPipe's two networks** cost ~2 ms a hand on the Fold's NPU and ~3 ms (landmarks) on the tablet's: 60 fps with
  two hands on both, as the light mode and the public default (licence, §6).
- **Run MediaPipe's networks directly, not the Tasks library:** the library on the GPU is 29-45 ms a frame against
  ~2-3 ms for its networks on the NPU; the difference is its image conversion and graph, not the networks. That
  means writing its pre and post-processing (anchors, the rotated hand crop) ourselves. The CPU delegate's lower hand
  count (0.78 against 1.72 per frame, the same on both devices) is not investigated.
- **FAH-S on the tablet needs another route to its NPU or GPU:** ONNX Runtime's NNAPI EP fails on a Split, and NNAPI
  is deprecated since Android 15 (its MediaTek driver still ran MediaPipe's landmarks fully). Options: rewrite the
  Splits as Slices and see how much of the ViT NNAPI then takes (LayerNorm and GELU may still fall back); or convert
  FAH-S to LiteRT and use its GPU delegate or MediaTek's NPU accelerator. Not tried.

## 8. The hand mouse on the PC (`tools/linux/hands/handmouse.py`, 2026-12-02)

FAH-S on the PC's iGPU (MIGraphX, ~11 ms a hand) finds the hand in the XREAL Eye's colour video, and a virtual
mouse (uinput) moves and clicks: it works wherever a mouse does, the desk's arrange mode included.
`tools/linux/hands/handmouse.sh` starts it; `--dry-run` tracks without touching the mouse. On the NPU it takes 90 ms
a hand (§6), too slow to use.

### What it recognises (one hand, the right by default; `--hand left`)

| Gesture | Does |
|---|---|
| Move the hand | moves the cursor, by where the palm is seen from the eyes in the room; turning the head doesn't move it (xdesk's head poses) |
| Thumb and index pinch | left button: a quick pinch clicks, a held pinch drags once the hand has moved 1° |
| Thumb and middle pinch | right button |
| Index and middle up together, ring and pinky curled | scroll: move the hand up and down |
| Drop the hand out of view and raise it | lifts the mouse: the cursor stays where it was |
| A hand lower than 35° below the eyes' horizon (on the keyboard) | nothing |

A click lands where the hand pointed before the pinch: the last 100 ms of motion is taken back at the press.

### Drawn in the glasses (CONFIRMED offscreen, not yet in the glasses)

With the lenses dimmed the real hand is hard to see, and nothing said what the tracker made of it. Now
handmouse.py sends each frame's hand to xdesk (UDP 47996, `desk/handview.h` says the datagram) and xdesk draws:

- **the 21 joints over the real hand**, each along its ray through the camera picture at FAH's depth for it, moved
  from the camera to the eyes (the factory calibration: the camera is 29 mm ahead of the eyes and 7 mm above) and
  turned into xdesk's world by the head's pose at the frame's capture time. Coloured by the gesture: light blue
  pointing, green left button, orange right button, violet scroll, grey too low. A dark line under each bone keeps
  it visible over a bright window. A hand more than 250 ms old isn't drawn.
- **the thumb's lines to the index and middle fingertips**, which light up as a pinch nears (from 1.75x the release
  threshold) and turn solid with a dot when pressed.
- **the gesture's name** beside the wrist: Pointing, "Pressed: let go to click, move to drag", Dragging, Right click,
  Scrolling, "Hand low: ignored"; "Click" for a moment after a quick pinch.
- **the same at the bottom left, wherever the hand is**: the camera sees far more than the picture (about 44° wide), so the hand
  is often below it. It also says "outside the picture", "No hand seen", or that the desk's head poses are missing.
  For the first 12 s, the gestures are listed over it.

`--show-port 0` stops sending. The offscreen test (an app.c-including harness fed made-up hands) checked every
state, the click, a stale hand disappearing, and the hand mouse's "off". The Python side was checked against a known
hand: the joints come back exactly, through the real calibration.

**Not checked yet:** how well the drawn hand lines up with the real one in the glasses. The depth is FAH's
estimate, and only the eyes' midpoint is used (the picture is the same for both eyes), so a near hand will look
doubled against its drawing when the eyes focus on it.

