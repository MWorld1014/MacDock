# MacDock fork 改动明细

本文件记录本仓库（[MWorld1014/MacDock](https://github.com/MWorld1014/MacDock)）相对上游的修改，供查阅与回溯。README 只保留摘要，细节以本文件为准。

## 基线

- 上游项目：[wanghcongcong-lulu/MacDock](https://github.com/wanghcongcong-lulu/MacDock)，基线为 **v4.0.2 源码**（上游提交 `7fd2125`）。
- 上游 v4.0.3 目前仅在官网以安装包形式发布，尚未放出对应源码；本仓库因此仍以 4.0.2 为基线。
- 上游历史按版本压平（squash）。后续跟进新版本时，以新版本为新基线重新打这些补丁，而不是直接 merge 旧提交。
- 以下改动**均未合并回上游**，提交号为本仓库历史，日期为 2026-12-07 ~ 2026-12-08。

---

## 1. 显示桌面（点按墙纸）

提交：`a934055`（入口与监控）、`73bf063`（两模式语义）、`095e88f`（台前调度左栏建卡）

- **触发方式**：系统级 Raw Input 鼠标监控（`RIDEV_INPUTSINK`），不安装底层鼠标钩子；鼠标抬起后约 40ms 判定，350ms 去抖。未处于显示桌面时，只有点在桌面空白墙纸才触发；已处于显示桌面时，点桌面任意位置都按当前模式处理。
- **非台前调度模式**：点墙纸藏掉当前所有可见普通窗口；隐藏期间出现新的前台窗口时，立即还原最后隐藏的那一批旧窗口，并把新窗口保持在最前；再次点墙纸重新整体隐藏。
- **台前调度模式**：墙纸点击只开关「当前可见的那一批窗口」——有可见窗口就藏起这一批，桌面已无可见窗口才还原最后隐藏批次；已经藏下的旧批次不会因为出现新窗口而回显，仍由台前调度自己的卡片管理。
- **左侧条建卡**：台前调度下，被墙纸藏掉的应用在调度逻辑里仍算活动组，原本不会出现在左侧条。新增独立集合 `m_desktopHiddenKeys`（不混入 `m_minimizedByUs`，避免 `ApplyStageVisibility` 把活动应用立刻恢复）；`RebuildCards` 为该应用全部窗口已最小化的键补卡，点卡或从 Dock 点回时退卡，还原最后批次或关闭台前调度时整体清空。
- **异步最小化时序**：`ShowWindowAsync(SW_MINIMIZE)` 是异步的，藏窗当帧窗口尚未 `IsIconic`，会让「全部最小化」判定漏卡。隐藏时记录 120ms 补建截止时间，由 `StageManager::Step` 保持帧循环并在到点后补建一次，保证卡片必然出现。
- **前台交还**：还原后把前台交回「藏这批时最近的前台窗口」或调用方指定的新窗口；隐藏后 250ms 内忽略最小化级联产生的前台事件，避免刚收起就误判为「有新窗口」而还原。
- **其它入口**：屏幕热角可配置动作（启动台 / 调度中心 / 显示桌面）；设置页新增「点按墙纸显示桌面」开关，默认开启；调度中心不提供显示桌面入口（按 macOS 语义走墙纸点击）。
- **涉及文件**：`src/shell/DesktopClickMonitor.{h,cpp}`、`src/dock/DockWindow.{h,cpp}`、`src/stage/StageManager.{h,cpp}`、`src/shell/HotkeyManager.{h,cpp}`、`src/ui/SettingsWindow.{h,cpp}`、`src/ui/MissionControlWindow.cpp`。

## 2. 多显示器亮度

提交：`29530be`

- 亮度缓存原为全局单值，双屏时一块屏的探测/调节会覆盖另一块，外接屏读不到或调错屏。改为按 `HMONITOR` 分别存储缓存与待设队列，调节一块屏不再影响另一块。
- 不支持 DDC/CI 与 WMI 硬件亮度的显示器，控制中心明确提示「不支持硬件亮度调节」，不再静默隐藏滑块。
- **涉及文件**：`src/shell/SystemControl.{h,cpp}`、`src/ui/ControlCenterWindow.cpp`。

## 3. 启动台

提交：`83d7360`、`0150c66`

- 窗口模式下左上角 macOS 红绿灯按钮可关闭：新增配置项 `launchpadTrafficLights`（默认开启），关闭后按钮不绘制、点击热区一并失效；设置页「启动台与快捷键」增加对应开关。
- 应用智能分类扩充到 9 类胶囊，过滤噪声项；右键菜单新增「刷新启动台」手动重扫。
- 透明度新增 48% / 64% / 80% 档。
- `LayoutTests` 增补启动台分类相关断言。
- **涉及文件**：`src/app/Config.{h,cpp}`、`src/ui/LaunchpadLogic.h`、`src/ui/LaunchpadWindow.{h,cpp}`、`src/ui/SettingsWindow.cpp`、`tests/LayoutTests.cpp`。

## 4. 台前调度

提交：`0150c66`（另见第 1 节的左栏建卡）

- 卡片组整屏垂直居中。
- 纯删除重排（集合变少且无新增键）增加 220ms 沉降防抖，等集合稳定后一次性重排；新增卡片仍立即应用。
- 同 `appKey` 去重，重排弹簧调柔，消除后台应用数量增减时整组卡片上下抖动。
- **涉及文件**：`src/stage/StageManager.{h,cpp}`。

## 5. 后台应用面板

提交：`0150c66`、`ed606a7`、`659321c`

- 支持拖拽排序并持久化（配置项 `trayAppOrder`，固定组始终置顶）。
- 点击面板外自动收起；右键菜单弹出期间面板不自动收起。
- 关闭按钮：悬停才显示，首次点击变红待确认，再次点击才关闭，点其他位置取消。
- 新打开且未进入自定义顺序的应用排在固定组之后、自由区最前；磁贴裁为活动监视器 / 液态控制中心 / 系统设置，移除底部提示。
- 面板高度 358 → 440 DIP，应用列表多显示两行，磁贴与底部按钮随之下移。
- **涉及文件**：`src/app/Config.{h,cpp}`、`src/dock/DockTrayPopupWindow.{h,cpp}`、`src/dock/DockWindow.cpp`、`src/ui/NotificationLayout.h`。

## 6. 壁纸、配置备份与首次启动

提交：`a934055`、`0150c66`

- 默认壁纸固定为卡特琳娜静态壁纸（`%APPDATA%/MacDock/wallpapers/catalina_static.jpg`）；`build.ps1` 打包壁纸资源，缺失时 `EnsureDefaultWallpaper` 自动补齐。
- 新增动态太阳壁纸选帧引擎 `src/shell/SolarWallpaper.h`：按 NOAA 太阳高度角计算，纯函数、可单元测试。
- 「恢复默认」前先把当前配置快照到 `config-history`；设置页新增「恢复上次备份」按钮。
- **涉及文件**：`build.ps1`、`src/app/Config.{h,cpp}`、`src/shell/WallpaperManager.{h,cpp}`、`src/shell/SolarWallpaper.h`、`src/ui/SettingsWindow.{h,cpp}`、`wallpapers/catalina_static.jpg`、`tests/LayoutTests.cpp`。

## 7. 桌面组件与收纳筐

提交：`ed606a7`、`659321c`

- 桌面小组件支持 `anchorX / anchorY / marginX / marginY` 持久化。
- 桌面收纳筐支持同样的锚点与边距持久化，多显示器/分辨率变化后可恢复到指定位置。
- **涉及文件**：`src/app/Config.{h,cpp}`、`src/ui/DesktopWidgetsWindow.{h,cpp}`、`src/ui/DesktopBoxesWindow.{h,cpp}`、`src/dock/DockWindow.cpp`。

## 8. 兼容性

提交：`0150c66`

- 适配 Avalonia 应用（如 v2rayN）：关闭主窗口的行为、缩略图与舞台卡片捕获。
- **涉及文件**：`src/shell/Launcher.cpp`、`src/ui/GenieMinimizeOverlay.cpp`。

## 9. 设置分类重排与 Dock / 菜单栏入口精简

提交：`a597fda`

- **设置分类 10 → 16**：通用外观、程序坞、菜单栏、通知、行为模式、灵动岛、AI 与邮箱、游戏模式、启动台、搜索与快捷键、手机屏幕镜像、桌面与小组件、壁纸中心、版本更新与日志、赞助打赏支持、问题反馈与建议。侧栏按「核心界面 / 日常功能 / 扩展工具 / 支持与关于」四组留 10px 呼吸间距，并用发丝线分隔。
- **归类调整**：原「停靠位置与自动隐藏」「尺寸与光学缩放」并入程序坞；「自定义游戏模式名单」并入游戏模式；「辅助功能」更名「AI 与邮箱」；「控制中心」更名「搜索与快捷键」；「桌面小组件」更名「桌面与小组件」。
- **编号统一**：新增 `src/ui/SettingsTabs.h`，设置搜索目录（26 条）、`macdock://updates` / `macdock://bugs` / `macdock://settings`、菜单与 Dock 模块的跳转全部改用枚举，不再使用魔法数字。
- **自定义图标**：从应用右键移到设置 →「程序坞显示模块」顶部，只控制可开关的 Dock 模块（启动台 / 下载 / 托盘 / 电源 / 废纸篓 / iPhone 镜像），支持恢复默认；音乐与时钟为程序化绘制，不支持自定义图片。
- **Dock 右键精简**：应用菜单只保留窗口列表、多实例、打开/新建、还原、最小化、最大化、关闭与固定开关，移除强制退出、打开所在位置、隐藏运行中、卸载、偏好设置等入口；模块菜单移除向左/向右移动、更改自定义图标、隐藏系统托盘；顶部 MacDock 菜单移除关于、反馈、检查更新、赞助与关闭 Finder 菜单栏。
- **程序坞顺序**：启动台固定跟在第一个固定应用之后，访达/资源管理器在最左；拖拽插入位置按「固定区 + 穿插的启动台」计算。
- **涉及文件**：`src/ui/SettingsTabs.h`、`src/ui/SettingsWindow.{h,cpp}`、`src/dock/DockWindow.{h,cpp}`、`src/dock/DockLayout.{h,cpp}`、`src/ui/MenuBarWindow.cpp`、`tests/LayoutTests.cpp`、`README.md`、`README_EN.md`、`changelogs/FORK_CHANGES.md`。

## 10. 补记：台前调度左栏建卡

提交：`095e88f`（本提交补记）

- 该提交实现「显示桌面」在台前调度模式下，为被墙纸藏掉的应用在左侧调度条补卡片；功能细节与两种模式的语义见第 1 节「左侧条建卡」。提交当时未单独更新本文件，本条为事后补记，便于按提交号回溯。
- **涉及文件**：`src/dock/DockWindow.cpp`、`src/stage/StageManager.{h,cpp}`。

---

## 10. 开始菜单「MacDock 偏好设置」快捷方式

提交：本提交

- **目的**：顶部菜单栏与底部程序坞都隐藏时，偏好设置仍有一个不依赖 MacDock 界面的系统级入口；开始菜单能搜到，启动台扫描开始菜单 .lnk 后也会自动出现。
- **快捷方式**：默认在 `%APPDATA%\Microsoft\Windows\Start Menu\Programs` 创建 `MacDock 偏好设置.lnk`，目标为当前 `MacDock.exe`，参数 `--settings`，图标取主程序。每次启动自动创建/修正，便携版移动目录后也能自愈；只覆盖「参数为 --settings 且描述或目标程序名匹配」的本程序快捷方式，不覆盖用户自建的同名项。
- **运行中再次点击**：`main.cpp` 的单实例分支不再静默退出，而是找到 `MacDockRenderWindow` 并发送注册消息 `MacDockOpenSettingsMessage`，主实例收到后直接打开偏好设置。
- **未运行时点击**：带 `--settings` 正常启动，通过环境变量 `MACDOCK_OPEN_SETTINGS` 在启动完成后自动打开偏好设置。
- **关闭方式**：设置页「启动台」新增「在开始菜单创建『MacDock 偏好设置』快捷方式」开关（默认开启）；关闭即删除本程序创建的那一个。安装器卸载清理同步删除。
- **涉及文件**：`src/main.cpp`、`src/dock/DockWindow.{h,cpp}`、`src/shell/StartMenuShortcut.{h,cpp}`、`src/app/Config.{h,cpp}`、`src/ui/SettingsWindow.cpp`、`installer/setup_main.cpp`、`tests/LayoutTests.cpp`。

---

## 11. 后台应用分组、托盘磁贴与顶部菜单精简

提交：本提交

- **托盘磁贴**：「液态控制中心」改为「偏好设置」，点击直接打开 MacDock 偏好设置；新增 `onOpenPreferences` 回调，原控制中心入口不再占用该磁贴。
- **后台应用分组**：`Config` 新增 `traySystemApps`（按 pinKey 存储）。归入「系统应用」的应用不再进入顶部菜单栏，且归组时自动取消固定；未归组的应用行为不变。
- **抽屉两组**：全部后台应用按「我的应用 / 系统应用」分段显示，系统组默认收起、点标题展开；归组后可在两组标题之间拖拽，拖到标题上松手即可换组。
- **卡片操作**：移除卡片上的 × 退出按钮；鼠标悬停卡片时，图钉右侧出现「⋯」分组按钮，点击弹出「移到系统应用分组 / 移回我的应用 / 退出应用」三项（不随悬停自动弹出），菜单锚定在「⋯」右边缘正上方；右键仍保留应用原生托盘菜单。
- **设置管理**：设置 → 菜单栏的「后台应用分组」改为 macOS 观感的左右穿梭列表——一块内嵌圆角容器中间一条发丝分隔线，左栏「我的应用」、右栏「系统应用」，两栏标题右侧显示各自数量；每行带应用真实彩色图标（端侧缓存的 `colorIcon`，按 22dip 高质量降采样），按系统/非系统分区后各自按名称排序；列表固定六行高、每列滚轮独立滚动并有列内滚动条，应用再多也不会把设置页拉长。悬停整行浮起、右端出现 ‹/› 圆形箭头提示「点击换组」，点击任一应用即移到另一组；容器下方只保留一句说明。
- **顶部菜单**：Logo 菜单把「偏好设置 / iPhone 屏幕镜像」移到第二组并移除「超清壁纸中心」快捷入口；应用菜单移除「MacDock 偏好设置」；窗口菜单移除「关闭当前窗口」（应用菜单与 Alt+F4 仍可关闭）。
- **涉及文件**：`src/app/Config.{h,cpp}`、`src/dock/DockTrayPopupWindow.{h,cpp}`、`src/dock/DockWindow.{h,cpp}`、`src/ui/MenuBarWindow.{h,cpp}`、`src/ui/SettingsWindow.{h,cpp}`。

## 12. 运行中应用图标：信任 exe 自身图标资源

提交：本提交

- **问题**：程序坞里运行中且未固定的应用（如 Magpie）显示系统默认「应用」图标，而启动台同一应用图标正常。原因是 `ExtractForWindow` 的白纸启发式会过滤「彩色占比 < 2.5% 且近白占比 > 72%」的图标：Magpie 白底黑色喜鹊图标实测近白 77.3%、彩色 0%，被误判为空白图丢弃；Magpie 是 Wails/WebView 窗口（`GCLP_HICON` 为空，且代码不跨进程发 `WM_GETICON`），窗口类图标也取不到，最终回退到 `SIID_APPLICATION`。
- **修复**：`ExtractForWindow` 在走 shell 启发式之前，先用 `ExtractViaPrivateExe` 从 exe 的 PE 资源直提图标；该来源是文件本体，直提成功即采用（只排除与系统默认应用图标相同的图），不再受白纸启发式影响。`ExtractCore` 及其它路径保持不变。
- **影响面**：只改变运行中未固定应用的图标选择；固定项、启动台与图标缓存逻辑不受影响。
- **涉及文件**：`src/shell/IconExtractor.cpp`。
- **验证**：`build.ps1` Release 编译通过，LayoutTests 全部通过；Magpie.exe 的 PE 图标直提（96px）确认能取到正确图标。界面显示需重启 MacDock 后在真机确认。

## 13. v2rayN 托盘/Dock 唤醒适配（Avalonia 窗口状态机）

提交：本提交

- **问题**：v2rayN 从托盘关闭后，经顶部菜单栏/系统托盘/Dock 唤醒时，Stage B2 会用跨进程 ShowWindow(SW_SHOW/SW_RESTORE) 强行显示隐藏主窗。v2rayN（Avalonia）内部仍认为窗口已关闭，导致关闭按钮随后失效；再次最小化/恢复后 ANGLE 渲染表面失效，客户区变透明（只剩标题栏），只能重启进程。
- **修复**：v2rayn.exe 不再走 Stage B2 强显；窗口处于 iconic/隐藏态时统一交给应用自身单实例入口（再次运行 exe）恢复（真机实测同 PID、无新进程、画面正常）。Stage C 放开 v2rayN 的存活进程重启限制，唤醒轮询要求窗口非最小化；Dock 恢复路径对 iconic v2rayN 同样改走原生再启动。
- **影响面**：仅 v2rayn.exe / pin=v2rayn 的唤醒路径；其它应用与普通窗口恢复不变。
- **涉及文件**：src/shell/TrayWakeLogic.h、src/shell/TrayBridge.{h,cpp}、src/dock/DockWindow.cpp、tests/LayoutTests.cpp。
- **验证**：已复现「关闭 -> 外部 ShowWindow -> 关闭失效 -> 最小化/恢复后客户区透明」；再次运行 exe 可同 PID 恢复。Release 编译通过，LayoutTests 全部通过；菜单栏/托盘/Dock 三条入口需真机点验。

## 14. 豆包（Doubao/Doubao.exe）托盘/Dock 唤醒适配（Chromium/Electron 窗口状态机）

提交：本提交

- **问题**：豆包（Doubao.exe，窗口类 `Chrome_WidgetWin_1`）从托盘/Dock 唤醒时，Stage B2 用跨进程 ShowWindow 强行显示隐藏主窗口，破坏了 Electron/Chromium 内部窗口状态，导致窗口能显示但网页内容已死：无法输入、无法最大化，只能重启进程。实测日志反复出现 `TrayBridge::ActivateOrLaunchBackgroundApp [StageB2 DirectMainWake]: 打开豆包窗口`，对应窗口 hwnd 正是被最小化到屏幕外的那一个。
- **修复**：把 doubao.exe / pin=doubao 纳入原生单实例唤醒白名单（与 v2rayN/飞书同一判定）：不再 Stage B2 强显示，窗口 iconic 时交给应用自身单实例入口（再次运行 exe）恢复。Dock 恢复路径沿用已有的原生再启动唤醒。
- **影响面**：仅 doubao.exe / pin=doubao 的唤醒路径；其它应用不变。
- **涉及文件**：src/shell/TrayWakeLogic.h、src/dock/DockWindow.cpp、tests/LayoutTests.cpp。
- **验证**：Release 编译通过，LayoutTests 全部通过；真机需重启豆包后从顶部菜单/Dock 唤醒，验证内容可输入、可最大化。

## 15. OneNote / Tailscale 顶部菜单栏托盘唤醒

提交：本提交

- **问题**：OneNote（Microsoft OneNote 托盘助手 `ONENOTEM.EXE`，主程序 `ONENOTE.EXE`）与 Tailscale（Go walk 托盘程序 `tailscale-ipn.exe`）从 MacDock 顶部菜单栏点击时打不开。两者都是托盘程序、没有可见主窗口；顶部菜单栏左键走 `ActivateOrLaunchBackgroundApp`（找主窗口激活），找不到窗口就重拉 exe，仍无界面；右键走「触发原生托盘菜单」也取不到它们的托盘回调窗口（日志 `target=0x0`）。
- **修复**：① 托盘协议表 `FindTrayRightClickTarget` 补上 Go walk 框架的 `WalkNotifyIconSink` 窗口类，回调消息取 lxn/walk 的 `notifyIconMessageID = WM_USER+3 (0x0403)`（首个图标 uID=0），且**只送一条** `WM_CONTEXTMENU` 事件（lParam 低字=0x7B、高字=图标 id，wParam=屏幕坐标）触发原生托盘菜单——绝不能先送 `RBUTTONDOWN/UP`，否则会置 `disableShowContextMenu` 把菜单挡住；② 顶部菜单栏左键对「无可见主窗口」的托盘应用，优先触发原生托盘菜单，失败才回退常规激活；③ OneNote 托盘回调消息无法安全逆向，改为直接启动同目录主程序 `ONENOTE.EXE`，即「点击 OneNote 托盘图标打开 OneNote」。
- **真机首轮**：OneNote 打开正常；Tailscale（`tailscale-ipn.exe`）经两轮误判后，本轮用一次性探测脚本实证：msg=`0x0403` + iconId=0 + `WM_CONTEXTMENU` 能弹出 `#32768` 原生菜单，现改代码于此，需复验。
- **真机次轮**：顶部菜单栏已通过；底部 dock 区域「系统托盘」弹窗里点击 Tailscale 仍闪。根因：`DockTrayPopupWindow.cpp` 左键直接 `ActivateOrLaunchBackgroundApp`，没有顶部菜单栏那条「无可见主窗口 → 先触发原生托盘菜单」。已按同一逻辑补齐。
- **影响面**：影响「无可见主窗口」的托盘应用在顶部菜单栏和底部 dock 托盘弹窗的左键行为；有主窗口的应用维持原样。
- **涉及文件**：src/shell/TrayBridge.cpp、src/ui/MenuBarWindow.cpp、src/dock/DockTrayPopupWindow.cpp。
- **验证**：Release 编译通过，LayoutTests 全部通过；真机需点验 OneNote 能打开、Tailscale 能弹出原生托盘菜单。

## 16. Dock 上方点击死带收窄（C 方案）

提交：本提交

- **问题**：鼠标靠近 dock 时，dock 上沿约 24px 的输入捕获带 + 20dip（30px）悬停保持环，会把紧贴 dock 的按钮点击一并吞掉（实测：浏览器贴底按钮点不到）。
- **修复**：`SyncInputWindowBounds` / `SyncInputBounds` 删除悬停态的沿厚度方向膨胀（`perpPadPx`，主屏 16dip、副屏 8dip）；同时移除定时自愈中的 `inHoverZone`（交互区 ±20dip 的悬停保持环），只保留“光标仍在输入窗内或触边唤出”两种保活条件。左右方向 `hystPx`（主屏 48dip、副屏 28dip）保留，用于悬停 dock 两端图标时不掉状态。
- **影响面**：只收窄 dock 输入窗口在悬停时的上/下沿外扩；空闲态输入窗口不变，图标放大（鱼眼）判定内环不变，自动隐藏的触边唤出不变。
- **涉及文件**：`src/dock/DockWindow.cpp`、`src/dock/SecondaryDockWindow.cpp`。
- **验证**：Release 增量编译通过，LayoutTests 1/1 Passed。真机实测（物理像素，150%）：空闲输入窗 `711,1444,1849,1600`，悬停时 `637,1443,1923,1600`——上沿只差 1px（取整），左右各扩约 74px；悬停不再向上撑开。`WindowFromPoint` 扫描 x=1280：≤1440 已落回浏览器/桌面，≥1450 才命中 `MacDockInputWindow`，dock 上方不再有 24+30px 的吞点击带。仍需真机人工复验“贴 dock 顶的按钮可点”。

## 17. Dock 上方「非图标玻璃」穿透（最窄版 3）

提交：本提交

- **问题**：C 方案（第 16 条）去掉悬停向上膨胀后，鼠标贴 dock 顶点的按钮仍点不到。实测红框带（屏幕 y≈1443–1495）里，可见玻璃板本身上沿在 y≈1495，但输入窗一直顶到 y=1443，这一条看不见的输入窗玻璃压在浏览器底边上，悬停态下吞掉点击，光标还没到 dock 就从 resize 变成箭头。
- **根因（实测）**：`DockWindow::HandleInputMessage` 的 `WM_NCHITTEST` 里上边界曾用 `minY = m_layout.interactiveTop - pad(8dip)`；`interactiveTop` 即 `DockLayout` 的 `minTop`＝放大后图标的顶边（`DockLayout.cpp:201/224` 取 `min(plateY, 图标顶)`），悬停放大时它升到可见玻璃板上方 40px，输入窗随之长高、整条吞点击。可见玻璃板上沿是 `plateY`。
- **修复（最窄版 3）**：Bottom 方向把上边界钉在 `minY = m_layout.plateY`（可见玻璃板顶），不再用放大后的 `interactiveTop`。使「图标上方那条非图标玻璃」一律返回 `HTTRANSPARENT` 穿透；玻璃板以内（`dipY ≥ plateY`）保持 `HTCLIENT`，图标点击与鱼眼放大判定不动。Top / Left / Right 三向维持原状，左右 `pad` 亦不变。
- **影响面**：只调整 Bottom dock 输入窗在 `WM_NCHITTEST` 中的上边界判定；输入窗几何位置、左右扩充、图标带命中、自动隐藏唤出均不变。代价：放大图标顶出玻璃板的那一小截（非图标带）不再可点，换取玻璃板以上彻底穿透。
- **涉及文件**：`src/dock/DockWindow.cpp`。
- **验证**：Release 编译通过，LayoutTests 1/1 Passed。真机 NCHITTEST 实测（x=1280，物理像素 150%）：空闲态与悬停态边界都落在 y≈1491——y≤1490 返回 -1（HTTRANSPARENT，穿透），y≥1492 返回 1（HTCLIENT，图标带命中）；悬停不再把 1443–1491 抬成吞掉区。仍需真机人工复验「贴 dock 顶的按钮可点、dock 图标及间隙仍可点」。

## 18. Dock 放大→移走→回来 死区复位（悬停态 latch 修复）

提交：本提交

- **问题**：第 17 条修好后，dock 触发放大一次，鼠标移走再回来，dock 上方那条带又变成无法点击。即「放大→移走→回来」死区复现。
- **根因（带日志实测）**：`DockWindow::SyncInputWindowBounds` 的 `activeHoverOrPress = (m_pressedIndex >= 0) || m_pointerInside || m_dockForceLayoutPass` 把 `m_dockForceLayoutPass`（强制重算布局标志）也算作「用户正在悬停/按压」。该标志在一次悬停循环后被 latch 成 true，令早退「只扩不缩」条件恒真 → 输入窗永远停在放大态 rect 顶 1443（基础态应为 1483），盖住玻璃板上方那条带。带日志复现实锤：`SYNC early-return(no shrink) nextTop=1483 lastTop=1443 active=1 ptrIn=0 dflp=1`——光标已不在（ptrIn=0）、dflp 仍 1、active 恒 1。
- **修复**：把 `m_dockForceLayoutPass` 从 `activeHoverOrPress` 中剔除（真正的按压由 `m_pressedIndex >= 0` 覆盖、悬停由 `m_pointerInside` 覆盖；dflp 只是布局重算标志，不该阻止收缩）。
- **影响面**：只改 Dock 输入窗在「是否阻止收缩」上的判定；悬停放大、图标点击、拖拽（由 pressedIndex/dragPhase 覆盖）不受影响。
- **涉及文件**：`src/dock/DockWindow.cpp`。
- **验证**：Release 编译通过，LayoutTests 1/1 Passed。带 `MACDOCK_DIAG=1` 复现日志确认早退消失、`SYNC set nextTop=1483` 缩回；连续复现（放大→移走→回来）rect 顶稳定在 1483（不再钉死 1443），带上方 y1450/1470 为 noInput（点击天然穿透到 Chrome），图标带 y1505 仍命中。仍需真机人工复验「放大后移走再回来，贴 dock 顶的按钮与图标间隙均照常」。

## 19. 截图选区遮罩 Z 序豁免（主 + 副屏）

提交：本提交

- **问题**：系统截图（Win+Shift+S / Snipaste 等）选定后，若不慎点到 Dock 区域，因 Dock 输入窗无 `WS_EX_TRANSPARENT` 且自愈抬升到截图遮罩之上，点击被 Dock 吃掉，遮罩收不到鼠标抬起 → 选区退不出、卡死。
- **根因（已核对代码确认）**：① `DockWindow.cpp:4699-4716` 非全屏自愈分支在 `prevPid != 本进程` 时 `SetWindowPos(HWND_TOPMOST)` 把输入窗压回最顶，无截图遮罩豁免；② `FullscreenDetector.cpp:308-313` 前台为截图遮罩时返回非全屏，故 Dock 走进上面分支；③ `MenuBarWindow.cpp:585` 菜单栏有 `IsScreenshotWindowClass` 豁免，Dock 没有——不对称点；④ 副屏 `SecondaryDockWindow.cpp:654-673` 同样缺豁免。
- **修复**：主屏在自愈抬升判定加入 `workarea_logic::IsLiveScreenshotOverlayWindow(prevWnd) || IsLiveScreenshotOverlayWindow(GetForegroundWindow())` 豁免（遮罩在时绝不抬到其上）；副屏同样加入截图遮罩检测（任一上方为遮罩或前台为遮罩则不自愈抬升）。
- **影响范围**：仅调 Dock 的 Z 序/点击命中；普通使用、非截图场景不变。跨屏/副屏、多显示器一并处理。
- **涉及文件**：`src/dock/DockWindow.cpp`、`src/dock/SecondaryDockWindow.cpp`。
- **验证**：Release 编译通过，LayoutTests 1/1 Passed；普通 Dock 行为复现无回归（1443 悬停 → 1483 空闲，带 noInput）。截图场景需真机用 Win+Shift+S 及第三方截图工具在遮罩中点 Dock 区域各验一次。

## 20. 借鉴 4.0.5：QQ/TIM 群人数不当未读 + 开机隐藏桌面图标就绪门控

提交：本提交

参照上游 4.0.5 更新日志中两条高价值稳定性项（「QQ 未读角标防误报」「根治开机自启偶发桌面黑屏」），在本地源码上重写（4.0.5 仅有安装包、无源码，此为实现对照而非搬码）。

- **QQ/TIM 角标防误报**：群聊窗口标题尾部 `(N)` 实为群成员数，原宽松括号解析会误判成未读。新增 `NotificationLayout.h` 的 `IsQqOrTimMessagingKey()` / `ExtractUnreadCountForMessagingTitle()`：对 QQ/TIM 关闭「尾部裸括号当未读」的解析，微信等其它通讯/邮件应用维持原行为。接入 3 处调用点：`DockWindow::SyncRunningApps` 标题未读统计、远程已读扫描的按进程标题聚合（对 QQ/TIM 进程号跳过宽松解析）、`HSHELL_REDRAW` 清理判定。
- **开机隐藏桌面图标就绪门控**：原 `SystemControl::SetDesktopIconsVisible` 在隐藏时最后会 `ShowWindow(lv, SW_HIDE)` 直接隐藏桌面 `SysListView32`——开机阶段桌面壳未就绪就强隐，会导致黑屏与右键失效。改为：新增 `SystemControl::IsDesktopShellReady()`（探测 Progman / SHELLDLL_DefView / SysListView32 就绪），隐藏前门控未就绪即返回 false 交上层延迟重试；**删除直接 `SW_HIDE`**，隐藏只走官方 shell 切换（`0x7402` + `HideIcons` 注册表），仅「恢复显示」允许 `SW_SHOW` 兜底。`DockWindow` 开机重试循环加就绪门控（未就绪不消耗重试次数，等壳层起来再隐）。
- **未做（如实说明）**：4.0.5 同条里的「单次 FlashWindowEx 会话闩锁去重 / 拖窗派生伪闪烁」本轮未新增闩锁——现有每应用 2s 弹跳冷却、每 hwnd 3.2s 提醒冷却、托盘点击后抑制窗已覆盖大部分重复；如需更严格可后续再补。
- **影响面**：QQ 改动只影响 QQ/TIM 的标题未读解析；门控只影响开机 / Explorer 重启时「隐藏桌面图标」路径，普通使用与「恢复显示」不变。
- **涉及文件**：`src/ui/NotificationLayout.h`、`src/dock/DockWindow.cpp`、`src/shell/SystemControl.h`、`src/shell/SystemControl.cpp`、`tests/LayoutTests.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed（新增 `IsQqOrTimMessagingKey` 与「QQ 群(8)=0 / 微信(12)=12」解析用例）；`dist\MacDock.exe` 拷贝因主程序正在运行占用而跳过，构建产物在 `build/Release/`。真机需验：① 开启「隐藏桌面图标」+开机自启，冷启动无黑屏、桌面右键正常；② QQ 群聊窗口不再出现把群人数当未读的假角标。

## 21. 借鉴 4.0.5：壁纸亮度 64×36 自适应文字/描边对比度

提交：本提交

4.0.5 仅提供安装包，其「壁纸局部亮度采样自适应高对比文字」通过设置页截图与二进制键名确认；本地按纯计算模块自行实现，未搬码。

- **新增 `src/ui/WallpaperLuma.h`**：把壁纸降采样为 64×36 线性光域网格（`BuildFromBgra`），按归一化矩形取区域平均色（`SampleRect`，支持负坐标副屏 `NormalizeScreenRect`），复用 `LaunchpadLogic.h` 的 `SrgbChannelToLinear` / `CompositeTintOverBackground` / `ShouldUseWhiteMenuBarForeground` 做判色（纯透桌面阈值 0.62，叠玻璃着色后 0.50）。
- **`WallpaperManager`**：新增 `DecodeWallpaperSample()`（复用现有 WIC 缩略图解码，输出 64×36 预乘 BGRA）。
- **`DockWindow`**：新增 `UpdateWallpaperLuma()`，壁纸路径变化时构建网格并推送给小组件/收纳筐；接入壁纸 Configure、轮换、导入与低频兜底（路径字符串比较，变化才解码）。
- **`DesktopWidgetsWindow`**：透明小组件按自身窗口所在屏幕区域的壁纸亮度选择白字/显式深色字；不透明卡片保持主题字色。修正深色主题下 `tooltipText` 本身为白色导致「自适应深色」仍显示白字的问题。
- **`DesktopBoxesWindow`**：`RefreshBoxAdaptiveContrast` 叠加壁纸区域亮度与框体玻璃着色判色，亮壁纸区域用深色字。
- **涉及文件**：`src/ui/WallpaperLuma.h`、`src/ui/DesktopWidgetsWindow.{h,cpp}`、`src/ui/DesktopBoxesWindow.{h,cpp}`、`src/shell/WallpaperManager.{h,cpp}`、`src/dock/DockWindow.{h,cpp}`、`tests/LayoutTests.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed（新增网格取色、亮/暗判色、深色着色叠亮壁纸、负坐标副屏归一化用例）。真机：临时亮色壁纸下透明航空组件文字自动转深色、可读；恢复暗色壁纸后保持白字；配置与壁纸已还原。

## 22. 借鉴 4.0.5：菜单栏外观 4 键（字色/模糊/描边）+ 设置控件

提交：本提交

- **依据**：4.0.5 仅有安装包无源码，键名/默认值取自二进制宽字符串与隔离运行抓到的默认 `config.json`（`menuBarTextColorMode=auto`、`menuBarCustomTextColor=#1D1D1F`、`menuBarBlurRadius=24`、`menuBarBorderOpacity=0.55`），控件形态参照「菜单栏与通知」设置页截图。沿用 4.0.5 真实键名，便于日后源码对齐。
- **配置（Config）**：新增 `menuBarTextColorMode`（`auto`/`dark`/`light`/`custom`，非法值回退 `auto`）、`menuBarCustomTextColor`（`#RRGGBB`，默认 `#1D1D1F`）、`menuBarBlurRadius`（0~40，默认 24）、`menuBarBorderOpacity`（0~1，默认 0.55）。加载时缺失键落上述默认值（兼容旧配置），保存时写出。新增两个纯函数 `ParseMenuBarHexColor` / `ResolveMenuBarForeground`（`#RRGGBB` 解析含非法回退；四模式到前景色映射），置于 `Config.h/.cpp` 便于单测。
- **渲染（MenuBarWindow）**：新增 `SyncAppearance(...)`；`Redraw` 用解析出的前景色生成主文字/图标笔刷——`auto` 沿用 `m_effectiveDark` 自适应，`dark` 强制深色字、`light` 强制亮白、`custom` 用自定义色（非法回退深色）；副栏同用该逻辑。描边/底边线 alpha 以 4.0.5 默认 55% 为基准线性缩放（0% 隐藏、100% 约 1.8 倍，默认观感不变）。**模糊半径与胶囊描边已接入**：`SyncAppearance` 将模糊半径下发 `GlassSurfaceWindow::SetMenuBarBlurRadius`，`SetMenuBarBackdropState` 的 sigma 由 `menuBarBlurRadius`（24px=基准）调制（按 DPI 换算，默认 24 观感与现状一致、0 近无模糊）；hover/托盘收缩胶囊的折射描边 `LiquidGlass::DrawGlassPill` 新增可选 `rimScale` 参数，MenuBarWindow 按 `menuBarBorderOpacity` 系数传入（0% 描边不可见、55% 与现状一致），其它调用点默认 1.0 不受影响。
- **下发（DockWindow）**：主菜单栏与副菜单栏 `Configure` 后同步 `SyncAppearance`；`ApplyLiveConfig` 增加 4 值变化检测 `menuAppearanceChanged`，设置页改动即时生效（不重建窗口）。
- **设置页（SettingsWindow「菜单栏与通知」）**：新增「顶部栏背景高斯模糊度」（0–40 px，实时 `xx px`）、「顶部栏与胶囊描边对比度」（0–100%，实时 `xx%`）两条滑杆；「顶部栏字体与图标颜色（改善浅色壁纸辨识度）」四段（智能对比自适应 / 深色字（浅壁纸）/ 亮白文字 / 自定义颜色）；选中「自定义颜色」时展开「自定义字体颜色」预设色板（深灰/纯黑/纯白/品牌蓝/暖橙/玫红，6 色块）并显示当前 `#RRGGBB`，复用现有分段控件模式，不引入新依赖。
- **涉及文件**：`src/app/Config.{h,cpp}`、`src/ui/MenuBarWindow.{h,cpp}`、`src/render/GlassSurfaceWindow.{h,cpp}`、`src/render/LiquidGlass.h`、`src/dock/DockWindow.cpp`、`src/ui/SettingsWindow.cpp`、`tests/LayoutTests.cpp`。
- **验证**：`powershell -File .\build.ps1 -Config Release` 编译通过；`ctest`（LayoutTests）1/1 Passed。新增 `TestMenuBarAppearanceKeys` 覆盖：①旧配置缺键加载 4 默认值 + 保存往返；②`#RRGGBB` 解析（含/不含 `#`、非法回退不改输出）；③四模式映射（auto 走自适应、dark/light 强制色、custom 解析与非法回退）。
- **缺口（需真机复核）**：①模糊半径采用「以 24px 为基准调制既有按透明度 sigma」的换算（24＝现状、0≈无模糊），若需严格按绝对 px 线性还需真机校准；②描边对比度换算基准（55%=现状）与字色/模糊/描边的 4.0.5 精确视觉需真机截图对照微调；③设置页自定义色为文字色名分段 + 当前 #RRGGBB 显示（复用现有分段控件、无新依赖），非图形色块。

---

## 23. 借鉴 4.0.5：桌面小组件三档尺寸（小/中/大）+ 右键切换 + 设置规格

提交：本提交

- **尺寸实测来源**：MacDock 4.0.5 无源码，隔离运行（`MACDOCK_DATA_DIR`）启用全部 12 类组件后 `EnumWindows` 抓取 `MacDockDesktopWidgetItem` 窗口矩形，扣除 12px 四周阴影边距得到的内容尺寸表见 `ai/tmp/batch3_widget_sizes.md`（原始外框：`batch3_widget_sizes_small_medium.txt` / `batch3_widget_sizes_raw.txt`）。medium 一列与原 `DimensionsForType` 完全一致，即现有默认尺寸就是 4.0.5 中尺寸；small/large 按实测表新增。
- **配置**：`WidgetConfig` 新增 `size`（`small`/`medium`/`large`，默认 `medium`）。加载 `widgets[]` 时读取 `size`，缺失/非法值回退 `medium`，其余字段无损保留；保存时始终写出 `size`。
- **布局**：`DimensionsForType(type, size = L"medium")` 增加尺寸参数并返回三档实测尺寸（默认 medium 保持既有调用零改动）；新增纯函数 `NormalizeWidgetSize`（非法→medium）便于测试。拖动磁吸/边界夹紧算法不变，尺寸变化后传新 w/h 即可。
- **窗口与交互**：每个小组件窗口按自身 `size` 创建；桌面右键任意单个小组件弹出原生菜单，新增「小尺寸·紧凑方卡 / 中尺寸·标准宽卡 / 大尺寸·详尽面板」三项，当前档位打勾；选择后更新该组件 `size`、原地以窗口左上角为锚调整窗口尺寸并重绘（不重建、不改位置）。原有右键菜单/拖拽/层级锁定/堆叠等交互全部保留。
- **自适应渲染**：以「中尺寸设计稿」为基准画布，把各组件前景内容等比缩放到当前窗口并居中绘制（medium 缩放比恒为 1，绘制与原来完全一致），保证 small 紧凑、large 更宽松且不裁切/不溢出；卡片底色、天气天空等整卡背景仍按实际窗口尺寸绘制。
- **设置页**：「桌面与小组件」新增「小组件尺寸规格」三段（小尺寸(紧凑)/中尺寸(标准)/大尺寸(详尽)，默认中尺寸）；语义为全局规格，切换后把该档同步写入所有已启用 `widgets[].size` 并即时生效，与 4.0.5「规格」文案一致。
- **跨屏坐标记忆**：保持 config x/y 绝对坐标（含 anchor+margin），未新增 monitorId；尺寸调整只重算宽高，锚点与边距不变，故不会跨屏位置漂移。
- **DockWindow 接线**：`WidgetsChanged` 字段比较加入 `size`（设置页全局规格切换即可置 kSuiteWidgets 并即时重排窗口）；`m_desktopWidgets.Initialize` 回调列表末尾接入 `onWidgetSizeChanged`（按 id 及其堆叠组写回 `widgets[].size`，SaveConfigSync + SyncConfig，窗口已原地调整故不整体重建），使单组件右键切换即时持久化。
- **涉及文件**：`src/app/Config.{h,cpp}`、`src/ui/WidgetLayoutLogic.h`、`src/ui/DesktopWidgetsWindow.{h,cpp}`、`src/ui/SettingsWindow.cpp`、`src/dock/DockWindow.cpp`、`tests/LayoutTests.cpp`。
- **验证**：`build.ps1 -Config Release` 编译通过，`LayoutTests` 全部通过（新增 `TestBatch3WidgetSizes` 覆盖 12 类×3 档逐项比对、非法值归一、三档尺寸下吸附/夹紧合法范围）。视觉与逐档交互命中需真机复核。

## 24. 借鉴 4.0.5：托盘二次点击/失焦关闭/原生右键，程序坞二次点击收起

提交：本提交

- **背景**：对齐上游 4.0.5 文案「程序坞与 Finder 应用点击打开、再点立即收起，托盘面板失焦自动关闭」「右键原生菜单」。原实现已具备关闭能力，但「再点同一托盘图标」会被拆成「先关再开」：Dock 在 `WM_LBUTTONDOWN` 无条件 `m_trayPopup.Hide()`，菜单栏/托盘面板的「外部点击守卫 / 失焦」也会在按下瞬间收起面板，随后同一次点击的抬起又调用 `Toggle` 重新展开，表现为点了不收起（或闪烁）。
- **托盘面板二次点击收起**：新增 `TrayBridge::ShouldToggleTrayPanel(panelOpenForSameIcon, isRightButton)` 纯判定；Dock 在 `WM_LBUTTONDOWN` 先记录「按下前面板是否正由 Dock 托盘图标打开」(`m_trayPopupOpenDockAtPress`)，`HandleSlotLeftClick` 的 Tray 分支命中该状态时直接视为收起、不再重开。菜单栏/其它入口由 `DockTrayPopupWindow` 记录「外部点击/失焦自动收起的落点与来源」，`Toggle` 用 `ConsumeCollapseForSameTrigger` 结合 `TrayBridge::IsSameTrayTriggerAnchor`（锚点容差，不依赖双击时间阈值）识别为「再点同一图标 -> 收起」。
- **失焦/点外部自动关闭**：保留并沿用现有 `WM_ACTIVATE(WA_INACTIVE)` 与 25ms 外部点击守卫两条兜底；本次仅在其收起时补充记录自动收起落点/来源，服务上面的二次点击判定。
- **右键原生菜单**：托盘面板右键继续走 `ShowAppContextMenu`（内部优先 `TrayBridge::TriggerNativeTrayContextMenuAt` 弹原生托盘菜单）；新增 `WM_CONTEXTMENU` 处理，覆盖键盘/合成右键，命中后台托盘卡片时同样优先弹原生菜单，绝不把右键当成左键去激活/开面板。
- **程序坞二次点击收起**：新增 `TrayBridge::ShouldToggleDockWindow(isActive, isMinimized)` 纯判定；在 `MinimizeHwnd` 分支执行前用实时状态复核，仅「目标确在前台且未最小化」才收起，速度/焦点快照过期时改走 `RestoreOrActivateWindow`，避免已打开应用点击无反应。未重写既有 `SelectAppClickDecision` 窗口激活逻辑，只加一道安全复核。
- **副屏自动隐藏核对**：`SecondaryDockWindow` 已完整复用 `dock_hide_logic`（`IsPointAtDockWakeEdge` / `StepDockRevealTimers` / `ComputeDockInputBoundsPx` / `ShouldHideDockForState`），未见明显遗漏，本轮不改，仅列入真机复核。
- **涉及文件**：`src/shell/TrayBridge.h`、`src/dock/DockTrayPopupWindow.{h,cpp}`、`src/dock/DockWindow.{h,cpp}`、`tests/LayoutTests.cpp`。
- **验证**：worktree 根 `powershell -File .\build.ps1 -Config Release` 编译通过，`ctest` 全绿；新增 `TestTrayAndDockToggleInteraction` 覆盖 `ShouldToggleTrayPanel` / `ShouldToggleDockWindow` / `IsSameTrayTriggerAnchor`。真机需复核：Dock 托盘图标连点两次能收起不闪；菜单栏托盘按钮连点两次能收起；点面板外任意处/切走焦点自动收起；右键托盘应用弹原生菜单且不激活；已打开且在前的应用点 Dock 图标立即收起、未打开应用点开。

## 25. 借鉴 4.0.5：5 步新手引导 + 一键恢复默认设置

提交：本提交

- **改动**：新增 5 步「新手引导」自绘卡片窗口（类名 `MacDockOnboardingWindow`，标题「欢迎使用 MacDock」），文案严格照 4.0.5 实证：①「偏好设置」快捷入口 ②顶部栏字色/模糊度与秒开秒关 ③台前调度编组与 MathType 兼容 ④小组件三尺寸/跨屏/高 DPI ⑤一键恢复默认设置（正文含「重置外观、布局、小组件与快捷键为初始默认值」及收纳筐文件保留说明）。交互与 4.0.5 一致：右上角「跳过 Skip」、底部 5 个进度点、按钮「立即打开偏好设置 / 上一步 / 继续（最后一步为开始使用）」。
- **触发**：配置新增 `onboardingSeenVersion`；`ShouldShowOnboarding(seen, current)` 判定「从未看过或版本不同」时首启弹出，跳过/完成写回当前版本。设置页「通用外观」新增「重播交互式新手引导」入口。
- **一键恢复默认设置**：「通用外观」首屏新增按钮（与重播入口并排），重置**外观主题 / 程序坞与顶部栏布局 / 小组件尺寸与快捷键**为默认值；默认值统一复用 `DockConfig` 字段默认构造与 `DockConfig::DefaultWidgets()`，不手写第二套。明确保留 `pinned`（固定应用）、`desktopBoxes`（收纳筐列表及用户文件映射）、`quickNote`（便签）、`wallpaper*`（壁纸目录/选择）等用户数据。
- **二次确认**：点击按钮弹出 `MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2` 确认框，写明重置范围与保留项；取消不做任何改动。确认后 `DockConfig::ResetToDefault` 的 `config-history` 快照机制仍可找回（走 `SaveConfigSync` 前的现有备份路径）。
- **引导是否重播**：恢复默认**不强制**重播引导（沿用 4.0.5「设置新增一键恢复默认设置与本交互引导重播入口」语义：恢复默认只重置上述字段，不改 `onboardingSeenVersion`；用户可从设置页主动「重播」）。
- **涉及文件**：`src/app/Config.h`、`src/app/Config.cpp`（新增字段 + `ShouldShowOnboarding`/`ResetAppearanceDefaults` 纯函数 + 读写持久化）、`src/ui/OnboardingWindow.h`、`src/ui/OnboardingWindow.cpp`（新增）、`src/ui/SettingsWindow.h`、`src/ui/SettingsWindow.cpp`（新增回调、通用外观新区块与按钮、二次确认）、`src/dock/DockWindow.h`、`src/dock/DockWindow.cpp`（初始化/接线 `ShowOnboarding` 与 `ResetAppearanceToDefaults`）、`src/app/App.cpp`（首启接线）、`tests/LayoutTests.cpp`（`TestBatch6OnboardingAndReset`）。
- **验证**：Release 编译通过，LayoutTests 全绿（新增版本判定、关键字段重置值、用户数据保留三组断言）。

---

## 26. 日历三处统一：周日起始 + 今日蓝底白字 + 农历/节日小字

提交：本提交

- **问题**：Dock 日历、通知中心月历、桌面小组件日历三处的周起始与视觉不一致——Dock 日历以周一为起始，同一日期在三个面板里落在不同列；「今天」在通知中心/小组件是红点、在 Dock 是蓝底；后两处没有农历信息。
- **周日起始**：`DockCalendarPopupWindow.cpp` 的 `WeekdayMonFirst` 改为 `WeekdaySunFirst`（Zeller 结果由 `(h+5)%7` 改为 `(h+6)%7`），星期名与表头改为「日 一 二 三 四 五 六」；周末列判定由 `col>=5` 改为 `col==0 || col==6`（周日与周六同用周末色）。
- **今日高亮统一**：通知中心与桌面小组件月历的「今天」由红色圆点改为与 Dock 相同的圆角矩形蓝底 + 白字（通知中心用 `accentB`，小组件用 `blueB`）。
- **农历/节日小字**：两处月历格内新增底行小字，复用既有 `src/ui/LunarCalendarLogic.h` 的 `SolarToLunar`——`cellLabel` 优先显示节日/节气，初一显示农历月名，其余显示农历日；节日用红色，其余用次要色，今日格内为白字。新增文本格式 `calDayFmt`/`lunarFmt`（小组件）与 `m_calDayFmt`/`m_lunarFmt`（通知中心）。
- **涉及文件**：`src/dock/DockCalendarPopupWindow.cpp`、`src/ui/NotificationCenterWindow.{h,cpp}`、`src/ui/DesktopWidgetsWindow.{h,cpp}`。
- **验证**：Release 编译通过；`build/Release/LayoutTests.exe` 全部通过。月历视觉（列位置、农历小字、今日蓝底）需真机打开 Dock 日历、通知中心月历与桌面日历组件对照。

---

## 27. 面板内小组件库（第一步：绘制体抽取）

提交：本提交

目标（按 macOS 摆放模型，分步落地）：12 种组件改为「关闭 / 桌面 / 面板」三态摆放，面板只显示选「面板」的组件；面板去掉分段、改为单列「通知在上、组件在下」滚动；面板内顺序由设置页上下移按钮调整。

- **本步改动**：`DesktopWidgetsWindow::RedrawWidget` 原本把约 1400 行绘制体写在 `w.glass.DrawForeground([&](ctx){...})` 的内联 lambda 里，面板无法复用。现抽成成员函数 `DrawWidgetForeground(ID2D1DeviceContext* ctx, WidgetInstance& w)`，`RedrawWidget` 只负责在组件玻璃层上调用它。坐标基准、变换（含脏矩形偏移的 `baseXf`）、画笔创建、绘制顺序均原样保留，桌面组件行为不变。
- **涉及文件**：`src/ui/DesktopWidgetsWindow.{h,cpp}`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed；真机启动后航空仪表组件外观、数值与抽取前一致。
- **后续步骤**：② 摆放模型与设置页三态控件；③ 面板单列改版与组件网格渲染、数据接入；④ 排序与多屏/DPI 验收。

---

## 28. 组件摆放三态（关闭 / 桌面 / 面板）+ 设置页紧凑分段

提交：本提交

- **配置**：`WidgetConfig` 新增 `place`（`desktop` | `panel`，默认 `desktop`）。加载时缺失或非法值一律回退 `desktop`，旧配置无损；保存时写出。新增纯函数 `WidgetShownOnDesktop` / `WidgetShownInPanel`（关闭优先于摆放位置），供桌面与面板共用。
- **桌面侧过滤**：`DesktopWidgetsWindow::Configure` 只在 `WidgetShownOnDesktop` 时创建实例，堆叠组合同样按该条件聚合；选「面板」的组件不再在桌面建窗口。
- **设置页**：12 个组件行的开关改为「关闭 / 桌面 / 面板」三态分段，行标题与说明在左、分段在右。为此 `ControlItem` 新增 `rowLabel` / `rowSub` / `rowRect`，新增 `addRowSegments` 布局与对应绘制；`SelectSegment` / `GetSegmentSelected` 按 `kCtrlWidgetPlaceBase + kWidgetPlaceOrder 下标` 映射到 `SetWidgetPlace` / `GetWidgetPlaceIndex`。把组件从「关闭」切到桌面/面板时若配置里尚无该组件条目，按现有避让逻辑补建一条。
- **涉及文件**：`src/app/Config.{h,cpp}`、`src/ui/SettingsWindow.{h,cpp}`、`src/ui/DesktopWidgetsWindow.cpp`、`tests/LayoutTests.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed（新增 `TestWidgetPlaceConfig`：默认桌面、三态判定、旧配置缺 `place` 回退、保存往返保留 `panel`）。隔离运行实测：把 clock/aviation 设为桌面、calendar/weather 设为面板后，只创建 `MacDockWidget_clock_1`、`MacDockWidget_aviation_1` 两个桌面窗口；设置页三态分段渲染与配置一致。
- **尚未完成（下一步）**：面板侧还不消费「面板」组件，这一步之后选面板的组件暂时两处都不显示；第三步在通知中心面板内按顺序绘制它们。

---

## 29. 通知中心面板改版：单列「通知在上、组件在下」+ 面板内小组件网格

提交：本提交

- **去分段**：删除通知中心顶部的「通知中心 / 小组件与便签」分段切换栏及其月历、CPU/内存仪表、快捷便签视图与相关命中区域；面板固定为单列——顶部操作按钮行、其下通知列表、最下「小组件」网格。
- **顶部头卡精简**：移除原头卡的时间与日期显示（避免与面板内「时钟」小组件重复显示时间），只保留「刷新 / 全部清除 / 免打扰」三个按钮，横向一排铺开。
- **布局分区**：新增 `NotifTopDip()`（116）、`NotifBottomDip()`（有面板组件时占上部约 45%，无组件时到底）、`WidgetsTopDip()`、`WidgetsBottomDip()`。通知卡片层 `m_cardsClip` 的上下内缩与 `notif_layout::ComputeListLayout` 的上下界改用上述分区；无面板组件时通知区自动占满整个面板。
- **面板内组件渲染**：`DesktopWidgetsWindow` 新增离屏组件库 API——`AttachOffscreenFormats` / `SetOffscreenCardMetrics`（在 `GlassSurfaceWindow`）让组件文本格式与卡片像素尺寸无需 HWND 即可建立；`ConfigurePanelWidgets` 按 `WidgetShownInPanel` 构建 `m_shelf`（以组件中尺寸为设计基准），`PanelWidgetsHeightDip` 量高，`DrawPanelWidgets` 单列大卡渲染：卡片铺满面板整行宽度、高度按设计宽高比等比放大，逐卡片 `Translation` 变换调用既有 `DrawWidgetForeground`。面板内强制不透明卡片底，并临时切换 DPI/透明度绘制后恢复，避免多显示器不同 DPI 污染桌面实例基准。
- **数据接入**：面板内组件与桌面组件同源读取 `m_metrics`/`m_battery`/`m_mediaSnap`/`m_aviation` 等；`DockWindow` 注入 `SetPanelWidgetSource` 并在每次打开面板前重配组件库、`RefreshPanelWidgetData()` 拉取最新指标。组件区有独立滚动弹簧，滚轮按光标所在区（通知区/组件区）分别滚动。
- **涉及文件**：`src/render/GlassSurfaceWindow.{h,cpp}`、`src/ui/DesktopWidgetsWindow.{h,cpp}`、`src/ui/NotificationCenterWindow.{h,cpp}`、`src/dock/DockWindow.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed；隔离实例（clock/weather/calendar/aviation 设为面板）实测：面板顶部通知列表、下方「小组件」标题与单列大卡网格正常绘制（时钟/天气铺满整行、航空等宽组件不再被压小），超出区域可滚轮滚动；无面板组件时通知区占满。
- **已知限制（后续处理）**：面板内组件当前为只读展示（离屏无 HWND，便签/番茄钟/音乐/文档等交互未接入）；旧面板的快捷便签编辑入口随分段视图移除，便签编辑仍在桌面便签组件内可用。排序（设置页上下移）与多屏/DPI 验收见第四步。

---

## 30. 面板组件实时刷新 + 设置页面板排序（第四步）

提交：本提交

- **实时数据**：面板打开期间，通知中心 1 秒定时器在重绘前调用注入的 `m_panelWidgetsRefresh`，DockWindow 转入 `DesktopWidgetsWindow::RefreshPanelWidgetData()`：刷新 CPU/内存、电池、媒体、日历；存在航空组件时按节拍采样遥测并推进 10 分钟趋势；文档组件改为非强制刷新（目录签名不变时复用缓存，避免每秒重扫磁盘）。面板内组件不再停留「打开瞬间」的快照。
- **面板排序**：设置页 12 个组件三态行右侧新增 ▲▼ 小按钮（`kCtrlWidgetOrderUp/DownBase`），`MovePanelWidgetOrder` 在配置 `widgets` 中与相邻「面板」组件交换顺序并持久化；面板按 `widgets` 顺序单列绘制，即所见顺序。
- **多屏/DPI**：面板仍按打开时鼠标所在显示器 DPI 配置离屏组件；绘制期临时切换 DPI、画完恢复，避免污染桌面实例。多显示器切换仍需真机验证。
- **涉及文件**：`src/ui/NotificationCenterWindow.{h,cpp}`、`src/ui/DesktopWidgetsWindow.cpp`、`src/ui/SettingsWindow.{h,cpp}`、`src/dock/DockWindow.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed；隔离实例面板间隔 5 秒两次截图约 31.5% 像素变化，确认时钟与遥测数值持续刷新。

---

## 31. 面板内小组件交互（第 1 档：点击交互）

提交：本提交

- **命中与坐标还原**：`DesktopWidgetsWindow` 新增 `HandlePanelWidgetClick(xDipInRegion, yDipInRegion, availWDip, scrollDip, HWND dialogOwner)`。它按 `DrawPanelWidgets`/`PanelWidgetsHeightDip` 完全一致的单列大卡布局逐卡求卡片矩形，命中后把区域坐标除以放大系数 `k = availWDip / widthDip` 还原为组件「中尺寸设计空间」DIP，再复用与桌面组件一致的命中矩形分派动作（桌面逻辑本就按中尺寸设计 DIP 书写，故可直接搬迁）。
- **已接入动作**：日历翻月（上/下月，年份夹紧 1900–2100）、番茄钟开始/暂停与重置（含 `SyncPomodoroFromClock`/`SavePomodoroState`）、音乐上一首/播放暂停/下一首、AI 卡片翻页与 ⚙ 打开 AI 设置、航空分页圆点/右侧指标行切页、文档打开文件夹/选择映射目录/打开条目、剪贴板分类页签与复制/固定/打开/删除、天气点击刷新、电池省电模式开关。
- **事件接入**：`NotificationCenterWindow` 新增 `PanelWidgetsClickFn` 回调，`SetPanelWidgetSource` 增加第 4 个参数（DockWindow 注入 `HandlePanelWidgetClick`）；`WM_LBUTTONUP` 在顶部按钮之后、通知卡片逻辑之前，对落在组件区（`WidgetsTopDip..WidgetsBottomDip`）内的点击做命中，命中即 `RefreshPanelWidgetData()+Redraw()` 并消费事件，避免穿透。
- **顺带修复**：`RefreshPanelWidgetData` 不再每秒把 `calYear/calMonth` 重置为当月（否则用户在面板内翻到的月份会被 1 秒刷新拉回）；日历年月只在 `ConfigurePanelWidgets` 初始化。
- **涉及文件**：`src/ui/DesktopWidgetsWindow.{h,cpp}`、`src/ui/NotificationCenterWindow.{h,cpp}`、`src/dock/DockWindow.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed；隔离实例（calendar 设为面板）实测点击右上「>」后月历从「2026年12月」翻到「2027年1月」，点击命中链路（区域坐标→设计 DIP→分派）经临时日志核对 `lx/ly` 落在期望命中矩形内。
- **后续**：③ 拖拽/智能堆叠/右键菜单；② 便签与天气城市文本输入（需把键盘/IME 路由到面板离屏组件）。

---

## 32. 面板内小组件交互（第 3 档：拖拽排序 + 右键菜单）

提交：本提交

- **拖拽排序**：`NotificationCenterWindow` 新增组件区拖拽状态机——`WM_LBUTTONDOWN` 命中卡片即记录起点并 `SetCapture`，`WM_MOUSEMOVE` 超过 5 DIP 阈值后进入拖拽、按光标所在卡片实时就地移动（`m_panelWidgetsMove`），`WM_LBUTTONUP` 松手时提交顺序（`m_panelWidgetsCommit`）并消费本次抬起；未拖动则继续走点击交互。`WM_CAPTURECHANGED` 清理拖拽状态，`Show` 打开时重置。
- **顺序持久化**：`DesktopWidgetsWindow` 新增 `PanelWidgetHitIndex` / `PanelWidgetMoveDrag`（`std::rotate` 就地换位）/ `PanelWidgetCommitOrder`，并通过新回调 `onPanelWidgetOrderChanged(orderedPanelIds)` 交给 `DockWindow`：按 id 顺序重排 `m_config.widgets` 中「面板」组件所在槽位并 `SaveConfigSync`，面板顺序与设置页 ▲▼ 共用同一份配置。
- **右键菜单**：`DesktopWidgetsWindow::HandlePanelWidgetContextMenu` 命中卡片后弹出原生菜单，按组件类型给出快捷动作（天气刷新 / AI 设置 / 文档切换与打开 / 剪贴板清空分类与全部 / 音乐播放器）以及「在设置中管理小组件…」；`NotificationCenterWindow` 在组件区 `WM_RBUTTONUP` 用 `m_contextMenuOpen` 包裹弹出过程，避免菜单激活导致面板失活自动隐藏。
- **取舍**：按确认，面板内**不做**组件堆叠组合（组合仅保留在桌面组件），面板排序只做整卡上下拖动。
- **涉及文件**：`src/ui/DesktopWidgetsWindow.{h,cpp}`、`src/ui/NotificationCenterWindow.{h,cpp}`、`src/dock/DockWindow.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed；隔离实例（clock/weather/calendar/pomodoro 设为面板）实测把「时钟」卡向下拖到「天气」卡下方后，面板即时变为「天气在上、时钟在下」，且配置 `widgets` 顺序同步为 weather/clock 并跨重开面板保持；右键组件弹出菜单窗口（原生 `#32768`）出现后按 Esc 关闭，进程保持响应。

---

## 33. 面板内小组件交互（第 2 档：便签 / 天气城市文本输入）

提交：本提交

- **进入编辑**：面板内「便签」卡任意点击即进入编辑态（复用组件既有编辑 UI：标题变「正在编辑便签」、清空/完成按钮、光标）；「天气」卡点击头部城市区进入城市输入并全选旧城市、点击主体仍为刷新天气。`HandlePanelWidgetClick` 内切换到便签/天气编辑并记录 `m_panelTextEditKind`。
- **键盘/IME 路由**：通知中心 `WM_CHAR` / `WM_KEYDOWN`（含 Ctrl+A 全选、Delete、Home/End/左右移动、Ctrl+V 粘贴、Esc/Enter）与 `WM_IME_COMPOSITION`（结果串）在 `m_panelTextEdit != 0` 时转发给 `DesktopWidgetsWindow::PanelWidgetTextChar/Key/ImeResult/Commit`，由组件实例的 `text_edit` 状态与缓冲区（便签 `m_quickNote`、天气 `w.weatherCityDraft`）处理；便签每次改动经 `onNoteChanged` 实时持久化，天气提交经 `onWeatherCityChanged` 写回 `weatherCity` 并刷新。
- **焦点管理**：进入编辑时临时移除面板 `WS_EX_NOACTIVATE` 并 `SetForegroundWindow/SetFocus` + `ImmAssociateContextEx`，使面板可接收键盘与 IME；点击组件区以外或面板隐藏时提交并恢复 `WS_EX_NOACTIVATE`。
- **涉及文件**：`src/ui/DesktopWidgetsWindow.{h,cpp}`、`src/ui/NotificationCenterWindow.{h,cpp}`、`src/dock/DockWindow.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed；隔离实例实测：面板便签点击后键入「ABC便签」正文变为「初始便签ABC便签」且显示编辑 UI 与光标，Esc 结束后 `config.quickNote` 持久化为「初始便签ABC便签」；天气卡点击头部键入「上海」回车后 `config.weatherCity` 持久化为「上海」。
- **已知限制**：中文输入法候选框的定位仍沿用旧面板的近似固定坐标（未按当前卡片位置精确跟随），后续可细化；面板内未实现鼠标点选/拖选重定位光标。

---

## 34. 面板文本输入修复：点击其他位置退出、便签清空/完成可用

提交：本提交

- **便签「清空 / 完成」按钮**：面板便签编辑态下，顶栏「清空」「完成」之前因 `HandlePanelWidgetClick` 的便签分支无条件重新进入编辑而失效。现按编辑态判断命中顶栏按钮区域：清空清空正文并复位光标、实时持久化；完成调用 `PanelWidgetTextCommit(true)` 退出编辑。点击正文保持编辑不再重置光标。
- **天气「必须回车才确认」+ 点击其他位置退出**：天气城市输入改为「回车才写回」；点击组件区空白、其他组件、组件区以外或按 Esc 均退出输入框且**不写回**（`PanelWidgetTextCommit(false)`）。`HandlePanelWidgetClick` 在命中非当前编辑卡片或落空时先结束上一个编辑；通知中心组件区点击分支改为无论是否命中卡片都按 `PanelWidgetTextMode()` 决定进入/退出编辑并同步 `m_panelTextEdit` 与 `WS_EX_NOACTIVATE`。
- **涉及文件**：`src/ui/DesktopWidgetsWindow.{h,cpp}`、`src/ui/NotificationCenterWindow.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed；隔离实例实测：便签输入后点「清空」正文清空（`config.quickNote` 置空）、点「完成」正文保留并退出编辑（`quickNote=初始便签HELLO`）；天气输入「错误城市」后点击组件区空白，输入框消失、面板保持打开且 `weatherCity` 仍为原值（未被确认）。

---

## 35. 三态直切修复 + 面板右键菜单统一 + 月历铺满改版

提交：本提交

- **三态直切（桌面 → 面板）**：`DockWindow.cpp` 的 `WidgetsChanged` 只比较 `id/type/enabled/transparent/stackId/stackOrder/size/x/y`，漏了 `place`。设置里把组件从「桌面」直接切到「面板」只改 `place`，差异检测认为无变化 → 不置 `kSuiteWidgets` → `DesktopWidgetsWindow::Configure` 不重建，桌面实例残留；先切「关闭」再切「面板」时因 `enabled` 变化会被检测到，故能生效。现补上 `place` 比较，直切即销毁桌面实例并重建面板组件库。
- **面板右键菜单统一**：`DesktopWidgetsWindow::HandlePanelWidgetContextMenu` 去掉原生 `CreatePopupMenu/TrackPopupMenu`，改与桌面组件同一套 `ContextMenuWindow` 自绘毛玻璃菜单；`ContextMenuSource` 新增 `PanelWidget`。菜单项与动作不变（天气刷新 / AI 配置 / 文档切换与打开 / 剪贴板清空 / 音乐播放器 / 在设置中管理），异步回调内按配置 `id` 重新查找实例，避免 UAF。
- **菜单与面板焦点**：`ContextMenuWindow` 在失活时会自隐藏，而通知中心默认 `WS_EX_NOACTIVATE`，直接弹出会在 1 帧内被自身 `WA_INACTIVE` 收起。现在右键组件区时先把面板临时切成可激活窗口并置前，再置 `m_contextMenuOpen`、弹菜单；新增 `SetContextMenuVisibleQuery`（Dock 注入 `m_contextMenu.IsVisible()`），`WM_ACTIVATE` 失活时只要菜单仍可见就不隐藏面板，规避「旧菜单关闭回调」与「新菜单打开」的时序竞争；菜单关闭回调 `SetContextMenuOpen(false)` 在非编辑态恢复 `WS_EX_NOACTIVATE`，且若前台已不属于本进程（用户点了面板外）补一次隐藏。
- **月历组件（桌面与面板共用绘制体）**：头部改为「2026年12月」主标题 + 「丙午年 · 马年」农历年副标题（取当月 1 号干支/生肖）；右侧导航改为 `‹ 今天 ›`（今天=跳回当前月份，新增命中区）。日期网格由「只画本月、5 行 24.5px」改为 **6 × 7 满格铺满卡片**：前后补相邻月日期并灰显、每格日期下方显示农历（初几/月名），节气与节日红字，今天为蓝色圆角胶囊 + 白字；行高按 `kCalGridTop=58 / kCalGridBottom=208` 均分。头部导航几何抽成 `CalendarNavRects`，绘制、面板命中、桌面命中三处共用，桌面命中先把小/中/大档位坐标换算回设计 DIP，避免三档尺寸下点击漂移。
- **涉及文件**：`src/dock/DockWindow.cpp`、`src/ui/ContextMenuWindow.h`、`src/ui/DesktopWidgetsWindow.{h,cpp}`、`src/ui/NotificationCenterWindow.{h,cpp}`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。隔离实例（calendar 设为面板）截图确认：头部农历年与 `‹ 今天 ›` 正常，网格 6 行铺满、相邻月灰显、大雪/冬至/圣诞/元旦等红字、今天 10 号蓝色胶囊；点「›」翻到 2027 年 1 月（丙午年 · 马年、元旦/小寒/腊八/大寒/除夕/春节/立春红字），点「今天」回到 2026 年 12 月；右键日历卡弹出 `MacDockContextMenu` 自绘毛玻璃菜单（非 `#32768`），面板保持打开。三态直切为差异检测补一个字段，建议真机在设置页「桌面→面板」再确认一次。

---

## 36. 月历日期点选（桌面与面板）

提交：本提交

- **日期格可点选**：月历组件此前只有 `‹ 今天 ›` 可点，网格本身无交互。现在点任意日期格即选中该日：今天保持实心蓝胶囊白字不变，其他选中日画淡蓝圆角底 + 蓝色数字；再次点其他日期即切换选中。选中状态存在组件实例（`WidgetInstance::calSelYear/Month/Day`），初始化为今天。
- **相邻月自动翻页**：点到前后补位的灰显日期时，自动翻到对应月份并选中该日（与菜单栏日历弹窗的行为一致），不会出现「选了看不见的月份」。
- **命中几何**：新增 `CalendarCellDate(calYear, calMonth, cellIndex)` 统一换算 42 个格子的真实年月日（含相邻月），绘制、面板命中、桌面命中三处共用；列宽 `(卡片宽-28)/7`，纵向在 `kCalGridTop..kCalGridBottom` 六等分；桌面命中先把当前档位尺寸换算回设计 DIP 再判定。
- **涉及文件**：`src/ui/DesktopWidgetsWindow.{h,cpp}`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。隔离实例（面板档）截图确认：点 25 号出现淡蓝选中底；点本月 29 号只切换选中不翻月；点上一行灰显的 11 月 30 号自动翻到「2026年11月」且 30 号选中，今天 12 月 10 日仍在相邻月格显示蓝色胶囊。桌面档同法验证：点 22 号选中，点相邻 11 月 29 号翻到 2026年11月。

---

## 37. 月历选中样式对齐 macOS：蓝色描边环（今天仍为实心蓝）

提交：本提交

- **选中日描边而非填充**：上一版选中日用 22% 蓝色填充，在实际壁纸上呈现为灰蓝色色块，既不够醒目又容易和「今天」混淆。现按 macOS 参考改为 1.2 DIP 蓝色描边圆角环、不填充，选中日的公历数字与农历小字都转为蓝色；「今天」保持实心蓝胶囊 + 白字，两种状态一眼可分。
- **底色覆盖两行**：今天胶囊与选中环的圆角矩形统一为覆盖「日期 + 农历」两行（`y0+0.5 .. y0+24.5`、宽 `min(colW-8, 26)`、圆角 7），与参考中选中环包住日期与农历的观感一致，也避免环底边被农历文字压住。
- **涉及文件**：`src/ui/DesktopWidgetsWindow.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed；隔离实例面板截图：10 号为实心蓝胶囊白字（含初二），17 号为蓝色描边环、17/初九 均为蓝色，环完整不压农历。

---

## 38. 月历选中描边改为红色，数字与农历保持原色

提交：本提交

- **描边颜色**：选中日的圆角描边由蓝色（`blueB`，与「今天」同色）改为应用红色强调色 `#FF453A`（`redB`，95% 不透明），与今天的实心蓝胶囊彻底区分。
- **不再改文字颜色**：上一版会把选中日的公历数字与农历小字转蓝，现恢复为正常配色——数字用正文色、农历按「灰/节日红」原规则，选中态只多一圈红描边。
- **涉及文件**：`src/ui/DesktopWidgetsWindow.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed；隔离实例面板截图：17 号红描边环，「17」为正文白色、「初九」为原灰色；今天 10 号仍为实心蓝胶囊白字。

---

## 39. 通知中心面板改为 macOS 形态：整屏高、右/底贴边、整片磨砂

提交：本提交

- **高度**：`m_panelHDip` 由 `clamp(monH-64, 320, 640)` 固定 640 改为 `max(320, monH - 34)`，卡片从菜单栏下沿（`kPanelTopDip=34`）一直落到屏幕底部；不再随「640 上限」在桌面端留一大截空白。
- **贴边**：卡片宽度额外加一个圆角半径（`kPanelCornerDip=14`），窗口按「卡片右缘 = 屏幕右缘 + 14」摆放，右侧圆角落在屏幕外被裁掉，视觉上只剩左侧圆角；卡片底边贴屏幕底部（窗口下缘多出的 14 DIP 阴影区同样在屏幕外）。定位只夹左/上边界，允许窗口超出显示器右下边界。
- **材质**：模糊 30→48 DIP（`CreateFrostedBackdropBrush` 的引擎上限）、底色不透明度深色 0.36→0.56 / 浅色 0.48→0.62；圆角 22→14，D2D 外壳半径与合成裁剪半径统一为 `kPanelCornerDip`。不再像一块浮在角落的卡片，而是 macOS 通知中心那种整片磨砂、壁纸色隐约透出的长条。
- **涉及文件**：`src/ui/NotificationCenterWindow.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。隔离实例（2560×1600@150%，虚拟 1707×1067）PrintWindow 截图确认卡片高 1033 DIP（屏幕 1066、菜单栏 34），右侧/底部圆角已在屏幕外、左侧圆角保留；实屏截屏确认右缘与屏幕右边齐平、面板一直到底；面板内点日历 24 号红圈选中正常。
- **已知差异**：Windows 任务栏若未自动隐藏且为 topmost，会盖在面板最底部约 30 DIP 上（macOS 无此问题）；这属于系统 chrome 层级，未在本次处理。

---

## 40. 面板顶部按实际菜单栏高度贴齐（去掉固定 34 DIP 的缝）

提交：本提交

- **传入菜单栏高度**：`NotificationCenterWindow::Toggle/Show` 新增 `menuBarHeightDip`（默认 34）；DockWindow 打开面板时传 `m_menuBar.HeightPx() / m_dpiScale`（竖向菜单栏传 0），面板顶由此紧贴菜单栏下沿，底部仍贴屏幕底。
- **去掉固定常量**：删掉 `kPanelTopDip=34`，`m_panelHDip = max(320, 屏幕高 - 菜单栏高)`，定位 `top = 屏幕顶 + 菜单栏高 - 阴影边距`。菜单栏缩放配置变化时面板会自动跟随，不再有 3 DIP 的固定缝。
- **涉及文件**：`src/ui/NotificationCenterWindow.{h,cpp}`、`src/dock/DockWindow.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed；隔离实例菜单栏 31 DIP 时面板窗口高 1063（卡片 1035）、卡片顶正好在 31 DIP；实屏截屏确认顶部无缝、底部到底、左侧圆角正常。

---

## 41. 面板内小组件滚动区触底（去掉底部 14 DIP 空带）

提交：本提交

- **视口底边贴卡片底**：`NotificationCenterWindow::WidgetsBottomDip()` 由 `m_panelHDip - 14` 改为 `m_panelHDip`。绘制裁剪、滚轮滚动、拖拽排序命中都共用这个函数，滚动到底时最后一张组件卡直接贴到面板底边，不再留一条 14 DIP 的空带。
- **其余不变**：通知区底边仍保留 14 DIP 内边距，通知/组件 45% 切分基数不变，组件视口因此净增 14 DIP；左上/左下圆角仍由卡片裁剪几何保证。
- **涉及文件**：`src/ui/NotificationCenterWindow.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed；隔离实例面板启用天气/时钟/日历三张卡（内容高约 934 DIP > 视口），截图确认组件内容一直画到卡片底边、没有底部空白带。

---

## 42. 免打扰（专注）从通知中心移到控制中心

提交：本提交

- **控制中心新增专注胶囊**：第二行原「桌面收纳 / 桌面图标」两小格（各 70×52）合并为一枚「专注」胶囊（150×52，位于 184,168）：月亮图标 + 标题「专注」+ 副标题「免打扰已开 / 静默时段中 / 免打扰未开启」。激活时用靛紫渐变（#5E5CE6→#4B48D6）+ 白字，未激活为玻璃胶囊；点击直接开关 `notificationDndEnabled`，与通知过滤共用同一配置。
- **水晶球一排换位**：原「自动隐藏 / 小组件」两球改为「桌面收纳 / 纯净桌面」（文件夹、显示器图标），沿用原有开关逻辑。自动隐藏与小组件不再出现在主面板（设置里仍有入口）。
- **通知中心去掉免打扰**：删除顶部「免打扰模式」开关胶囊，「刷新」「全部清除」改为左右各半（24..172 / 180..328）；横幅右键菜单移除「开启/关闭免打扰模式」项。空态文案仍可提示已开启免打扰/静默时段。
- **代码清理**：`ControlCenterWindow::State` 增加 `dndEnabled/quietHoursActive`，`Callbacks` 增加 `onToggleDnd`；删除已无入口的 `onToggleSmartHide/onToggleDesktopWidgets` 回调与对应 State 字段。`NotificationCenterWindow` 删除 `ToggleDndCallback`，`SetSilenceCallbacks` 只保留静默单个应用的回调，`SetSilenceState` 保留给空态文案。
- **涉及文件**：`src/ui/ControlCenterWindow.{h,cpp}`、`src/ui/MacIcons.{h,cpp}`（新增 `DrawMoon` 月牙路径）、`src/ui/NotificationCenterWindow.{h,cpp}`、`src/dock/DockWindow.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。隔离实例（2560×1600@150%）实屏截图：控制中心第二行为「台前调度 + 专注」，五个球为 电脑热点/深色/夜览/桌面收纳/纯净桌面；点击专注后胶囊变紫、副标题变「免打扰已开」，关闭再打开仍保持；通知中心头部只剩「刷新 / 全部清除」两个等宽按钮。

---

## 43. 并入另一会话的 Dock 双分隔条改动（左线 + 尾线）

提交：本提交

- **左线 + 尾线**：`DockWindow::EnsureSeparator` 由「有固定区 + 有右侧内容就插一条」改为两条线——左线在固定区（访达/启动台/固定应用）之后；尾线在有运行中应用、且右侧有缩略卡/右侧模块时，插在右侧内容之前。数量或位置不对时统一移除全部分隔条后按需重建，避免误删左线或尾线。
- **运行应用插入点**：新增 `RecentRegionEndIndex()`，`SyncRunningApps` 新运行应用插到尾部线之前（而不是右侧模块之前）；拖拽运行区图标时，左线改为按 `PinnedRegionEndIndex()` 精确定位，可拖范围也以 `RecentRegionEndIndex()` 为上限。
- **来源**：并入 `D:\MacOS\integration-405` 工作区另一会话未提交的改动；同批里的日历周首改周日、农历小字、今天蓝色圆角底等改动在 main 已有对应实现（后续面板改版），未重复合入。
- **涉及文件**：`src/dock/DockWindow.{h,cpp}`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed；真机底栏截图确认分隔条位于固定应用与右侧「时钟/下载/废纸篓」模块之间；当前没有未固定运行应用，尾线与运行区插入点的实际场景未单独截图。

---

## 44. 通知中心头部改版：× 两步清除、去掉顶部按钮与「小组件」标题

提交：本提交

- **右上角清除按钮两步操作**：头部右侧只保留一枚圆形玻璃按钮，收起态显示「×」（13pt，空列表时变灰且不可点）；点一下展开成 96 DIP 宽的「全部清除」胶囊，再点才执行清除；展开后点面板其他位置自动收起，避免误触。清除仍走原来的 240Hz GPU 卡片左滑瀑布动画。
- **顶部按钮区移除**：删除原「刷新」「全部清除」两枚等宽胶囊（24..172 / 180..328）及「刷新」入口；`RefreshNotifications` 保留 Show 时的异步拉取与动画帧内的自动刷新，不再由界面按钮触发。
- **头部收紧**：`NotifTopDip()` 116→58，标题「通知中心 (N)」上移到 24,22，与右侧按钮同一行，通知列表从 58 DIP 开始。
- **去掉「小组件」标题**：通知区与面板内小组件之间不再画分组标题，`WidgetsTopDip()` 间距 26→14，避免留下一条空带。
- **涉及文件**：`src/ui/NotificationCenterWindow.{h,cpp}`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。隔离实例（2560×1600@150%）真机鼠标点击验证：收起态右上是「×」；第一次点击展开为「全部清除」胶囊；第二次点击后列表清空、标题变「通知中心 (0)」并显示空态卡；PrintWindow 截图确认头部只剩标题 + 清除按钮、通知与小组件之间无「小组件」标题。

---

## 45. 通知中心按 macOS 改为流式布局 + 同应用分组 + 每组全部清除

提交：本提交

- **流式布局**：通知与面板内小组件改为同一条纵向流，小组件紧跟在最后一条通知下方（间距 14 DIP），通知变多时把小组件往下推；两者共用同一个滚动弹簧和一个 `maxScroll`，不再有独立的小组件滚动区。空列表时小组件上移到空态卡下方。
- **同应用分组**：以应用名（小写）/appId/exePath 为组键，系统通知兜底 `__system__`；同一应用的多条通知只显示最新一条，卡片底部露出两层堆叠边（额外 8 DIP 装饰高度，不计入正文），应用名后显示「· N 条」。点收起态卡片正文展开整组（所有条目平铺）；展开后组顶悬停胶囊变为「收起」，点击收拢。
- **每组全部清除**：收起态组顶悬停胶囊为红色「全部清除」，点击只移除该组全部通知并收起展开态；原有头部「全部清除」仍清空全部。移除后布局与小组件位置立即重算。
- **多应用排序**：沿用 `SortNotificationsNewestFirst`（到达时间倒序、同时间按 id 倒序），组顺序取各组首条出现顺序，因此多个应用之间按最新一条通知的到达时间倒序排列。
- **布局与命中**：`NotificationLayout` 的卡片测量新增 `extraBottomDip`，卡片总高度计入堆叠装饰但仍保持 8 DIP 卡间距、零重叠；命中测试按组顶卡片与组内真实条目区分，滚轮在任意位置都驱动统一滚动。
- **涉及文件**：`src/ui/NotificationCenterWindow.{h,cpp}`、`src/ui/NotificationLayout.h`、`tests/LayoutTests.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed（新增用例：`extraBottomDip` 计入卡片高度且不侵占卡间距）。隔离实例（2560×1600@150%）用 PowerShell 发送 9 条测试通知截图确认：收起态显示「Windows PowerShell · 9 条」加堆叠边、其它应用单条平铺、小组件紧跟末条通知；展开后 9 条平铺、小组件被推到面板折叠线以下；滚轮上滚时通知滑入头部下方、小组件跟随进入可视区；点击组顶「全部清除」后条目数由 8 降为 3、小组件随之上移。

---

## 46. 并入另一会话台前调度最小化飞向左栏改动

提交：本提交

- **最小化飞向左侧条**：台前调度开启时，用户点最小化、点 Dock 图标收起、或窗口收到外部最小化事件，都播放「旧窗口缩向左侧最近应用条卡片槽位」的单向过渡，并同步最小化真窗口；关闭台前调度时回退到底部 Dock 沙漏。新增 `StageManager::AnimateMinimizeToStage(HWND)`，按监视器复用飞行层（`EnsureFlySurfaceForMonitor`），飞行期间用纯缩放平移代替 3D 透视，避免大窗口透视变形。
- **活动应用全部最小化**：窗口全被收起的活动应用在左侧条补一张卡片（`RebuildCards`），点击卡片或 Dock 图标可重新飞回；该卡不改变舞台选择状态，只用于恢复入口。
- **最小化事件去重**：台前调度先一步静默收起窗口时，Dock 的窗口事件回声不再补播沙漏；`TriggerMinimizeTrailForHwnd` 用「最近被调度收起 + 当前是否在飞行」区分用户主动最小化与自动收纳。
- **Dock 分隔条**：运行应用插入点改用 `RecentRegionEndIndex()`，新应用插到尾部线之前；拖拽运行区图标时左线按固定区结束位置精确判定。与条目 43 已并入的左线 + 尾线实现一致，合并时保留现有实现，未重复引入。
- **合并去重**：另一会话工作区里的 Dock 日历周日开头、桌面/面板月历农历小字与今天蓝色圆角底，在 main 已有等价实现（条目 38～44 的面板改版），本次合并保留 main 版本，未重复改动。
- **涉及文件**：`src/stage/StageManager.{h,cpp}`、`src/dock/DockWindow.{h,cpp}`（其中 DockWindow 仅保留台前调度相关新增，分隔条部分沿用 main）。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。真机最小化动画与左侧条收发卡行为需在台前调度开启时手动点验（见待办）。

---

## 47. 通知中心空列表不再占位，小组件直接顶到顶部

提交：本提交

- **空态不占位**：无通知时不再绘制 184 DIP 的空态卡，`NotifContentHeightDip()` 返回 0，面板内小组件从通知列表起点（`NotifTopDip()`，58 DIP）开始绘制，和标题行只留原有 10 DIP 间隙；通知与组件之间的 14 DIP 间隔只在两者都有内容时保留。
- **滚动高度**：空列表时 `maxScroll` 只按小组件自身高度计算，组件超出面板仍可滚动；清除通知时不再强制把滚动位置归零。
- **兜底提示**：只有面板内也没有配置小组件时，才在顶部画两行状态文字（「暂无未读系统通知」/「MacDock 会实时接管…」或免打扰提示），不画卡片、不占布局高度。
- **涉及文件**：`src/ui/NotificationCenterWindow.cpp`（顺带删除一个未使用的局部变量）。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。隔离实例（2560×1600@150%）在 14 条通知时点头部「全部清除」清空后 PrintWindow 截图：头部「通知中心 (0)」下方直接是天气组件，无空态卡、无空白占位；有通知时组件仍紧跟末条通知。

---

## 48. 台前调度：修正显示桌面动效、左侧条落点与卡片数量上限

提交：本提交

- **显示桌面动效**：台前调度开启时，显示桌面不再让每个窗口各播一次底部 Dock 沙漏/左侧飞行（逐窗并发、互相打断）；改为领衔（原前台）窗口飞向左栏卡片，其余窗口整批收起。`NotifyShowDesktopHidden` 同时把这批窗口记为“调度收纳”，Dock 收到逐窗最小化回声时不再补播动画。
- **左侧条落点**：`AnimateMinimizeToStage` 的落点改为用当前监视器与菜单栏偏移现算左侧条原点，不再依赖 `UpdateStripPlacement` 的缓存——该缓存只在左侧条已有卡片时更新，无卡片时会停留在 (0,0)，把飞行终点算到屏幕左上角。预测卡片数也按 `stageManagerMaxGroups` 上限计算。
- **结束后立即摆卡**：最小化飞行结束（`FinishFlySwapAndCommit`，仅收缩方向）时立即 `CheckAutoHide()` + `RebuildCards()`，卡片与左侧条在动画结束就位，不再需要鼠标移入左侧触发区才“落下来”。
- **卡片数量上限**：显示桌面托管补卡、全最小化活动应用补卡都可能让数量超过设置值；现在补卡后统一按 `stageManagerMaxGroups`（3~7）截断，优先保留可点回的卡片，不再出现“设置 5 张显示 6 张”。
- **涉及文件**：`src/stage/StageManager.cpp`、`src/dock/DockWindow.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。空卡片缓存导致落点 (0,0)、补卡突破上限为代码审查确认的成因；显示桌面与左侧条动画需真机复验（见待办）。

---

## 49. 台前调度回显：卡片上限外仍从左侧飞入、显示桌面补卡与回显最后窗口

提交：本提交

- **上限外应用仍从左侧飞入**：左侧条显示名额受 `stageManagerMaxGroups` 限制时，从 Dock 点击不在显示名单里的应用，原先用 `(14,12)` 的合成卡片起点，飞行层可能无效而直接弹窗；现在按当前监视器与菜单栏偏移合成“第一张卡片槽位”作为起点，快照也改为在该应用任意窗口的快照里查找，保证仍从左侧条位置飞入。
- **显示桌面补卡优先占位**：显示桌面藏下的应用卡片原先追加到列表尾部，卡片满额时会被上限直接截掉，导致“窗口没缩成卡片”“回显时左侧条闪一下”；现改为插到列表最前，优先占用显示名额。回显前先撤下这批卡片（新增 `NotifyShowDesktopRestoring`），再异步 `SW_RESTORE`，避免恢复期间卡片先留后删的闪动。
- **点桌面回显最后隐藏窗口**：显示桌面时若桌面已无可见窗口（例如用户手动把窗口都收进左侧条），不再直接返回；台前调度开启时回显最近一次飞向左栏的窗口（`LastStowedWindow()`，由 `AnimateMinimizeToStage` 记录）。
- **涉及文件**：`src/stage/StageManager.{h,cpp}`、`src/dock/DockWindow.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。三条均为真机交互路径，需按待办复验。

---

## 50. 台前调度最小化落点与卡片排序对齐，去掉“先偏高再落下”

提交：本提交

- **原因**：收缩动画的终点按“新卡片会排在第一张槽位”预测（`StageFirstCardTopYDip`），但动画结束后 `RebuildCards` 按 `recentOrder` 重新排序，刚收纳的应用可能被排到后面；卡片于是在动画终点下方一格或多格出现，表现为先落在偏高位置、再重新计算往下掉。
- **改法**：新增 `m_lastStowedKey`，在 `AnimateMinimizeToStage` 开始时记录本次收纳的应用；`RebuildCards` 在截断上限之前把该应用的卡片固定到列表首位。这样动画落点（第一槽位）与最终卡片位置一致，不再二次位移；也符合左侧条“最近退场应用在最上”的顺序。
- **涉及文件**：`src/stage/StageManager.{h,cpp}`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。真机最小化观感需复验（见待办）。

---

## 51. 台前调度最小化：收缩期间同步卡片布局并按真实卡片位置驱动落点

提交：本提交

- **原因**：最小化的“卡片模型重建”和“缩窗飞向左栏动画”是两条不同步的流程——飞行中 `UpdateApps` 直接延迟重建，`AnimateMinimizeToStage` 只在启动时算一次冻结的预测终点，`RedrawFlyOverlay` 每帧往这个固定坐标插值。于是最旧卡先被移除、其余卡让位，与缩窗图像落位发生在不同时刻，表现为“落点后又重新计算高度掉一下”。
- **收缩期间提交模型**：`UpdateApps` 的飞行守卫改为 `m_fly.active && !m_fly.shrinkToStage`，收缩动画进行中就允许重建（新卡插首位、超上限删最旧、其余卡片弹簧同步让位）；普通点卡片切换舞台的飞入（`shrinkToStage=false`）仍保持延迟，不受影响。
- **终点每帧对齐真实卡片**：`RedrawFlyOverlay` 在收缩分支里用 `m_lastStowedKey` 对应卡片的实时 `xDip/yDip` 现算 `outEndPx`，让缩窗图像与卡片落位在同一段运动、同一帧重合，不再“落点后再重排”。
- **涉及文件**：`src/stage/StageManager.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。动画观感需真机最小化复验（见待办）；被挤出的最旧卡目前仍为瞬间移除，淡出效果留作后续（方案 B）。

---

## 52. 台前调度最小化：收缩开始即插入卡片、落点与卡片位置逐帧一致

提交：本提交

- **条目 51 为什么没生效**：51 只是把 `UpdateApps` 的飞行守卫改成“收缩时允许重建”，但真正的问题在更上层——`DockWindow` 的窗口同步定时器在 `IsFlyAnimating()` 时**整段跳过** `SyncRunningApps()`（`DockWindow.cpp` 的 `kTimerWindowSync` 分支），`UpdateApps` 根本不会被调用。于是卡片仍要等落点后（`FinishFlySwapAndCommit`）才重建，表现为“最下面一张先消失 → 窗口缩成卡片落到最上面 → 落点后又整组重算高度掉一下”。
- **收缩一开始就插入卡片**：`AnimateMinimizeToStage` 在启动动画时立即把该应用按最终槽位并入左侧条模型（新增 `m_forcedInactiveKey` 预先放行正在收纳的应用），其余卡片同时弹簧让位；起飞卡片本身由 `launchingKey` 在栏目里隐身，不会与飞行层分身。
- **落点与卡片逐帧一致**：收缩期间在 `Step` 内把这张卡每帧钉死在它的 `targetYDip`（它隐身、弹簧没有观感价值），`RedrawFlyOverlay` 的飞行终点改用 `targetYDip` 而非弹簧当前值，保证缩窗图像落到的就是卡片最终所在位置。新建卡片时也不再给收纳卡加“从上一格滑入”的起始偏移（`snapStowed`）。
- **卡片不丢兜底**：`RebuildCards` 增加兜底——刚收纳的应用若因窗口同步延迟/新开窗口保护仍被当成活动组，只要其窗口确实都已最小化，也保留一张可点回的卡片，避免落点交接后卡片突然消失。
- **涉及文件**：`src/stage/StageManager.{h,cpp}`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。真机脚本驱动（2560×1600@150%、上限 5 卡）：单窗口应用（mspaint）最小化，日志显示飞行全程 `yDip == targetYDip == 197.3`、终点 `top == 350.0`，提交时 `stowedY == 197.3` 且卡片保留；已有卡片的应用（Antumi）同样由旧的 73.9（比目标高一整格）收敛到 197.3。注：多窗口应用只最小化其中一个窗口时不出卡（另一个窗口仍可见，属正确行为）。

---

## 53. 台前调度恢复：卡片即时更新、抑制恢复闪动、清理收纳游标

提交：本提交

- **背景**：按“操作 × 期望状态”表逐条审计（表与不变量见工作区 `ai/notes/stage-manager-state-model.md`），发现恢复相关三处与不变量不符。
- **卡片即时更新（I4 违例）**：`RebuildCards` 的“纯删除 220ms 沉降防抖”会把“应用被恢复/激活”导致的卡片移除也延迟 220ms，表现为恢复后卡片残留、随后才消失并整组回弹（即“卡片丢了一个 / 没更新 + 闪”）。现判断：若被移除的卡片对应应用已 `IsActive`（用户恢复操作），跳过防抖立即生效。
- **抑制恢复闪动（I6 违例）**：`ExitShowDesktop` 批量还原窗口时未抑制 DWM 原生恢复动画。现于 `NotifyShowDesktopRestoring` 内对该批窗口 `SuppressDwmTransitionFor`，`NotifyShowDesktopRestored` 统一还原（提前返回前也先还原，避免抑制泄漏）。
- **清理收纳游标**：应用被恢复后 `m_lastStowedKey/Hwnd` 未清空，后续重建的“兜底补卡 / 钉首位”仍可能引用它。现 `ActivateAppGroup` 命中即清空；显示桌面回显时同步清空。
- **涉及文件**：`src/stage/StageManager.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。桌面点击在本机自动化中被 MacDock 自身 `MacDockInputWindow` 覆盖、合成点击到不了 `Progman`，恢复类改动需真机点验。

---

## 54. 台前调度：Dock 唤起无卡（历史）应用从循环槽位滑出

提交：本提交

- **需求**：点击 Dock 图标唤起一个当前没有左侧卡片的应用（超出 `stageManagerMaxGroups` 显示名额的历史应用）时，原先要么固定从第 1 槽位飞入，要么因抓不到窗口快照而直接无动画弹出。期望：按“隐藏卡循环叠在可见槽位之后”的规则，从该应用概念卡片所在槽位滑出。
- **循环槽位**：在全部非活动（已最小化）应用里按“最近使用→最旧”取 1 起排名 `rank`，起点槽位 = `(rank-1) mod 上限`（0 起）。例：上限 5、共 13 个应用组，倒数第 8 个从第 3 槽位滑出、倒数第 12 个从第 2 槽位滑出。起点 y 复用当前可见卡组的居中基准 + `slotIdx × 124 DIP`（卡高 104 + 间距 20），与该槽位实际卡片对齐。
- **无快照兜底**：历史窗口常已最小化、`CaptureWindowThumb` 抓不到画面；新增 `ComposeIconCardBitmap`，把应用图标等比居中、预乘合成到卡片比例（144×104 DIP）的不透明深色底板（与卡片底色一致）上作为飞行缩略图。飞行层以 `ALPHA_MODE_IGNORE` 绘制，故必须用不透明底板，避免透明区被当成黑色块。这样一定播放“从左侧卡片滑出”，而不是 `StartFlySwapTransition` 因 `inSnap`/`outSnap` 皆空直接返回 false。
- **涉及文件**：`src/stage/StageManager.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。槽位映射已按用户给出的“倒数第 8→第 3、倒数第 12→第 2”核对；实际观感需真机点 Dock 复验（见待办）。

---

## 55. 台前调度：显示桌面回显时卡片“丢一张再回来”的翻转修复

提交：本提交

- **现象**：手动最小化后点桌面回显，窗口能显示，但左侧条卡片会先少一张、约 200ms 后又回来（表现为“卡片丢了一个、没有更新”）。
- **日志定位**（临时诊断，已移除）：`ExitShowDesktop` 的 `NotifyShowDesktopRestored` 在 `SW_RESTORE` 后立即清空 `m_restoringKeys` 并重建；但 `SW_RESTORE` 是异步的，此时窗口往往仍是 `IsIconic`。紧接着的重建把“正在回显、仍最小化”的领衔应用当成普通最小化重新补一张卡插到首位，把刚顶上来的下一张卡挤出（日志：`.513` 卡片={antumi+其余 4} → `.515` 变成={记事本+原来 4} → `.760` 才变回 5 其余）。
- **改法**：回显抑制改为“持续到窗口真正可见”：`NotifyShowDesktopRestored` 只清 `m_desktopHiddenKeys`，保留 `m_restoringKeys` 并排一次 60ms 后的重建；`RebuildCards` 在应用任一窗口 `IsWindowVisible && !IsIconic` 后才逐键解除抑制；新增 `m_restoringDeadlineMs`（2s）兜底，防止恢复失败导致卡片永久缺席。关闭台前调度时一并清理这些状态。
- **涉及文件**：`src/stage/StageManager.{h,cpp}`、`src/dock/DockWindow.cpp`（仅移除诊断日志后回到原逻辑）。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。用热角（临时开启，验完已恢复配置）复现同一路径：修复前卡片集合在回显 2ms 后翻转，修复后 `restoring` 保持到窗口可见，卡片由 `{antumi+其余 4}` 直接变为 `{其余 5}`，不再插回被恢复应用、不再挤掉顶上的卡。

---

## 56. 台前调度：手动最小化→点桌面回显后左侧卡片“少一张且不更新”的根因修复

提交：本提交

- **现象（用户区分）**：`点击桌面隐藏→点击桌面显示` 卡片正常；但 `手动最小化窗口→点击桌面显示` 后窗口虽能显示，左侧条却少一张卡且不再更新。
- **两条路径差异**（这是用户问的关键，已核实）：前者走 `ShowDesktop()`→`NotifyShowDesktopHidden`→`ExitShowDesktop()`→`NotifyShowDesktopRestoring/Restored`，是整批隐藏/整批 `SW_RESTORE`，且带 `m_restoringKeys` 抑制——窗口真正可见前不给该应用建卡；后者走 `ShowDesktop()` 的“空桌面分支”`LastStowedWindow()`→`RestoreOrActivateWindow`→`ActivateAppGroup`→`StartFlySwapTransition`（飞入），此前**没有** `m_restoringKeys` 抑制。
- **根因**：`SW_RESTORE` 是异步的。飞入结束后的延迟重建（`Step` 里 `m_deferredUpdateAfterFly` 分支）在较慢的机器上可能仍在窗口 `IsIconic` 时执行；`RebuildCards` 的“活动组全部窗口已最小化 → 补一张可点回卡片”逻辑于是给这个**正在恢复、尚未可见**的应用补了一张卡，把一张真实后台卡挤出上限；且恢复可见后没有再一次收敛重建，于是稳定停在“少一张、不更新”。本机恢复很快，延迟重建时窗口已可见，故单纯复现不到；但该机制在代码层确定存在。
- **改法（Flow B 接入 Flow A 同一套抑制）**：
  1. `ActivateAppGroup` 在被激活应用“当前无任何可见窗口”（即从最小化回显）时，把其 key 并入 `m_restoringKeys`，设 `m_restoringDeadlineMs=now+2000` 兜底；窗口可见后由 `RebuildCards` 顶部逐键解除。
  2. `RebuildCards` 的 restoring 清理中，若清理后仍有键（异步恢复未落地），排一次 `m_desktopHiddenRebuildDueMs=now+120` 的复检（由 `Step` 消费），窗口一经可见即解除抑制并按最新可见性收敛，确保最终卡片集合权威；2s 截止兜底终止。
- **涉及文件**：`src/stage/StageManager.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。带临时诊断的等价构建上，用“记事本置前→最小化→空桌面回显”连续 6 轮压测：每轮卡片集合始终为 5 张（最小化阶段 `{记事本+4}`，回显阶段 `{5 张真实后台卡}`），回显期间日志可见 `restoring={记事本}` 生效、不再插回被恢复应用、不再挤掉顶上的卡；6/6 无 <5 张、无 4 张提交。移除诊断后行为不变。

---

## 57. 台前调度：左侧条“少一张且不更新”的真正根因——重复键占满上限名额

提交：本提交

- **背景**：第 56 条把回显路径接入 `m_restoringKeys` 抑制后，用户坚持“必定复现”，要求用真实点桌面流程复测。用真实入口 `ToggleShowDesktop()`（等价空白桌面点击，走 `ShowDesktop/ExitShowDesktop/RestoreOrActivateWindow` 全状态机）加临时日志复现，抓到决定性证据：`RebuildCards` 里 `inactive={code.exe,code.exe,idea64.exe,typora.exe,feishu.exe}`——**同一应用 `code.exe` 在 `recentOrder` 里出现两次**，`InactiveGroups(5)` 按“排序取前 5”把它算成两个名额，但建卡循环按应用去重，第二个重复项只能建一张卡（或该键已失效直接跳过），于是 `cards` 只有 4 张。每次重建都如此 → “少一张且不更新”。
- **根因**：`StageSelectionLogic::InactiveGroups(maxGroups)` 只做“按 recentOrder 排序取前 N”，不感知应用是否真有窗口、也不去重；`recentOrder` 里一旦出现重复/失效键（同一应用两个 key 变体，或历史残留键），它就会占掉一个显示名额却产不出卡片，使左侧条永远比上限少一张。
- **改法**：
  1. `RebuildCards` 取候选时改为 `InactiveGroups(m_maxGroups + 8)`（多取 8 个余量），随后新增“按可建卡的应用过滤并去重、再截到上限”的一步：逐键解析到 `TrackedApp`，要求存在至少一个存活窗口（`IsWindow`），并按应用 `key` 去重，取满 `m_maxGroups` 个唯一应用为止。这样重复/失效键不再占用名额，被挤掉的真实后台卡会被补回。
  2. `StageSelectionLogic::InactiveGroups` 的内部上限由 `clamp(...,1,8)` 放宽到 `clamp(...,1,64)`，允许调用方索取足够多的候选（其余调用仍传 `maxGroups`，行为不变；单测 `InactiveGroups(5)` 不受影响）。
- **与第 56 条的关系**：56 条的抑制仍保留（防止慢速 `SW_RESTORE` 期间给正在恢复的应用多补一张卡，属另一类瞬态），但用户所见的**持续少一张**是本次的重复键问题，已由本条修正。
- **涉及文件**：`src/stage/StageManager.cpp`、`src/stage/StageLogic.h`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed（含 `InactiveGroups` 相关用例）。用真实入口 `ToggleShowDesktop()` 复测：修复前日志 `inactive` 有重复 `code.exe`、`cards` 仅 4 张；修复后 `inactive` 与 `cards` 均为 5 个不重复应用（`explorer,code,idea64,typora,feishu`），截图确认左侧条为 5 张。真实鼠标点桌面受本机 Antumi 常驻前台与桌面图标影响不稳定，故以 `ToggleShowDesktop()` 这一真实入口驱动同一状态机复测。

---

## 58. 通知中心面板透明化、卡片浓度控制与小组件参数联动

提交：本提交

- **面板底图全透明**：`kPanelShowGlassBackground` 改为 `false`，`GlassSurfaceWindow` 新增 `SetCardBackgroundVisible(false)`，面板只保留前景 D2D 内容，毛玻璃底图、描边、着色与投影全部隐藏；通知卡片另用与面板同色的 `CardFallbackTint` 底垫，卡片自身观感不变（用户要求「只改面板底图，卡片背景不改」）。
- **通知卡片/卡片组浓度可调**：`DockConfig` 新增 `notificationCardOpacity`（默认 0.60，0~1），设置「通知」页新增「通知卡片背景浓度」滑杆（`kCtrlNotifCardOpacity=118`）；`NotificationCenterWindow::SetCardOpacity` 同步重绘单卡与同应用叠层，叠层边缘与卡片底垫透明度按浓度缩放，0% 时整叠全透、100% 实心。
- **小组件参数作用到通知中心面板**：面板组件改由 `m_config.widgetOpacity/widgetTransparent/desktopWidgetsEnabled` 驱动，去掉之前面板内强制透明/最低 0.36 的覆盖；「启动桌面小组件系统」关闭时面板组件一并清空；小组件背景浓度上限由 85% 放宽到 100%，`GlassSurfaceWindow` 着色 alpha 上限相应由 0.96 放宽到 1.0。
- **删除通知中心顶部标题行**：不再绘制「通知中心 (N)」与右上角清除按钮，`NotifTopDip` 58→14，通知列表整体上移，首张卡片直接从顶部开始；顶部「全部清除」点击区随之删除（单条清除走卡片 ×，整组清除走组顶悬停胶囊）。
- **通知卡片右击菜单玻璃化**：原生 `TrackPopupMenu` 白框替换为项目 `ContextMenuWindow`（新增 `ContextMenuSource::NotificationCard`），`NotificationCenterWindow` 暴露 `SetNotificationMenuSource`，DockWindow 组装「定位并打开窗口 / 静默应用的所有通知 / 清除此条通知」三项；右键时临时激活面板并在菜单关闭后恢复 `WS_EX_NOACTIVATE`。
- **涉及文件**：`src/app/Config.{h,cpp}`、`src/dock/DockWindow.cpp`、`src/render/GlassSurfaceWindow.{h,cpp}`、`src/ui/ContextMenuWindow.h`、`src/ui/DesktopWidgetsWindow.{h,cpp}`、`src/ui/NotificationCenterWindow.{h,cpp}`、`src/ui/SettingsWindow.cpp`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed；截图核对：面板底图无边框无投影、卡片底色随滑杆 0%/40%/100% 变化、小组件浓度 85%→100% 生效、关闭小组件总开关后面板组件消失、标题行删除后首卡贴顶、右击卡片弹出深色玻璃菜单且面板不消失。

---

## 59. 通知组展开/收起/全部清除交互改造（组顶开关 + 组末收起）

提交：本提交

- **现状问题**：分组已有（按应用聚成一叠、点组顶展开），但「收起」放在展开组组顶卡片的悬停胶囊里，且只在悬停时出现，用户找不到；展开后组顶又只剩「收起」，导致整组清除在展开状态无入口。
- **交互调整**：
  1. 组顶悬停胶囊在收起、展开两种状态都显示「全部清除」，点击清掉该应用整组；不再占用组顶做收起（与 macOS 一致）。
  2. 展开组最后一张卡片底部预留 34 DIP 常驻「收起」行，绘制 72×24 DIP 居中玻璃胶囊（`kShowLessRowDip/kShowLessPillWDip/kShowLessPillHDip`），始终可见、悬停高亮，点击折回一叠（对应 macOS Show less）。
  3. 展开态组顶卡片恢复为普通通知：与组内其他条目一样，单击打开对应应用/详情；最新一条也能直接单击打开。收起只走组末「收起」行（与 macOS 一致，方案 B 经实测后撤回）。
  4. 收起后固定把滚动归零、回到列表最上面，不再计算该组位置。必须显式置 `m_scrollingAnim=true` 才会推进滚动动画，否则只设 target 不生效。
- **实现**：`CardVisualSlot` 新增 `groupBottom/showLessDip/hoverShowLess`；`SyncCardSlots` 判定组末并把 `showLessDip` 并入布局 `extraBottomDip`（复用收起态叠边的预留机制）；单卡绘制在 `mainH` 之外画收起胶囊、卡片底只铺到 `mainH`；`WM_MOUSEMOVE`/`WM_MOUSELEAVE` 维护悬停；`WM_LBUTTONUP` 先拦截收起行命中，再处理组顶开关、整组清除与单条 ×；新增 `CollapseNotificationGroup` 统一收起与滚动锚定。
- **涉及文件**：`src/ui/NotificationCenterWindow.{h,cpp}`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。实机截图确认：①展开多条目组并滚到底部，最后一张卡片下方出现居中「收起」；②展开后组顶卡片恢复为普通通知，单击打开对应应用/详情、面板关闭，最新一条也能单击打开；③点组末「收起」折回一叠后滚动固定回到列表最上面（Antumi 组重新成为首条），不再计算组位置；④组顶悬停仍显示「全部清除」。

---

## 60. 修复通知卡片第二次右键会关闭通知中心

提交：本提交

- **现象**：通知卡右击能弹出玻璃右键菜单，但菜单开着时在另一张卡片上再次右击，通知中心被关掉；应保持打开并弹出新菜单。
- **根因**：右键临时激活面板（去掉 `WS_EX_NOACTIVATE`）并置 `m_contextMenuOpen=true`；菜单关闭回调 `SetContextMenuOpen(false)` 只看前台窗口 PID，若不属本进程就 `Hide`。旧菜单关到新菜单开的瞬间焦点还没切回本进程，PID 判断误判为「面板失焦」而隐藏面板。
- **改法**：`SetContextMenuOpen(false)` 在 `fgPid != GetCurrentProcessId()` 之外，再用 `GetCursorPos`+`GetWindowRect` 判断光标是否仍落在面板矩形内；只要光标在面板上（例如在另一张卡片再右键）就保持面板打开，仅点面板外才补隐藏，随后照常恢复 `WS_EX_NOACTIVATE`。
- **涉及文件**：`src/ui/NotificationCenterWindow.{h,cpp}`。
- **验证**：Release 编译通过，`LayoutTests` 1/1 Passed。自动化实测：打开通知中心后在第一张卡片右键，面板保持可见（`after1=True`）；菜单开着时在第二张卡片再次右键，弹出新菜单且面板仍可见（`after2=True`），截图 `v12_rc1.png`/`v12_rc2.png` 确认两次右键菜单均为玻璃样式、通知中心未关闭。

---

## 验证方式

- 每次改动后执行 `powershell -File .\build.ps1`（Release 增量编译）与 `build/Release/LayoutTests.exe`。
- 当前基线：编译通过，`LayoutTests` 全部通过；界面类改动（显示桌面两模式、左栏建卡、面板交互）需在真机手动点验。
- 本仓库不发布二进制；部署脚本、验证脚本与过程记录统一放在工作区的 `ai/` 目录，不进入仓库。