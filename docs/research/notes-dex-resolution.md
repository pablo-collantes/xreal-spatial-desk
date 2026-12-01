# DeX and external-display resolution control: research notes

Researched 2026-11-25. The question: XREAL One / One Pro (X1 chip) in "UltraWide" mode breaks Samsung DeX on a
Galaxy Z Fold 6 and a Tab S10+. Can a privileged process (shell uid through Shizuku, or an `app_process`
server like scrcpy's) force DeX or the external display to a given resolution or aspect ratio?

Each claim carries its source. **CONFIRMED** means I read it in a primary source: vendor docs, AOSP source,
or a repository's own code or docs. **UNVERIFIED / INFERRED** means it comes from a search-engine snippet, a
third-party write-up, a decompile of a different firmware, or my own reasoning. Reddit could not be fetched
(it blocks this crawler), so Reddit items are search snippets only.

---

## 0. The short version

1. **In 32:9 mode the glasses advertise a single mode, 3840x1080.** There is no other mode to choose, so
   `set-user-preferred-display-mode` has nothing to pick (§1, §3).
2. **Classic DeX (One UI 7 and earlier) sizes its desktop from a fixed 8-entry table with no 32:9 entry.** On a
   3840x1080 sink that gives 2560x1080 (21:9) in a "Desktop" virtual display. This matches XREAL's statement that
   **21:9 works in DeX "without additional configuration"** (§2).
3. **One UI 8 rebuilt DeX on Android 16 desktop mode, and both target devices received it.** That is the most
   likely place the 32:9 behaviour changed. Not verified (§2).
4. **Two levers are within shell's reach:** `wm size WxH -d <id>` / `wm density N -d <id>` (logical size, Android
   10+), and Samsung's own `cmd desktopmode resolution set W H DPI`. The second is gated behind a debug flag that
   shell may be able to turn on with `persist.log.tag.DMS`. That route is unverified (§3.3).

---

## 1. XREAL One series: UltraWide behaviour

### CONFIRMED
- UltraWide offers **16:18, 21:9 and 32:9**. XREAL: "not all devices or systems support video output in a true
  32:9 signal format."
  https://tutorials.xreal.com/docs/glasses/one-series/osd/ultrawide-mode/
- About 21:9, the same page says: "Offers better device and game compatibility compared to「32:9」. **Samsung
  phones can use this format directly in DeX mode without additional configuration.**" About 32:9: "An earlier
  supported UltraWide specification with higher requirements for device video signal output."
  https://tutorials.xreal.com/docs/glasses/one-series/osd/ultrawide-mode/
- **How to toggle:** double-click X, then Spatial Screen > UltraWide Mode, then pick a size. Laboratory >
  21:9 / 32:9 / 16:18 sets a default, after which the glasses "automatically enter UltraWide Mode each time they
  connect." The host must use the glasses as an *extended* display; a mirrored display keeps the source aspect.
  https://tutorials.xreal.com/docs/glasses/one-series/osd/ultrawide-mode/ ,
  https://tutorials.xreal.com/docs/glasses/one-series/osd/lab
- **XREAL lists DeX as supported.** Its compatibility table marks UltraWide ✅ for "Android (Desktop Mode, e.g.
  DeX)" and for "Android Tablet". It marks ❌ for "Android (No Desktop Mode)" and for iPhone.
  https://tutorials.xreal.com/docs/glasses/one-series/first-use/connect-device/
- I found **no XREAL statement that ultrawide is unsupported on DeX**. The only caveat is the 32:9 signal one above.
- On Steam Deck, XREAL's instructions are to turn off Automatic Resolution and set 3840 × 1080. This confirms 32:9 is
  a 3840x1080 signal.
  https://tutorials.xreal.com/docs/glasses/one-series/troubleshooting/steamdeck-ultrawide/
- **Changing modes changes the EDID and re-plugs the display.** This was measured on an XREAL 1S (same One-series
  X1 platform) under Linux:
  - "the EDID changes with the setting";
  - in Ultrawide mode, "a single mode, `3840x1080`";
  - in 16:9/16:10 mode, six timings (1920x1200 and 1920x1080 at 60/90/120 Hz);
  - "Changing display mode re-plugs the display, not the USB link. The DRM connector went `disconnected` for about
    1.8 s and came back with a different EDID."

  https://github.com/kevindurb/xreal-linux/blob/main/docs/findings.md
- **An XREAL One EDID observed on Linux has only 3840x1080@60** (297 MHz, `3840 4016 4104 4400 / 1080 1084 1089 1125`).
  `xrandr` shows `3840x1080 60.00*+` as the only EDID mode.
  https://github.com/linuxmint/muffin/issues/881
- **Firmware history for UltraWide:**
  - 32:9 existed from early on. The XREAL user guide of 2025-03-03 covers "Ultra-Wide Mode" and says the setting
    was not retained across reconnects.
    https://us.shop.xreal.com/blogs/buying-guide/user-guide_xreal-one-series
  - XREAL said "ultrawide 21:9" arrived in the "wave after wave of firmware updates" of mid-2025 (tweet, about
    2025-09-19). https://x.com/XREAL_Global/status/1969004069298782376
  - v1.9.0 (2026-07-22) added 90 fps input for 21:9.
    https://www.iphoneincanada.ca/2026/07/23/xreal-one-pro-firmware-update-adds-90fps-ultrawide-mode-and-better-controls/ ,
    https://note.com/solo_dev_jp/n/n3cdc319b0577?hl=en
- **The glasses have a host-to-glasses control channel** with RPC names including `NRDpSetInputMode`,
  `NRDpSetCurrentEdid`, `NRDpGetCurrentEdid` and `NRDisplaySetCurrentResolution`. `NRDpSetInputMode = 1` was sent
  from a host and switched a 1S into full SBS.
  https://github.com/kevindurb/xreal-linux/blob/main/docs/findings.md ,
  https://github.com/kevindurb/xreal-linux/blob/main/docs/nebula-rpc-names.txt

### UNVERIFIED / INFERRED
- **One-series 32:9 almost certainly advertises only 3840x1080 (at 60 Hz, maybe 90).** The evidence is the 1S
  single-mode EDID plus the XREAL One `xrandr` output above. I have not seen a decoded One / One Pro 32:9 EDID with
  every block.
- **21:9 is probably 2560x1080.** XREAL does not publish the number. 2560x1080 is the standard 21:9 FHD size, and
  it is an entry in DeX's table (§2).
- **What exactly "breaks" on Fold 6 / Tab S10+ is not documented anywhere I could reach.**
  - A May 2025 report (before 21:9 existed) of S23 Ultra + XREAL One "in widescreen mode" in DeX says it worked.
    https://news.ycombinator.com/item?id=43976786
  - That points at a One UI 8 regression, or a hotplug interaction, rather than a hard incompatibility. This is
    inference.
- **Possible cause: the mid-session hotplug.** Toggling UltraWide is a hotplug of about 1.8 s. Samsung says that
  after One UI 8 the external display must be set to *Extend* for DeX to start; otherwise it mirrors.
  https://www.samsung.com/us/support/troubleshoot/TSG10007466/
  - **Test:** set the default UltraWide mode in Laboratory, then plug in cold. This avoids the mid-session
    re-plug.
- **Search snippets only (Reddit, unread):**
  - "Xreal and dex only go higher than 1080p if you put them in 3d mode (2560x1080)" (r/Xreal, 2024-03, Air
    series). https://www.reddit.com/r/Xreal/comments/1bdg0su/ultrawide_display_nebula_for_windowsdex/
  - This is consistent with DeX choosing 2560x1080 for a 3840x1080 sink (§2).
- Whether `NRDpSetCurrentEdid` / `NRDpSetInputMode` could switch the glasses into 21:9 from the phone is untested.

---

## 2. Samsung DeX: resolution handling

### CONFIRMED (Samsung docs and press)
- **Original DeX developer doc:** "Samsung DeX with SEP v9.0 supports FHD(1920x1080, 16:9), HD+(1600x900, 16:9),
  and WQHD(2560x1440, 16:9)". The DeX density is 160 dpi.
  https://developer.samsung.com/samsung-dex/how-it-works.html
- **There is a DeX "Display resolution" setting:**
  - Before One UI 8: Settings > Samsung DeX > Display resolution, in DeX mode.
  - Good Lock > MultiStar > "I ♡ Samsung DeX" > "High resolutions for external display" unlocks more, including 4K.

  https://www.sammobile.com/news/samsung-dex-enable-4k-resolution-guide/ ,
  https://community.samsung.com/sg/conversations/samsung-dex/samsung-dex-external-display-resolution/r1_20875408
- **One UI 8 (Android 16) rebuilt DeX on Android 16 desktop mode.**
  https://www.androidauthority.com/one-ui-8-classic-dex-3580755/ ,
  https://9to5google.com/2025/07/25/samsung-dex-android-16-desktop-mode-redesign/
  - The resolution setting moved to Settings > Connected devices > Samsung DeX > Connected display > Display
    resolution, which "supports a wider range of resolutions."
    https://www.samsung.com/us/support/answer/ANS10001972/ ,
    https://www.sammobile.com/news/samsung-dex-new-features-one-ui-8-android-16/
  - The display must be set to **Extend** for DeX to start.
    https://www.samsung.com/us/support/troubleshoot/TSG10007466/
- **Both target devices got One UI 8 with the new DeX.**
  - Fold 6: https://www.sammobile.com/news/stable-one-ui-8-update-galaxy-z-flip-6-fold-6-released/
  - Tab S10+: https://www.androidauthority.com/galaxy-tab-s10-plus-one-ui-8-update-3601973/
- **DeX for PC was dropped from One UI 7.**
  https://www.samsung.com/latin_en/support/apps-services/changes-to-the-way-you-connect-samsung-galaxy-mobile-devices-to-pcs/
- **DeX picks its own mode and sometimes picks badly.** With "High resolution for external display" on, a Tab S9
  and an S24 Ultra negotiated 4096x2160 at 24 fps instead of 3840x2160@60.
  https://community.samsung.com/in/conversations/Tablets/DEX-negotiating-beyond-4k-4096x2160-with-rather-than-standard/r2_17403123
- **On a 5120x2160 (21:9) monitor:**
  - By default DeX ran at 2560x1080, filling 21:9.
  - With high-res on, it switched to 3840x2160 16:9 "and that is why we have black bars on both sides" (2023).

  https://nasilemaktech.com/samsung-dex-ultrawide-monitor-screen/

### CONFIRMED from a decompile (Samsung `services.jar`, Android 15 / One UI 7 era; not One UI 8)
Source: https://github.com/488315/samsung_framework (decompiled sources; last pushed 2024-12, commit "bump to android 15").
- **The resolution table** is `MultiResolutionManager.RESOLUTION_TABLE`, in this order:

  | Name  | Size      |
  |-------|-----------|
  | UHD   | 3840x2160 |
  | UWQHD | 3440x1440 |
  | WQXGA | 2560x1600 |
  | WQHD  | 2560x1440 |
  | UWFHD | 2560x1080 |
  | WUXGA | 1920x1200 |
  | FHD   | 1920x1080 |
  | HD    | 1600x900  |

  **There is no 32:9 entry.**
  https://github.com/488315/samsung_framework/blob/main/services/sources/com/android/server/desktopmode/MultiResolutionManager.java#L522
- **How the size is chosen.** `calculateMaxSupportedResolution()` returns the first table entry with
  `realSize.x >= w && realSize.y >= h`. For 3840x1080 that is **UWFHD 2560x1080**. The user setting
  (`resolution_user_setting`) is used only if it fits.
  https://github.com/488315/samsung_framework/blob/main/services/sources/com/android/server/desktopmode/MultiResolutionManager.java#L666
- **Where DeX renders.** Classic DeX draws into a **VirtualDisplay named "Desktop"** of the chosen size, not the
  physical display's native size.
  https://github.com/488315/samsung_framework/blob/main/services/sources/com/android/server/wm/DexController.java#L582
- **Samsung has a shell interface** (service name `desktopmode`):
  - `settings get|put|delete|clear|list`
  - `resolution set WIDTH HEIGHT DENSITY`
  - `resolution supportAll [on|off]`
  - `on|off|toggle`

  https://github.com/488315/samsung_framework/blob/main/services/sources/com/android/server/desktopmode/Shell.java
- **That interface is gated:**
  - `onShellCommand` returns early unless `DesktopModeFeature.DEBUG`, then requires uid 2000 (shell) or 0.
    https://github.com/488315/samsung_framework/blob/main/services/sources/com/android/server/desktopmode/DesktopModeService.java#L1758
  - `DEBUG = Debug.semIsProductDev() || Build.IS_DEBUGGABLE || Log.isLoggable("DMS", 3)`.
    https://github.com/488315/samsung_framework/blob/main/framework/sources/com/samsung/android/desktopmode/DesktopModeFeature.java#L45
- **DeX settings live in a content provider:** `content://com.sec.android.desktopmode.uiservice.SettingsProvider/settings`,
  call methods `getSettings` / `setSettings` with Bundle keys `key` / `val` / `def`. Keys seen include
  `resolution_user_setting`, `resolution_max` and `dual_mode_screen_zoom`. The provider's permission is unknown.
  https://github.com/488315/samsung_framework/blob/main/services/sources/com/android/server/desktopmode/DesktopModeSettings.java

### UNVERIFIED / INFERRED
- **This logic predicts what reporters described.** On a 3840x1080 sink, classic DeX shows a 2560x1080 desktop
  (21:9, pillarboxed in the 32:9 frame) unless something forces the virtual display wider.
  - The r/SamsungDex snippet (OG Fold, One UI 4.1.1): "DeX didn't do it's last resolution step which is 'change
    display signal to 21:9' … Since Desktop Hub couldn't do it's 'resolution override' option I used adb over WiFi
    `wm size 3840x1080 -d 3`."
    https://www.reddit.com/r/SamsungDex/comments/zbgemf/look_at_this_329_dex/ (snippet only)
- **Whether One UI 8 DeX still uses this code is unknown.** It may still use `MultiResolutionManager`, the
  "Desktop" virtual display and the `desktopmode` shell. If it now drives the physical display directly through
  Android 16 desktop mode, the "2560x1080 inside a 3840x1080 sink" path may be what fails.
- Good Lock MultiStar's high-resolution option most likely maps to `resolution supportAll` (`resolution_max` = `ADB`
  appears in the same method). Not confirmed.

---

## 3. Android shell commands and APIs

### 3.1 Summary table (AOSP; "shell OK" means the `shell` uid, which is what ADB, Shizuku-on-ADB and scrcpy's `app_process` server run as)

| Command / API | Introduced | Permission | Shell OK? | Can exceed advertised (EDID) modes? |
|---|---|---|---|---|
| `cmd display set-user-preferred-display-mode W H HZ [ID]` | Android 13 | none checked in the handler | yes | **No.** Matched against `mSupportedModes`; otherwise ignored |
| `cmd display clear-/get-user-preferred-display-mode [ID]` | Android 13 | none checked in the handler | yes | n/a |
| `IDisplayManager.setUserPreferredDisplayMode(id, Mode)` / `DisplayManager.setGlobalUserPreferredDisplayMode` / `Display.setUserPreferredDisplayMode` (@TestApi, @hide) | Android 13 | `MODIFY_USER_PREFERRED_DISPLAY_MODE` (signature); held by Shell | yes | **No** |
| `cmd display get-displays --type external` | Android 15 (bare `get-displays` in 13) | none | yes | n/a |
| `cmd display enable-display / disable-display ID` | Android 15 | none | yes | n/a |
| `wm size WxH -d ID`, `wm density N -d ID` | `-d` since Android 10 | `WRITE_SECURE_SETTINGS` (Shell has it) | yes | Not a mode change. Changes the **logical** size; SurfaceFlinger scales it into the active mode |
| `WindowManager.LayoutParams.preferredDisplayModeId` (public) | API 23 | none | any app | **No**; OEMs often ignore it on external displays |

### 3.2 CONFIRMED (AOSP source)
- **Shell command syntax and handler.** "Sets the user preferred display mode which has fields WIDTH, HEIGHT and
  REFRESH-RATE. If DISPLAY_ID is passed, the mode change is applied to display with id = DISPLAY_ID, else mode change
  is applied globally." The handler calls `mService.setUserPreferredDisplayModeInternal(...)` directly.
  https://android.googlesource.com/platform/frameworks/base/+/refs/tags/android-16.0.0_r1/services/core/java/com/android/server/display/DisplayManagerShellCommand.java#151
  , #396
- **Version history:**
  - Absent in `android-12.1.0_r1`; present from `android-13.0.0_r1`.
  - `enable-display` and `--type` arrive in `android-15.0.0_r1`.

  Checked by fetching each tag's `DisplayManagerShellCommand.java`.
- **The Binder path enforces the permission.** It is `@EnforcePermission(MODIFY_USER_PREFERRED_DISPLAY_MODE)`.
  https://android.googlesource.com/platform/frameworks/base/+/refs/tags/android-16.0.0_r1/services/core/java/com/android/server/display/DisplayManagerService.java#5316
- **Who holds that permission.** It is `protectionLevel="signature"`, @hide, @TestApi.
  https://android.googlesource.com/platform/frameworks/base/+/refs/tags/android-16.0.0_r1/core/res/AndroidManifest.xml#6675
  - **Shell holds it** (Android 13 and 16 manifests).
    https://android.googlesource.com/platform/frameworks/base/+/refs/tags/android-16.0.0_r1/packages/Shell/AndroidManifest.xml#548
- **A preferred mode cannot exceed the sink's advertised modes.** In `LocalDisplayAdapter.setUserPreferredDisplayModeLocked`:
  - `findMode(w,h,hz)` searches only `mSupportedModes`, the modes SurfaceFlinger / HWC report from the sink.
  - `findUserPreferredModeIdLocked` returns `INVALID_MODE_ID` when nothing matches, and the system falls back to
    its default mode.

  https://android.googlesource.com/platform/frameworks/base/+/refs/tags/android-16.0.0_r1/services/core/java/com/android/server/display/LocalDisplayAdapter.java#1106
  , #1419
- **Android 15 adds OEM caps on external modes.** `config_externalDisplayPeakWidth/Height/RefreshRate`: "prevent
  the framework from using higher resolution, even if display modes with higher resolutions are available." The caps
  are enforced as a `PRIORITY_LIMIT_MODE` vote in `DisplayModeDirector`.
  https://android.googlesource.com/platform/frameworks/base/+/refs/tags/android-16.0.0_r1/core/res/res/values/config.xml#5712
  , https://android.googlesource.com/platform/frameworks/base/+/refs/heads/main/services/core/java/com/android/server/display/mode/DisplayModeDirector.java
  - AOSP Settings' external-display resolution page filters by the same caps and applies the result through
    `setUserPreferredDisplayMode`.
    https://android.googlesource.com/platform/packages/apps/Settings/+/refs/heads/main/src/com/android/settings/connecteddevice/display/ResolutionPreferenceFragment.java
- **`wm size` behaviour.**
  - `setForcedDisplaySize` is `@EnforcePermission(WRITE_SECURE_SETTINGS)`.
    https://android.googlesource.com/platform/frameworks/base/+/refs/tags/android-16.0.0_r1/services/core/java/com/android/server/wm/WindowManagerService.java#6030
  - `-d DISPLAY_ID` exists from Android 10; it is absent from Android 9's help.
    https://android.googlesource.com/platform/frameworks/base/+/refs/tags/android-16.0.0_r1/services/core/java/com/android/server/wm/WindowManagerShellCommand.java#1564
  - Shell has `WRITE_SECURE_SETTINGS`.
    https://android.googlesource.com/platform/frameworks/base/+/refs/tags/android-16.0.0_r1/packages/Shell/AndroidManifest.xml#150
- **A forced logical size is scaled into the physical mode with the aspect ratio kept** (letterbox or pillarbox).
  So `wm size 1920x1080` on a 3840x1080 mode gives a centred 16:9 picture, and `wm size 3840x1080` on a 2560x1080
  virtual display fills 32:9.
  https://android.googlesource.com/platform/frameworks/base/+/refs/tags/android-16.0.0_r1/services/core/java/com/android/server/display/LogicalDisplay.java#776
- **Shell can set log-tag properties on user builds.** AOSP sepolicy grants `set_prop(shell, log_tag_prop)`
  unconditionally, and `persist.log.tag` is `log_tag_prop`. liblog consults `persist.log.tag.<tag>` for `isLoggable`.
  https://android.googlesource.com/platform/system/sepolicy/+/refs/heads/main/private/shell.te ,
  https://android.googlesource.com/platform/system/sepolicy/+/refs/heads/main/private/property_contexts ,
  https://android.googlesource.com/platform/system/logging/+/refs/heads/main/liblog/properties.cpp
- **Shell is what these privileged tools run as.**
  - scrcpy's server is started as `adb shell CLASSPATH=… app_process /…`, and "Capturing the screen requires some
    privileges, which are granted to `shell`."
    https://github.com/Genymobile/scrcpy/blob/master/doc/develop.md
  - Shizuku runs its server "with root or ADB", and its permissions are those of the Shell package.
    https://github.com/RikkaApps/Shizuku

### 3.3 UNVERIFIED / INFERRED
- **Samsung may ignore preferred-mode requests**, as other OEMs do. Display Extend issue #4: on a Z Flip5, applying
  a resolution "doesn't change anything."
  https://github.com/jqssun/android-display-extend/issues/4
  - DroidDeck's PR notes that OxygenOS's SurfaceFlinger only applied mode requests to the built-in panel, and that
    HyperOS logged `Invalid displayId: 2, only 0 and 1 are supported`.
    https://github.com/Droid-Deck/DroidDeck/pull/1464
- **Possible Samsung debug-shell unlock** (built from the decompile above plus AOSP sepolicy; untested, and Samsung
  sepolicy or One UI 8 may differ). `DEBUG` is `static final`, so a reboot is needed:
  ```
  adb shell setprop persist.log.tag.DMS D      # makes Log.isLoggable("DMS", DEBUG) true
  adb reboot
  adb shell cmd desktopmode help
  adb shell cmd desktopmode resolution supportAll on
  adb shell cmd desktopmode resolution set 3840 1080 160
  adb shell cmd desktopmode settings list
  ```
- **The DeX settings provider through `content call`.** `--extra` exists since Android 11. Whether shell may call
  this provider is unknown:
  ```
  adb shell content call --uri content://com.sec.android.desktopmode.uiservice.SettingsProvider/settings --method getSettings
  adb shell content call --uri content://com.sec.android.desktopmode.uiservice.SettingsProvider/settings \
      --method setSettings --extra key:s:resolution_user_setting --extra val:s:UWFHD
  ```
- `dumpsys desktopmode` dumps DeX state, including `mDesktopDisplayId` (third-party notes, unverified).
  https://github.com/XYR05/linux-dex/blob/main/docs/SAMSUNG_DEX_INTERNALS.md

---

## 4. Existing apps and tools

### CONFIRMED (their own code or docs)
- **SecondScreen (farmerbb)**
  - Uses `wm size … -d <externalId>`, `wm density … -d` and `wm overscan … -d` only when *Taskbar's* desktop mode
    is active; otherwise it targets display 0. It has no DeX-specific path.
  - Last push 2024-09.

  https://github.com/farmerbb/SecondScreen (`app/src/main/java/com/farmerbb/secondscreen/util/U.java`)
- **Display Extend (jqssun)**
  - Runs over Shizuku. Calls `IWindowManager.setForcedDisplaySize` and `setForcedDisplayDensityForUser` per
    display, and `IDisplayManager.setUserPreferredDisplayMode(displayId, Display.Mode(w,h,hz))` for modes.
  - Open issues: no effect on a Samsung Flip5 (#4), and `NoSuchMethodError` from a 2- vs 3-argument binder
    signature on OnePlus 15 / Android 16 (#11).

  https://github.com/jqssun/android-display-extend ,
  https://github.com/jqssun/android-display-extend/blob/main/app/src/main/java/io/github/jqssun/displayextend/job/ApplyDisplayMode.java
- **MoniTune (goodeesh)**
  - Uses Shizuku once to `pm grant … WRITE_SECURE_SETTINGS`, then sets resolution, UI scale and an "ultrawide"
    preset itself. Android 10+.
  - Targeted at Xiaomi mirroring; it does not mention DeX.

  https://github.com/goodeesh/monitune
- **A Shizuku + Termux DeX recipe:** `sh ./rish -c 'wm size 1280x1024 -d 2'` on an S23. It notes "Galaxy Fold users
  … may require adjustment to `-d 3` or `-d 4`" (2023-12).
  https://ikwbb.github.io/en/coding/dex-customize-resolution/
- **Good Lock MultiStar > "I ♡ Samsung DeX" > "High resolutions for external display"** is Samsung's own unlock.
  https://www.sammobile.com/news/samsung-dex-enable-4k-resolution-guide/

### UNVERIFIED
- "Desktop Hub for Samsung DeX" (`com.touchtechnologies.dexprofile`) has a "resolution override" that needs USB
  debugging. One report says it failed on an OG Fold.
  https://apkcombo.com/desktop-hub-for-samsung-dex/com.touchtechnologies.dexprofile/ , Reddit snippet above.
- Taskbar (farmerbb) only provides the AOSP desktop mode, not DeX. I did not check it further.

---

## 5. What to test on the Fold 6 / Tab S10+ (in order)

1. **See what the sink offers in 32:9.** Note the display ids, `mSupportedModes`, the active mode and any
   "Desktop" virtual display:
   ```
   adb shell dumpsys display | grep -iE "mDisplayId|uniqueId|mSupportedModes|mActiveMode|Desktop|3840|2560"
   adb shell cmd display get-displays --type external
   adb shell dumpsys desktopmode
   ```
2. **Check 21:9 first.** XREAL documents it as working in DeX. If 21:9 works and 32:9 does not, DeX's table (no
   32:9 entry) is the likely culprit.
3. **Force a 32:9 logical size on the DeX display** (the id from step 1; on a Fold it is likely not 1):
   ```
   adb shell wm size 3840x1080 -d <id>
   adb shell wm density 160 -d <id>
   # undo: adb shell wm size reset -d <id> ; adb shell wm density reset -d <id>
   ```
4. **Pin the physical mode.** This is only useful if more than one mode is offered, such as 60 vs 90 Hz:
   ```
   adb shell cmd display set-user-preferred-display-mode 3840 1080 60 <physicalId>
   adb shell cmd display get-user-preferred-display-mode <physicalId>
   adb shell cmd display clear-user-preferred-display-mode <physicalId>
   ```
5. **Try the Samsung debug shell (§3.3) if `wm size` is overridden by DeX:**
   ```
   adb shell setprop persist.log.tag.DMS D   # then reboot
   adb shell cmd desktopmode resolution set 3840 1080 160
   ```
6. **Avoid the mid-session re-plug.** Set the glasses' Laboratory default to 32:9 and plug in cold, with
   Connected display set to Extend.
