# Implementation Plans (`docs/plans/`)

This directory holds active architecture and implementation plans for **Aorus22/GameScrcpy** (fork of `NuoRan/GameScrcpy` v2.3.0, Apache-2.0). Any coding agent or contributor picking up work in a fresh session should read this file and the relevant plan before editing code.

## Repository Context
- **Fork (`origin`)**: `https://github.com/Aorus22/GameScrcpy`
- **Upstream (`upstream`)**: `https://github.com/NuoRan/GameScrcpy` (base tag: `v2.3.0`, commit `42ae7c9`)
- **Primary Objective**: Port GameScrcpy to Linux by cleanly separating OS-specific code into `windows/` and `linux/` directories behind platform-agnostic C++20 interfaces, keeping all business logic OS-agnostic while preserving Windows build compatibility.

## Verified Local Development Environment (CachyOS Linux)
All required toolchains and system libraries are already installed on the host machine:
- **OS / GPU**: CachyOS Linux (`x86_64`), AMD Radeon 610M (VA-API + Vulkan/OpenGL)
- **Toolchain**: `cmake`, `ninja`, `g++`, `clang++`, `pkg-config`, `adb`, `python3`
- **Qt**: `Qt 6.12.1` (`/usr/lib`) — exact match with upstream `CMakeLists.txt`
- **System `pkg-config` libraries verified**:
  - FFmpeg: `libavcodec` 63.24.100, `libavformat` 63.16.100, `libavutil` 61.19.100, `libswresample` 7.6.100
  - Input / USB / HID: `sdl3` 3.4.22, `libusb-1.0` 1.0.30, `libudev` 262, `hidapi-hidraw` 0.15.0
  - Security / Desktop / IPC: `openssl` 4.1.1, `libsecret-1` 0.21.8.2, `dbus-1` 1.16.4
  - Audio / Display / GPU: `libpipewire-0.3` 1.6.12, `wayland-client` 1.26.0, `vulkan` 1.4.363, `libva` 1.24.0, `libva-drm` 1.24.0

## Strict Rules for Agents
1. **Read `AGENTS.md` first**: Keep `tools/check_source_rules.py` (`gs_source_rules`) and `all_qmllint` passing. Do not introduce `sleep`-based synchronization or break protocol golden vectors (`protocol/vectors/`).
2. **Uniform OS Split**: Every module touching OS APIs must follow:
   ```text
   src/<module>/
     include/gs/<module>/   # Platform-agnostic public headers (zero Win32/POSIX/D3D11/Wayland headers)
     src/                   # Shared cross-platform business logic
     src/windows/           # Windows-only implementation (WIN32)
     src/linux/             # Linux-only implementation (UNIX AND NOT APPLE)
   ```
3. **Never Break Windows**: Move existing Windows `.cpp` files intact into `src/windows/` instead of deleting them; gate OS sources cleanly in `CMakeLists.txt`.
4. **Zero OS Leaks in Business Logic**: Never add `#ifdef _WIN32` / `#include <windows.h>` or Linux syscalls directly inside business logic (`adb`, `session`, `input` engine, `script`, `bp`, `vision`, `record`, `cli`, `app`, `ui`). Put OS primitives in `gs::platform` or module backend interfaces.
5. **Update Progress**: Check off `- [x]` items in the active plan as each phase/gate passes. Do not commit or push unless explicitly requested by the user.

## Active Plans
- [`linux-platform-abstraction.md`](./linux-platform-abstraction.md) — Master 5-phase plan, complete Win32 coupling inventory (~72 files), and verification gates.
