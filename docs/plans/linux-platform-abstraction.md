# Master Plan: Linux Port & Windows/Linux Platform Abstraction

> Read [`docs/plans/README.md`](./README.md) and root [`AGENTS.md`](../../AGENTS.md) before starting work.

## 1. Objective & Design Principles
Refactor `GameScrcpy` so every OS-specific implementation lives under `src/<module>/src/windows/` or `src/<module>/src/linux/` behind clean platform-agnostic C++20 interfaces in `src/<module>/include/gs/<module>/`. Business logic must never care whether it runs on Windows or Linux.

- **Unchanged / Already Cross-Platform (~85% of codebase)**:
  - `android/` (Java server `<320 KB` + Kotlin companion) — 100% OS-agnostic via binary protocol v2 (`protocol/SPEC.md`).
  - `src/base`, `src/protocol`, `src/vision`, `src/tsstrip`, `src/bp`, `src/codedebug`, `src/ext`, `src/ui` (239 QML/SVG files), and most of `src/input`, `src/session`, `src/adb`, `src/script`, `src/record`, `src/app`.
  - All vendored `third_party/` dependencies (`doctest`, `ffmpeg`, `libusb`, `lucide`, `miniz`, `nlohmann-json`, `qrcodegen`, `quickjs-ng`, `qwindowkit`, `sdl3`, `tl-expected`, `typescript`).

## 2. Complete Inventory of Windows-Coupled Files (Audit of v2.3.0)
Out of 1,370 files in `src/`, the following ~72 files directly include Windows/Direct3D/MediaFoundation/WASAPI headers and must be split or abstracted:

| Module | Windows-Coupled Files | Abstraction / Linux Replacement |
| :--- | :--- | :--- |
| `src/platform` (23 `.cpp`) | `Accessibility.cpp`, `AtomicFile.cpp`, `Autostart.cpp`, `CrashHandler.cpp`, `Credentials.cpp`, `Crypto.cpp`, `Cursor.cpp`, `Diagnostics.cpp`, `Foreground.cpp`, `InputCapture.cpp`, `KeyboardLayout.cpp`, `PipeName.cpp`, `RunningMarker.cpp`, `Speech.cpp`, `StreamingPower.cpp`, `TcpStream.cpp`, `TextReader.cpp`, `Thread.cpp`, `Toast.cpp`, `TrayNotice.cpp`, `UdpSocket.cpp`, `Usb.cpp`, `WindowFrame.cpp` | Move all 23 `.cpp` to `src/platform/src/windows/`. Implement Linux equivalents in `src/platform/src/linux/` (POSIX sockets, OpenSSL, XDG dirs, `libsecret`, `libusb`+`libudev`, SDL3/Wayland input, D-Bus notifications/power, clean stubs for optional speech/accessibility). |
| Core leaks (10 files) | `adb/src/ServerLauncher.cpp`, `session/src/AdbServerHost.cpp`, `script/src/ScriptHost.cpp`, `record/src/Pictures.cpp`, `cli/main.cpp`, `cli/DeviceTools.cpp`, `cli/ExtCommands.cpp`, `cli/McpRelay.cpp`, `cli/ScriptProject.cpp`, `cli/ScriptTools.cpp` | Extract Win32 process spawning, console/UTF-8 setup, path lookup, and pipe/signal helpers into `gs::platform` (`Process.h`, `Paths.h`, `Console.h`) so these files become 100% OS-agnostic. |
| `src/exthost` (6 files) | `Channel.h`, `Container.h`, `ImageSection.h`, `InProcess.cpp`, `MediaRing.h`, `TapSection.h` | Split into `src/windows/` vs `src/linux/`: `AF_UNIX` sockets, `memfd_create`/`shm_open` shared memory, `dlopen` (`.so`), and Landlock/`seccomp`/`bwrap` isolation. |
| `src/scripthost` (4 files) | `Pipe.h`, `RemoteLogicHost.cpp`, `Sandbox.h`, `Server.cpp` | Split into `src/windows/` vs `src/linux/`: `AF_UNIX` pipes, POSIX sockets, Linux process sandbox. |
| `src/media` (5 files + HLSL) | `AudioOutput.cpp`, `VideoDecoder.cpp`, `FrameUploader.cpp`, `FrameSnapshot.cpp`, `PlaneReader.h`, `shaders/convert.hlsl` (`fxc`) | Move D3D11VA/WASAPI/HLSL to `src/media/src/windows/`. Implement `src/media/src/linux/`: FFmpeg software decode first → VA-API DMA-BUF (Radeon 610M), audio via SDL3 Audio / PipeWire. Abstract native GPU surface handle. |
| `src/render` (4 files + HLSL) | `GraphicsDevice.cpp`, `VideoRenderNode.h`/`.cpp`, `FilterChain.h`/`.cpp`, `PresentClock.cpp`, `shaders/video.hlsl` (`fxc`) | Move D3D11/DXGI/HLSL to `src/render/src/windows/`. Implement `src/render/src/linux/`: Qt Quick RHI (`QRhi` Vulkan/OpenGL) video node & shaders. |
| `src/app` & `src/ui` (12 files) | `app/AmsiScan.cpp`, `app/CaptureDemo.cpp`, `app/CompanionLan.cpp`, `app/ExtensionLinks.cpp`, `app/GlobalHotkeys.cpp`, `app/GridWindow.cpp`, `app/McpServer.cpp`, `app/MirrorWindow.cpp`, `app/NearbyWindows.cpp`, `app/UiStallProbe.cpp`, `app/WindowShape.cpp`, `ui/controls/BackdropClock.cpp` | Replace direct Win32/WinSock/D3D11/DWM calls with `gs::platform` abstractions or small `windows/` vs `linux/` adapters. |
| `src/capture` (7 files, optional) | `AudioCapture.cpp`, `AudioPairing.cpp`, `CaptureDevices.cpp`, `Encoders.cpp`, `FrameBuilder.cpp`, `MediaFoundation.h`/`.cpp`, `MediaFoundationSource.cpp` | Move to `src/capture/src/windows/`. Add clean Linux stub first, then V4L2 + PipeWire backend in `src/capture/src/linux/`. |
| `src/hardware` (5 files, optional) | `BleLink.cpp`, `HidLink.cpp`, `SerialLink.cpp`, `Win32.cpp`, `WindowsBackend.cpp` | Move to `src/hardware/src/windows/`. Add clean Linux stub first, then `/dev/tty*`, `hidapi-hidraw`, and BlueZ in `src/hardware/src/linux/`. |

---

## 3. Phased Execution Checklist

### Phase 1: Build System & Third-Party Linux Wiring
- [x] Update `CMakeLists.txt` to allow `CMAKE_SYSTEM_NAME STREQUAL "Linux"` alongside `"Windows"`.
- [x] Update `cmake/GsCompilerPolicy.cmake` with GCC/Clang C++20 flags (`-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers`, optional `-Werror`, Linux ASan support) while preserving MSVC rules.
- [x] Update `third_party/CMakeLists.txt`:
  - Wrap Windows `.dll`/`.lib` imported targets (`FFmpeg::*`, `SDL3::SDL3`, `libusb::libusb`) in `if(WIN32)`.
  - Add `elseif(UNIX AND NOT APPLE)` branch resolving `FFmpeg::avcodec`, `FFmpeg::avformat`, `FFmpeg::avutil`, `FFmpeg::swresample`, `FFmpeg::swscale`, `SDL3::SDL3`, and `libusb::libusb` via `PkgConfig` / `find_package`.
  - [x] Make `tools/gen_licenses.py` accept non-MSVC toolchains (make `--msvc-version` optional).
- [x] Add `linux-base`, `linux-core-only`, `linux-debug`, and `linux-release` presets (Ninja) to `CMakePresets.json`.
- [x] **Gate 1a**: `cmake --preset linux-core-only` configures cleanly with zero errors.

### Phase 2: `src/platform/` Split & Core Leak Cleanup (`linux-core-only` Green)
- [x] Move all 23 `.cpp` files in `src/platform/src/` → `src/platform/src/windows/` and update `src/platform/CMakeLists.txt` to branch on `if(WIN32)` / `elseif(UNIX AND NOT APPLE)`.
- [x] Add new cross-platform headers in `src/platform/include/gs/platform/` (`Process.h`, `SignalWaiter.h`) to absorb Win32 leaks from core modules (`adb`, `session`, `script`), with `src/windows/` and `src/linux/` backends.
- [x] Implement Linux backend in `src/platform/src/linux/` for all 25 `gs::platform` headers (`gs_platform` compiles & links with 0 errors and 0 warnings on GCC 16.2.1):
  - Core networking & I/O: `TcpStream`, `UdpSocket`, `AtomicFile`, `RunningMarker`, `PipeName`, `Thread`, `Process`, `SignalWaiter`.
  - Security & USB: `Crypto` (OpenSSL), `Credentials` (user-scoped encrypted store), `Usb` (`libusb`).
  - Diagnostics & desktop helpers: `CrashHandler`, `Diagnostics`, `InputCapture`, `Cursor`, `KeyboardLayout`, `Foreground`, `WindowFrame`, `Autostart`, `StreamingPower`, `Accessibility`, `Toast`, `TrayNotice`, `Speech`, `TextReader`.
- [x] Refactor core leak files in `adb` (`ServerLauncher.cpp`), `session` (`AdbServerHost.cpp`), `script` (`ScriptHost.cpp`, `Engine.cpp`), `vision` (`Simd.cpp`, `CMakeLists.txt`), and `record` (`windows/Pictures.cpp` vs `linux/Pictures.cpp` via FFmpeg/libswscale).
- [x] Refactor remaining 6 CLI files (`src/cli/{main.cpp,DeviceTools.cpp,ExtCommands.cpp,McpRelay.cpp,ScriptProject.cpp,ScriptTools.cpp}`) and `src/cli/CMakeLists.txt`.
- [x] **Gate 2**: `cmake --build --preset linux-core-only` compiles (535/535 targets) and `ctest --preset linux-core-only` passes 100% (184/184, 0 failures, including `gs_platform_tests` 59/59, `gs_media_tests`, `gs_session_tests`, `gs_vision_tests`, `gs_bp_tests`, `gs_script_tests`, `gs_ext_tests`, `gs_scripthost_tests`, `gs_mockhost_tests`, `gs_hardware_tests`, `gs_capture_tests`, `gs_cli`).

### Phase 3: `src/exthost/` & `src/scripthost/` Backend Split
- [x] Move Windows IPC, shared memory, DLL loader, and sandbox files into `src/exthost/src/windows/` and `src/scripthost/src/windows/`.
- [x] Implement `src/exthost/src/linux/` and `src/scripthost/src/linux/` (`AF_UNIX`, `memfd_create`/`shm_open`, `dlopen`, Linux process sandboxing).
- [x] **Gate 3**: `gs_exthost` and `gs_scripthost` unit tests pass under `linux-core-only` (`gs_ext_tests`, `gs_scripthost_tests`, `gs_mockhost_tests` 100% PASSED).

### Phase 4: `src/media/` & `src/render/` GPU & Audio Abstraction
- [x] Design & introduce opaque GPU/frame surface abstraction so cross-module headers never expose `ID3D11Device*` or `ID3D11Texture2D*`.
- [x] Move D3D11VA/WASAPI/HLSL (`fxc`) code and CMake rules into `src/media/src/windows/` and `src/render/src/windows/`.
- [x] Implement `src/media/src/linux/`:
  - Audio output via SDL3 Audio (or PipeWire).
  - Video decode: FFmpeg software decode first (NV12/YUV420P), then FFmpeg VA-API DMA-BUF for AMD Radeon 610M.
- [x] Implement `src/render/src/linux/`: Qt Quick RHI (`QRhi` Vulkan/OpenGL) video render node, filter chain, and present clock.
- [x] **Gate 4**: `build/linux-debug/bin/GameScrcpy --demo-device tests/data/video/emulator_h265.media` launches and renders video smoothly on CachyOS (verified on live Wayland `wayland-0`: Hub, Mirror window decoding H.265 288×640, and Logic/Blueprint workbench open cleanly with 0 QML errors after moving `QQuickWindow::setGraphicsApi(Direct3D11)` behind `GraphicsDevice::configureQtGraphicsApi()` and switching `dataDirectory()` to `gs::platform::appDataDirectory()`).

### Phase 5: `src/app/`, `src/ui/`, `src/capture/`, & `src/hardware/`
- [x] Abstract/split OS-specific helpers in `src/app/` and `src/ui/controls/BackdropClock.cpp` (`windows/` vs `linux/` or `gs::platform`).
- [x] Move `src/capture/` Media Foundation files to `src/capture/src/windows/` and add `src/capture/src/linux/` (stub first, then V4L2 + PipeWire).
- [x] Move `src/hardware/` Win32 files to `src/hardware/src/windows/` and add `src/hardware/src/linux/` (stub first, then `/dev/tty*`, `hidapi-hidraw`, BlueZ).
- [x] Full `linux-debug` build passes (100% targets including all test binaries), `all_qmllint` has 0 warnings, `python3 tools/check_source_rules.py` has 0 violations, and headless offscreen tests pass for `gs_keymap_tests`, `gs_extui_tests`, `gs_app_ui_tests`, `gs_shortcut_tests`, `gs_plain_text_layout_tests`, `gs_stability_tests`, and `gs_mirror_input_tests` (remaining `gs_app_tests` Linux fixes & UI offscreen checks in progress).
- [x] **Gate 5**: Full `linux-debug` build passes, `all_qmllint` has 0 warnings, `python3 tools/check_source_rules.py` passes, and live Android mirroring + keymapping works on Linux/Wayland (verified on live Xiaomi `25099RP08G` / `c570f33`, Android 16 SDK 36: `gs_adb_device_tests` 11/11, `gs_session_device_tests` 15/15, `gs_session_probe` 1920×1280 H.264 live stream over ADB tunnel on Wayland `wayland-0` with 2.0 ms network / 1.9 ms best RTT / 0 packet loss).

### Status Verifikasi Linux
- Full `linux-debug` build: **LULUS** (`cmake --build --preset linux-debug -j4`, 0 error).
- `all_qmllint`: **LULUS** (0 warning, 0 error).
- `python3 tools/check_source_rules.py`: **LULUS** (`0 violation(s)`).
- Android server APK: **LULUS** (`android/server/build/outputs/apk/release/server-release-unsigned.apk` -> `build/linux-debug/bin/gs-server.apk`, 275 KB).
- Suite UI & core headless (`QT_QPA_PLATFORM=offscreen`) yang lulus 100%: `gs_controls_tests` (465/465 pass, 6 skipped), `gs_tour_tests` (56/56 pass), `gs_blueprint_ui_tests` (199/199 pass), `gs_keymap_tests`, `gs_extui_tests`, `gs_app_ui_tests`, `gs_shortcut_tests`, `gs_plain_text_layout_tests`, `gs_stability_tests`, `gs_mirror_input_tests`.
- `gs_app_tests`: **2.093/2.093 test case lulus** (111.120 assertions, 0 failed, 1 skipped; termasuk `AiProvidersTests.cpp` 8/8 & `NativeExtensionTests` restricted sandbox setelah perbaikan per-container Landlock share dir di `src/exthost/src/linux/Container.cpp` & `HostProcess.cpp`).
- Gate 4 (`GameScrcpy --demo-device tests/data/video/emulator_h265.media` di Wayland `wayland-0`): **LULUS** (Hub, Mirror H.265 288×640, dan Logic workbench terbuka tanpa error QML).
- Gate 5 (live Android/Wayland pada Xiaomi `25099RP08G` / `c570f33`, Android 16 SDK 36): **LULUS** (`gs device list` menampilkan `c570f33 device 25099RP08G`, `gs_adb_device_tests` **11/11** [88 assertions], `gs_session_device_tests` **15/15** [127 assertions, termasuk lossless PNG screenshot 3200×2136 & 5× consecutive sessions/launches], dan `gs_session_probe` pada Wayland `wayland-0` streaming 1920×1280 H.264 dengan network 2.0 ms, RTT 1.9 ms best, 0 stalls, 0 packet loss).
