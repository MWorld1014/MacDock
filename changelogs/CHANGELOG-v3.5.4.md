# MacDock v3.5.4 更新日志

发布日期：2026-11-29  
开发者：爱运动的Cc

## 本次 20 项专项修复与功能升级

1. **五入口快捷分屏（新增）**：支持鼠标侧键（`Alt + 侧键` 或标题栏带侧键）、键盘快捷键（`Ctrl+Alt+←/→/↓/Enter`）、悬停窗口最大化按钮弹出 macOS 风格 6 宫格液态玻璃分屏选单、灵动岛快捷分屏按钮及右键菜单，以及台前调度左侧窗口卡片拖入前台并排分屏，带 DWM 不可见边框补偿实现双窗零缝并排显示。
2. **通知中心最新消息置顶**：在历史加载、实时入队、WinRT 拉取与合并截断前全链路按时间戳降序重排，新消息永久置顶显示。
3. **灵动岛自动收缩永久生效 + 触发逻辑优化（合并第 3、20 项）**：使用跨进程命名互斥锁 `Local\MacDockConfigFileMutex` 与原子写盘彻底解决双进程配置覆盖；调整收缩规则为仅在应用窗口全屏或最大化时收缩为顶部闪光条，非全屏及桌面静止态始终正常显示。
4. **应用全屏时 Dock 可用性修复**：仅在全屏游戏模式下禁用触边；普通全屏应用仍支持底边唤出 Dock 切换其他应用，点击当前全屏应用图标直接退出全屏。
5. **第三方音乐软件识别与防微信视频干扰修复**：仅对文件名做黑名单匹配（防止路径含 `WeChat Files` 误杀），大幅扩充第三方音乐客户端白名单（汽水/洛雪/MusicFree/SPlayer/Plexamp/HiFi 播放器等），修复全端点音频采集、SMTC 异常锁死及微信视频号（`WeChatAppEx.exe`）误触发。
6. **Alt+Tab 偶发无法切换主窗口修复**：强制当前前台应用位于切换列表首位，吞掉 `Tab UP` 并支持 `Esc` 取消，切窗时逆序非激活恢复副窗并最后激活主窗口，解决从微信切换后弹回微信的问题。
7. **动态壁纸引擎彻底重构（Win11 24H2/25H2 兼容）**：抛弃旧版 `ID2D1HwndRenderTarget + WS_EX_LAYERED`，全面升级为 `Direct3D 11 + Direct2D 1.1 + DXGI Composition SwapChain + DirectComposition` 原生管线，适配 Win11 25H2 `Progman (WS_EX_NOREDIRECTIONBITMAP)` Raised Desktop，移除每 3 秒重复发 `0x052C`，引入线程代次令牌与精准遮挡过滤，彻底解决动态壁纸不工作及重载/重启无效。
8. **新增 7 款真 4K 云端风光壁纸（25 → 32 款）**：由 8K 源图无损 Lanczos 重采样生成 3840×2160 4K 壁纸及 384×216 缩略图并同步上线云端（纽约大桥霓虹夜、阿尔卑斯雪峰、雪域群峰全景、沙海银河星穹、南极冰原极境、风暴云海静湖、极地蓝冰冰川）。
9. **适配 `Win+1~9` 快捷键**：在底层键盘钩子中精准拦截 `Win+1..9`（带 `VK_F24` 防开始菜单弹出掩码），映射到 Dock 第 1~9 个应用槽位，`Shift+Win+数字` 启动新实例。
10. **UWP 计算器与远程桌面 (`mstsc`) 最小化恢复修复**：支持追踪当前虚拟桌面已最小化的 Shell-Cloaked `ApplicationFrameWindow`（带 AUMID 缓存与 `IApplicationActivationManager` 唤醒兜底）及 `TscShellContainerClass`。
11. **Karing / Clash / 远程桌面自动隐藏失效修复**：将 `IsZoomed` 无边框自绘窗口正确归类为最大化而非独占全屏，豁免远程桌面截屏误判，并增加高权限窗口焦点切换后的自动隐藏自愈。
12. **桌面便签小工具多行定位与鼠标多选修复**：强制多行 `IDWriteTextLayout` 使用顶部对齐 (`NEAR`) 修复点击仅定位第 1 行问题，并完整接入鼠标拖拽选区与 `IDC_IBEAM` 光标。
13. **最大化窗口恢复防缩放闪烁 + 修复 Edge 重复图标**：读取 `WPF_RESTORETOMAXIMIZED` 一步直达 `SW_SHOWMAXIMIZED` 消除先缩放再最大化闪烁；精准区分 Edge/Chrome 多 Profile 与真实 `_crx_` PWA，解决 Edge 在 Dock 产生重复未固定图标。
14. **灵动岛 AI 助手长期「待命中」修复**：升级三层检测（18+ 常见 AI 客户端进程 + 浏览器/终端可见标题识别 + `config.json` 已启用 `aiProviders` 联动）。
15. **Dock 固定程序指向错误修复（如点击 QQ 音乐打开 QQ）**：修正 `CanonicalAppKey` 中 `qqmusic` 与 `qq` 匹配顺序与边界，新增严格 `MatchesTrayApp` 禁用危险子串匹配，彻底消除跨应用误唤醒。
16. **强制退出与进程状态同步 + 菜单栏图标可见性与唤醒修复**：升级强制退出支持进程树清理、系统关键进程保护及 UAC `taskkill /F /T` 提权兜底并实时刷新 Dock 与托盘状态；修复展开态 `+N` 溢出与深色图标在暗色菜单栏不可见问题。
17. **最大化窗口 Finder 顶栏自动避让修复**：新增顶栏安全区重叠检测、右上角 165 DIP 三键禁触区与 130ms 防误触悬停，确保绝不遮挡最大化窗口右上角三键，同时保持 Dock 隐藏逻辑不变。
18. **PicRope 等 C# WPF/WinForms 后台应用托盘显示与唤醒修复**：支持 `WindowsForms10`、`WindowMessageSink`/`WPFTaskbarIcon` 回调窗口探测与 `NotifyIconSettings` 最优聚合，解锁安全后台窗唤醒通道。
19. **刘海岛防自动跳回灵动岛修复**：灵动岛配置写入后实时通知主进程同步内存配置，且点击 Dock 灵动岛/MacDock 图标走轻量 IPC 不再覆写旧配置。
