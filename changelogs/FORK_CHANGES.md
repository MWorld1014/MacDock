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

## 验证方式

- 每次改动后执行 `powershell -File .\build.ps1`（Release 增量编译）与 `build/Release/LayoutTests.exe`。
- 当前基线：编译通过，`LayoutTests` 全部通过；界面类改动（显示桌面两模式、左栏建卡、面板交互）需在真机手动点验。
- 本仓库不发布二进制；部署脚本、验证脚本与过程记录统一放在工作区的 `ai/` 目录，不进入仓库。