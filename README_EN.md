<div align="center">

<img src="docs/images/og-cover.jpg" alt="MacDock v3.2 Banner" width="100%" />

# MacDock v3.2 — Native C++20 iOS 26 Liquid Glass macOS Suite for Windows

**Zero Electron · Zero WebView · ~1.5 MB Static Binary · 0.0% Idle CPU · 60–240 Hz Physical Springs**

[![Version](https://img.shields.io/badge/Release-v3.2.0-0A84FF?style=for-the-badge)](https://github.com/wanghcongcong-lulu/MacDock/releases/latest)
[![Stars](https://img.shields.io/github/stars/wanghcongcong-lulu/MacDock?style=for-the-badge&color=FF9F0A)](https://github.com/wanghcongcong-lulu/MacDock/stargazers)
[![OS](https://img.shields.io/badge/Windows-10%20%2F%2011%20x64-5E5CE6?style=for-the-badge)](https://macdock-win.pages.dev)
[![Size](https://img.shields.io/badge/Core-1.48%20MB-30D158?style=for-the-badge)](#architecture--performance)
[![Idle CPU](https://img.shields.io/badge/Idle%20CPU-0.0%25-30D158?style=for-the-badge)](#architecture--performance)
[![License](https://img.shields.io/badge/License-MIT-BF5AF2?style=for-the-badge)](LICENSE)

[🌐 Official Website & Live Web Demo](https://macdock-win.pages.dev) · [⬇️ GitHub Releases](https://github.com/wanghcongcong-lulu/MacDock/releases/latest) · [中文说明](README.md)

> Created & maintained by **爱运动的Cc**

</div>

---

## ✨ What is MacDock?

Most desktop dock utilities for Windows are bloated Electron/WebView wrappers consuming hundreds of megabytes of RAM, causing micro-stutters in games, or patching risky system files.

**MacDock** is written from the ground up in **pure native C++20** directly targeting **Win32, Direct3D 11, Direct2D 1.1, and Windows.UI.Composition** with a static CRT (`/MT`). It delivers a complete **macOS + iOS 26 Liquid Glass** experience on Windows 10/11 in a **~1.5 MB zero-dependency executable** that sleeps at **0.0% CPU** when idle and restores your Windows desktop **100% cleanly** upon exit.

---

## 🖼️ Showcase

| Liquid Glass Dock & Fisheye Magnification | Full-Color Collapsible Tray & Liquid Glass Control Center |
| :---: | :---: |
| ![Hero Desktop](docs/images/hero-desktop.jpg) | ![Control Center & Tray](docs/images/control-center-tray.jpg) |

| Dual-Form Dynamic Island & Top-Right Notifications | Borderless 3D Stage Manager & Smooth Genie Minimize |
| :---: | :---: |
| ![Dynamic Island](docs/images/dynamic-island-notif.jpg) | ![3D Stage Manager](docs/images/stage-manager-3d.jpg) |

| Native VSync Genie Funnel Effect | Editable Right-Side Dock & 8 Interactive Widgets |
| :---: | :---: |
| ![Genie Effect](docs/images/genie-minimize.jpg) | ![Widgets & Dock Editing](docs/images/widgets-dock-edit.jpg) |

---

## 🚀 Key Highlights (v3.2.0)

- **iOS 26 Liquid Glass Aesthetic**: Real-time refractive frosted glass, optical specular rims, and spring-damped interactions across Dock, Menu Bar, Control Center, Notifications, and Widgets.
- **Full-Color Background Tray with Collapse & Pinning**: Enumerates all background tray apps even when the Windows taskbar is hidden, renders crisp full-color icons, and lets you collapse overflow apps or pin favorites directly to the top bar.
- **Dual-Form Dynamic Island (Capsule / MacBook Notch) + Top-Right Notifications**: Switch seamlessly between floating capsule and top-anchored MacBook notch with live audio spectrum and synced lyrics; intercepts native Windows bottom-right toasts and routes clean glass notifications to the top-right corner.
- **Borderless 3D Stage Manager & VSync Genie Minimize**: Floating 3D-tilted live window cards on the left edge with app badges, plus a silky-smooth multi-strip Genie funnel minimize effect straight into the Dock.
- **Fully Editable Dock & 5 Premium Themes**: Drag-to-reorder both app icons and right-side utility modules, puff-of-smoke removal, Gaussian fisheye zoom, built-in music capsule with synced lyrics, and crisp macOS squircle icon replacement.
- **8 Interactive Desktop Widgets**: Analog Clock, Weather, Calendar, System Monitor, **Click-to-Type Sticky Note**, Battery Health, Spinning Vinyl Lyrics, and Pomodoro Timer.
- **GPU-Cached Launchpad & Spotlight Calculator**: Instant app search (including Pinyin initials), right-click open location/uninstall, and `Alt + Q` Spotlight launcher with live math evaluation.
- **Optional macOS Window Traffic Lights**: Adds top-left red/yellow/green window controls with 100% lossless restoration when toggled off or exited.

---

## 📦 Download

| Edition | File | Size | SHA-256 |
|---|---|---|---|
| **Windows Installer (Recommended)** | `MacDock-Setup-3.2.0-x64.exe` | `1.85 MB` | `C94EC7717A6328B5D7D6948F4E0947DC6EA8EBCEAB23D3F129A510849991D4C4` |
| **Portable ZIP** | `MacDock-v3.2.0-win64-portable.zip` | `738 KB` | `DB4507D271ECD6A6D3FF2B9236644896DEDB1D2FCA595E7ACF1072BF0FC60BD0` |

Direct fast mirror: **[https://macdock-win.pages.dev/#download](https://macdock-win.pages.dev/#download)**

---

## ⚡ Architecture & Performance

![Native C++20 Specs](docs/images/native-cpp-specs.jpg)

- **Stack**: `C++20` · `Win32` · `Direct3D 11` · `Direct2D 1.1` · `DirectWrite` · `Windows.UI.Composition` · Static CRT (`/MT`)
- **Zero external runtime DLLs** — runs immediately on stock Windows 10 (1903+) and Windows 11 x64.

---

## 🛠️ Building from Source

Requirements: Windows 10/11 x64, Visual Studio 2022 (or Build Tools with Desktop C++ & Windows SDK), CMake 3.24+, Ninja.

```powershell
# Clean Release build -> dist\MacDock.exe
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Clean

# Build installer & portable archive -> dist\
powershell -ExecutionPolicy Bypass -File .\package_release.ps1 -Version 3.2.0 -Clean
```

---

## 📄 License

Released under the [MIT License](LICENSE). Copyright © 2026 **爱运动的Cc**.
