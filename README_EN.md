<div align="center">

<img src="website/assets/v4-hero-studio.jpg" alt="MacDock v4.0.2 Banner (upstream asset)" width="100%" />

# MacDock v4.0.2-fork — Native C++20 macOS-style Desktop Suite for Windows (Personal Fork)

**Based on the open-source MacDock v4.0.2 by 爱运动的Cc · Pure native C++20 · Unofficial fork · Source only**

[![Repo](https://img.shields.io/badge/Repo-MWorld1014%2FMacDock-0A84FF?style=for-the-badge)](https://github.com/MWorld1014/MacDock)
[![Based on](https://img.shields.io/badge/Based%20on-wanghcongcong--lulu%2FMacDock%20v4.0.2-FF9F0A?style=for-the-badge)](https://github.com/wanghcongcong-lulu/MacDock)
[![License](https://img.shields.io/badge/License-MIT-BF5AF2?style=for-the-badge)](LICENSE)

[⬆️ Upstream project](https://github.com/wanghcongcong-lulu/MacDock) · [🌐 Upstream website](https://macdock-win.pages.dev) · [🧩 Fork changes](changelogs/FORK_CHANGES.md) · [🛠️ Build from source](#-building-from-source) · [简体中文](README.md)

> **This repository is a personal fork — not an official release.**
> It is based on the open-source project [MacDock](https://github.com/wanghcongcong-lulu/MacDock) v4.0.2 by **爱运动的Cc**,
> with no affiliation to the original maintainer. All original code, artwork and attribution belong to **爱运动的Cc**.
> Fork modifications are released under the MIT License, with the original copyright notices preserved.

</div>

---

## ⚠️ Read this first

- **Baseline**: forked from upstream v4.0.2 source (upstream commit `7fd2125`). Upstream v4.0.3 is currently distributed as an installer on the official website only, without matching source, so this repository stays on the 4.0.2 baseline until upstream publishes source. Do not overwrite the binary built from this repo with the official 4.0.3 installer — that would discard the fork's code changes (settings and pinned items are preserved).
- **Scope**: a personal, locally-tested modification set. It does not represent upstream, and **none of these changes have been merged upstream**.
- **Distribution**: this repository publishes **no installers, website or mirror links**. For a stable install, use upstream's official channels; to try this fork, build from source.
- **Feedback**: report fork-specific problems in this repository's Issues; report upstream feature problems to the upstream project.
- **License**: MIT, see [LICENSE](LICENSE).

---

## 🧩 What this fork changes (vs. upstream v4.0.2)

| Area | Summary |
|---|---|
| Show Desktop | Clicking the wallpaper now follows two distinct semantics (Stage Manager on/off); under Stage Manager the left strip creates cards for wallpaper-hidden apps, and clicking a card restores the whole group; a 250 ms foreground-event grace window prevents false restores caused by the minimize cascade |
| Per-monitor brightness | Brightness cache is keyed per monitor (HMONITOR), fixing cross-monitor interference and silently failing external displays; screens without hardware dimming now show an explicit notice |
| Launchpad | The macOS traffic-light buttons can be disabled (`launchpadTrafficLights`, on by default); 9 smart categories, noise filtering, right-click refresh, 48% / 64% / 80% opacity steps |
| Stage Manager | Card stack vertically centered; 220 ms settle debounce for pure-removal reflows, same-app dedup, softer spring — no more whole-stack jitter when background counts change |
| Background app panel | Drag-to-reorder persisted (`trayAppOrder`, pinned group stays on top), click-outside to collapse, two-step close confirmation, panel height raised to 440 DIP |
| Wallpaper & config | Catalina static wallpaper provisioned by default, dynamic solar wallpaper frame engine, config history snapshots with "restore last backup" |
| Desktop widgets | Widgets and organizer boxes persist `anchorX / anchorY / marginX / marginY` |
| Compatibility | Avalonia apps (e.g. v2rayN): closing the main window, thumbnail/stage-card capture |

Detailed entries (behavior, implementation notes, touched files, commit hashes) live in [changelogs/FORK_CHANGES.md](changelogs/FORK_CHANGES.md) (Chinese).

---

## 📦 Download (Windows 10 1903+ / Windows 11 x64)

**Recommended: upstream official installer (does NOT include this fork's changes)**

- 🌐 Upstream website: [https://macdock-win.pages.dev/#download](https://macdock-win.pages.dev/#download)
- 📦 Upstream GitHub Releases: [https://github.com/wanghcongcong-lulu/MacDock/releases](https://github.com/wanghcongcong-lulu/MacDock/releases)
- Version numbers, file sizes and SHA-256 are authoritative on the official pages; this repository neither mirrors nor redistributes them.

**This repository (fork): source only**

No binaries are published here. To use this fork, build it yourself:

```powershell
# Clean Release build (produces dist\MacDock.exe and runs the unit tests)
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Clean
```

---

## ✨ Upstream v4.0.2 baseline features

The following come from upstream v4.0.2 and are inherited here; they are not original to this fork:

- 💎 **Pure Liquid Glass theme (`lume_liquid`) & Apple optical installer**: physical optical refraction rims, transparent floating widgets, user-mode `asInvoker` installer with on-demand elevation and lossless upgrade.
- 📌 **Native drag-to-pin `.lnk` / UWP apps** with real target-path and argument resolution; out-of-tree `compat_rules.json` hot reload for domestic apps.
- 🛡️ **Self-hosted `--watchdog` anti-brick guard & dGPU `D3` sleep protection**: restores the native taskbar and work area within seconds after a crash; zero PCIe wakeups while the discrete GPU sleeps.
- 🏝️ **Top-edge Dynamic Island · live per-process bandwidth ranking · 12 spatial widgets · multi-monitor docks**.
- 🔒 **`/guard:cf` hardening across the suite**: `0` global hotkeys and `0` low-level hooks enabled out of the box.

---

## 🖼️ Showcase (screenshots from the upstream project)

| Liquid Glass Dock & Fisheye Magnification | Full-Color Collapsible Tray & Liquid Glass Control Center |
| :---: | :---: |
| ![Hero Desktop](docs/images/hero-desktop.jpg) | ![Control Center & Tray](docs/images/control-center-tray.jpg) |

| Dual-Form Dynamic Island & Top-Right Notifications | Borderless 3D Stage Manager & Smooth Genie Minimize |
| :---: | :---: |
| ![Dynamic Island](docs/images/dynamic-island-notif.jpg) | ![3D Stage Manager](docs/images/stage-manager-3d.jpg) |

---

## ⌨️ Hotkeys (zero defaults upstream; enable or record your own in Preferences)

| Preset | Action |
|---|---|
| `Alt + Space` | Launchpad (CN/EN, pinyin initials and full pinyin search; right-click locate/uninstall) |
| `Alt + Q` | Spotlight search (Everything full-disk search + calculator) |
| `Double-tap Ctrl` | Quick full-disk search & clipboard history |
| `Ctrl + Alt + ↑` | Mission Control (bird's-eye window overview) |
| `Ctrl + Alt + S` | Toggle 3D Stage Manager |
| `Ctrl + Alt + C` | Liquid Glass Control Center |
| `Ctrl + Alt + N` | Notification Center (top-right) |
| `Ctrl + Alt + T` | Temporarily show/hide the native Windows taskbar |

---

## ⚡ Architecture & source layout

![Native C++20 specs (upstream asset)](docs/images/native-cpp-specs.jpg)

- **Stack**: `C++20` · `Win32` · `Direct3D 11` · `Direct2D 1.1` · `DirectWrite` · `Windows.UI.Composition` · Static CRT (`/MT` + `/guard:cf`)
- **Layout (upstream structure; this fork's changes are concentrated in `src/dock/`, `src/stage/`, `src/shell/`, `src/ui/` and `src/app/`)**:
  - `src/app/` & `src/core/`: config persistence, spring physics, hotkey recorder, SMTC media sessions, lyrics core
  - `src/ui/`: Liquid Glass Dock (primary + secondary), Finder menu bar, Control Center, 3D Stage Manager, Genie minimize, desktop widgets/boxes, Launchpad, Spotlight
  - `src/shell/`: native taskbar management, `--watchdog`, `compat_rules.json` engine, tray bridge, notification center, wallpaper and desktop-click monitoring
  - `tools/DynamicIsland/`: standalone centered Dynamic Island subprocess
  - `installer/`, `website/`: upstream installer and website sources

---

## 🛠️ Building from source

Requirements: Windows 10/11 x64, Visual Studio 2022 (or Build Tools with Desktop C++ & Windows SDK), CMake 3.24+, Ninja.

```powershell
# Clean Release build -> dist\MacDock.exe (unit tests run automatically)
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Clean
```

> `package_release.ps1` is upstream's installer packaging script; this fork does not maintain or verify its output, and publishes no installers.

---

## 📄 License & credits

- Core application under the [MIT License](LICENSE); original copyright **© 2025-2026 爱运动的Cc**.
- Fork modifications **© 2026 MWorld1014**, also released under MIT.
- Bundled helper-tool license boundaries: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- Upstream: [https://github.com/wanghcongcong-lulu/MacDock](https://github.com/wanghcongcong-lulu/MacDock) · [https://macdock-win.pages.dev](https://macdock-win.pages.dev)

If this project makes your Windows desktop nicer, please star the upstream repository — this fork simply stands on upstream's shoulders.