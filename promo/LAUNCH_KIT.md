# MacDock v3.2.0 全平台开源宣传与发布素材包（爱运动的Cc）

> 官方网站：[https://macdock-win.pages.dev](https://macdock-win.pages.dev)  
> 宣传视频：[MacDock-v3.2-Promo-16x9.mp4](MacDock-v3.2-Promo-16x9.mp4)（横屏 60fps） / [MacDock-v3.2-Shorts-9x16.mp4](MacDock-v3.2-Shorts-9x16.mp4)（竖屏 60fps）  
> 高清展示图：`docs/images/`（8 张 1080p 精选图）  
> 开源协议：MIT License · 开发者与署名：**爱运动的Cc**

---

## 1. GitHub / Gitee Release v3.2.0 发行说明

**Release Title**: `MacDock v3.2.0 — iOS 26 Liquid Glass & Native C++20 Flagship Release`  
**Tag**: `v3.2.0`  
**Attachments**:
- `dist/MacDock-Setup-3.2.0-x64.exe` (`1.85 MB`, SHA-256: `C94EC7717A6328B5D7D6948F4E0947DC6EA8EBCEAB23D3F129A510849991D4C4`)
- `dist/MacDock-v3.2.0-win64-portable.zip` (`738 KB`, SHA-256: `DB4507D271ECD6A6D3FF2B9236644896DEDB1D2FCA595E7ACF1072BF0FC60BD0`)

```markdown
## ✨ MacDock v3.2.0 旗舰升级亮点

纯原生 **C++20 · Win32 · Direct3D 11 · Direct2D 1.1 · Windows.UI.Composition** 构建（静态 CRT `/MT`，零 Electron / 零 WebView / 核心 ~1.5 MB / 静止 0% CPU）。

### 本次核心进化
- **iOS 26 液态玻璃（Liquid Glass）视觉重构**：全面升级折射层次、高光描边与弹簧交互反馈。
- **右上角通知独占接管**：自动拦截 Win11 原生右下角通知，统一从右上角 Dock/菜单栏区域弹出。
- **原色全量后台托盘 + 一键收缩与固定**：完整枚举后台常驻应用并恢复原本清晰色彩，支持收缩折叠与自定义固定到顶部栏。
- **顶部栏弹窗精准定位**：控制中心、电池、托盘面板统一弹出在对应按钮正下方。
- **原生 VSync 高帧率「咻」一下神奇漏斗（Genie Effect）**：重构最小化吸入渲染管线，高刷屏丝滑不掉帧。
- **无边框 3D 透视台前调度（Stage Manager）**：修复多窗口切换 Bug，还原 macOS 左侧悬浮 3D 卡片预览。
- **双形态灵动岛（胶囊 / MacBook 刘海屏）**：修复刘海屏模式右半边裁切问题，支持网易云实时同步歌词。
- **Dock 右侧可编辑与拖拽排序**：支持对右侧下载/托盘/电源等功能区自由拖动重排。

### 📦 下载与校验
- 标准安装版：`MacDock-Setup-3.2.0-x64.exe`（自动升级旧版并保留配置）
  - SHA-256: `C94EC7717A6328B5D7D6948F4E0947DC6EA8EBCEAB23D3F129A510849991D4C4`
- 绿色便携版：`MacDock-v3.2.0-win64-portable.zip`（单文件免安装）
  - SHA-256: `DB4507D271ECD6A6D3FF2B9236644896DEDB1D2FCA595E7ACF1072BF0FC60BD0`
```

---

## 2. 小众软件 Appinn 论坛（`meta.appinn.net` · 发现频道）

- **标题**：`[开源免费 · Windows] MacDock v3.2 — 纯原生 C++20 打造、仅 1.5MB 零占用的 iOS 26 液态玻璃 macOS 桌面套件`
- **标签**：`Windows` `开源软件` `桌面美化` `Dock` `效率工具`
- **正文**：
  > 大家好，我是独立开发者 **爱运动的Cc**。受够了市面上动辄上百 MB 的 Electron 桌面美化工具和改系统底层的风险，我用纯原生 **C++20 + Direct3D 11 + Direct2D 1.1 + Windows.UI.Composition** 从零写了一套 Windows 下的 macOS 桌面体验套件 **MacDock**，现以 MIT 协议完整开源并免费提供安装包与绿色便携版！
  >
  > **核心硬指标：**
  > - 体积仅 **1.48 MB**，静态 CRT 编译，零外部 DLL 依赖
  > - 静止时 **0.0% CPU 占用**，原生支持 **60–240Hz** 物理弹簧动画
  > - 100% 不修改系统底层文件，退出即无损还原 Windows 原貌
  >
  > **v3.2 主要功能：**
  > 1. **iOS 26 液态玻璃 Dock & 控制中心**：高斯鱼眼放大、5 套皮肤、左右模块均可自由拖拽编辑，控制中心直接在顶部按钮正下方弹出；
  > 2. **双形态灵动岛 + 右上角通知接管**：支持胶囊 / MacBook 刘海屏切换、网易云音乐实时逐行同步歌词，拦截 Win11 原生右下角通知；
  > 3. **原色全量后台托盘**：隐藏原生任务栏后依然完整展示后台原色图标，支持一键收缩与自定义固定；
  > 4. **无边框 3D 台前调度 + VSync 神奇漏斗最小化** + **8 款交互桌面小组件**（含桌面直接打字便签、黑胶歌词、番茄钟）+ **拼音首字母秒搜启动台 & Spotlight 计算器**。
  >
  > 🌐 官网（含 60fps 宣传片 & 在线交互预览）：https://macdock-win.pages.dev  
  > 💻 GitHub 开源地址：https://github.com/wanghcongcong-lulu/MacDock  
  > 📦 最新 Release 下载：https://github.com/wanghcongcong-lulu/MacDock/releases/latest

---

## 3. V2EX（`v2ex.com/go/create` · 分享创造）

- **标题**：`用纯原生 C++20 写了一套仅 1.5MB、0% 占用的 Windows macOS 液态玻璃桌面套件 MacDock v3.2（MIT 开源）`
- **正文**：
  > 折腾了不少 Windows 下的 Dock 美化工具，要么是 Electron/WebView 套壳吃内存，要么高刷屏掉帧、托盘图标隐藏后找不到后台程序。索性用 **C++20 + Win32 + Direct3D 11 + Direct2D 1.1 + Windows.UI.Composition** 自己撸了一套原生套件 **MacDock v3.2**，现在以 MIT 协议完整开源，欢迎 V 友体验拍砖。
  >
  > **几个技术与体验上的执念：**
  > - **零依赖轻量化**：`/MT` 静态编译，`MacDock.exe` 核心约 1.5MB，静止完全休眠 0% CPU；
  > - **高刷物理动效**：固定步长弹簧模型，60–240Hz 手感统一，实现了 56+ 层 VSync 神奇漏斗最小化（Genie Effect）与无边框 3D 透视台前调度；
  > - **实用性不妥协**：隐藏原生任务栏后，顶部菜单栏可完整枚举原色后台托盘并支持一键收缩/固定；支持胶囊与刘海屏双形态灵动岛、网易云双引擎实时歌词、右上角通知接管、8 款桌面组件与拼音秒搜启动台；
  > - **无损还原**：可选全局窗口左上角红黄绿按钮，退出时 100% 恢复原窗口样式与任务栏。
  >
  > 在线演示与 60fps 宣传片：https://macdock-win.pages.dev  
  > GitHub 开源仓库：https://github.com/wanghcongcong-lulu/MacDock  
  > 欢迎提 Issue 和 Star！

---

## 4. 少数派 / 知乎 / 酷安 / B站视频简介

- **B站 / 抖音 / 小红书标题**：`不用买 MacBook！我用原生 C++20 给 Windows 写了一套 1.5MB 零占用的 iOS 26 液态玻璃桌面【MacDock v3.2 开源免费】`
- **标签**：`#Windows美化` `#开源软件` `#Mac桌面` `#iOS26液态玻璃` `#独立开发` `#桌面美化` `#C++` `#效率神器`
- **简介**：直接附 `https://macdock-win.pages.dev` + GitHub 仓库地址，搭配 `MacDock-v3.2-Promo-16x9.mp4`（B站/知乎）或 `MacDock-v3.2-Shorts-9x16.mp4`（抖音/小红书/视频号/酷安）。

---

## 5. 海外软件收录站（AlternativeTo / SourceForge / Product Hunt）

- **Name**: `MacDock`
- **Tagline (<= 60 chars)**: `Native C++20 iOS 26 Liquid Glass macOS suite for Windows`
- **Website**: `https://macdock-win.pages.dev`
- **License**: `Open Source (MIT) — Free`
- **Platforms**: `Windows 10`, `Windows 11`
- **Alternatives to**: `MyDockFinder`, `Nexus Dock`, `RocketDock`, `ObjectDock`, `Cairo Desktop`
- **Categories / Tags**: `dock`, `macos-theme`, `desktop-customization`, `dynamic-island`, `stage-manager`, `windows-11`, `cpp20`, `open-source`, `lightweight`
- **Short Description (EN)**:
  > MacDock is a pure native C++20 / Direct3D 11 / Direct2D 1.1 / Windows.UI.Composition desktop suite (~1.5 MB static binary, 0% idle CPU, zero Electron) that brings iOS 26 Liquid Glass aesthetics, a physics-driven fisheye Dock, Dual-Form Dynamic Island (Capsule & MacBook Notch), Borderless 3D Stage Manager, VSync Genie minimize animation, a full-color collapsible & pinnable background tray, 8 interactive desktop widgets, Launchpad, and Spotlight calculator to Windows 10 and Windows 11 — with 100% lossless restoration on exit.
