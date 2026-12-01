# XREAL One / One Pro on Android: XREAL's apps and SDK, Android XR, and how to build a multi-window spatial desktop

Researched 2026-11-25. Target hosts: Galaxy Z Fold 6 and Galaxy Tab S10+, with XREAL One or One Pro glasses (X1 chip).

Each section splits its claims into:

- **CONFIRMED**: read today in a primary source (a vendor doc, a store listing, AOSP source, or a project's own repo or docs). The URL follows each claim.
- **UNVERIFIED / INFERRED**: a secondary source, a search snippet I could not open, or my own reasoning. The reason is given.

AOSP note: on android.googlesource.com, `refs/heads/main` of `platform/frameworks/base` is **stale**. It is missing
permissions that every release branch from Android 13 to 17 grants the shell. Read `android16-release` or
`android17-release` instead. All AOSP claims below were checked on **android17-release** unless marked otherwise.

---

## 0. The five findings that matter most for this decision

1. On Android phones, XREAL has stopped building consumer software for the One series. Nebula for Android is
   unmaintained and gone from Play. The only XREAL app on Play is a Unity SDK launcher. Every "spatial" feature of the
   One series runs in the glasses' firmware (X1): Anchor/Follow, UltraWide, Side View, and 6DoF with the XREAL Eye. It
   works with any DisplayPort source and draws **one** virtual screen. (§1)
2. The XREAL SDK only works inside **Unity**. On Android phones it is tested only on the Galaxy S24/S25. It is
   currently broken on Samsung Android 16 unless you use a preview build, switch the display to "Mirrored", and turn
   off multi-resume. It offers no way to host other Android apps. Raw IMU access is enterprise-only. (§2)
3. Android XR will not come to the One series on a phone. Android XR runs on Aura's compute puck. When Aura is plugged
   into a phone, it behaves like a One series display. (§3)
4. Your idea already exists and is open source. **Pocket XR** (GPL-3.0, on Play and GitHub) and **MiruXR** (free on
   Play, closed source) draw any Android app as a head-tracked window in the glasses. Both get shell privileges
   (Shizuku, or the app's own wireless-debugging pairing) to create **trusted** VirtualDisplays. Both read the One's
   IMU over its USB-Ethernet link at 169.254.2.1:52998, which XREAL does not document. A Fold 6 user has reported
   Pocket XR working. (§4, §5.7)
5. Android's rules make shell identity unavoidable for third-party apps. A normal app can create a VirtualDisplay
   with no permission. But on an *untrusted* display the system only launches `allowEmbedded` activities, and the
   caller must hold ACTIVITY_EMBEDDING. Creating a `TRUSTED` display needs ADD_TRUSTED_DISPLAY (signature|role), which
   the shell has. Protected (FLAG_SECURE/DRM) content stays black even then. A 2026 security fix limits
   `Presentation` on task-hosting external displays (DeX/desktop) to an app that holds global focus. (§5)

---

## 1. XREAL's own Android apps (late 2026)

### CONFIRMED

**Nebula for Android is discontinued**
- XREAL's release notes say "Please note that Nebula will no longer be maintained", starting with NRSDK 2.4.0
  (Control Glasses 1.0.0 is dated 2024-12-06) and repeated in XREAL SDK 3.0.0.
  https://developer.xreal.com/download/ · https://docs.xreal.com/Release%20Note/XREAL%20SDK%203.0.0
- In its place, XREAL ships ControlGlasses: "For developers who want to continue working with Android phones instead of using
  BeamPro, the ControlGlasses app is required to perform OTA updates and launch 3D applications on XREAL glasses."
  https://developer.xreal.com/download/
- The Play listing for `ai.nreal.nebula.universal` returns HTTP 404 "Not Found" (fetched 2026-11-25).
  https://play.google.com/store/apps/details?id=ai.nreal.nebula.universal
- XREAL's statement of 24 June 2025 (thread on its official X account): a "completely revamped public beta version of
  Nebula" for **PC/Mac**, "specifically optimized for our X1-powered glasses like the One Pro". Under the heading
  "Spatial Computing Focus on Android XR", true spatial computing is assigned to Android XR. Tweet 1/ of the thread is
  titled "SDK for the Eye Camera, Vetted Program for Sensors".
  https://x.com/XREAL_Global/status/1937582173542097362 · https://x.com/XREAL_Global/status/1937582170555728031

**The only XREAL app on Google Play is the SDK launcher**
- "XREAL Technology Limited" has exactly one app on Play: **GlassesControl** (`com.xreal.glassescontrol.store`).
  - Description: "SDK server launcher". "Unity applications developed using the SDK require a server-side launcher to
    start them."
  - Updated Mar 10 2026. What's new: "Update to the latest SDK version 3.1.0.20251118115716".
  - Rated about 1.5 stars from 63 ratings.
  https://play.google.com/store/apps/developer?id=XREAL+Technology+Limited&hl=en_US&gl=US ·
  https://play.google.com/store/apps/details?id=com.xreal.glassescontrol.store

**ControlGlasses: what it does**
- It is the *server* in XREAL's client/server model. It:
  - switches the glasses into 3D mode;
  - stores the algorithm libraries that SDK apps load dynamically;
  - shows the firmware version;
  - sets the refresh rate (limited by the phone's own refresh rate);
  - auto-launches a chosen app when the glasses connect.
- On a Beam Pro, the MyGlasses app plays the server role instead.
  https://docs.xreal.com/Tools/ControlGlasses
- APKs are linked from the developer download page:
  - https://public-resource.xreal.com/download/XREALSDK_Release_3.0.0.20250314/ControlGlasses-1.1.0.20250307172552-release.apk
  - https://public-resource.xreal.com/download/NRSDKForUnity_2.4.1_Release_20250102/ControlGlasses-1.0.1.apk
  - ControlGlasses 3.1.0 accompanies SDK 3.1.0; the 3.1.2 Preview accompanies SDK 3.1.9 Preview.
  https://developer.xreal.com/download/ · https://docs.xreal.com/release-notes/xreal-sdk-3-1-9-preview

**XREAL Link app**
- An Android app (Android 10+) used **only to read the glasses' serial number**, "mainly used ... for ... the national
  subsidy program in Mainland China". It supports xbx glasses and the One series.
  https://tutorials.xreal.com/docs/glasses/one-series/quick-guide

**Firmware updates**
- Official path: the web updater at https://www.xreal.com/ota/ from a **Windows or Mac computer** ("Connect the glasses to
  your computer"). A Beam Pro also prompts for updates automatically.
  https://tutorials.xreal.com/docs/glasses/one-series/faq · https://tutorials.xreal.com/docs/glasses/one-series/quick-guide
- SDK 3.1.0 needs the newest firmware for 6DoF with the Eye. For an S25 host, the note says to use the PC website:
  "connect the glasses to a PC and update the firmware via the OTA website".
  https://docs.xreal.com/Release%20Note/XREAL%20SDK%203.1.0

**What the glasses do by themselves (firmware on X1, any DisplayPort source, no app)**

Modes and screen controls:
- **Follow** and **Anchor** modes. Click X to switch; long-press X to recenter.
- OSD menu: Screen Size, Screen Distance, 3D Mode, UltraWide, Side View, Stabilizer, Screen Leveling and IPD.
- **Spatial Anchor**: appears in the menu only when the XREAL Eye is attached. It is 6DoF and "will replace the
  original Anchor mode".

https://tutorials.xreal.com/docs/glasses/one-series/quick-guide ·
https://tutorials.xreal.com/docs/glasses/one-series/osd/osd-intro ·
https://tutorials.xreal.com/docs/accessories/eye/how-to-use/6dof

UltraWide and Side View:
- **UltraWide** offers 16:18, 21:9 and 32:9.
  - "Samsung phones can use this format [21:9] directly in DeX mode without additional configuration."
  - The glasses must be an **extended** display. When mirroring, the aspect ratio of the main screen is kept.
  - UltraWide is supported on "Certain Android devices with desktop mode support – Samsung DeX", and not on
    "Standard mobile Android devices".
  https://tutorials.xreal.com/docs/glasses/one-series/osd/ultrawide-mode
- The device table says the same:
  - Android (No Desktop Mode): UltraWide ❌.
  - Android (Desktop Mode, e.g. DeX): ✅. Android Tablet: ✅.
  - Anchor & Follow works everywhere.
  https://tutorials.xreal.com/docs/glasses/one-series/first-use/connect-device
- **Side View** shrinks the single screen to a top corner (54 to 85 inches).
  https://tutorials.xreal.com/docs/glasses/one-series/osd/side-view

The glasses as a USB network device:
- The One series identifies itself to phones as a **network device**. The OSD has a hidden "Developer" page (hold X
  for 5 s on "Serial Number") that turns **TCP/IP** off when "the system may be prioritizing the glasses as a network
  device".
  https://tutorials.xreal.com/docs/glasses/one-series/osd/tcp-ip

**Supported phones**
- For display, XREAL needs "USB-C port that supports DP output" with 5V/1A of power. It names "Mobile Phones (e.g.,
  iPhone 15/16/17, Galaxy S Series)" and "Tablets". There is no per-model Android list.
  https://tutorials.xreal.com/docs/glasses/one-series/first-use/connect-device
- XREAL does not name the Z Fold 6 or Tab S10+ anywhere I could find.
- Samsung lists DeX support (including over an HDMI cable) for the **Z Fold6** and the **Tab S10 series**. The
  exceptions are the Tab S10 FE and Tab S10 Lite, which have no cable DeX.
  https://www.samsung.com/us/apps/dex/

**Beam Pro**
- XREAL's own Android device (Android 14 with "nebula OS"). It offers Body Anchor and Smooth Follow spatial modes and
  turns "any 2D app from the Google Play Store into 3D". It is the only XREAL host with a first-party multi-app
  spatial UI. https://www.xreal.com/us/beampro

### UNVERIFIED / INFERRED

- The Nebula Play listing was **removed on 2026-04-23**, after about 190k installs. Source: AppBrain, via search
  snippets only; AppBrain returned 403 when fetched. https://www.appbrain.com/app/nebula/ai.nreal.nebula.universal
- Whether Nebula for Android ever supported the One series: no XREAL source found.
- GlassesControl on Play is very likely ControlGlasses republished under a new name. The descriptions and version
  numbers match, but XREAL never states it.
- Whether xreal.com/ota works from Chrome on Android: the page only mentions computers.
- **The rest of XREAL's own software adds nothing on a Fold 6 or Tab S10+ beyond plain DisplayPort.** XREAL offers
  no app that gives floating windows, launches apps, or anchors per window. That requires a Beam Pro, a Unity SDK
  app, or third-party software.

---

## 2. The XREAL SDK (formerly NRSDK, now "XREAL SDK 3.x")

### CONFIRMED

**Platform**
- **Unity only.** It is a Unity XR Plugin ("Unlike NRSDK, which relied on proprietary APIs ... the XREAL SDK now
  operates under the Unity XR Plugin umbrella"). Interaction uses XR Interaction Toolkit; AR features use AR
  Foundation. https://docs.xreal.com/
- Requirements: Unity 2021.3, 2022.3 or 6000.0 LTS; minimum Android 10; IL2CPP ARM64; OpenGL ES3.
  https://docs.xreal.com/Getting%20Started%20with%20XREAL%20SDK
- The docs describe no native Android, Kotlin, NDK or OpenXR-runtime API. The navigation contains only Unity topics.
  The 3.0.0 notes mention OpenXR only as the reference for the 26-joint hand model.
  https://docs.xreal.com/Release%20Note/XREAL%20SDK%203.0.0
- Other platforms: a PC SDK (Windows/macOS, beta) and an iOS SDK (beta, **One series only**, "GlassesControl API
  License" required). Both are Unity, packages `com.xreal.xr.3.1.2.20260206`.
  https://docs.xreal.com/pc-sdk-beta · https://docs.xreal.com/ios-sdk-beta

**Hosts and versions**
- Supported glasses: Air 2 Ultra, Air 2 and the **One series**.
- Hosts: Beam Pro, or an Android phone running ControlGlasses. "Samsung S24, and subsequent flagship series are
  supported". https://docs.xreal.com/Getting%20Started%20with%20XREAL%20SDK
- Tested hosts: S24 (3.0.0); Beam Pro and S25 (3.1.0, released 2025-11-25). The compatibility table lists only
  galaxy S24 (Android 14) and S25 (Android 15).
  https://docs.xreal.com/Release%20Note/XREAL%20SDK%203.1.0 · https://docs.xreal.com/XREALDevices/Compatibility

**What it exposes**
- Tracking modes: MODE_6DOF, MODE_3DOF, MODE_0DOF and MODE_0DOF-STAB. The One series falls in
  "XREAL_DEVICE_CATEGORY_VISION" (3DoF). https://docs.xreal.com/Getting%20Started%20with%20XREAL%20SDK
- SDK 3.1.0 "Adds support for 6DoF tracking on XREAL One series with XREAL Eye" (firmware update required).
  https://docs.xreal.com/Release%20Note/XREAL%20SDK%203.1.0
- On the One series (with the RGB camera):
  - head tracking 6DoF; plane, image and hand tracking, depth mesh and spatial anchors: **No**;
  - controller: 3DoF (the phone as a "Virtual Controller");
  - first-person view: Application & Reality.
  https://docs.xreal.com/XREALDevices/Compatibility
- Rendering: the SDK controls stereo rendering, warping/reprojection "before every VSync", and Composition Layers
  (Overlay: video, WebView, WebXR). https://docs.xreal.com/ · https://docs.xreal.com/Overlay/Overlay

**Multi-display ("Multi-Resume")**
- Multi-Resume is "dual-screen independent display mode": the AR view stays in the glasses while the phone runs other
  2D apps. It is on by default and asks for a permission the first time.
  https://docs.xreal.com/Tools/Dual%20Screen%20Display
- **It breaks on Android 16.** SDK 3.1.9 Preview with Control Glasses 3.1.2 Preview: "Support Multi Resume launches
  the MR application's Activity on the secondary display. Android 16 restricts this behavior."
  - The workaround is Samsung *Settings > Connected devices > Samsung DeX > Connected display > Mirrored*, plus
    turning off Support Multi Resume.
  - "Android 17 and host devices not listed as compatible remain unverified."
  https://docs.xreal.com/release-notes/xreal-sdk-3-1-9-preview ·
  https://docs.xreal.com/Frequently%20Asked%20Questions
- The FAQ also says: "disable Samsung DeX mode during development". https://docs.xreal.com/Frequently%20Asked%20Questions

**Licence and sensor access**
- Downloading requires ticking "I agree to the XREAL APIs Terms of Service" and promising to disclose how the SDK
  collects data. The link goes to https://www.xreal.com/terms-of-service, which is only a country picker for the
  consumer Terms of Service; no SDK-specific text is visible. https://developer.xreal.com/download/
- "By configuring the License, you can unlock advanced features of the SDK."
  https://docs.xreal.com/Getting%20Started%20with%20XREAL%20SDK
- The **Enterprise SDK** ("APIs for gray camera data, IMU data, and other glasses control functionalities") is for
  "Enterprise partners" only (NRSDK 2.3.0). https://developer.xreal.com/download/tryexperimental/

### UNVERIFIED / INFERRED

- Fold 6 and Tab S10+ as SDK hosts are untested by XREAL. The Fold 6 shares the S24's Snapdragon 8 Gen 3, so it is
  plausible, but the Android 16 Multi-Resume problem applies to any One UI 8+ device.
- **Inferred:** a Unity SDK app can render head-tracked content to the glasses but cannot show other Android apps
  inside its scene. The SDK has no API for that, so it does not solve "multi-window desktop" by itself.
- Licence terms for a personal, unpublished app: the actual SDK licence text was not found. What *is* clear: the raw
  IMU is an enterprise-licence API, and the iOS SDK needs an API licence.

---

## 3. Android XR, Project Aura, and the XREAL One

### CONFIRMED

**Aura has shipped, and Android XR runs on its puck**
- **XREAL AURA** launched on 2026-10-28.
  - Price: $1,099 launch / $1,279 regular (12GB); $1,299 / $1,499 (16GB).
  - Shipping from mid-November, in the US, CA, JP and KR.
  - "split-compute architecture, with the main compute and battery housed in a compact puck".
  https://www.prnewswire.com/news-releases/xreal-aura-launches-as-the-first-wired-xr-glasses-powered-by-android-xr-302921776.html
- Android XR runs on the **Compute Puck** (Snapdragon Reality Elite, 12/16 GB). The glasses carry an X1S co-processor,
  70° FOV and two tracking cameras. https://tutorials.xreal.com/docs/aura/specifications/
- Aura plugged straight into a phone or PC acts as a plain display. "This connection cannot run Android XR apps or
  Gemini on the Compute Puck and does not provide Android XR hand interaction." In that mode it "uses the same OSD
  menus and button controls as the XREAL One Series".
  https://tutorials.xreal.com/docs/aura/using-aura/use-external-display
- Aura developers use the standard Android XR stack (Jetpack XR, Unity OpenXR: Android XR, OpenXR); minimum API 35.
  https://tutorials.xreal.com/docs/aura/developers/getting-started

**Google's device categories**
- Android XR lists XR headsets, **wired XR glasses**, and **audio/display glasses**. https://developer.android.com/develop/xr/devices
- Audio and display glasses use **Jetpack Projected**: an Activity in the *phone's* app, marked
  `android:requiredDisplayCategory="android.hardware.display.category.XR_PROJECTED"`, is projected to the glasses.
  The library is `androidx.xr.projected:projected:1.0.0-alpha14`.
  https://developer.android.com/develop/xr/jetpack-xr-sdk/glasses/first-activity

**What XREAL has said**
- At CES 2026 XREAL said it is "a lead hardware partner" for Android XR, and will work on "bringing Android XR to
  optical see-through devices, like wired XR glasses".
  https://www.gsmarena.com/xreals_goes_allin_with_android_xr_announces_deepened_collaboration_with_google-news-70984.php
- Neither the Aura launch release nor XREAL's I/O 2026 blog mentions Android XR for the One or One Pro, or Android XR
  hosted on a phone.
  https://www.prnewswire.com/news-releases/xreal-aura-launches-as-the-first-wired-xr-glasses-powered-by-android-xr-302921776.html ·
  https://www.xreal.com/us/blog/project-aura-google-io-2026

### UNVERIFIED / INFERRED

- **Inferred: the One / One Pro will not run Android XR from a Fold 6 or Tab S10+.** No Google or XREAL source says
  so, and the architecture argues against it:
  - Android XR runs on its own compute puck.
  - The phone-hosted "Projected" path targets AI and display glasses that have their own runtime and a
    `XR_PROJECTED` display category.
  - The One series is a DisplayPort monitor with an IMU.
- XR VisionDevCamp (a secondary source, dated 2026-05-29) says: "Today's XREAL glasses use the XREAL SDK (Unity).
  Project Aura uses the Android XR SDK. Don't assume code moves between them without a port."
  https://www.xrvdc.org/news/xreal-android-xr-glasses/

---

## 4. Third-party ways to get several screens or a wider desktop on Android

### CONFIRMED

| Option | What it does | Privilege needed | Source |
|---|---|---|---|
| **Pocket XR** (`com.hayeco.flipspaces`, GPL-3.0, Play + GitHub, repo created 2026-11-02) | Any Android app as a window in 3D space, 3DoF head tracking at 1000 Hz on the One family, phone as trackpad, Steady mode | **Shizuku** ("Without Shizuku, apps open as ordinary desktop windows instead"); an optional add-on for an accessibility service and notification access | https://github.com/pocket-xr/pocket-xr |
| **MiruXR** (`com.miruxr.app`, Amanuz SpA, free, Play, updated 2026-11-23) | "Your phone's apps ... floating in your glasses", Screen or Space modes, theater, HUD | Pairs with **its own Wireless debugging session** ("no root or any other app"), Android 11+, Wi-Fi needed after each reboot | https://play.google.com/store/apps/details?id=com.miruxr.app · https://miruxr.com/docs/android-apps/setup/ · https://miruxr.com/docs/android-apps/limits/ |
| **UxSpace** (Apache-2.0, alpha) | DeX-style spatial desktop on Android and Windows | Shizuku at first, now its own shell helper through self-ADB pairing (libadb-android) | https://github.com/darkclad/uxspace · https://github.com/darkclad/uxspace/blob/main/Android/docs/PRIVILEGE.md |
| **ShadowScreen** (GPL-3.0) | Shizuku creates a TRUSTED VirtualDisplay, shown on XREAL One through a `Presentation`; tested on Xiaomi 17 Pro + XREAL One | Shizuku; Android 15+ | https://github.com/li-junlei/ShadowScreen |
| **android-display-extend** (GPL-3.0) | General display manager for physical and virtual displays | Shizuku | https://github.com/jqssun/android-display-extend |
| **SimpleVirtualDisplay** (Apache-2.0) | "open any apps in virtual display" | Shizuku | https://github.com/kangrio/SimpleVirtualDisplay |
| **scrcpy `--new-display`** (Apache-2.0, v3.0 from 2024-11-24, now v5.0.1) | New virtual display plus `--start-app`, run from a PC | adb shell (uid 2000) | https://github.com/Genymobile/scrcpy/blob/master/doc/virtual-display.md |
| **Samsung DeX** | Windowed desktop on the external display (Fold6 and Tab S10 series supported); with One series Anchor + 21:9 UltraWide it becomes an anchored wide desktop | None | https://www.samsung.com/us/apps/dex/ · https://tutorials.xreal.com/docs/glasses/one-series/osd/ultrawide-mode |
| **Taskbar** (Apache-2.0, last push 2024-11) | Launcher for Android 10+ desktop mode / freeform windows | "certain settings require granting a special permission via adb" | https://github.com/farmerbb/Taskbar |
| **SecondScreen** (Apache-2.0, last push 2024-09) | Changes resolution and density for external displays | "REQUIRES elevated permissions, granted via root access or adb" | https://github.com/farmerbb/SecondScreen |
| **Breezy Desktop** (GPL-3.0) | Multiple virtual monitors, **Linux only** (GNOME 45–51 / KDE Plasma 6). For Android, the author points to *Breezy Box*, a work-in-progress single-board "XR dock" that pretends to be a DisplayLink device | n/a | https://github.com/wheaney/breezy-desktop · https://github.com/wheaney/breezy-box |

Details worth keeping:

**Pocket XR**
- Tested hosts include the **Galaxy Z Fold 6** (with a One Pro+, "Windows showed"; a pitch-calibration fix followed),
  an S24+ on Android 16 with a One Pro, and a Z Flip 7.
- One-series setup: **Follow mode, Stabilizer off**. The Beam Pro "may switch One series glasses back to Anchor".
  https://github.com/pocket-xr/pocket-xr#supported-glasses-and-phones
- Its log from the Fold 6 shows "Head tracking came over the USB network (NCM / ECM) ... at 1000 reports a second".
  https://github.com/pocket-xr/pocket-xr/blob/main/docs/GLASSES.md

**MiruXR**
- Samsung DeX must be **off**: "When it's on, it takes over the glasses' display".
- In older versions, a VPN such as **Tailscale** or AdGuard broke head tracking. Since 2.2.2 the app "asks for access
  to the glasses over USB" instead.
- On Android 17, several Samsung phones had no sensor link until 2.2.3.
  https://miruxr.com/docs/troubleshooting/samsung/
- DRM video "comes out black". On Android 16 "Connected displays" (e.g. Pixel), protected apps move to the glasses'
  own screen instead. https://miruxr.com/docs/android-apps/limits/
- Users report the Z Fold6 working (with a ROG XREAL R1). https://miruxr.com/docs/compatibility/phones/

**DeX on One UI 8**
- One UI 8 (Android 16) may default to **mirroring**. Turn DeX back on with *Settings > Connected devices > Samsung DeX
  > Connected display > Extend*. https://www.samsung.com/us/support/troubleshoot/TSG10007466/
- DeX limits: "Up to four workspaces ..., with a maximum of five apps open simultaneously in each workspace".
  https://www.samsung.com/us/apps/dex/

**Android 16 QPR3 connected displays**
- Generally available from 2026-03-03 on Pixel 8/9/10, Galaxy S26, Fold7, Flip7 and Tab S11. The **Fold 6 and Tab
  S10+ are not on that list**; they keep DeX.
  https://android-developers.googleblog.com/2026/03/android-devices-extend-seamlessly-to.html

**XRLinuxDriver**
- Supports the One, One Pro and 1S. Note from the README: "Disable stabilizer/anchor features on glasses".
  https://github.com/wheaney/XRLinuxDriver

### UNVERIFIED / INFERRED

- One UI 8 DeX "rebuilt using Android 16's native Desktop Mode": reported by Android Authority, a secondary source.
  https://www.androidauthority.com/samsung-dex-on-pc-one-ui-8-3582695/
- How MiruXR's "access to the glasses over USB" works is not documented. **Inferred:** it reads the glasses' network
  interface from user space through the USB host API instead of going through Android's network stack.
- 32:9 UltraWide from DeX on a Fold 6 / Tab S10+ is unconfirmed. XREAL confirms only 21:9 for Samsung DeX.

---

## 5. The Android technique for building it yourself

### 5.1 Drawing on the glasses: `android.app.Presentation`

**CONFIRMED**
- Public API, no permission. Pick the display with `MediaRouter.getSelectedRoute(ROUTE_TYPE_LIVE_VIDEO)
  .getPresentationDisplay()` or `DisplayManager`. A Presentation is "automatically canceled ... when the application's
  associated task is removed". "showing a presentation is subject to system policies (such as occlusion rules)".
  https://developer.android.com/reference/android/app/Presentation
- The policy in `PresentationController.canPresent` (android17-release):
  - the display must be a public presentation display;
  - only one presentation per display;
  - not every display can present at the same time;
  - "A presentation can't cover its own host task".
  https://android.googlesource.com/platform/frameworks/base/+/refs/heads/android17-release/services/core/java/com/android/server/wm/PresentationController.java
- **Security fix (committed 2026-08-19, "Flag: EXEMPT CVE_FIX"): "Limit presentations on task-hosting displays to
  focused tasks".** After it, `return isHostGloballyFocused || !canDisplayHostTasks;`. It is present in
  `android17-security-release`.
  https://android.googlesource.com/platform/frameworks/base/+/ca5297bdc95722cd294a1b0fc656dc5475fdf388

**INFERRED**
- With DeX or desktop mode on, the glasses display hosts tasks. Your app's host task must then be the globally
  focused task when the Presentation is added. With "Mirrored" (DeX off), the display hosts no tasks and the classic
  Presentation behaviour applies. This matches MiruXR telling users to turn DeX off.
- The other option is a full-screen Activity *on* the DeX display (Pocket XR's approach; see its SPATIAL.md §2.5/§5a).

### 5.2 VirtualDisplay flags and the permission each needs

**CONFIRMED**, from `DisplayManagerService.createVirtualDisplayInternal` (android17-release):
https://android.googlesource.com/platform/frameworks/base/+/refs/heads/android17-release/services/core/java/com/android/server/display/DisplayManagerService.java

| Flag | Rule in code |
|---|---|
| `PUBLIC` | Adds `AUTO_MIRROR` (and forbids `CAN_SHOW_WITH_INSECURE_KEYGUARD`) |
| `OWN_CONTENT_ONLY` | Removes `AUTO_MIRROR`, so **PUBLIC + OWN_CONTENT_ONLY needs no permission** |
| `AUTO_MIRROR` (left in place) | Needs ADD_MIRROR_DISPLAY, CAPTURE_VIDEO_OUTPUT, CAPTURE_SECURE_VIDEO_OUTPUT, or a MediaProjection token |
| `SECURE` | Needs CAPTURE_SECURE_VIDEO_OUTPUT or a MediaProjection that allows secure video |
| `TRUSTED` | "Requires ADD_TRUSTED_DISPLAY permission to create a trusted virtual display." (any caller except SYSTEM_UID) |
| `OWN_DISPLAY_GROUP` | Needs ADD_TRUSTED_DISPLAY |
| `ALWAYS_UNLOCKED` | Needs ADD_ALWAYS_UNLOCKED_DISPLAY |
| `SHOULD_SHOW_SYSTEM_DECORATIONS` | Dropped unless `TRUSTED`; without TRUSTED it needs INTERNAL_SYSTEM_WINDOW |
| Home support / ignore size restrictions (VirtualDisplayConfig) | Ignored unless `TRUSTED` |

- `PUBLIC` displays behave "just like most any other display ... Applications can open windows on the display". A
  private display "belongs to the application that created it". `TRUSTED` is `@hide @SystemApi`.
  https://android.googlesource.com/platform/frameworks/base/+/refs/heads/android17-release/core/java/android/hardware/display/DisplayManager.java

Protection levels (android17-release core manifest):
- `signature|role`: ADD_TRUSTED_DISPLAY, ADD_ALWAYS_UNLOCKED_DISPLAY, CAPTURE_SECURE_VIDEO_OUTPUT.
- `signature`: CAPTURE_VIDEO_OUTPUT, INJECT_EVENTS.
- `signature|privileged`: ACTIVITY_EMBEDDING.
- `signature|module|recents`: INTERNAL_SYSTEM_WINDOW.
- `internal|role`: ADD_MIRROR_DISPLAY, CREATE_VIRTUAL_DEVICE.

https://android.googlesource.com/platform/frameworks/base/+/refs/heads/android17-release/core/res/AndroidManifest.xml

### 5.3 Who may launch an activity onto a display

**CONFIRMED**, from `ActivityTaskSupervisor.isCallerAllowedToLaunchOnDisplay` (android17-release, around line 1284):
https://android.googlesource.com/platform/frameworks/base/+/refs/heads/android17-release/services/core/java/com/android/server/wm/ActivityTaskSupervisor.java

The checks, in order:

1. The display must exist and not be a rear display. New in Android 16/17: with
   `DesktopExperienceFlags.ENABLE_DISPLAY_CONTENT_MODE_MANAGEMENT`, the display must `canHostTasks()`.
2. A caller holding **INTERNAL_SYSTEM_WINDOW** may launch anywhere.
3. On an **untrusted** display: the target activity must declare `FLAG_ALLOW_EMBEDDED` (`android:allowEmbedded`), *and*
   the caller needs **ACTIVITY_EMBEDDING** or already has a window on that display. The code comments: "their contents
   can be read from Surface by apps that created them".
4. On a public display, the launch is allowed if the user is visible there. On a private display, only the display
   owner or a uid already on it may launch.

**Consequence (CONFIRMED from the code above):** a normal sideloaded app can create PUBLIC + OWN_CONTENT_ONLY
displays and draw them as textures. But it can only put *its own* `allowEmbedded` activities on them; ordinary third-party apps are refused.
To host Chrome, YouTube or any other app you need a **trusted** display (ADD_TRUSTED_DISPLAY) or INTERNAL_SYSTEM_WINDOW, which means shell,
root or system privileges.

### 5.4 What the shell uid holds (adb, Shizuku, self-ADB)

**CONFIRMED**
- `packages/Shell/AndroidManifest.xml` requests **ADD_TRUSTED_DISPLAY** and **ADD_ALWAYS_UNLOCKED_DISPLAY** in
  android13-release, 14, 15, 16, 16-qpr2 and 17-release. It does *not* request them on the stale `main` branch.
- In android17-release the shell also requests INTERNAL_SYSTEM_WINDOW, ACTIVITY_EMBEDDING, CAPTURE_VIDEO_OUTPUT,
  INJECT_EVENTS, ADD_MIRROR_DISPLAY, CREATE_VIRTUAL_DEVICE, NETWORK_SETTINGS and
  CONNECTIVITY_USE_RESTRICTED_NETWORKS. It does **not** request CAPTURE_SECURE_VIDEO_OUTPUT or
  MANAGE_ETHERNET_NETWORKS.
  https://android.googlesource.com/platform/frameworks/base/+/refs/heads/android17-release/packages/Shell/AndroidManifest.xml
- **So DRM and FLAG_SECURE windows render black** on shell-created displays. MiruXR and Pocket XR both document this.
  https://miruxr.com/docs/android-apps/limits/
- **Ways to get the shell identity without a PC:**
  - **Shizuku.** It runs "with root or ADB"; on Android 11+ it starts through Wireless debugging; "the startup steps
    need to be performed again after each reboot".
    https://github.com/RikkaApps/Shizuku · https://shizuku.rikka.app/guide/setup/
  - **The app pairs with its own wireless-debugging port** and runs `app_process` as uid 2000 (libadb-android).
    UxSpace and MiruXR do this. It needs Wi-Fi to enable after a reboot.
    https://github.com/darkclad/uxspace/blob/main/Android/docs/PRIVILEGE.md · https://miruxr.com/docs/android-apps/limits/

### 5.5 How scrcpy 3.x `--new-display` does it

**CONFIRMED** (`server/.../video/NewDisplayCapture.java`, master as of 2026-11-19):

Flags by Android version:
- All versions: `PUBLIC | PRESENTATION | OWN_CONTENT_ONLY | SUPPORTS_TOUCH | ROTATES_WITH_CONTENT`. Optionally
  `DESTROY_CONTENT_ON_REMOVAL` and `SHOULD_SHOW_SYSTEM_DECORATIONS`.
- Android 13+: adds `TRUSTED | OWN_DISPLAY_GROUP | ALWAYS_UNLOCKED | TOUCH_FEEDBACK_DISABLED`.
- Android 14+: adds `OWN_FOCUS | DEVICE_DISPLAY_GROUP`.

How it runs and launches apps:
- It builds a `DisplayManager` from a `FakeContext` whose package is `com.android.shell`, and calls
  `createVirtualDisplay(name, w, h, dpi, surface, flags)`.
- The server runs from `app_process` as shell, started by the client over adb.
- Apps are started with `IActivityManager.startActivityAsUser` and `ActivityOptions.setLaunchDisplayId`.
- It sets the IME policy for the display (`--display-ime-policy`).

https://github.com/Genymobile/scrcpy/blob/master/server/src/main/java/com/genymobile/scrcpy/video/NewDisplayCapture.java ·
https://github.com/Genymobile/scrcpy/blob/master/server/src/main/java/com/genymobile/scrcpy/wrappers/DisplayManager.java ·
https://github.com/Genymobile/scrcpy/blob/master/server/src/main/java/com/genymobile/scrcpy/device/Device.java ·
https://github.com/Genymobile/scrcpy/releases/tag/v3.0

### 5.6 The resulting architecture (what Pocket XR and ShadowScreen build)

**CONFIRMED from their repos:**
- A shell helper creates trusted VirtualDisplays backed by a `SurfaceTexture`, launches apps onto them, and injects
  input by display id.
- The app draws each display as a textured panel in a GLES scene shown full-screen (or in a `Presentation`) on the
  glasses.
- Head pose comes from the glasses' IMU stream.

https://github.com/pocket-xr/pocket-xr/blob/main/docs/SPATIAL.md · https://github.com/li-junlei/ShadowScreen

**INFERRED.** Three practical tiers for the Fold 6 / Tab S10+:
- **(a) No code.** DeX on the glasses, with Anchor (or Spatial Anchor with the Eye) and 21:9 UltraWide. You get one
  wide anchored desktop of DeX windows.
- **(b) Normal app, no shell.** A Presentation with your own content plus `allowEmbedded` activities on your own
  VirtualDisplays. Third-party apps are impossible.
- **(c) Shell via Shizuku or self-ADB.** Full multi-window with third-party apps; DRM content stays black.

### 5.7 Head tracking without the XREAL SDK (One series)

**CONFIRMED (community sources; the protocol is undocumented by XREAL)**

The stream:
- The One, One Pro and 1S expose CDC NCM/ECM USB networking with the glasses at **169.254.2.1**.
  - TCP **52998** streams sensor frames: magic `0x28 0x36`, a big-endian length, about 1 kHz, gyro, accelerometer
    and magnetometer.
  - TCP **52999** takes control commands.
  https://github.com/rohitsangwan01/xreal_one_driver (MIT, `addr = "169.254.2.1:52998"` in `src/lib.rs`) ·
  https://github.com/pocket-xr/pocket-xr/blob/main/docs/SPATIAL.md §1.1
- **one-xr** (MIT) is an Android/Kotlin library: "without needing the Unity-based XREAL SDK". It uses
  `Network.socketFactory` for link-local routing and needs Follow mode with stabilization off.
  https://github.com/Skarian/one-xr

Problems seen on Samsung:
- Pocket XR saw the glasses' interfaces (eth0/eth1) stay down on a Flip 7 with One UI 9 ("Ethernet State:
  disabled"). It turns Ethernet on through a shell helper (`setEthernetEnabled`, needs NETWORK_SETTINGS).
- A VPN can make `bindSocket` fail with EPERM. Its shell helper avoids this because the shell holds
  CONNECTIVITY_USE_RESTRICTED_NETWORKS.
  https://github.com/pocket-xr/pocket-xr/blob/main/docs/SPATIAL.md §1.7–1.8

Anchoring must stay off:
- The glasses' own Anchor mode must be off (Follow + Stabilizer off), or the image is compensated twice. No public
  command turns Anchor on from the host.
  https://github.com/pocket-xr/pocket-xr/blob/main/docs/SPATIAL.md §1.4 · https://github.com/wheaney/breezy-desktop

**UNVERIFIED / relevant to this user:** the phone carries Tailscale (adb runs over it). Expect the VPN to block the
app's own socket to 169.254.2.1, as MiruXR and Pocket XR both report. Plan for a shell-side socket, or add a Tailscale
exclusion for the app.

### 5.8 What changed in Android 15, 16 and 17

**CONFIRMED**
- **Android 16 QPR1 Beta 2** (2025-06-10): a developer preview of desktop sessions on connected displays (Pixel 8/9).
  https://android-developers.googleblog.com/2025/06/developer-preview-enhanced-android-desktop-experiences-connected-displays.html
- **Android 16 QPR3** (2026-03-03): connected displays generally available; phones start a separate desktop session.
  https://android-developers.googleblog.com/2026/03/android-devices-extend-seamlessly-to.html
- **Android 16:** `FLAG_PRESENTATION` may now attach to internal displays.
  https://developer.android.com/reference/android/app/Presentation
- **Android 16 / One UI 8:**
  - XREAL says Android 16 restricts an SDK app launching its Activity on the secondary display.
    https://docs.xreal.com/release-notes/xreal-sdk-3-1-9-preview
  - One UI 8 can default the external display to mirroring.
    https://www.samsung.com/us/support/troubleshoot/TSG10007466/
- **Android 16 → 17:** on screens of sw ≥ 600 dp, apps' orientation and resizability limits (`screenOrientation`,
  `resizeableActivity`, min/max aspect) are ignored. Android 16 has an opt-out; Android 17 (API 37) removes it.
  Games are exempt. https://android-developers.googleblog.com/2026/02/prepare-your-app-for-resizability-and.html
- **Android 16/17 framework:**
  - launch-on-display refuses displays that cannot host tasks (behind the desktop-experience flag; §5.3);
  - the 2026-08 security fix limits Presentation on task-hosting displays (§5.1).

**INFERRED**
- XREAL's Multi-Resume failure on Samsung Android 16 is probably the `canHostTasks()` launch rule meeting One UI 8's
  mirrored or DeX-owned external display. XREAL does not name the mechanism.
- The newer platform rules affect *Presentation-on-DeX* and *launching onto the physical glasses display*. They do
  not affect shell-created trusted VirtualDisplays. Pocket XR reports its Shizuku path working on One UI 9
  (Android 17), SPATIAL.md §5a.

---

## 6. To check on the user's own devices

- One UI version on the Fold 6 and Tab S10+ (8.x is Android 16, 9 is Android 17), and the security patch level (the
  Presentation fix, §5.1).
- `adb shell dumpsys display` with the glasses attached: display flags (TRUSTED, PRESENTATION, DeX hosting) in DeX
  versus Mirrored.
- `adb shell ip addr` and `dumpsys ethernet`: does One UI bring up the glasses' NCM/ECM interface? Does
  169.254.2.1:52998 answer with Tailscale on?
- Whether DeX on these devices can send 32:9 (3840×1080) to the One, or only 21:9.
- A quick test of Pocket XR (Shizuku) or MiruXR (self-ADB) on the Fold 6 before writing new code. Both are recent
  (Nov 2026) and do what this project is aiming for.
