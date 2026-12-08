<div align="center">

<img src="website/assets/v4-hero-studio.jpg" alt="MacDock v4.0.2 封面（上游素材）" width="100%" />

# MacDock v4.0.2-fork — Windows 原生 macOS 风格桌面套件（个人修改版）

**基于 爱运动的Cc 的开源项目 MacDock v4.0.2 · 纯原生 C++20 · 非官方分支 · 仅提供源码**

[![Repo](https://img.shields.io/badge/Repo-MWorld1014%2FMacDock-0A84FF?style=for-the-badge)](https://github.com/MWorld1014/MacDock)
[![Based on](https://img.shields.io/badge/Based%20on-wanghcongcong--lulu%2FMacDock%20v4.0.2-FF9F0A?style=for-the-badge)](https://github.com/wanghcongcong-lulu/MacDock)
[![License](https://img.shields.io/badge/License-MIT-BF5AF2?style=for-the-badge)](LICENSE)

[⬆️ 上游项目](https://github.com/wanghcongcong-lulu/MacDock) · [🌐 上游官网](https://macdock-win.pages.dev) · [🧩 本 fork 改动明细](changelogs/FORK_CHANGES.md) · [🛠️ 从源码编译](#-从源码编译) · [English](README_EN.md)

> **本仓库是个人修改版（fork），不是官方版本。**
> 它基于 **爱运动的Cc** 的开源项目 [MacDock](https://github.com/wanghcongcong-lulu/MacDock) v4.0.2 修改而来，
> 与原项目维护者没有隶属关系；原项目的代码、界面素材与署名归 **爱运动的Cc** 所有。
> 本仓库的修改按 MIT 协议发布，并完整保留原版权声明。

</div>

---

## ⚠️ 关于本仓库（先读）

- **基线**：以上游 v4.0.2 源码（上游提交 `7fd2125`）为起点。
- **定位**：个人在本机自用的修改与验证记录，不代表上游立场；以下改动**均未合并回上游**。
- **发布**：本仓库**不发布安装包，也没有官网或网盘镜像**。需要稳定安装版请走上游官方渠道；想用本修改版请按下方步骤从源码编译。
- **反馈**：由本仓库修改引起的问题请提到本仓库 Issues。
- **许可**：MIT，见 [LICENSE](LICENSE)。

---

## 🧩 本 fork 改了什么（相对上游 v4.0.2）

| 模块 | 改动摘要 |
|---|---|
| 显示桌面 | 点按墙纸区分「台前调度 / 非台前」两套语义；台前调度下左侧条会为被墙纸藏掉的应用建卡、点卡整组恢复；隐藏后 250ms 忽略最小化级联的前台事件，避免刚收起就误还原 |
| 多显示器亮度 | 亮度缓存按显示器（HMONITOR）独立，修复双屏亮度串扰与外接屏静默失效；不支持硬件调光的屏幕明确提示 |
| 启动台 | 窗口左上角 macOS 红绿灯可关闭（`launchpadTrafficLights`，默认开启）；9 类智能分类、噪声项过滤、右键刷新、透明度 48% / 64% / 80% 档 |
| 台前调度 | 卡片组整屏垂直居中；纯删除重排加 220ms 沉降防抖 + 同 app 去重 + 更柔弹簧，消除后台数量增减时的整组抖动 |
| 后台应用面板 | 拖拽排序并持久化（`trayAppOrder`，固定组置顶）、点面板外自动收起、关闭按钮二次确认、面板加高到 440 DIP |
| 壁纸与配置 | 默认卡特琳娜静态壁纸（缺失自动补齐）、动态太阳壁纸选帧引擎、配置历史快照与「恢复上次备份」 |
| 桌面组件 | 桌面小组件与收纳筐支持 `anchorX / anchorY / marginX / marginY` 锚点持久化 |
| 兼容性 | 适配 Avalonia 应用（如 v2rayN）：关闭主窗口、缩略图与舞台卡片捕获 |

完整条目（行为细节、实现要点、涉及文件、提交号）见 [changelogs/FORK_CHANGES.md](changelogs/FORK_CHANGES.md)。

---

## 📦 获取与安装（Windows 10 1903+ / Windows 11 x64）

**推荐：上游官方安装包（请注意，它不包含本 fork 的修改）**

- 🌐 上游官网与高速直连：[https://macdock-win.pages.dev/#download](https://macdock-win.pages.dev/#download)
- 📦 上游 GitHub Releases：[https://github.com/wanghcongcong-lulu/MacDock/releases](https://github.com/wanghcongcong-lulu/MacDock/releases)
- 具体版本号、文件大小与 SHA-256 以上游官方页面为准（本仓库不复制、不代发）。

**本仓库（修改版）：只提供源码**

本仓库未发布任何二进制文件。使用本修改版请自行编译：

```powershell
# 清理并编译 Release（生成 dist\MacDock.exe，并运行单元测试）
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Clean
```

---

## ✨ 上游 v4.0.2 基线特性

以下能力来自上游 v4.0.2，本仓库只是继承并在此基础上修改，不是本仓库的原创发布内容：

- 💎 **纯液态玻璃主题（`lume_liquid`）与 Apple 光学安装向导**：物理光学折射玻璃边框、桌面小组件透明悬浮模式；安装器默认用户态 `asInvoker` 免 UAC 弹窗（按需提权），覆盖升级保留个人配置。
- 📌 **原生拖拽直固 `.lnk` / UWP 应用**：拖入程序坞实时固定，自动解析底层真实程序路径与启动参数；国产软件兼容规则通过外置 `compat_rules.json` 热加载。
- 🛡️ **自宿主 `--watchdog` 防砖守护与独显 `D3` 休眠保护**：主进程异常退出时秒级还原原生任务栏与工作区；双显卡笔记本 `D2/D3` 休眠态零 PCIe 唤醒。
- 🏝️ **贴顶灵动岛 · Finder 实时流量排行 · 12 款空间小组件 · 多屏独立程序坞**：音乐频谱与桌面逐字歌词、微信免打扰过滤、顶栏进程流量排行、桌面分区收纳筐。
- 🔒 **全系 `/guard:cf` 安全加固**：`MacDock.exe`、`MacDockIsland.exe` 与安装器全系启用 Control Flow Guard；开箱默认 `0` 全局热键与 `0` 底层钩子占用。

---

## 🖼️ 界面一览（以下截图来自上游项目）

| iOS 26 液态玻璃程序坞与鱼眼放大 | 全彩后台托盘收纳与液态玻璃控制中心 |
| :---: | :---: |
| ![Hero Desktop](docs/images/hero-desktop.jpg) | ![Control Center & Tray](docs/images/control-center-tray.jpg) |

| 双形态灵动岛与右上角通知接管 | 无边框 3D 台前调度与丝滑神奇漏斗 |
| :---: | :---: |
| ![Dynamic Island](docs/images/dynamic-island-notif.jpg) | ![3D Stage Manager](docs/images/stage-manager-3d.jpg) |

---

## ⌨️ 效率快捷键（上游默认零占用，可在偏好设置一键开启或自由录制）

| 预设组合键 | 功能 |
|---|---|
| `Alt + Space` | 打开丝滑启动台（中英文 / 拼音首字母与全拼搜索、右键定位/卸载） |
| `Alt + Q` | 打开 Spotlight 聚焦搜索（集成 Everything 极速全盘秒搜与实时计算器） |
| `双击 Ctrl` | 呼出快捷全盘搜索与剪贴板历史面板 |
| `Ctrl + Alt + ↑` | 打开调度中心（Mission Control 多窗口鸟瞰） |
| `Ctrl + Alt + S` | 开关 3D 台前调度（Stage Manager 多屏隔离工作组） |
| `Ctrl + Alt + C` | 打开液态玻璃控制中心 |
| `Ctrl + Alt + N` | 打开右上角通知中心 |
| `Ctrl + Alt + T` | 临时显示 / 隐藏 Windows 原生任务栏 |

---

## ⚡ 原生架构与目录结构

![原生 C++20 性能指标（上游素材）](docs/images/native-cpp-specs.jpg)

- **技术栈**：C++20 · Win32 API · Direct3D 11 · Direct2D 1.1 · DirectWrite · Windows.UI.Composition · Static CRT (`/MT` + `/guard:cf`)
- **目录结构（上游结构；本 fork 的改动集中在 `src/dock/`、`src/stage/`、`src/shell/`、`src/ui/` 与 `src/app/`）**：
  - `src/app/` & `src/core/`：配置持久化、弹簧物理引擎、热键录制、SMTC 媒体会话与双引擎歌词核心
  - `src/ui/`：液态玻璃 Dock（主屏+副屏）、顶部 Finder 菜单栏、控制中心、3D 台前调度、Genie 神奇漏斗、桌面小组件、桌面收纳筐、启动台与聚焦搜索
  - `src/shell/`：原生任务栏管理、自宿主 `--watchdog` 防砖守护、外置 `compat_rules.json` 兼容引擎、全量托盘桥接、通知中心接管、壁纸与桌面点击监控
  - `tools/DynamicIsland/`：独立居中灵动岛常驻子进程源码
  - `installer/`：Apple 光学液态玻璃单文件安装/卸载程序源码
  - `website/`：上游官网与在线交互演示舞台源码

---

## 🛠️ 从源码编译

### 环境要求
- Windows 10 / 11 (x64)
- Visual Studio 2022（或 Build Tools，含「使用 C++ 的桌面开发」与 Windows 10/11 SDK）
- CMake 3.24+ & Ninja

### 一键编译
```powershell
# 清理并编译 Release 版本（生成 dist\MacDock.exe 并自动运行全套单元测试）
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Clean
```

> `package_release.ps1` 是上游的安装包打包脚本，本 fork 未维护、也未验证其产出；本仓库不发布安装包。

---

## 📄 开源协议与致谢

- 核心程序基于 [MIT License](LICENSE) 开源；原版权声明：**Copyright © 2025-2026 爱运动的Cc**。
- 本仓库的修改部分：**Copyright © 2026 MWorld1014**，同样按 MIT 协议提供。
- 随包附带的独立子进程投屏辅助工具许可边界详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
- 上游项目：[https://github.com/wanghcongcong-lulu/MacDock](https://github.com/wanghcongcong-lulu/MacDock) · 上游官网：[https://macdock-win.pages.dev](https://macdock-win.pages.dev)

如果这个项目让你的 Windows 桌面更顺手，欢迎去上游仓库点亮 **⭐ Star**；本仓库只是站在上游肩膀上的个人修改版。