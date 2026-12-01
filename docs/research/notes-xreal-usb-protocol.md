# XREAL One / One Pro (X1) over USB: what software can see and control

Research date: 2026-11-25. Desk research only: web pages and source code read at the commits pinned below. Nothing here was run against real glasses.

**What the labels mean**
- **CONFIRMED**: stated in an official XREAL page, or implemented in open-source code that people use, and backed by at least two independent projects unless marked *(1 source)*.
- **UNVERIFIED**: claimed by one project, seen only on another model (usually the Aura), or contradicted somewhere else.
- **INFERRED**: my own reasoning from the evidence. It is not stated anywhere.

The repositories cited, at the commits read:

| Short name | Repo @ commit |
|---|---|
| XRLinuxDriver | https://github.com/wheaney/XRLinuxDriver/tree/da303d2bc594bb5bf8a9123c6203f81f5869d955 |
| xrealOneDeviceKit | https://github.com/wheaney/xrealOneDeviceKit/tree/f5833f611265f418b1ea549da20dc4764d86a4ec |
| xreal_one_driver (Rust) | https://github.com/rohitsangwan01/xreal_one_driver/tree/3e912315ec16e94e9a47688770d649cfef293624 |
| xr-tools | https://github.com/0xcaff/xr-tools/tree/0b387d6f002af3bd115c4085d1e8abdad8722361 |
| one-xr (Android, MIT) | https://github.com/Skarian/one-xr/tree/c7b000444cacc23090a71867e46cebc549205dd5 |
| pocket-xr (Android, GPL-3) | https://github.com/pocket-xr/pocket-xr/tree/0ff4bdabdc2ed39a88c4dcb93dbd042fd8b0a766 |
| xreal-one-control-panel (macOS) | https://github.com/GarfDev/xreal-one-control-panel/tree/d11d9d0aea96c226393303c4c48a68fd7f7fc837 |
| xreal-one-cli (macOS, self-declared "AI slop", hardware-verified) | https://github.com/georgehorrell/xreal-one-cli/tree/6e871ed6e86d258f741bea1e34cb88acc3c25fe7 |
| xrprobe (usbmon capture on Android) | https://github.com/davnozdu/xrprobe/tree/fe7397161e3ecf3bcd7a182dfb3b8cf2fae6c2c2 |
| xreal-eye-android (Android USB Host) | https://github.com/sunpin/xreal-eye-android/tree/e9abb9b4390d16920b19b056928629f8cc310f7a |

---

## 1. USB interfaces the One exposes

### CONFIRMED
- **Vendor ID `0x3318`. Product IDs in normal mode: One `0x0438`, One Pro `0x0436`. Recovery mode: One `0x0437`, One Pro `0x0435`.**
  - xr-tools: https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/usb/mod.rs#L88-L138
  - XRLinuxDriver lists all four IDs plus the 1S (`0x043D`/`0x043E`) without separating out recovery mode: https://github.com/wheaney/XRLinuxDriver/blob/da303d2bc594bb5bf8a9123c6203f81f5869d955/src/devices/xreal.c#L56-L69
- **The device is a composite USB 2.0 high-speed device. With no camera attached it has 9 interfaces:**
  - interface 0: vendor HID (usage page `FF00`) used as the control channel, with 1024-byte interrupt IN and OUT endpoints;
  - interfaces 1–2: CDC **NCM** network (`eth0` on Android);
  - interfaces 3–4: CDC **ECM** network (`eth1`);
  - interfaces 5–7: USB Audio (speakers and mic, 48 kHz stereo, S32_LE);
  - interface 8: HID mouse, media keys and system control;
  - interfaces 9–10: UVC video, which appear only after the Eye camera is enabled.

  Captured with usbmon on a OnePlus 15 running Android 16 *(1 source)*: https://github.com/davnozdu/xrprobe/blob/fe7397161e3ecf3bcd7a182dfb3b8cf2fae6c2c2/PROTOCOL.md#L6-L19

  xr-tools independently confirms the same set of USB functions. Its USB-config bitfield has `ncm, ecm, uac, hid_ctrl, mtp, mass_storage, uvc0, uvc1`: https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/usb/usb_config.rs#L32-L50
- **Video arrives over USB-C DisplayPort alt mode, which is not a USB interface.** XREAL markets "video over USB-C" and support for "nearly any compute device": https://us.shop.xreal.com/blogs/news/xreal-one-series-launch-global-press-release
- **XREAL officially documents that the One enumerates as a network device.** An OSD Developer page (reached by holding X for 5 s on Other > Serial Number) has a "TCP/IP" toggle. Its purpose is to stop the glasses being "identified in a network-related way" when "the connected device loses network access" (phones, TV boxes): https://tutorials.xreal.com/docs/glasses/one-series/osd/tcp-ip/
- **The One does NOT stream its IMU over HID, unlike the Air and Air 2.** The IMU stream and all runtime control go over TCP on that USB network:
  - XRLinuxDriver marks every One-family ID `uses_hid_transport = false` and opens `device_imu_open_xreal_one`: https://github.com/wheaney/XRLinuxDriver/blob/da303d2bc594bb5bf8a9123c6203f81f5869d955/src/devices/xreal.c#L128-L141 and https://github.com/wheaney/XRLinuxDriver/blob/da303d2bc594bb5bf8a9123c6203f81f5869d955/src/devices/xreal.c#L250-L253
  - xr-tools: the HID channel is "for lower-level functions like reading firmware info, firmware updates, and usb-config queries": https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/lib.rs#L1-L11
- **Your recollection of `169.254.2.1:52998` is correct, with two details:**
  - The transport is **TCP**. The glasses are the server.
  - A second port, **52999**, carries control. The glasses are at `169.254.2.1` and the host sits on the same /24.
  - Sources:
    - Rust driver (no request is sent; it just reads): https://github.com/rohitsangwan01/xreal_one_driver/blob/3e912315ec16e94e9a47688770d649cfef293624/src/lib.rs#L20-L36
    - xr-tools: https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/net/reports.rs#L15 and https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/net/control.rs#L56
    - one-xr: https://github.com/Skarian/one-xr/blob/c7b000444cacc23090a71867e46cebc549205dd5/onexr/src/main/java/io/onexr/Models.kt#L8-L10
- **IMU rate is about 1000 Hz.**
  - XRLinuxDriver sets `sample_rate = 1000`: https://github.com/wheaney/xrealOneDeviceKit/blob/f5833f611265f418b1ea549da20dc4764d86a4ec/src/xreal_one_devices.c#L13
  - Demo README says "~1000Hz": https://github.com/SamiMitwalli/One-Pro-IMU-Retriever-Demo/blob/16f45c73610b04b4da238895b46733794a9f5944/README.md

### UNVERIFIED
- **Two links with two subnets.**
  - NCM: the phone is `169.254.2.10/24` and the glasses are `169.254.2.1`. IMU and control run here.
  - ECM: the phone gets `169.254.1.10/24` by DHCP from the glasses at `169.254.1.1`.
  - pocket-xr says it is not confirmed whether ports 52998/52999 also answer on `169.254.1.1`: https://github.com/pocket-xr/pocket-xr/blob/0ff4bdabdc2ed39a88c4dcb93dbd042fd8b0a766/docs/findings-john-s20fe-android11.md#L19-L27
  - xrprobe says both links serve "only DHCP and a stub DNS": https://github.com/davnozdu/xrprobe/blob/fe7397161e3ecf3bcd7a182dfb3b8cf2fae6c2c2/PROTOCOL.md#L15-L16
- **TCP 52997 is a third "secondary RPC/service" port.** Seen on One firmware 1.9.0 *(1 source)*: https://github.com/GarfDev/xreal-one-control-panel/blob/d11d9d0aea96c226393303c4c48a68fd7f7fc837/docs/REVERSE_ENGINEERING.md#L7-L15

---

## 2. Wire protocols

### 2a. Sensor stream, TCP 52998 (read only)
**CONFIRMED.** The stream needs no handshake: connect and read.
- **Frame layout:** `magic u16 BE | length u32 BE | body`. Reports use magic `0x2836` and a 128-byte little-endian body:
  - device_id u64 at 0x00
  - timestamp in ns, u64, at 0x08
  - report type u32 at 0x18 (`0x0B` = IMU, `0x04` = magnetometer)
  - gyro, 3× f32 rad/s, at 0x1C
  - accel, 3× f32 m/s², at 0x28
  - mag, 3× f32, at 0x34
  - temperature f32 at 0x40
  - imu_id at 0x44
  - 24-bit frame counter at 0x45
- **Source:** https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/net/reports.rs#L47-L128
- **Corroboration:** the Rust driver uses the same header bytes, `28 36 00 00 00 80`: https://github.com/rohitsangwan01/xreal_one_driver/blob/3e912315ec16e94e9a47688770d649cfef293624/src/lib.rs#L20-L21
- **UNVERIFIED:** one-xr also accepts magic `0x2736` ("dual-header compatibility") and gives no explanation: https://github.com/Skarian/one-xr/blob/c7b000444cacc23090a71867e46cebc549205dd5/README.md

### 2b. Control channel, TCP 52999 (read/write)
**CONFIRMED (xr-tools, one-xr and xreal-one-cli all agree).**
- **Framing:** `magic u16 BE | length u32 BE | txid u32 BE | body`. The top bit of txid is set on requests.
- **Body:** a protobuf-like property message:
  - GET request = `18 00`
  - SET request = `1A <len> 08 <varint>`
  - response root tag = `22`
  - nested tag `08` = status (0 = OK; `10001` = rejected)
- **Sources:**
  - https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/net/control.rs#L118-L186
  - https://github.com/Skarian/one-xr/blob/c7b000444cacc23090a71867e46cebc549205dd5/onexr/src/main/java/io/onexr/XrControlProtocol.kt#L28-L168
  - https://github.com/georgehorrell/xreal-one-cli/blob/6e871ed6e86d258f741bea1e34cb88acc3c25fe7/README.md
- **Command numbering:** the wire command equals 10000 + the internal RPC ID (One firmware 1.9.0 *(1 source)*): https://github.com/GarfDev/xreal-one-control-panel/blob/d11d9d0aea96c226393303c4c48a68fd7f7fc837/docs/REVERSE_ENGINEERING.md#L15
- **Floats:** float setters use `1A 05 0D <f32 LE>`: https://github.com/GarfDev/xreal-one-control-panel/blob/d11d9d0aea96c226393303c4c48a68fd7f7fc837/docs/REVERSE_ENGINEERING.md#L37

### 2c. USB HID control channel (interface 0, endpoints 0x01/0x81, 1024 B)
**CONFIRMED (xr-tools; matches the xrprobe capture byte for byte).**
- **Frame:** `0xFD | CRC32 LE | len u16 | req_id u32 | timestamp u32 | cmd[2] | 5 unknown bytes | payload`. Responses carry a status byte.
  - https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/usb/endpoint.rs#L165-L181
  - https://github.com/davnozdu/xrprobe/blob/fe7397161e3ecf3bcd7a182dfb3b8cf2fae6c2c2/PROTOCOL.md#L21-L56
- **Commands:**
  - `0x26` MCU firmware version
  - `0x18` DSP firmware version
  - `0x1213` (payload `02`) Pilot version
  - `0xD2` get USB config
  - `0xD3` set USB config (for example `45 10 01 00` enables the UVC camera; the device then re-enumerates)
  - `0xD4` "internal code"
  - `0xD5` camera present
  - `0x3E` set U-Boot upgrade flag
  - `0x44` reboot
  - `0x12xx`/`0x46–0x48` MCU, DSP and Pilot update sequences
  - Source: https://github.com/0xcaff/xr-tools/tree/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/usb
- **UNVERIFIED:** xrprobe labels `0xD2` "status" and `0xD4` "read USB config", which conflicts with xr-tools. It also lists `0xD6` = read a property by ASCII name.

---

## 3. What can be controlled: command table (TCP 52999 unless noted)

R = read, W = write, E = event the glasses send unprompted. Status: **C** = CONFIRMED on One/One Pro; **U** = UNVERIFIED, or seen only on the Aura (pocket-xr's main device, which uses the same protocol family).

| Wire | Function | R/W | Values | Status, sources |
|---|---|---|---|---|
| 0x271C | Display brightness | W | 0–9 | **C**. [xr-tools](https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/net/control.rs#L207-L218), [one-xr](https://github.com/Skarian/one-xr/blob/c7b000444cacc23090a71867e46cebc549205dd5/onexr/src/main/java/io/onexr/XrControlProtocol.kt#L31), cli |
| 0x2727 | Electrochromic dimmer (lens tint) | W | 0 clear, 1, 2 darkest | **C**. [xr-tools](https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/net/set_elechromic_dimmer.rs#L7-L18), one-xr, cli |
| 0x2822 | DP input mode, 2D or SBS 3D | W | 0 regular, 1 SBS. The glasses re-advertise as 3840×1080 and the video blinks | **C** command. [xr-tools](https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/net/dp_set_input_mode.rs#L8-L17), one-xr, [cli caveats](https://github.com/georgehorrell/xreal-one-cli/blob/6e871ed6e86d258f741bea1e34cb88acc3c25fe7/README.md). The re-advertise behaviour: cli plus [pocket-xr](https://github.com/pocket-xr/pocket-xr/blob/0ff4bdabdc2ed39a88c4dcb93dbd042fd8b0a766/core/src/main/kotlin/com/hayeco/flipspaces/core/spatial/GlassesWire.kt#L115-L122) |
| 0x2821 | Read 2D/3D state | R | | U (Aura). pocket-xr, same file |
| 0x2829 | "Scene mode" | W | 0/1 | **C** that 1 makes the glasses stop handling their own buttons, which then reach the host as events ([xr-tools](https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/net/display_set_scene_mode.rs#L8-L17), cli). pocket-xr reads it as 0 = the glasses' own spatial screen, 1 = host-rendered frames (U) |
| 0x272E | Button event | E | 64 B: key 1–4 (bottom, front rocker, back rocker, top), down/up, device time | **C**. [xr-tools](https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/net/key_submit_state.rs#L13-L29), one-xr |
| 0x282C / 0x28B5 | **Set / get spatial mode** | W / R | **0 Anchor, 1 Follow, 2 Side View, 3 UltraWide** | U *(1 source on the One: firmware 1.9.0 static analysis plus a macOS app that uses it)*. [REVERSE_ENGINEERING.md](https://github.com/GarfDev/xreal-one-control-panel/blob/d11d9d0aea96c226393303c4c48a68fd7f7fc837/docs/REVERSE_ENGINEERING.md#L17-L37), [protocol.js](https://github.com/GarfDev/xreal-one-control-panel/blob/d11d9d0aea96c226393303c4c48a68fd7f7fc837/protocol.js#L7). On the Aura, pocket-xr agrees (0 hover/world lock, 1 follow): [GlassesWire.kt#L152-L161](https://github.com/pocket-xr/pocket-xr/blob/0ff4bdabdc2ed39a88c4dcb93dbd042fd8b0a766/core/src/main/kotlin/com/hayeco/flipspaces/core/spatial/GlassesWire.kt#L152-L161) |
| 0x2827 | Native recenter | W | empty body | U. GarfDev (One). On the Aura, pocket-xr says it is refused with result 5004 while scene mode is 1 |
| 0x2825 / 0x2826 | Get / set UltraWide | R/W | bool | U. GarfDev (One), pocket-xr (Aura) |
| 0x2868 / 0x286A / 0x286B | Aspect-ratio slot count / get / set | R/W | 9 slots; 16:18, 21:9, 32:9 plus internal 4:3, 5:4, 9:16… | U. GarfDev |
| 0x289D / 0x289E | Screen size (FOV factor) | R/W | float (for example 0.95) | U. GarfDev, pocket-xr |
| 0x28A0 / 0x28A1 | Screen distance | R/W | float, metres | U. GarfDev, pocket-xr |
| 0x28A6 / 0x28A7 | Stabilizer ("space screen EIS") | R/W | bool | **C** command exists ([xr-tools](https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/net/space_screen_set_eis_enable.rs#L7); its CLI names it "stabilizer": [target.rs](https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_ctl/src/commands/target.rs#L9-L52)) and GarfDev agrees |
| 0x28A4 / 0x28A5 | 6DoF in Anchor ("Spatial Anchor", firmware `translation_enable`) | R/W | bool; refused with no camera | **C** on the 1S with the XREAL Eye (2026-11-30, read back). pocket-xr (Aura) |
| 0x2718 / 0x2719 | Wear (proximity) sensor | R/W | bool | **C**. xr-tools, GarfDev |
| 0x275E / 0x275F | DP **EDID index** get / set | R/W | xr-tools: 2 = 1080p60, 3 = 1080p90, 4 = 1080p120, 5 = 3840×1080@60. Aura: 5–8 = 3840×1080@60/72/90/120 | **U / partly broken.** On One firmware, get returns 9 (not in the table) and setting 2 is **rejected with 10001**: [one-xr UNRESOLVED.md](https://github.com/Skarian/one-xr/blob/c7b000444cacc23090a71867e46cebc549205dd5/docs/UNRESOLVED.md). xr-tools comments out the getter: [control.rs#L267-L285](https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_driver/src/proto/net/control.rs#L267-L285). The cli says the same for firmware 1.8.1. On the Aura, EDID index 6 caused a reboot (pocket-xr) |
| 0x271D / 0x272D / 0x2729 | Firmware, DSP version, serial | R | strings | **C** |
| 0x271F | Factory calibration JSON (IMU/display/camera intrinsics and extrinsics, about 190 KB) | R | | **C**. xr-tools, one-xr, cli |
| 0x2766 / 0x278A / 0x2712 | DP state changed / temperature / internal state | E | | U. one-xr, cli, pocket-xr |
| 0x2751 / 0x2752 | OLED panel duty | R/W | % (about 90 % head-locked, 16–32 % world-locked) | U (Aura). pocket-xr |
| 0x2710 + 0x2AF8 (msg 205) | Heartbeat + "set glasses mode LSR" | W | | U (Aura, experimental). See §4 |

**Not found anywhere for the One:**
- a free refresh-rate selector, other than the EDID index command (which the One's firmware rejects);
- raw EDID writes;
- a documented OSD "anchor" toggle other than 0x282C.

**The Air family, for comparison (HID MCU, not the One):** display-mode IDs 1 = 1080p60, 3/4/9 = 3840×1080 SBS at 60/72/90, 5 = 1080p72, 10 = 1080p90, 11 = 1080p120. Brightness read/write is `0x03`/`0x04`: https://gitlab.com/wheaney/nrealAirLinuxDriver/-/blob/61ecd4ccccdce06cd7f38561cc3b9743231a694f/interface_lib/include/mcu_hid.h

---

## 4. How Anchor, UltraWide and SBS work at the display level

### CONFIRMED
- **The X1 does 3DoF on the glasses with any DP source.**
  - It "tracks head movement, scales and positions incoming video, and handles the Xreal One user interface": https://www.digitaltrends.com/computing/xreal-one-review/
  - About 3 ms motion-to-photon at 120 Hz, and anchoring "with the simple press of a button": https://us.shop.xreal.com/blogs/news/xreal-one-series-launch-global-press-release
  - X: single press toggles Follow/Anchor, long press recenters: https://tutorials.xreal.com/docs/glasses/one-series/first-use/buttons/
- **In the native modes the source does nothing special.** It outputs ordinary DisplayPort at whatever mode the glasses advertise, and the reprojection happens on the glasses (same sources as above).
  - Firmware analysis places the on-glasses compositor and OSD in the "Pilot" AArch64 service (`libnr_driver.so` plus compositor libraries) *(1 source)*: https://github.com/GarfDev/xreal-one-control-panel/blob/d11d9d0aea96c226393303c4c48a68fd7f7fc837/docs/REVERSE_ENGINEERING.md#L41-L53
- **UltraWide needs the source to output a true wide signal to an extended display. A mirrored phone does not work.**
  - XREAL lists "standard Android phones" as unsupported, and Samsung DeX and Huawei desktop mode as supported. Formats are 16:18, 21:9 and 32:9: https://tutorials.xreal.com/docs/glasses/one-series/osd/ultrawide-mode/
  - The host sees **3840×1080** in 32:9 mode: https://www.notebookcheck.net/Xreal-One-Pro-AR-glasses-review-A-giant-external-display-wherever-you-go.1194048.0.html
  - Android reports UltraWide and SBS 3D as the same 3840×1080 mode: https://github.com/pocket-xr/pocket-xr/blob/0ff4bdabdc2ed39a88c4dcb93dbd042fd8b0a766/docs/GLASSES.md#L90-L93
- **3D mode is either Full SBS (3840×1080, each eye unsqueezed) or Half SBS (1920×1080):** https://tutorials.xreal.com/docs/glasses/one-series/osd/3d-mode/
  - REAL 3D converts 2D to 3D on the glasses: https://tutorials.xreal.com/docs/glasses/one-series/osd/real-3d
- **Any app that does its own head tracking must put the glasses in Follow mode with Stabilizer off.** Otherwise the compensation is applied twice.
  - XRLinuxDriver README ("Disable stabilizer/anchor features"): https://github.com/wheaney/XRLinuxDriver/blob/da303d2bc594bb5bf8a9123c6203f81f5869d955/README.md
  - one-xr README
  - pocket-xr: https://github.com/pocket-xr/pocket-xr/blob/0ff4bdabdc2ed39a88c4dcb93dbd042fd8b0a766/docs/GLASSES.md#L23-L44
- **Stabilizer is on by default in Follow mode and also works in Anchor mode:** https://tutorials.xreal.com/docs/glasses/one-series/osd/stabilizer

### UNVERIFIED / INFERRED
- **INFERRED, strongly supported: UltraWide plus Anchor means the glasses pin one wide canvas in the room and the wearer turns their head to look across it.** In other words, the X1 takes the 3840×1080 input and pans across it with head tracking.
  - XREAL describes the 32:9 screen as "up to 310-inch", against 171-inch normally, with only a 50–57° field of view.
  - pocket-xr's "Steady mode" relies on exactly this ("the glasses then hold one flat canvas in the room by themselves… turning your head looks across it"). It was tested on the Aura only, and is "expected" on the One: https://github.com/pocket-xr/pocket-xr/blob/0ff4bdabdc2ed39a88c4dcb93dbd042fd8b0a766/docs/GLASSES.md#L73-L93
- **UNVERIFIED: the 21:9 resolution is probably 2560×1080.** No source states it.
- **UNVERIFIED, Aura only, experimental: the "host-render / LSR" path**, which is apparently how XREAL's SDK gets the X1 to late-warp frames the host has rendered:
  1. the host sends scene mode 1 (0x2829);
  2. it then sends "glasses mode LSR" (render message 205 inside device message 0x2AF8), plus heartbeats on 0x2710;
  3. it draws a per-frame pose "record" into the **first pixel row** of the DP picture: 9 pixels per byte, with luma thresholding, parity and a checksum;
  4. the glasses read that row and hide the top two rows.
  - Sources: [FrameRecord.kt](https://github.com/pocket-xr/pocket-xr/blob/0ff4bdabdc2ed39a88c4dcb93dbd042fd8b0a766/core/src/main/kotlin/com/hayeco/flipspaces/core/spatial/FrameRecord.kt#L1-L15), [GlassesWarp.kt](https://github.com/pocket-xr/pocket-xr/blob/0ff4bdabdc2ed39a88c4dcb93dbd042fd8b0a766/core/src/main/kotlin/com/hayeco/flipspaces/core/spatial/GlassesWarp.kt#L77-L120)
  - pocket-xr reports frequent drops back to scene mode 0 and keeps the path behind an off-by-default beta switch.

---

## 5. Android (not Linux)

### CONFIRMED
- **There is no Android port of XRLinuxDriver or Breezy.** XRLinuxDriver's README covers Linux targets only. Other projects do the job on Android:
  - **one-xr**: an MIT Kotlin library plus demo with IMU, brightness, dimmer, SBS, scene mode, buttons and config.
  - **pocket-xr**: GPL-3, a spatial desktop on Google Play.
  - **vr2xr**: an SBS VR video player.
  - **xreal-eye-android** and Aloim's app: Eye camera without the SDK.
- **The phone's kernel creates the network interface; the app does not.**
  - Android's Generic Kernel Image (GKI) ships the `cdc_ether.ko` and `cdc_ncm.ko` modules: https://android.googlesource.com/kernel/common/+/refs/heads/android16-6.12/modules.bzl (lines 35–41; also in android14-6.1). Both are `default y` when USBNET is on: https://android.googlesource.com/kernel/common/+/refs/heads/android16-6.12/drivers/net/usb/Kconfig
  - Android's Ethernet service manages interfaces named `eth\d`: https://android.googlesource.com/platform/frameworks/base/+/refs/heads/main/core/res/res/values/config.xml#424
  - On a OnePlus 15 (Android 16) the One Pro's NCM and ECM functions appeared as `eth0` and `eth1` (xrprobe).
- **A normal app with only `INTERNET` and `ACCESS_NETWORK_STATE` can reach the glasses.** It finds the `ConnectivityManager` network that has a `169.254.x` address and opens sockets through `network.socketFactory`. No USB permission and no root are needed.
  - https://github.com/Skarian/one-xr/blob/c7b000444cacc23090a71867e46cebc549205dd5/onexr/src/main/java/io/onexr/OneXrClient.kt#L1009-L1028
  - https://github.com/Skarian/one-xr/blob/c7b000444cacc23090a71867e46cebc549205dd5/onexr/src/main/java/io/onexr/OneXrClient.kt#L646-L650
  - https://github.com/Skarian/one-xr/blob/c7b000444cacc23090a71867e46cebc549205dd5/docs/android-library.md
- **Known Android obstacles** (pocket-xr field reports):
  - **Samsung One UI may ship with Ethernet switched off globally.** Then `eth0` and `eth1` exist but stay down, and no Network appears. pocket-xr works around this through Shizuku: as the shell user it calls the hidden `IEthernetManager.setEthernetEnabled(true)`. A static IP fallback needs Shizuku running as root. https://github.com/pocket-xr/pocket-xr/blob/0ff4bdabdc2ed39a88c4dcb93dbd042fd8b0a766/docs/SPATIAL.md#L217-L235
  - **An always-on VPN can make `Network.bindSocket` fail with EPERM.** The workaround is a shell-user helper through Shizuku: https://github.com/pocket-xr/pocket-xr/blob/0ff4bdabdc2ed39a88c4dcb93dbd042fd8b0a766/docs/SPATIAL.md#L237-L245
  - **Some Android 11 phones bring up only the ECM link**, which gives no route to `169.254.2.1`. The suspected cause is a missing `cdc_ncm`: https://github.com/pocket-xr/pocket-xr/blob/0ff4bdabdc2ed39a88c4dcb93dbd042fd8b0a766/docs/findings-john-s20fe-android11.md#L19-L27
  - **Phones can lose internet access when the glasses enumerate as a network device.** This is why XREAL's TCP/IP toggle exists: https://tutorials.xreal.com/docs/glasses/one-series/osd/tcp-ip/
- **The HID control channel is reachable from Android through the USB Host API.** On a Pixel, an app runs `UsbDeviceConnection.claimInterface(intf, true)` on the interface with endpoints 0x01/0x81, then uses `bulkTransfer` to send `SetUsbConfigAll`. After the device re-enumerates, Android shows the USB permission prompt again: https://github.com/sunpin/xreal-eye-android/blob/e9abb9b4390d16920b19b056928629f8cc310f7a/app/src/main/kotlin/com/sunpin/xrealeye/protocol/GlassesTransport.kt#L8-L41
- **Precedent for the Air family:** HID IMU on Android through the USB Host API, using a file descriptor from `UsbDeviceConnection`:
  - https://github.com/badicsalex/ar-drivers-rs/blob/56bfa489ab697706ea95b36c2e43c5ca15d6a263/src/nreal_air.rs#L204-L219
  - https://github.com/BladeRunner28/XrealBeam

### UNVERIFIED / INFERRED
- **INFERRED: talking NCM or ECM over raw bulk endpoints with `UsbDeviceConnection` is possible in principle, but no project does it.** It would take three pieces of work:
  1. `claimInterface(force=true)` on the CDC data interface, which removes the kernel's `ethX`;
  2. NCM transfer-block framing in user space (ECM is just raw Ethernet frames, so it is simpler);
  3. a user-space IP/TCP stack (lwIP or similar), plus DHCP or a static link-local address.

  This is only worth building if a target phone's kernel lacks `cdc_ncm`/`cdc_ether`, or the vendor ROM blocks the Ethernet service.
- **INFERRED: refresh rate, but only among the modes the glasses' EDID advertises.** An app can request one with `WindowManager.LayoutParams.preferredDisplayModeId` on its window on the glasses display: https://developer.android.com/reference/android/view/WindowManager.LayoutParams#preferredDisplayModeId
  - pocket-xr chooses between 2D 1920×1080@120 and SBS 3840×1080@60 this way: https://github.com/pocket-xr/pocket-xr/blob/0ff4bdabdc2ed39a88c4dcb93dbd042fd8b0a766/core/src/main/kotlin/com/hayeco/flipspaces/core/spatial/GlassesViewMode.kt
- **UNVERIFIED: phones mirror by default.** Getting an extended display to drive UltraWide needs DeX, or Android 16 desktop mode (`mirror_built_in_display=0`, plus developer settings): https://github.com/mhalder/xreal-desktop-mode/blob/32a6c8869aeece66a3f68464e392599928c69ab2/README.md

---

## 6. Firmware, EDID and advertised modes

### CONFIRMED
- **No public tool writes raw EDID bytes.**
- **What the glasses advertise can be changed only by choosing among built-in EDID profiles over RPC:**
  - SBS on/off (0x2822): **works**
  - UltraWide / aspect ratio (0x2826 / 0x286B): One firmware 1.9.0 only *(1 source)*
  - EDID index (0x275F): **rejected (10001) on current One firmware** ([UNRESOLVED.md](https://github.com/Skarian/one-xr/blob/c7b000444cacc23090a71867e46cebc549205dd5/docs/UNRESOLVED.md))
- **Firmware updates are official and go over HID.** XREAL's updater runs in Chrome over WebHID, and the recovery page is https://www.xreal.com/ota/recovery (XRLinuxDriver README support table: "Requires Chrome").
  - xr-tools implements MCU, DSP and Pilot update commands, but its CLI exposes only `flash mcu-recovery`: https://github.com/0xcaff/xr-tools/blob/0b387d6f002af3bd115c4085d1e8abdad8722361/packages/xreal_one_ctl/src/commands/flash/mod.rs

### UNVERIFIED *(1 source, static analysis of One firmware 1.9.0)*
- **The firmware has three parts:**
  - MCU = a signed Artosyn "OTRA" container: embedded Linux with A/B kernel and rootfs slots, an **RSA-verified** update path, and ADB/Dropbear present but closed;
  - DSP = "KNFS";
  - Pilot = a 64-byte header around a ZIP XOR-ed with `0x69`, holding a SHA-256 manifest.
  - Source: https://github.com/GarfDev/xreal-one-control-panel/blob/d11d9d0aea96c226393303c4c48a68fd7f7fc837/docs/REVERSE_ENGINEERING.md#L41-L65
- **The firmware's EDID tables hold more than the retail menu offers**, including 1080p@133 Hz "overclock" and 240 Hz "frame-rate-boost". Raw EDID, AUX and lane-rate operations also exist in the binaries but are not exposed over RPC: https://github.com/GarfDev/xreal-one-control-panel/blob/d11d9d0aea96c226393303c4c48a68fd7f7fc837/docs/FIRMWARE_CAPABILITIES.md#L22-L39 and #L80-L89
- **A modified Pilot package can be rebuilt offline (OSD/config/EDID tables), but has never been flashed or tested for rollback.** A separate effort to add an OSD menu entry stopped before flashing, because recovery could not be guaranteed:
  - https://github.com/GarfDev/xreal-one-control-panel/blob/d11d9d0aea96c226393303c4c48a68fd7f7fc837/docs/PILOT_REPACK_AND_RECOVERY.md
  - https://github.com/luoluoluo22/xreal-one-osd-research-lessons

---

## 7. What this means for a phone app (INFERRED summary)

| Capability | How | Effort / risk |
|---|---|---|
| IMU at about 1 kHz, plus magnetometer and temperature | TCP 52998 through `network.socketFactory` | Low. Normal permissions. Samsung needs the Ethernet switch on |
| Brightness, lens dimmer, 2D↔SBS, button capture and suppression, serial/firmware/calibration | TCP 52999 | Low. Corroborated by several projects |
| Anchor/Follow/SideView/UltraWide, recenter, screen size and distance, stabilizer, aspect ratio | TCP 52999 (0x282C etc.) | Medium. One source on the One; read back after every set |
| Refresh rate | Pick an advertised mode with `preferredDisplayModeId`; EDID-index RPC is rejected | Medium |
| Arbitrary EDID or new modes | Firmware modification only | Do not attempt |
| Camera (Eye), USB function config | HID interface 0 through the USB Host API | Medium. Permission prompt, then re-enumeration |
