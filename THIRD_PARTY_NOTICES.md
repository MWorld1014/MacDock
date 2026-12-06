# Third-Party Notices & Process Boundary Statement

## 1. MacDock Core Software (`MacDock.exe`, `MacDockIsland.exe`, `MacDock-Setup-*-x64.exe`)
- **Copyright**: (c) 2025-2026 `爱运动的Cc`
- **License**: MIT License (see `LICENSE`)
- **Linkage**: Pure native C++20 linked solely against Microsoft Windows SDK system libraries (`d3d11`, `d2d1`, `dwrite`, `dwmapi`, `dcomp`, `user32`, `shell32`, etc.) and the Microsoft Visual C++ Runtime (`/MT`). Neither `MacDock.exe` nor `MacDockIsland.exe` links statically or dynamically against any GPL or LGPL library.

---

## 2. Standalone Out-of-Process Helper Tools (Mere Aggregation)
For optional wireless screen mirroring convenience, the official installer bundles two unmodified/standalone command-line helper directories under `tools\`. When invoked by the user, MacDock launches these standalone executables strictly as separate operating-system processes (`CreateProcessW`) with standard command-line arguments and communicates over standard OS process/window boundaries:

### A. `tools\AndroidMirror\` (Android Wireless / USB Screen Mirroring)
- **scrcpy** — Apache License 2.0 (`tools\AndroidMirror\LICENSE.txt`)
- **Android Platform Tools (`adb.exe`, `AdbWinApi.dll`, `AdbWinUsbApi.dll`)** — Apache License 2.0
- **SDL3 (`SDL3.dll`)** — zlib License
- **FFmpeg runtime libraries (`avcodec`, `avformat`, `avutil`, `swresample`)** — GNU Lesser General Public License v2.1+ (LGPL-2.1+)
- **libusb (`libusb-1.0.dll`)** — GNU Lesser General Public License v2.1+ (LGPL-2.1+)

### B. `tools\MirrorDock\` (AirPlay / iOS Screen Mirroring Helper)
Full license texts for every component in `tools\MirrorDock\` are distributed alongside the binary in `tools\MirrorDock\licenses\`:
- **UxPlay (`uxplay_gpl-3.0.txt`)** — GNU General Public License v3.0 (standalone executable `mirror_dock.exe`, executed in an isolated process; source availability and GPL-3.0 terms apply solely to that standalone AirPlay receiver program)
- **FFmpeg (`ffmpeg_lgpl-2.1.txt`)** — LGPL-2.1+
- **libplist (`libplist_lgpl-2.1.txt`)** — LGPL-2.1+
- **OpenSSL (`openssl_apache-2.0.txt`)** — Apache License 2.0
- **LLVM libc++ (`llvm_libcxx_apache-2.0-with-llvm-exception.txt`)** — Apache-2.0 WITH LLVM-exception
- **llhttp / winpthreads (`llhttp_mit.txt`, `winpthreads_mit.txt`)** — MIT License
