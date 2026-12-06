<div align="center">

<img src="website/assets/v4-hero-studio.jpg" alt="MacDock v4.0.2 Banner" width="100%" />

# MacDock v4.0.2 — Native C++20 Liquid Glass macOS Desktop Suite for Windows

**Zero Electron · Zero WebView · ~4.8 MB Core Static Binary · Ultra-Low Idle Overhead · 60–240 Hz Physical Springs**

[![Version](https://img.shields.io/badge/Release-v4.0.2-0A84FF?style=for-the-badge)](https://github.com/wanghcongcong-lulu/MacDock/releases/latest)
[![Stars](https://img.shields.io/github/stars/wanghcongcong-lulu/MacDock?style=for-the-badge&color=FF9F0A)](https://github.com/wanghcongcong-lulu/MacDock/stargazers)
[![OS](https://img.shields.io/badge/Windows-10%20%2F%2011%20x64-5E5CE6?style=for-the-badge)](https://macdock-win.pages.dev)
[![Size](https://img.shields.io/badge/Core-4.8%20MB-30D158?style=for-the-badge)](#architecture--performance)
[![License](https://img.shields.io/badge/License-MIT-BF5AF2?style=for-the-badge)](LICENSE)

[🌐 Official Website & Promo](https://macdock-win.pages.dev) · [⬇️ GitHub Releases](https://github.com/wanghcongcong-lulu/MacDock/releases/latest) · [📋 v4.0.2 Changelog](changelogs/CHANGELOG-v4.0.2.md) · [简体中文](README.md)

> Created & maintained by **爱运动的Cc**

</div>

---

## ✨ What is MacDock?

Most desktop dock utilities for Windows are bloated Electron/WebView wrappers consuming hundreds of megabytes of RAM, causing micro-stutters in games, or patching risky system files.

**MacDock v4.0.2** is written from the ground up in **pure native C++20** targeting **Win32, Direct3D 11, Direct2D 1.1, DirectWrite, and Windows.UI.Composition** with a static CRT (`/MT` + `/guard:cf`). Its core executable `MacDock.exe` is only **~4.8 MB** with zero external runtime dependencies, adapts natively to **60–240 Hz** displays, protects laptop dGPU `D3` sleep states, includes a self-hosted `--watchdog` anti-brick guard, and restores your Windows desktop **100% cleanly** upon exit.

---

## 🚀 What's New in v4.0.2

- **Pure Liquid Glass Theme (`lume_liquid`) & Minimalist Apple Optical Installer**: Crystal-clear physical optical refraction rims, transparent floating spatial widgets, and a zero-UAC (`asInvoker`) installer with on-demand elevation and lossless settings preservation.
- **Native Drag-to-Pin `.lnk`/UWP Resolution & Hot-Reload `compat_rules.json`**: Drag desktop shortcuts, UWP apps, or executables straight onto the Dock with real-time spring gap animations; automatically resolves underlying target paths & arguments so deleting desktop shortcuts never breaks pinned icons.
- **Self-Hosted `--watchdog` Guard & Laptop dGPU `D3` Sleep Protection**: Instantly restores the native Windows taskbar and work area if the main process ever crashes or is force-terminated (saving `.dmp` + 200-line log snapshots); `CfgMgr32` power-state pre-checks guarantee zero PCIe wakeups while discrete GPUs sleep in `D2/D3`.
- **Dynamic Island · Finder Live Network Monitor · 12 Spatial Widgets · Multi-Monitor Docks**: Synchronized lyrics & audio visualizer, per-process live bandwidth ranking in the top Finder bar, desktop organizer boxes, and secondary-monitor Docks.
- **Full `/guard:cf` Hardening & Zero Default Global Hotkey Conflicts**: Ships with `0` global hotkeys and `0` low-level hooks enabled out of the box; customize or record any shortcut in Preferences.

---

## 📦 Download (Windows 10 1903+ / Windows 11 x64)

| Edition | File | Size | SHA-256 |
|---|---|---|---|
| **Official Windows Installer (Recommended)** | `MacDock-Setup-4.0.2-x64.exe` | `20.16 MB` | `3450DD1418D519EAB4556F941557381731E2C4E8BAD44DEDB5251D3703365760` |
| **Portable ZIP** | `MacDock-v4.0.2-win64-portable.zip` | `19.04 MB` | `A4052FFEF547644548726564DE2AC470EE495AD8F1C186A4C75E6705C521D018` |

- 🌐 **Official Fast Mirror**: [https://macdock-win.pages.dev/#download](https://macdock-win.pages.dev/#download)
- 📦 **GitHub Releases**: [https://github.com/wanghcongcong-lulu/MacDock/releases/tag/v4.0.2](https://github.com/wanghcongcong-lulu/MacDock/releases/tag/v4.0.2)

---

## 🖼️ Showcase

| Liquid Glass Dock & Fisheye Magnification | Full-Color Collapsible Tray & Liquid Glass Control Center |
| :---: | :---: |
| ![Hero Desktop](docs/images/hero-desktop.jpg) | ![Control Center & Tray](docs/images/control-center-tray.jpg) |

| Dual-Form Dynamic Island & Top-Right Notifications | Borderless 3D Stage Manager & Smooth Genie Minimize |
| :---: | :---: |
| ![Dynamic Island](docs/images/dynamic-island-notif.jpg) | ![3D Stage Manager](docs/images/stage-manager-3d.jpg) |

---

## ⚡ Architecture & Performance

![Native C++20 Specs](docs/images/native-cpp-specs.jpg)

- **Stack**: `C++20` · `Win32` · `Direct3D 11` · `Direct2D 1.1` · `DirectWrite` · `Windows.UI.Composition` · Static CRT (`/MT` + `/guard:cf`)
- **Zero external runtime DLLs** — runs immediately on stock Windows 10 (1903+) and Windows 11 x64.

---

## 🛠️ Building from Source

Requirements: Windows 10/11 x64, Visual Studio 2022 (or Build Tools with Desktop C++ & Windows SDK), CMake 3.24+, Ninja.

```powershell
# Clean Release build + full unit test suite -> dist\MacDock.exe
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Clean

# Build official installer + CFG/PE security audit -> dist\
powershell -ExecutionPolicy Bypass -File .\package_release.ps1 -Version 4.0.2 -Clean
```

---

## 📄 License & Third-Party Notices

Core application released under the [MIT License](LICENSE); bundled standalone mirror helper tool licenses are documented in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Copyright © 2026 **爱运动的Cc**.
