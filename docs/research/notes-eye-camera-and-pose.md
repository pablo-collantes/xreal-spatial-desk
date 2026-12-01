# XREAL Eye camera and 6DoF pose on the host (One / 1S)

Research date: 2026-11-30. These are desk-research notes. They draw on four kinds of evidence:
- static analysis of XREAL's binaries;
- open-source code read at the commits pinned below;
- public web pages;
- the coordinator's live, read-only probe results of the same day, quoted as given and marked *(live, coordinator)*.

Nothing in these notes was sent to the glasses by the author. The target is an XREAL 1S (`3318:043E`) with an Eye clipped on, running firmware `2.1.0.20261111160643`.

**What the labels mean** (as in [notes-xreal-usb-protocol.md](notes-xreal-usb-protocol.md))
- **CONFIRMED**: one of two kinds of evidence backs it.
  - It is read directly from an XREAL binary or from XREAL's own source or docs, cited as `file:offset` or as a URL.
  - Or it is implemented in open-source code that people run on hardware.
  - *(1 source)* means only one independent project shows it.
- **UNVERIFIED**: claimed by one project only, seen on a different model or firmware, or contradicted somewhere else.
- **INFERRED**: my own reasoning from the evidence. Nothing states it.

**Local binaries read**

| Short name | What it is | Where |
|---|---|---|
| fw 2.1.0 | 1S/One Pilot package `2.1.0.20261111160643` (same build as the user's glasses) | `external/xreal-one-fw/extract/pilot/{bin,conf}` |
| `libnr_driver.so` | glasses-side RPC / gRPC / stream server | fw 2.1.0 `bin/`. String offsets are file offsets (`.rodata` VA = file offset). Code addresses are VAs |
| `pilot`, `libnr_perception.so`, `libnr_flinger.so` | glasses-side state machine, tracking, compositor | fw 2.1.0 `bin/` |
| GC 3.1 | ControlGlasses 3.1.0 (the SDK's Android server app) | `external/glassescontrol/glassescontrol-3.1.0.apk`. Native libraries extracted to `/tmp/gc31/lib/arm64-v8a/`, Java in `external/glassescontrol/src/sources/` |
| SDK 3.1 | XREAL Unity package `com.xreal.xr` 3.1.0 | https://public-resource.xreal.com/download/XREALSDK_Release_3.1.0.20251125/com.xreal.xr.tar.gz (248 MB, unpacked to `/tmp/xrsdk/package`) |

The SDK app's `nr_api.aar` ships `libnr_api.so`, `libnr_plugin_6dof.so` and `libnr_rgb_camera.so`. All three are **byte-identical to GC 3.1's** (md5 `8e52ad38…`, `2936ba65…`, `38305a69…`).

**Repositories cited** (clones in `external/`, gitignored)

| Short name | Repo @ commit |
|---|---|
| xr-tools | https://github.com/0xcaff/xr-tools/tree/0b387d6f002af3bd115c4085d1e8abdad8722361 |
| xrprobe | https://github.com/davnozdu/xrprobe/tree/fe7397161e3ecf3bcd7a182dfb3b8cf2fae6c2c2 |
| xreal-eye-android (sunpin) | https://github.com/sunpin/xreal-eye-android/tree/e9abb9b4390d16920b19b056928629f8cc310f7a |
| nudou350 Xreal-tools | https://github.com/nudou350/Xreal-tools/tree/bd9419200a04a047aee36c94c40d10f414f17abe |
| aloim-eye-android | https://github.com/Aloim/Xreal-One-Pro-Eye-RGB-Camera-feed-on-Android/tree/2f1e03dba72270d105e0ce3144d72105109ac005 |
| xreal-eye-stream (Linux) | https://github.com/AlfaKeNTAvR/xreal-eye-stream/tree/3cb4aea9bd8f7eafa6a6f2c60eeade98de1d63d0 |
| xreal-eye-io (Linux) | https://github.com/andrewjlavoie/xreal-eye-io/tree/92603dfd23e5171801bbdedae8e2f31b43a70f70 |
| xreal-linux (**1S**) | https://github.com/kevindurb/xreal-linux/tree/241b0be3dc74900d0dc52ea06cf6b013c1a49087 |
| 1S Eye Capture (**1S**) | https://github.com/SyameimaruKoa/XREAL-1S_Eye-Capture-android/tree/8d557d9b947cc3f13961196aa8ea20932e06ddde (no licence: facts only) |
| Screen-XREAL-1S (**1S, fw 2.1.0**) | https://github.com/nikryden/Screen-XREAL-1S/tree/8fc1c79debe0e42d707930658146b925eeaad3c7 |
| xreal-eye-rgb (Windows) | https://github.com/KiwiQuest/xreal-server/tree/8476afd174370b6f58391a19a8b6e7b4e5e4b145/xreal-eye-rgb |
| pocket-xr (GPL-3, read only) | https://github.com/pocket-xr/pocket-xr/tree/1f8d6f4cbe27fb67295eeda72c0fbc43b3642cf7 |

---

## 0. Answers in brief

- **Q1. XREAL's SDK 3.1 computes the 6DoF pose on the host. It does not receive the glasses' own 6DoF.**
  - It runs XREAL's monocular visual-inertial tracker, `libnr_plugin_6dof.so`, on the phone or PC. Its inputs are the Eye's downscaled tracking stream (504×378 grey), the 1 kHz IMU and the factory calibration (§1).
  - The glasses' own tracker (`nr_perception_head_tracking_6dof_lite` on the X1, which powers Spatial Anchor) has no output to the host. That rules out the Frames gRPC Sensor and Camera areas, the 52998 report types, the 52999 handler list and the render messages.
- **Q2. There are three ways to get Eye frames, and which one works depends on the firmware.**
  - **(a) UVC.** HID `0xD3` sets `uvc0` (RGB) and/or `uvc1` (grey 512×378). This works on the One Pro.
    - On the 1S with 2.1.0 the interfaces enumerate but no frames arrive *(live, coordinator)*.
    - nikryden sees no UVC interface at all on Windows.
  - **(b) TCP 52995, RGB.** Send `NRRgbCameraStart` `0x2781` on 52999. HEVC then arrives on 52995. **This works on a 1S with 2.1.0**: two projects show it, and it was measured on the user's glasses at 1280×720, 59.4 fps, with capture timestamps on the IMU clock (§3c).
  - **(c) TCP 52997, grey.** Send `NRGrayscaleCameraStart` `0x2745`. On 2.1.0 this port is silent so far; on older firmware it streamed.
  - The HID frame format and the USB-config bitfield are now exact. They were decoded from XREAL's own `libnr_glasses_api.so`, and the config is a per-function mask, so no read-modify-write is needed (§3).
- **Q3. No other path carries a 6DoF pose to the host.**
  - Remote perception carries poses *into* the glasses (Aura only).
  - 52998 magic `0x2736` is just the older IMU message (`NRImuSubmit`).
  - Port 52996 is vsync.
  - The other candidates are dead ends or debug-only (§4).
- **Most promising route:** run our own mono VIO on the host, which is what XREAL's SDK does.
  - Feed it the 52995 HEVC stream, which runs on the user's 1S at 59.4 fps with frame timestamps on the IMU clock, decoded to grey.
  - Add the 52998 IMU and the factory calibration (intrinsics plus `imu_p_cam`/`imu_q_cam`).
  - OpenVINS mono is the first candidate (§6).
  - The cheap alternative needs no VIO: put all windows into one wide canvas and let the glasses' Spatial Anchor hold it (§5).

---

## 1. Q1: how XREAL's SDK 3.1 gets 6DoF on the One series with the Eye

### CONFIRMED

**The SDK supports it.**
- SDK 3.1.0 (2025-11-25) "Adds support for 6DoF tracking on XREAL One series with XREAL Eye", and this "requires updating the glasses firmware to the latest version". It was tested on Beam Pro and Galaxy S25: https://docs.xreal.com/Release%20Note/XREAL%20SDK%203.1.0
- The compatibility table gives "XREAL One Series (with RGB Camera)" Head Tracking **6DoF** and everything else No: https://docs.xreal.com/XREALDevices/Compatibility
- The PC SDK beta claims the same on Windows and macOS ("XREAL One series + Eye camera"): https://docs.xreal.com/pc-sdk-beta

**The glasses' own anchor runs on the X1.**
- "The positional tracking is processed on Xreal's X1 chip". XREAL also told UploadVR that the Beam Pro is not required: https://www.uploadvr.com/xreal-one-glasses-become-6dof-with-xreal-eye-camera-xreal-beam-pro/
- In fw 2.1.0 this mode is `nr_perception_head_tracking_6dof_lite` (`pilot`, string @0x63a6e0).
- The pose is read only inside the glasses:
  - `pilot`: "GetDevicePose with perception_type:{} dp_scene_mode:{}" @0x62d878.
  - `libnr_flinger.so`: "UpdateDevicePose VIO pose".
  - `libnr_perception.so`: "NotifyDevicePose6Dof msg …" @0xc12028.

**The SDK API chain** (SDK 3.1 C# sources, line numbers in `/tmp/xrsdk/package/Runtime/Scripts/`)

| Unity API | Where | Native export (`libXREALXRPlugin.so`) | XREAL C API it calls | What it really is |
|---|---|---|---|---|
| `TryAcquireLatestImage(ref frameHandle, ref resolution, ref ts)` | `XREALRGBCamera.cs:85-88,150`; used by `XREALRGBCameraTexture.cs:69` and `XREALCameraSubsystem.cs:130` | `TryAcquireLatestImage` | `NRRgbCameraCreate/SetCaptureCallback/Start`, `NRRgbCameraImageGetRawData/GetResolution/GetHMDTimeNanos` (`[NativeRGBCamera]` logs) | Latest **RGB** frame, delivered to C# as `AndroidYuv420_888` (`XREALCameraSubsystem.cs:132`) |
| `TryGetRGBCameraDataPlane(handle, plane, out ptr, out size)` | `XREALRGBCamera.cs:102-105,153`; planes 0 = Y, 1 = V, 2 = U (`XREALRGBCameraTexture.cs:103-105`) | `TryGetRGBCameraDataPlane` | same image object | Plane pointers of the already decoded YUV picture |
| `GetCameraIntrinsic(component, ref f, ref c)` | `XREALPlugin.cs:328-331,401`; used with `XREAL_COMPONENT_RGB_CAMERA` (`XREALCameraSubsystem.cs:153`) | `GetCameraIntrinsic` | `NRHMDGetComponentIntrinsic` | **Static factory calibration** (our `RGB_camera` fc/cc), not a runtime value |
| `GetDevicePoseFromHead(component, ref pose)` | `XREALPlugin.cs:252-255,386`; used by `XREALCameraInitializer.cs:54` to place the Unity camera | `GetDevicePoseFromHead` | `NRHMDGetComponentPoseFromHead` | **Static extrinsic** from a component (display, RGB or grey camera, IMU) to the head frame. **It is not head tracking** |
| head pose (`TrackingType.MODE_6DOF`, `XREALPlugin.cs:11-16`, default in `XREALSettings.cs:22`) | Unity XR input subsystem | — | `NRHeadTrackingAcquireHeadPose`, `NRHeadPoseGetPose/GetTrackingReason/GetBias/GetVelocity` | The runtime 6DoF pose |

The `NR*` imports are listed in `libXREALXRPlugin.so`'s strings. `libnr_loader.so` exports the matching C API (`llvm-objdump -T`).

**Where the pose is computed.**
- The SDK app bundles `libnr_plugin_6dof.so` (`Runtime/Plugins/Android/nr_api.aar`). It is a complete VIO/SLAM stack:
  - an MSCKF-style estimator with clone states, bundle adjustment, relocalisation and multi-map merging;
  - source paths `perception_6dof/vi-slam/…`;
  - log strings "Load single camera low performance config", "Load single camera high performance config" and "Load stereo camera low performance config";
  - calibration keys `imu_p_cam`, `imu_q_cam`, `camera_model` and `fisheye624`.
- It runs on the host CPU, in the app or in the ControlGlasses server. Both ship the same binary.
- Our 1S calibration (`/tmp/xreal-1s-cal-eye.json`, read live earlier) contains exactly what a single-camera VIO needs:
  - `SLAM_camera.device_1`: 504×378, `radial` model, fc ≈ 239.18/239.17, cc ≈ 252.38/189.33;
  - `imu_p_cam` = (−0.0250, 0.0143, 0.0038) m and `imu_q_cam` (JPL);
  - rolling shutter 1.789 ms.
- The SLAM camera is the RGB sensor scaled by exactly 1/4: same `kc`, and fc/cc divided by 4 (RGB fc 956.71, cc 1009.52/757.31 at 2016×1512).

**The SDK and the glasses both have the grey-camera RPCs.**
- SDK: `proto.NRGrayscaleCamera{Create,InitSet*,Start,Stop}Req` in GC 3.1's `libnr_service.so`.
- Glasses: a `GrayscaleCameraPlugin` server that ships frames to a host (§2).
- The SDK's host-side camera back ends are classes `CameraUvc`, `CameraV4l2`, `CameraOv580`, `CameraForFlora`, `CameraQvr` and `CameraOffline`. These are RTTI names in `libnr_api.so` / `libnr_service.so`.
- `libnr_rgb_camera.so` is a UVC reader built on libusb that drives Android `UsbDeviceConnection` (`claimInterface`, `bulkTransfer`, libuvc's "uvc: device has a status interrupt endpoint").

**Nothing sends a pose from the glasses to the host.**
- The Frames gRPC (`169.254.2.1:50051`, plaintext) does not:
  - `Sensor.GetCapabilities` lists only main/minor accel+gyro (ICM-45686, 1 kHz), magnetometer, ambient light, temperatures and off-body. **There is no pose sensor.**
  - `Camera.GetCapabilities` = `{1:1}`.
  - `Composition.GetCapabilities` = `lsr=2, lens_correction=3, HeadTracking{1:1,2:1000,3:1000,4:1}, 5:1`, plus `LsrTransport{1:1}` and `{1:2,2:1,3:1}`.
  - *(live, coordinator)*
- **52998** carries only report type 11 (IMU) and type 4 (magnetometer), even with 6DoF on *(live, coordinator)*.
- **52999**: the glasses register 333 request handlers and 114 event IDs (§2), and none of them is a pose.
  - `NRAxrCompositionSetHeadTrackingReadMethod` exists (`libnr_driver.so` @0x1a64710) but tells the compositor how to *read* head tracking.
- The firmware has no `NotifyPose`.
  - `proto.NotifyPose`, `NotifyHMDInfo`, `StartControl` and `Heartbeat` in GC 3.1 belong to the SDK's own client/server set.
  - The glasses' render set (`libnr_flinger.so`) is only `FrameMetaInfo`, `FrameEmbeddedInfo(Simple)`, `BufferMetaData`, `SetGlassesMode`, `UpdateHmdInfo`, `RenderHeartBeat`, `DpVsyncInfo` and `CloseEncrypt*`.
- Third-party 1S captures agree: "no pose or motion payload appeared here, so it is not an on-glasses 6DoF pose" ([xreal-linux docs/findings.md#L54-L65](https://github.com/kevindurb/xreal-linux/blob/241b0be3dc74900d0dc52ea06cf6b013c1a49087/docs/findings.md#L54-L65)).

### UNVERIFIED / INFERRED

- **INFERRED, strongly supported: the SDK's 6DoF on the One series is host-side mono VIO on the Eye's 504×378 tracking stream plus IMU.**
  - A host tracker with a "single camera" config is bundled.
  - The SLAM camera calibration with IMU extrinsics exists only for this.
  - The grey-camera RPCs exist on both sides.
  - No pose leaves the glasses.
  - The PC and iOS betas claiming 6DoF fit this, since they would run the same VIO on the host.
  - The press line "processed on X1" describes the consumer Spatial Anchor mode, which works with any DisplayPort host. That is a different feature.
  - Caveat: most of the SDK's log strings are obfuscated (`__DecodeAC(...)` in `libnr_service.so`), so the device-type branch that picks this tracker for the One series was not traced.
- **UNVERIFIED: which transport the SDK uses for the grey frames.**
  - Candidate 1: TCP 52997 (event `0x2748`).
  - Candidate 2: UVC `uvc1` (YUYV 512×378 at 25 fps), which the glasses can feed (`host_gray_camera_uvc_transport_fps`, §2).
  - ControlGlasses only ever sets `uvc0`, and only when its "UVC" switch is on (`XREALManager.java:395-416`). So the SDK probably uses the TCP route or switches `uvc1` some other way.
  - kevindurb found no 5299x constant in GC 3.1, but the strings are obfuscated, so that proves little.
- **UNVERIFIED: whether the SDK's RGB frames come from UVC `uvc0` or from TCP 52995.**
  - For UVC: `libnr_rgb_camera.so` is a UVC reader, and XREAL's FAQ says "After UVC is enabled, the device is exposed as a camera-class UVC device" (https://raw.githubusercontent.com/dengxian-xreal/xreal.github.io/main/docs/14_Frequently%20Asked%20Questions.md, Q9).
  - The images reach C# as YUV planes, so the HEVC/MJPEG is decoded on the host. `libnr_api.so` has AMediaCodec and a `com.xreal.chameleon.ImageListener` JNI.

---

## 2. Camera, IMU and vsync messages on the glasses' TCP protocol (fw 2.1.0)

All messages share one framing: `msg_id u16 BE | length u32 BE | …`.
- Requests on 52999 add `txid u32 BE` (top bit set) and a body.
- Events carry only the body.

Message id = 10000 + the internal RPC id.

### CONFIRMED (static, `libnr_driver.so` fw 2.1.0)

**Method.**
- Each request handler is registered with `mov w1,#id; bl 0x6a0758`. Each event class is registered with `mov w0,#id; bl 0xe30500`.
- The class behind each registration is named through the strings its vtable methods log (e.g. `NRGrayscaleCameraStartBase`).
- The bodies come from the protobuf-lite parse tables. The table pointer sits 0x20 bytes before each inline type name (e.g. `proto.NRGrayscaleCameraStartReq` @VA 0x1a64020 → table 0x1b8bf00, `max_field=1`, skip-map 0xfffffffe).
- Check: the method reproduces the known ids `0x28A4/0x28A5` (Get/SetTranslationEnable, registered @0x2c1b2c), `0x2829` SetSceneMode and `0x271C` brightness.
- Scripts: `/tmp/nraxr/{rpcids2,evids,tc}.py`.

**Body framing.** The request envelope is `{3: Req, 4: Rsp}`. A request body is therefore `1A <len> <Req bytes>`, and an empty Req is `1A 00`.

**Grey (tracking) camera requests**

| Wire id | Name | Req fields | Registered @ | Hardware |
|---|---|---|---|---|
| 0x273F (10047) | NRGrayscaleCameraCreate | (empty) | 0x2c6878 | answered `22 00` on a 1S (kevindurb) |
| 0x2740 | …InitSetPixelFormat | 1: int32 | | |
| 0x2741 | …InitSetImageResolution | 1: int32 | | |
| 0x2742 | …InitSetAutoExposureType | 1: int32 | | |
| 0x2743 | …InitSetExposureTime | 1: uint32 | | |
| 0x2744 | …InitSetGain | 1: float | | |
| 0x2745 (10053) | NRGrayscaleCameraStart | 1: uint32 (logged as `data_port`). Rsp 1: int32 | 0x2c5d04 | `1A 00` gave 4 frames on a 1S (kevindurb) |
| 0x2746 (10054) | NRGrayscaleCameraStop | (empty) | 0x2c5b30 | |
| 0x28AA (10410) | NRGrayscaleCameraSetFpsType | 1: int32 | 0x2c4b08 | **new in 2.x**; not in SDK 3.1 |
| 0x28C1 | NRGrayscaleCameraGetTemperature | | | |

**RGB camera requests**

| Wire id | Name | Req fields | Registered @ | Hardware |
|---|---|---|---|---|
| 0x277B | NRRgbCameraInitSetAutoExposureType | 1: int32 | | |
| 0x277C | …InitSetExposureTime | 1: uint32 | | |
| 0x277D | …InitSetGain | 1: float | | |
| 0x277E | NRRgbCameraCreate | (empty) | 0x2c359c | |
| 0x277F | …InitSetPixelFormat | 1: int32 | | |
| 0x2780 | …InitSetImageResolution | 1: int32 (`stream_type`) | 0x2c32ec | 1S: 9/10/12 accepted (below) |
| 0x2781 | NRRgbCameraStart | 1: uint32 (`data_port`). Rsp 1: int32 | 0x2c30cc | **1S fw 2.1.0: `1A 00` → HEVC on 52995** |
| 0x2782 | NRRgbCameraStop | (empty) | 0x2c2fbc | works |
| 0x2783 | (unnamed; NRRgbCameraRelease by its position) | | | |
| 0x2784 | NRRgbCameraGetPluginState | Rsp {1: int32, 2: int32} | | |
| 0x27EF | NRRgbCameraInitSetCompression | 1: int32 | 0x2c3044 | |
| 0x2853 | NRRgbCameraSetHostTimeOffset | 1: int64 | | |
| 0x28C2 | NRRgbCameraGetTemperature | | | |

**Other requests**

| Wire id | Name | Req fields | Registered @ | Hardware |
|---|---|---|---|---|
| 0x2734 / 0x2735 | NRImuStart / NRImuStop | | | |
| 0x2837 / 0x2838 / 0x2839 | NRImuStartExt (1: int32 imu_id) / StopExt / SetFrequencyExt | | | |
| 0x28D7 | NRHostSetSpatialMode | 1: int32 | 0x2bc94c | new; meaning unknown |

**Events (pushed from the glasses)**

| Id | Class | Seen on |
|---|---|---|
| 0x2748 (10056) | NRGrayscaleCameraSubmitFrame | TCP 52997, header `27 48 00 02 f5 40` (kevindurb) |
| 0x2785 (10117) | NRRgbCameraSubmitFrame | TCP 52995 (Syameimaru, nikryden) |
| 0x2786 | NRRgbCameraSubmitPluginState | |
| **0x2736** (10038) | **NRImuSubmit**, the legacy IMU message started by `NRImuStart` 0x2734 | 52998 |
| 0x2836 (10294) | NRImuSubmitExt, the normal 52998 stream started by `NRImuStartExt` 0x2837. It may carry several samples (`MultiImuMessage::Decode … sizeof(leopard::net::NRImuDataGG)` @0x13d08a8) | 52998 |
| 0x2731 (10033) | NRVsyncSubmit | TCP 52996, the "38-byte timestamp records … two per camera frame" kevindurb saw |
| 0x2712 / 0x272E / 0x273D / 0x278A | action / key / display state / temperature-type | 52999 |

- **Frame record layouts.** `NRGrayscaleCameraFrameDataBase` = {1: msg, 2: bytes, 3: int32, 4: uint32, 5: int32}. `NRGrayscaleCameraUnitDataBase` = 10 integer fields (u32/i32, u64 at 6 and 10).
- On the wire, the 52997 and 52995 payloads are **raw structs, not protobuf**:
  - grey: 320-byte header, then 512×378 8-bit, with u32 504 @11, u32 378 @15, u16 stride 512 @19 and u64 ns timestamp @23 ([xreal-linux findings.md#L496-L503](https://github.com/kevindurb/xreal-linux/blob/241b0be3dc74900d0dc52ea06cf6b013c1a49087/docs/findings.md#L496-L503));
  - RGB: width u32 @body+12, height @+16, HEVC Annex-B from body+97 ([1S Eye Capture tests/VideoFrameHeaderTest.java](https://github.com/SyameimaruKoa/XREAL-1S_Eye-Capture-android/blob/8d557d9b947cc3f13961196aa8ea20932e06ddde/tests/VideoFrameHeaderTest.java)).
- **Stream ownership (fw 2.1.0 strings).** A camera stream is owned by the control connection that started it:
  - "CameraStreamAuth authorized, stream={}, control_connid={}, port={}" @0x141b310
  - "CameraStreamAuth authorized legacy host (broadcast), stream={}, control_connid={}" @0x141b2b8
  - "CameraStreamAuth rejected Start, stream={}, owner={}, control_connid={}" @0x141b270
  - "CameraStreamAuth receiver gone, stream={}, connid={}, port={}" @0x141b6e8
  - "GrayscaleCamera, stream ownership lost, connid:{}, stop stream" @0x141b6a8
  - "Gray restart, data channel not ready" @0x141b750
  - "Handle NRGrayscaleCameraStart, result={}, connid={}, data_port={}" @0x13cef40
  - same for RGB @0x13d16f8
- **The grey stream can also leave over UVC.** `GrayscaleCameraPlugin` reads `host_gray_camera_transport_type` @0x141c340, `host_gray_camera_uvc_transport_fps` @0x141c3a0 and `gray_camera_host_interval`. Pilot parses "… rgb_camera_transport_mode … grayscale_camera_transport_mode … imu_transport_mode …" (`pilot` @0x626c90; values `tcp_ip`/`protocol`).
  - Only the Aura config sets these (`conf/pilot_default_config_hylla.json` L239-253, all `tcp_ip`).
  - The One/1S defaults are not in the package.
- **Port table.** `libnr_driver.so` @0x13ccec8-0x13cd098 lists ports 52988-52999 next to the classes Imu, Blob, AmbientLight, Streaming, Vsync, RgbCamera, GrayscaleCamera, DeviceMessage1, Leopard and their `…ReverseClient`s. Observed: 52995 = RGB video, 52996 = vsync, 52997 = grey video, 52998 = IMU, 52999 = control.
- **The camera is shared with on-glasses features.** `pilot` has "RgbCameraIsOccupied" @0x62f7c0, `libnr_driver.so` has "Rgb Occupied {}." @0x141e178, and the OSD has "Camera is in use" (`resource/osd_language.csv` row 115, `CameraOccupied`).
- **Frames entering the X1 come from the Eye over the glasses' internal USB.** "RgbCameraPlugin::OnFrameReceivedByUsb" @0x141efc0 and "GrayscaleCameraPlugin::OnFrameReceivedByUsb" @0x141bd28. The RGB plugin re-encodes them ("InitResolution, … fps, bit_rate, codec_type, codec_rc_mode, cf50_ratio" @0x141e6e0).

### UNVERIFIED / INFERRED

- **INFERRED: what `data_port` means.**
  - `data_port` = 0 is the "legacy host (broadcast)" case. That is what `1A 00` sends, and what works for RGB on 52995.
  - A non-zero `data_port` probably names the host's receiver connection (the "receiver gone … port" line), so the stream belongs to that receiver.
  - Not tested. The exact value (the host's local port on its 52997/52995 socket, or a port the host listens on) is unknown.
- **UNVERIFIED: frames may be AES-encrypted.** There are "NRGrayscaleCameraSubmitFrame::Encode, encrypt success, frame_id={}, aes_data_size={}" @0x13cf1e0, the same for IMU and RGB, and `NRCryptoEncrypt` from the MCU's `libcrypto.so` @0x14141e0.
  - Every observed stream (IMU, 52997 grey, 52995 HEVC) is plaintext.
  - My guess: encryption applies only to the newer `data_port`/`protocol` transport. Unconfirmed.

---

## 3. Q2: getting the Eye's frames to the host

### 3a. HID control frame: CONFIRMED byte for byte

Source: XREAL's own builder, GC 3.1 `libnr_glasses_api.so`.
- `cmd_build_sdk` @VA 0xa9ec4:
  - writes `0xFD` at 0;
  - writes `req_id` LE at 7-10;
  - zeros 11-14;
  - writes `cmd` u16 LE at 15-16;
  - zeros 17-21;
  - copies the payload to 22;
  - writes `len = 0x11 + payload_len` at 5-6;
  - computes CRC-32 over `[5, 5+len)` and stores it LE at 1-4.
- The CRC routine is `cmd_crc` @0xa9e84: table @0x1e5a0 starting `00000000 77073096 …`, init 0xFFFFFFFF, final NOT. This is **zlib's CRC-32**.

Frame layout:
```
0      0xFD
1..4   CRC-32 LE over bytes [5 .. 5+len)
5..6   len u16 LE = 17 + payload_len           (total frame = 5 + len)
7..10  request id u32 LE                       (XREAL's lib sends 0; xr-tools counts from 1)
11..14 timestamp u32 = 0
15..16 command u16 LE
17..21 five zero bytes
22..   payload
```

**Response.**
- Same header.
- XREAL's reader matches a reply **by command (offset 15), not by request id** (@0xa73f0).
- It checks the CRC but only warns on a mismatch ("crc not equal, host %08x, device %08x").
- Byte 22 is the status. 0 means OK, and **0xFA is also accepted** (@0xa7df0).
- Data starts at byte 23, length `len − 18`.

Agreement:
- [xr-tools endpoint.rs#L165-L181](https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/usb/endpoint.rs#L165-L181) and its builder L258-L298 pad to 1024 bytes.
- xrprobe and XREAL's lib send the exact length. Both work. IN reports are 1024 bytes.

Transport: interface 0 (vendor HID, interrupt EP 0x01/0x81). Interface 8 is a second HID (keys and mouse), so pick interface 0 explicitly.

**Commands (GC 3.1, by function).**
- `0xD2` NRBSPGetUsbConfig(All) @0xbc690 / 0xbd1c8, no payload. Reply: 4 config bytes.
- `0xD3` NRBSPSetUsbConfig(All) @0xbbcb4, 4-byte payload.
- `0xD5` NRBSPGetCameraStatus @0xbda7c. Reply byte: 0 = Eye plugged in, 1 = not plugged ([xr-tools get_camera_status.rs#L18-L29](https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/usb/get_camera_status.rs#L18-L29)).
- `0xD6` NRBSPGetProperty @0xbe6b0, payload = ASCII key. Example: `ro.bsp.app_prepare_done` → "true" when Pilot is ready.
- xrprobe's labels ("0xD2 status", "0xD4 read USB config") are wrong. `0xD4` is the internal-code query.

**Exact frames** (request id 0; each was computed and checks out against nudou350's capture `fd c6 e4 89 b8 …`):
```
0xD2 get config     fd ef b1 44 65 11 00 00 00 00 00 00 00 00 00 d2 00 00 00 00 00 00
0xD5 camera status  fd 61 8f e3 a0 11 00 00 00 00 00 00 00 00 00 d5 00 00 00 00 00 00
0xD3 uvc0 on        fd c9 4c 43 14 15 00 00 00 00 00 00 00 00 00 d3 00 00 00 00 00 00 00 10 01 00
0xD3 uvc0+uvc1 on   fd 09 c1 d9 64 15 00 00 00 00 00 00 00 00 00 d3 00 00 00 00 00 00 00 50 01 00
0xD3 uvc0 off       fd 59 a9 28 30 15 00 00 00 00 00 00 00 00 00 d3 00 00 00 00 00 00 00 20 01 00
0xD3 uvc0+uvc1 off  fd d9 b2 1d d1 15 00 00 00 00 00 00 00 00 00 d3 00 00 00 00 00 00 00 a0 01 00
0xD3 XREAL app      fd c6 e4 89 b8 15 00 00 00 00 00 00 00 00 00 d3 00 00 00 00 00 00 45 10 01 00
```

### 3b. USB-config word: CONFIRMED

**Layout.** A u32 LE with 2 bits per function, least significant first:

| Bits | Function |
|---|---|
| 0-1 | ncm |
| 2-3 | ecm |
| 4-5 | uac |
| 6-7 | hid_ctrl |
| 8-9 | mtp |
| 10-11 | mass_storage |
| 12-13 | uvc0 |
| 14-15 | uvc1 |
| 16-17 | enable |
| 18-31 | unused |

Sources:
- XREAL's JNI packer in GC 3.1 `libota-lib.so` `Java_…_NRBSPSetUsbConfigAll` @0xd7740-0xd7778: fields read in Java order `ncm, ecm, uac, hid_ctrl, mtp, mass_storage, uvc0, uvc1, enable`, then `bfi` at shifts 0,2,…,16.
- The Java class `ai/nreal/glasses/control/UsbConfigList.java`.
- [xr-tools usb_config.rs#L32-L50](https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/usb/usb_config.rs#L32-L50).
- The single-function setter `NRBSPSetUsbConfigWithHandle` @0xbb004 shifts function *i* by 2·*i* (jump table @0x1f1df). Its name table @0x1e554 reads `NCM, ECM, UAC, HID_CONTROL, MTP, MASS_STORAGE, ENABLE`; the older 7-entry table predates `uvc0`/`uvc1`.

**SET values: 0 = HOLD (leave unchanged), 1 = ENABLE, 2 = DISABLE.**
- The status-name table @0x1e548 reads `HOLD, ENABLE, DISABLE`, so the SET word is a **mask**.
- Send only the fields you want to change. There is no need to read first and OR in. `enable=1` makes it take effect (the device re-enumerates).
- GET reports 1 = on, 2 = off.

**Decoding `45 10 01 00`** (= 0x00011045): ncm 1, ecm 1, uac 0, hid_ctrl 1, mtp 0, mass_storage 0, **uvc0 1**, uvc1 0, **enable 1**.

**What XREAL's app sends** (GC 3.1 `XREALManager.java:395-416`):
1. Read 0xD2.
2. Start from an all-HOLD list.
3. Set ncm=ecm=1 only if they are not both 1 already.
4. Read 0xD5. Set `uvc0=1` only when the camera is present (status 0), the user's "UVC" switch is on (`HomeActivity` `uvc_switch`) and `uvc0 != 1`.
5. Set `enable=1` and write.

It never touches `uvc1`.

**Measured GET values** (One Pro):
- `55 aa 00 00` (camera off after a replug): ncm/ecm/uac/hid on; mtp, mass_storage, uvc0, uvc1 off.
- `55 9a 00 00` (uvc0 on).
- Source: [nudou350 kotlin-so-removal-design.md#L211-L232](https://github.com/nudou350/Xreal-tools/blob/bd9419200a04a047aee36c94c40d10f414f17abe/docs/superpowers/specs/2026-07-23-kotlin-so-removal-design.md#L211-L232).
- **Beware:** sunpin's and nudou350's decoder reads "uvc0" from bits 6-7, which is hid_ctrl ([sunpin GlassesCommands.kt#L29-L36](https://github.com/sunpin/xreal-eye-android/blob/e9abb9b4390d16920b19b056928629f8cc310f7a/app/src/main/kotlin/com/sunpin/xrealeye/protocol/GlassesCommands.kt#L29-L36)). Do not port it.

### 3c. What appears, and in which format

**CONFIRMED on the One Pro.**
- After `0xD3`, two UVC interfaces appear (9 = Video Control, 10 = Video Streaming, bulk EP 0x89), and stock `uvcvideo` makes `/dev/videoN` ([xrprobe PROTOCOL.md#L6-L19](https://github.com/davnozdu/xrprobe/blob/fe7397161e3ecf3bcd7a182dfb3b8cf2fae6c2c2/PROTOCOL.md#L6-L19)).
- `uvc0` (RGB) formats: MJPEG 1920×1080, 1080×1920, 720×1280 and HEVC 2048×1512, 1920×1080, each at 60/30/25 fps ([xreal-eye-stream README.md#L65-L73](https://github.com/AlfaKeNTAvR/xreal-eye-stream/blob/3cb4aea9bd8f7eafa6a6f2c60eeade98de1d63d0/README.md#L65-L73)).
  - Prefer MJPEG. HEVC 2048×1512 stalls every 20-90 s ([nudou350 mjpeg-pipeline-design.md#L3-L18](https://github.com/nudou350/Xreal-tools/blob/bd9419200a04a047aee36c94c40d10f414f17abe/docs/superpowers/specs/2026-07-23-mjpeg-pipeline-design.md#L3-L18)).
- Requires MCU firmware ≥ 15.1.03.232. Older firmware returns status 0 but ignores the bits ([xreal-eye-stream README.md#L11,#L93-L95](https://github.com/AlfaKeNTAvR/xreal-eye-stream/blob/3cb4aea9bd8f7eafa6a6f2c60eeade98de1d63d0/README.md#L93-L95)).
- `uvc1` = the tracking camera, **YUYV 512×378 at 25 fps**.
  - One Pro, MCU 15.1.03.603, Windows: write `0x00015000` ([KiwiQuest xreal-eye-rgb README.md#L10-L17,#L46-L50](https://github.com/KiwiQuest/xreal-server/blob/8476afd174370b6f58391a19a8b6e7b4e5e4b145/xreal-eye-rgb/README.md#L10-L17)).
  - Also expected as "Camera 1", 512×378 raw, in [xreal-eye-io src/main.rs#L103-L113](https://github.com/andrewjlavoie/xreal-eye-io/blob/92603dfd23e5171801bbdedae8e2f31b43a70f70/src/main.rs#L103-L113).
  - On the user's 1S: `45 50 01 00` enumerates camera 1 as YUYV 512×378@25 *(live, coordinator)*.
  - This is the 504×378 SLAM camera padded to a 512 stride.

**CONFIRMED on the 1S with fw 2.1.0: RGB over TCP, no UVC needed.**
1. Connect `169.254.2.1:52995` first, then 52999.
2. Send `27 81 00 00 00 06 80 00 00 <tx> 1A 00` and get `22 00`.
3. Then `0x2785` messages carry HEVC, default **1280×720 at about 30 fps**. A 600 s run gave 17,884 pictures and decoded cleanly.
4. Stop with `0x2782` and body `1A 00`.

Sources: [1S Eye Capture TcpSource.java#L118-L205](https://github.com/SyameimaruKoa/XREAL-1S_Eye-Capture-android/blob/8d557d9b947cc3f13961196aa8ea20932e06ddde/app/src/com/syameimarukoa/xreal_recorder/TcpSource.java#L118-L205), docs/20261028-usb-camera-evaluation.md L75, L111 and L125. Also verified on 2.1.0 by [nikryden docs/findings/xreal-eye-camera.md#L42](https://github.com/nikryden/Screen-XREAL-1S/blob/8fc1c79debe0e42d707930658146b925eeaad3c7/docs/findings/xreal-eye-camera.md#L42).

**Resolution** *(1 source)*: after a clean restart send `0x277E` Create, then `0x2780` with `1A 02 08 <stream_type>`, then Start ([docs/20261117-wide-angle-search.md#L28-L40](https://github.com/SyameimaruKoa/XREAL-1S_Eye-Capture-android/blob/8d557d9b947cc3f13961196aa8ea20932e06ddde/docs/20261117-wide-angle-search.md#L28-L40)).

| stream_type | Mode | Result |
|---|---|---|
| 9 | 2016×1512/60 | accepted |
| 10 | 2016×1512/30 | accepted |
| 12 | 1600×1200/30 | accepted |
| 4, 5 | 1920×1080 | rejected `22 03 08 89 27` |
| 11 | 1280×720/30 | rejected |
| 3 | 2560×1440 | Start rejected `22 02 08 01` |

A stale mode after a replug makes Start fail with `22 02 08 05`.

**Measured on the user's 1S, fw 2.1.0, 2026-11-30** *(live, coordinator)*
- **The RGB recipe works.**
  - Steps: open 52995, then send an empty `0x2781` (`1A 00`) on a 52999 connection that stays open.
  - Result: **1280×720 HEVC at 59.4 fps** by device timestamps. The first frame arrives 0.6 s after Start.
- **Metadata in the `0x2785` body:**
  - +24: u64 capture time in ns, **on the IMU's clock**. Capture to host takes about 38 ms.
  - +44: u32 frame counter.
- **Create `0x277E` followed by `0x2780` (value 10) restarted the glasses.**
- **Start returned −3 right after 6DoF (Spatial Anchor) was turned off.** A plain Start after the restart worked.
- **The grey camera stays silent.** Create `0x273F` + Start `0x2745` both answer 0, whether Start's body is empty or carries our local 52997 port, but **52997 delivers 0 bytes**. This held with 6DoF on or off and with UVC on or off.
- **UVC never streams**, through `uvcvideo` or raw libusb.

**The grey stream over TCP 52997** is 8-bit 512×378 with a 320-byte header (§2).
- Before 2.1.0 it ran with no host request: 60 fps with the glasses' Gesture Control on, 15 fps with it off, and in Anchor mode ([nikryden ADR-0016#L7](https://github.com/nikryden/Screen-XREAL-1S/blob/8fc1c79debe0e42d707930658146b925eeaad3c7/docs/decisions/ADR-0016-eye-camera-hand-control.md); [xreal-linux findings.md#L382-L411](https://github.com/kevindurb/xreal-linux/blob/241b0be3dc74900d0dc52ea06cf6b013c1a49087/docs/findings.md#L382-L411)).
- **On 1S fw 2.1.0, 52997 accepts the connection but sends 0 bytes** ([nikryden xreal-eye-camera.md#L19](https://github.com/nikryden/Screen-XREAL-1S/blob/8fc1c79debe0e42d707930658146b925eeaad3c7/docs/findings/xreal-eye-camera.md#L19)).
- A host `Create` + `Start` (`1A 00`) on an earlier 1S firmware gave exactly 4 frames, then silence ([xreal-linux findings.md#L440-L462](https://github.com/kevindurb/xreal-linux/blob/241b0be3dc74900d0dc52ea06cf6b013c1a49087/docs/findings.md#L440-L462)).

**Persistence.**
- UVC enable **does not survive a replug**: "Camera enable is needed once per plug-in" ([xreal-eye-stream README.md#L82](https://github.com/AlfaKeNTAvR/xreal-eye-stream/blob/3cb4aea9bd8f7eafa6a6f2c60eeade98de1d63d0/README.md#L82)).
- nudou350's post-replug read is `55 aa` (uvc0 = 2, off). Their "uvc0 persists" claim came from the buggy decoder.

### UNVERIFIED / INFERRED

- **Why do UVC and the grey stream stay silent on 1S fw 2.1.0?** The silence itself is measured; every explanation below is a guess.
  - Measured *(live, coordinator)*: `uvc0` and `uvc1` probe and commit fine, but no frames arrive (alt 1, 64 KB bulk reads), with 6DoF on or off. The grey Create + Start answers 0 and delivers nothing. nikryden sees no UVC interface on Windows on 2.1.0.
  - **INFERRED cause:** on 2.x a camera plugin must be started and owned (CameraStreamAuth, §2), and its host transport may default to TCP. The grey stream may also need the `InitSet*` / `SetFpsType` (`0x28AA`) calls first.
  - **Untried:** SetFpsType, InitSetImageResolution (`0x2741`), and a data port other than our local 52997 port.
  - **Caution:** the RGB `0x2780` resolution change restarted the glasses.
- **UNVERIFIED: does exposing the camera disturb the glasses' own 6DoF?**
  - No report says UVC stops Spatial Anchor.
  - One One Pro report says HEVC streaming in Anchor mode stalls more and can reset the USB link (blink, drop), with MJPEG milder ([nudou350 mjpeg-pipeline-design.md#L10-L18](https://github.com/nudou350/Xreal-tools/blob/bd9419200a04a047aee36c94c40d10f414f17abe/docs/superpowers/specs/2026-07-23-mjpeg-pipeline-design.md#L10-L18)).
  - The firmware's camera-occupied logic (§2) means a host stream and an on-glasses feature can conflict.
  - The colour TCP stream re-encodes on the X1, which costs X1 time.
- **UNVERIFIED: is `uvc0=2, enable=1` the off command?** That is frame `00 20 01 00` above. It follows from the HOLD/ENABLE/DISABLE table, and KiwiQuest's `--disable` exists, but no capture shows it.
  - A replug always resets the config.
  - Safe restore: send only the camera fields. Example: `00 a0 01 00` turns both cameras off and holds everything else.
- **aloim's "HID 0x68 RGB Enable / 0x69 RGB Stream / 0x1101 Start Stream / 0x1102 IDR Request"** ([aloim docs/camera-access-guide.md#L319-L327](https://github.com/Aloim/Xreal-One-Pro-Eye-RGB-Camera-feed-on-Android/blob/2f1e03dba72270d105e0ce3144d72105109ac005/docs/camera-access-guide.md#L319-L327)):
  - They are not sent by aloim's own code.
  - They are not among GC 3.1 `libnr_glasses_api.so`'s One-series commands, which only have legacy `RGB_Power_Enable/Disable` strings.
  - Treat them as Light/Air-era.

---

## 4. Q3: anything else that gets pose or tracking data to the host

### CONFIRMED

- **Remote perception runs the other way: host poses into the glasses.**
  - `TrackingManagerRemote` / `nr_perception_head_tracking_remote` (`pilot` @0x63a660) drops poses with "clock sync unavailable" (`libnr_perception.so` @0xc12180), "timestamp out of window" and similar.
  - It is enabled only by `perception_remote_enable: true` in the Aura config (`conf/pilot_default_config_hylla.json` L231). There the glasses also push camera and IMU *to* the host ("Notify data with type:{} to perception remote channel provider", `pilot` @0x640558).
  - That is Google's Android XR model: the host tracks and the glasses reproject.
  - No One/1S config enables it, and no RPC to switch it was found.
- **The 52998 magic `0x2736` is `NRImuSubmit`,** the older IMU message from `NRImuStart` (0x2734). `0x2836` is `NRImuSubmitExt` (§2). Neither carries a pose.
  - With 6DoF on, 52998 still carries only types 11 and 4 *(live, coordinator)*.
- **Port 52996 is `NRVsyncSubmit` (0x2731)**, timestamps on the IMU clock with no pose ([xreal-linux findings.md#L58-L65](https://github.com/kevindurb/xreal-linux/blob/241b0be3dc74900d0dc52ea06cf6b013c1a49087/docs/findings.md#L58-L65)). It is useful for aligning camera frames with the IMU.
- **The Frames gRPC has no pose sensor** *(live, coordinator)*.
  - Its time-sync messages (`TimeSync`/`TimeDelay`) give a PTP-style host-to-device clock link, which a host VIO needs (see [tools/linux/nraxr/FINDINGS.md](../../tools/linux/nraxr/FINDINGS.md) §3).
- **`XrealLinkTcpRecord` is a debug recorder.** The glasses' perception library has a client that connects *out* to a configured `HostIP` ("InitXrealLink config HostIP={} TcpLog={}", `libnr_perception.so` @0xc1d7e8). The config keys are not in any shipped JSON, and no RPC sets them.
  - In the SDK, the same "XrealLink" client connects to `127.0.0.1:8099`, which is local IPC ([xreal-linux nebula-findings.md §11.2](https://github.com/kevindurb/xreal-linux/blob/241b0be3dc74900d0dc52ea06cf6b013c1a49087/docs/nebula-findings.md)).

### UNVERIFIED / INFERRED

- **INFERRED, a long shot: pose through log streaming.**
  - `libnr_perception.so` logs "GetDevicePose {} tracking_reason {}, hmd_time_nanos {}, … quaternion {} {} {} {}, position {} {} {}" @0xc129b8.
  - The Frames Logging area has `WatchLogs`, and 52999 has `NRGlassesSetNetLogEnable`.
  - If the glasses stream that line at a usable rate and level, the host could parse the glasses' own 6DoF.
  - The level, rate limiting and privacy filtering are unknown. Read-only to try, but fragile.
- **UNVERIFIED: the new 2.x calls.** `NRHostSetSpatialMode` (0x28D7, {1:int32}) and `NRAxrCompositionSetHeadTrackingReadMethod` were not exercised. By name they configure the glasses; they do not export a pose.
- **UNVERIFIED: XREAL's PC SDK beta** (`com.xreal.xr` 3.1.2, Windows/macOS, 6DoF on One + Eye) would show the exact desktop data path (which ports, which requests) without Android in the way. Not downloaded or analysed yet.

---

## 5. What this means for the desk (INFERRED)

| Route | Pose source | Works on 1S fw 2.1.0 today? | Effort / risk |
|---|---|---|---|
| **A. Our own host VIO** (as the SDK does) | Eye frames, timestamped on the IMU clock (`0x2785` body +24) + 52998 IMU at 1 kHz + factory calibration (`RGB_camera` intrinsics, `imu_p_cam`/`imu_q_cam`, rolling shutter 1.79 ms) | RGB HEVC on 52995: **yes, measured** (1280×720 at 59.4 fps; changing resolution with 0x2780 restarted the glasses). Grey 504×378: no (52997 silent; UVC streams nothing) | High: mono VIO, HEVC decode, rolling shutter. Open mono-inertial options exist (OpenVINS, ORB-SLAM3, both GPL-3). Getting the grey stream would cut CPU cost and match XREAL's own tuning |
| **B. Glasses' Spatial Anchor holds one wide canvas** (pocket-xr "Steady mode" style) | the glasses (X1 `6dof_lite`) | yes (0x28A5 works) | Low: render every window into one 32:9 / 21:9 picture, with UltraWide + Spatial Anchor on, and draw no head motion. Windows cannot move independently of the canvas |
| C. Read the glasses' own pose | none exposed | no | Dead end unless the log-stream idea (§4) pans out |

**Single most promising route: A**, the same architecture XREAL's own SDK uses.
- **Getting started:** take the RGB stream from 52995, which works on the 1S. Decode it to grey, and use the frame's own capture time (body +24, on the IMU clock) as the image timestamp. Run a mono-inertial VIO with the factory calibration mapped onto the stream (§6).
- **In parallel:** try `SetFpsType` (0x28AA) and InitSetImageResolution (0x2741) before Start, to recover the native grey stream.
- **In the meantime:** route B gives a working 6DoF desk now, with one anchored canvas.

---

## 6. Which open-source VIO, and how to map the calibration (INFERRED unless linked)

**Input:** one rolling-shutter colour camera (1280×720 HEVC at about 60 fps, or 2016×1512), a 1 kHz IMU (ICM-45686) on the same clock, and the factory calibration. The target is x86 Linux.

| Candidate | Mono + IMU? | Licence | Fit |
|---|---|---|---|
| **OpenVINS** (MSCKF) | yes | GPL-3.0 | **Best first choice.** <br>• Filter-based, light on CPU. <br>• Can refine camera intrinsics, camera-IMU extrinsics and time offset online. <br>• Pinhole-radtan matches our `radial` k1, k2, p1, p2 (k3 ≈ −0.033 must be dropped or refined). <br>• Uses JPL quaternions internally, the same convention as `imu_q_cam`. <br>• No rolling-shutter model. <br>• No map reuse across sessions. <br>• Usable as a library (`VioManager::feed_measurement_imu/camera`) without ROS |
| **ORB-SLAM3** mono-inertial | yes | GPL-3.0 | **Choose if the desk must re-anchor across sessions**: it has relocalisation and map reuse (Atlas). <br>• Heavier. <br>• IMU start-up needs several seconds of good motion and is fragile with one camera. <br>• Pinhole with k1, k2, p1, p2 (k3 supported). <br>• No rolling-shutter model |
| **Basalt** | **no**: its VIO is stereo | BSD-3 | Does not fit a single camera (Monado uses it for stereo headsets) |
| VINS-Mono | yes | GPL-3.0 | Models a rolling shutter (`rolling_shutter_tr`) and estimates the time offset, but it is tied to ROS 1, which is end of life |

**What matters in practice**
- **Rolling shutter.** The calibration gives 1.79 ms of readout, far below the 16.7 ms frame period. Ignoring it should cost little, so OpenVINS and ORB-SLAM3 are fine.
- **Image size.** Downscale to about 640×360, grey, 30 Hz camera updates. That is plenty for a mono MSCKF and close to XREAL's own 504×378 tracking image.
- **Time base.** Timestamp each image with body +24. It is already on the IMU clock, with about 38 ms of host latency that a filter can absorb, so only the exposure mid-point offset remains, and OpenVINS can estimate it. Decimating the IMU to 200-400 Hz is fine.
- **IMU noise.** Set it from an Allan-variance recording of the glasses at rest, then inflate it 2-5×. The factory file has biases but no noise densities.
- **Extrinsics.** `SLAM_camera.imu_q_cam/imu_p_cam` is the same sensor as the RGB camera (the grey image is RGB ÷ 4), so it applies to the RGB stream.
  - It is near identity: about 0.2° of rotation and an offset of (−25, 14, 4) mm.
  - JPL `q = (qx, qy, qz, qw)`. For a Hamilton-based library use the conjugate.
- **Mapping 1280×720 onto the 2016×1512 calibration** (INFERRED, check before relying on it).
  - 4:3 → 16:9 at full width means a centred band of 2016×1134 (rows 189-1323), scaled by 1280/2016 = 0.63492.
  - That gives fx = fy ≈ 607.4, cx ≈ 1009.52×0.63492 = 641.0, cy ≈ (757.31 − 189)×0.63492 = 360.8, with distortion coefficients unchanged (they are in normalised coordinates).
  - The principal point lands on the 720p image centre, which supports this guess.
  - Confirm it in one of two ways:
    - Run a quick checkerboard calibration directly on the 720p stream (OpenCV or Kalibr camera-only), and let OpenVINS refine it online.
    - Or compare one 720p frame with one 2016×1512 frame of a static scene. Avoid the second option on this unit for now: switching resolution with `0x2780` restarted the glasses.
  - A 1600×1200 stream (stream_type 12, 4:3) would map by a pure ×0.79365 scale, but it needs the same resolution switch.
