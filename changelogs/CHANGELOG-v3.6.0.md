# MacDock v3.6.0 正式版更新日志

> 发布日期：2026-11-30 · 开发者：**爱运动的Cc**  
> 官方主页：<https://macdock-win.pages.dev>

## 五大核心顽疾根治 + 两轮真机对抗加固

本次 **v3.6.0 正式版** 聚焦主力桌面长期稳定性与高频真实痛点，完成微信 4.x 唤醒协议根治、锁屏解锁修饰键门闩、QQ 音乐 / SMTC 零轮询重塑、游戏模式自定义名单（含反作弊零句柄穿透）与桌面小组件/便签全链路防重置五大升级，并经过两轮对抗审计与 Session 1 全链路真机实测。

### 1. 微信 4.x / 通讯与代理软件精准直唤（永不新开登录窗）
- **微信 4.x 原生托盘协议精确适配**：新增 `TrayWakeLogic` 统一识别微信 4.x 托盘回调窗（`WxTrayIconMessageWindow`），精准发送 `0x8385` + `NOTIFYICON_VERSION_4` `NIN_SELECT (0x0400)`；同时保留网易云等未知协议禁盲发防崩防线。
- **双路直唤与严禁重拉登录窗**：无论是底部程序坞（Dock）还是顶部 Finder 菜单栏点击微信、QQ/TIM、千牛、企业微信、钉钉、飞书、Clash/v2rayN/Karing 等常驻软件，进程存活期间绝对禁止再次拉起可执行文件新开登录窗；新增隐藏真主窗直唤兜底并过滤微信 4.x `175×197` 隐藏辅助窗。

### 2. 锁屏（Win+L）解锁后 1-9 与输入法选词彻底防误触
- **实时硬件键态 + 锁屏门闩双保险**：低级键盘钩子忽略输入法 `VK_PROCESSKEY`，引入 `ReconcileWinKeyState` 实时核对 `GetAsyncKeyState(VK_LWIN/VK_RWIN)` 与 **`requireFreshWinDown` 锁屏门闩**——锁屏、解锁或休眠唤醒后，在检测到全新物理 `Win` 键按下前，即使 Windows 内核状态异常卡键也彻底拦截 `1-9` 与中文输入法按 `1` 选词误启 Dock 应用。
- **系统会话事件即时复位**：动态接入 `wtsapi32.dll` 监听 `WM_WTSSESSION_CHANGE`（锁屏/解锁/登录）与 `WM_POWERBROADCAST` 休眠唤醒事件，毫秒级清空修饰键缓存。

### 3. QQ 音乐 / SMTC + 系统会话服务高 CPU 根治
- **常驻事件驱动重塑**：`MediaSession` 彻底移除高频轮询建线程与 `TimelinePropertiesChanged` 事件风暴，改用单常驻后台线程复用长生命周期 SMTC `SessionManager`，仅订阅核心切歌/播放状态事件并增加 `500–850ms` CAS 防抖与已绑定会话保活。
- **纯本地时钟追词**：独立灵动岛 `FastTickLyricTimeline()` 改为 100% 本地单调时钟平滑推进歌词，彻底消除对 Windows `NPSMSvc`（正在播放会话管理器服务）的高频跨进程 RPC 轰炸，打开 32 位 QQ 音乐时 `MacDock`、`MacDockIsland` 与 `NPSMSvc` 均恢复极低 CPU 占用。

### 4. 游戏模式自定义名单与反作弊零句柄穿透
- **设置页自定义游戏名单**：在「行为与游戏模式」新增「自定义游戏模式名单」（`gameModeApps` 持久化），支持选择 `.exe/.lnk` 文件、一键从当前运行中的窗口添加、单项移除与清空；名单内游戏处于前台时（含窗口化与无边框游戏），主 Dock 与灵动岛默认立即自动隐藏。
- **反作弊保护进程零句柄识别**：新增 `QueryProcessExeNameSafe` 三级查询链路（`OpenProcess` → 零句柄 `ntdll!NtQuerySystemInformation(88)` → `Toolhelp32`），完整穿透腾讯 ACE、Riot Vanguard、EAC、BattlEye 等反作弊权限剥离，确保大型网游 100% 精准命中隐藏。

### 5. 桌面小组件增删防重置与首击编辑体验加固
- **位置与便签全链路防覆盖**：移动桌面小组件（含堆叠组与 `WM_CAPTURECHANGED` 拖拽中断场景）、编辑桌面便签或通知中心便签后实时同步设置页快照；增删任意小组件前自动提交编辑中草稿，新建小组件优先寻找空白位，彻底告别添加/删除单个组件导致全部组件位置与便签被重置的问题。
- **跨线程首击直入编辑**：修复从其他软件首次点击桌面便签或收纳筐重命名时，因 `AttachThreadInput` 触发伪 `WA_INACTIVE` 导致编辑态被瞬间踢出的隐蔽缺陷，首击即可流畅输入中英文。
