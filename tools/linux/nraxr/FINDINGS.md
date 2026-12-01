# NRAxr ("Frames") gRPC: offline findings (2026-11-29)

Decoded offline. Nothing was sent to the glasses. Schema: `nraxr.proto` here (protoc 36.1 compiles it;
every field carries a confidence tag). Scratch decoders: `/tmp/nraxr/` (`elf.py`, `tables.py`,
`xrefs.py`, `calls.py`, `armdis.py`, `genproto.py`), run with `/tmp/xreal-venv/bin/python` (capstone,
pyelftools, numpy).

**Method:** the libraries are stripped protobuf-lite, about version 26–27. Field numbers, types and
nesting come straight from the parse tables, so they are exact. Names come from the glasses' own
handler logs.

**Sources:**
- **Glasses (One firmware 2.1.0):** `libnr_driver.so` (the gRPC server), `libnr_flinger.so` (the
  compositor), `libnr_perception.so`, `pilot` and the `conf/*.json` files.
- **SDK:** `libnr_service.so` from glassescontrol 3.1.0.

**Confidence tags:** H = named by the glasses' handler log; M = from log order or usage; L = a guess.

## 1. Envelope (high confidence)

- **Request** `NRAxrEnvelopeRequestToFrames`: field 1 is `request_id` (int64), then one oneof over
  fields 2–39. The SDK 3.1.0 copy stops at 29, so the glasses are newer.
- **Response** `NRAxrEnvelopeResponseFromFrames`: field 1 `request_id`, 2 int32 status, 3 bytes
  error, then a oneof over fields 4–41.

Request number → response number:

| Area | Requests → responses |
|---|---|
| Session | 2→4 ProtocolVersion `{1 command, 2 desired_version, 3 repeated host_software_fingerprints}` (H); 3→5 Ping `{1 request_timestamp_ns, 2 sample_payload}` |
| Settings | 4→6 SetSystemTime `{timestamp_ms, time_zone}`; 35, 36, 39 privacy LED, LED mode and power status |
| DeviceState | 5→7 GetCapabilities; 6→8 ObserveState |
| Display | 7→9 GetCapabilities; brightness, auto-brightness, power mode and dimming setters at 8, 9, 27, 28, 37 |
| Time | 10→12 PTP-style clock sync |
| Logging | 11, 12, 29, 31 |
| Composition | **13→15 GetCapabilities**; **33→35 GetHeadsetConfig**; **38→40 SetLsrTransport** |
| Sensor | 14→16 GetCapabilities; 15→17 ReceiveSensorStream |
| Blob | 16→18 ReceiveBlob; 32→34 StreamBlob `{BlobId, max_chunk_size}` |
| Audio, Camera | Audio 17, 21; Camera 18 |
| Input | 19, 20 open and close the button-event stream |
| Calibration | **22→24 GetCalibration** |
| Crash reports | 34 |
| **NEVER send** | **23–26 Firmware**; **30 RebootDevice** |

## 2. Composition head tracking

**The main finding: no request carries poses to the compositor.**

- **`CompositionGetCapabilitiesResponse`:** 1 `lsr`, 2 `lens_correction` (both int32), 3 repeated
  `HeadTracking`, 5 bool, 6 bool, 7 repeated `LsrTransport`. Names are from `pilot`'s log.
- **`HeadTracking`:** `{int32, int64, int64, int32, int32}`. These are static capability records;
  `pilot` copies them from a fixed table.
- **`LsrTransport`:** `{1 location, 2 type, 3 format}` (H). This is where the X1 reads each frame's warp
  metadata from. The glasses report the active one through DeviceState value 14; the enum values are
  unknown.

**Where the late warp still gets its data:** the 52999 render protocol, as before.
1. The host sets scene mode 1 (0x2829).
2. It sends render message 205, `SetGlassesMode {3: 2}` = LSR, inside 0x2AF8. Id 205 is confirmed in
   the SDK. Other render ids found: 200 `CloseEncryptRequest`, 210 `NotifyServerInfo`, 211
   `NotifyClientInfo`.
3. Every frame carries metadata in one of two forms:
   - **`FrameEmbeddedInfo` drawn into the picture's top rows.** From the compositor's checks: field 3
     is `warp_mode` (0 = no warp), field 6 is `frame_buffer_mode` (0 needs one `BufferMetaData`, 1
     needs two), field 8 is the list of `BufferMetaData`. Per pocket-xr and our Android code, field 7
     is the pose time and field 9 the frame number. Fields 4, 5 and 10–13 are unknown u64s.
   - **`FrameMetaInfo` sent as its own message**, matched to the picture by frame number or guid.
     Fields: 3 frame_number, 4 buffer_mode, 5–6 guid, 7 warp_mode, 8 data_device_time, 10 pose_time,
     11 metadatas.
- **`BufferMetaData`:** `{1 eye, 2 MTransform {position, quaternion x/y/z/w}, 3 MFov4f, 4 plane point,
  5 plane normal}`.

**How the X1 uses it:** for each frame it looks up its own head pose ("head_pose target
ts…perception_type") and warps by the difference from the frame's pose. pocket-xr had to recenter
the glasses so their forward matched the record's zero yaw, so the comparison is absolute (M).

**Why the Android attempt failed:** that absolute comparison explains all three symptoms.
- **Yaw offset:** our zero was not theirs.
- **Right drift:** our tracker drifted about 0.88°/s (since fixed). Theirs is an EKF with gyro-bias
  states, online calibration and the magnetometer.
- **Wobble:** two different filters.

**Remote head tracking:** `TrackingManagerRemote` / `nr_perception_head_tracking_remote` lets host
poses drive the glasses. ~~It is enabled only in the Project Aura config, not in the One's.~~
Corrected 2026-11-30: `perception_remote_enable` defaults to 1 in pilot and no One/1S config turns it
off; scene mode 1 always warps against it, fed by device messages from the host. See
`docs/research/notes-lsr-host-render.md` §4.

**Options for the desk:**
- **(a) Render with the glasses' own pose.** This needs a pose source; check whether
  `SensorGetCapabilities` lists a pose-type sensor.
- **(b) Remote perception.** No switch is visible for the One.
- **(c) Keep our tracker and continuously re-align it to theirs.** Some residual drift remains.

## 3. Time, calibration and display

- **Time:** PTP-style, envelope 10/12, as a oneof of:
  - `TimeSync {}` → `{int64, int64}`;
  - `TimeDelay {t1, t2, t3, t4}`;
  - `TimeRaw`;
  - `TimeSyncInterval`.
  - Frame poses are on the glasses' clock, which is the IMU clock we already track.
- **Calibration and headset config:** both return a `BlobInfo` `{2 name, 3 size, 4 created_ms,
  5 modified_ms, 7 BlobId {table, local_id}, 8 mime_type, 9 extra}`. Fetch the bytes with StreamBlob.
  This should be the factory calibration, including IMU-to-display alignment.
- **`DisplayProfile`:** fields 10 and 11 are two `DisplayAngularOffset {float, float}` (static,
  probably per eye); 12 and 13 are two `DistortionMesh {int32, BlobInfo}`; 17 is the DP alt-mode
  transport.

## 4. Transport

- **Ports:** `0.0.0.0:50051`, `:50052` and `:50053` are hard-coded.
- **Server modes:** the server runs plain, ephemeral TLS, or persistent TLS with a bootstrap, chosen
  by `control_transport_sub_mode` (`PLAIN`, `TLS` or `all`).
- **Plain vs TLS:** the SDK client has no Bootstrap strings, so it most likely talks plaintext. The
  One has 50051 and 50052 open and 50053 closed. Best guess: plain Frames on 50051, TLS on 50052
  (unverified).
- **What Frames is:** the glasses advertise `com.google.frames-protocol` (`-camera`, `-imu`), Google's
  Android XR glasses protocol. Each stream is one session (`StartStreaming, session_id:{}`).

## 5. Sensor stream

- **Capabilities:** `SensorCapability {1 id, 2 type, 3 name, 4 vendor (H), 5 float, 6 float, 7 int32,
  8 int32, 10 bool}`.
- **Request:** `map<int32 id, {int32, int32, repeated int32}>`.
- **Samples:** `{1 id, 2 timestamp int64, 3 int32, 4 repeated float values, 5 int32}`.

## 6. Stabilizer

- **Modes:** `["0dof", "eis", "3dof", "6dof"]`. Follow plus stabilizer is
  `nr_perception_head_tracking_eis`, driven by `SetEisEnable` (on/off) and `SetEisMode` (strength
  level). The One shows only the switch; ROG configs set `eis_mode: 2`.
- **The filter:** `q_tracking_filter` in `libnr_perception.so`. It has three gains, `stab_k_base`,
  `stab_k_square` and `stab_k_I`, each a 3-vector, so it filters per axis rather than the whole
  rotation; which axes is unknown. The shape looks like a proportional term, a term on the error
  squared, and an integral term. It can be turned off (`disable_tracking_filter`); no deadzone was
  found.
- **Compiled-in defaults per level.** Which column is which gain is inferred from size and key order,
  not traced through the code:

| Level | Large vector (k_base?) | Small vector (k_square?) | Third (k_I?) |
|---|---|---|---|
| light | 0.84, 0.74, 0.80 | 0.00048, 0.0004, 0.00056 | 0 |
| middle | 0.486 ×3 | 0.0001 ×3 | 0 |
| strong | 0.18, 0.15, 0.16 | 1.2e-5, 9e-6, 1.5e-5 | 0 |

- **Units are unknown.** If `k_base` is per second, the time constant is about 1/k: light ≈ 1.2–1.35 s,
  middle ≈ 2.1 s, strong ≈ 5.5–6.7 s. Per frame it would be about 10 ms.
  - **Measured by eye (2026-11-29):** the user's tuning of xdesk's tau settled around 100–150 ms,
    which matches neither guess.
- **Which level the One uses** isn't in the package; runtime files on the glasses may override it.
- **Suggested model:** `w_out = k_base⊙e + k_square⊙e⊙|e|` per axis, where `e` is the error between
  the head pose and the filter's output. xdesk currently uses a single exponential ease (tau) over the
  whole rotation.
- **No smoothed or displayed pose is exposed** by any NRAxr message (`DisplayAngularOffset` is static).
  A pose-type sensor is the only candidate.

## 7. Read-only probe plan (needs the user's OK)

1. Open **one** plaintext channel to `169.254.2.1:50051` and make **one** `StartStreaming` call with
   raw bytes.
2. Send these envelopes on that one stream:
   - `08011a02087b`: Ping;
   - `08021200`: ProtocolVersion, empty;
   - `08036a00`: CompositionGetCapabilities;
   - `08057200`: SensorGetCapabilities;
   - `08043a00`: DisplayGetCapabilities;
   - `0806b20100`: GetCalibration;
   - `08078a0200`: GetHeadsetConfig.
3. Then fetch the calibration blob with StreamBlob on the same stream.
4. Never send Firmware, RebootDevice, Settings, any Display setter, or SetLsrTransport.
5. Half-close, wait 1 s, cancel **once**, then check `ss -tn` for CLOSE_WAIT.

DANGER (from Round 5): repeated StartStreaming connections pile up CLOSE_WAIT and stop the service
until a replug.

## 8. Open questions

- The `LsrTransport` enum values and which ones the One lists.
- What the `HeadTracking` fields mean, and the `lsr` and `lens_correction` values.
- Whether there's a pose-type sensor.
- Whether StartStreaming works in plaintext without the bootstrap, and whether ProtocolVersion must
  come first.
- `FrameEmbeddedInfo` fields 4, 5 and 10–13, and the exact pose clock for field 7.
- The stabilizer's update rate, units, axes and the One's default level.
- How Aura carries remote poses (`head_tracking_transport_mode: tcp_ip`).

## 9. The probe, run (2026-11-30, 1S on 2.1.0, `probe.py`)

- Plaintext 50051 answers StartStreaming with no bootstrap and no ProtocolVersion first.
- **Sensors:** main and minor accelerometer and gyroscope (InvenSense ICM-45686, 1000 Hz), magnetometer (Memsic
  MMC5603), ambient light, temperatures, low-latency off-body detect. **No pose sensor.**
- **Composition:** lsr 2, lens_correction 3, HeadTracking `{1, 1000, 1000, 1}`, LsrTransport `{1}` and
  `{1: 2, 2: 1, 3: 1}`. Camera.GetCapabilities `{1: 1}`. Display: 3840x1080 capability, distortion meshes
  (38,064 B each) as blobs.
- **Hang:** the first session's client crashed mid-stream and cancelled; a second session got no replies and
  52999 stopped taking connections until the glasses were replugged. The fixed probe (getters only, no
  ObserveState, half-close and let the glasses end the call) left nothing open and 52999 healthy.

