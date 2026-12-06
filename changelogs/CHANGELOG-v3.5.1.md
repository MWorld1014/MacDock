# MacDock v3.5.1 独立开发者更新日志（爱运动的Cc）

发布日期：2026-11-28

## 【核心体验修复：程序坞显示、多开微信与双屏自动隐藏唤起】
- **修复部分 App 无法正常显示在程序坞**：修正 `WindowTracker` 将真实截图软件（如 `Snipaste` / `ShareX` / `SnippingTool` 等）及部分带阴影/跨屏窗误滤的问题；打通 `IconExtractor` 对 Packaged UWP/MSIX 应用与无主资源图标的 Shell 兜底提取；解决 `AppResolver` 将 `Codex` 与 `ChatGPT` 误合并为同一图标的冲突；为 `DockLayout` 增加多图标超宽自适应缩放压缩（`fitScale`），确保 25+ 应用也不越界截断。
- **彻底支持微信多开实例独立识别与一键唤醒**：`TrayBridge` 托盘枚举与 `DockWindow` / `MenuBarWindow` 同步移除多开同进程归并，每个微信进程独立保留 `weixin#<pid>` 身份与窗口激活目标；点击第二个微信托盘图标或程序坞图标可精准弹出对应实例主窗。
- **修复双屏环境下主屏 Edge 最大化后底部无法唤起自动隐藏 Dock**：在 `DockHideAndMonitorLogic` 新增贴边光标触发带实时探测（`IsPointAtDockWakeEdge`），同时在 `FullscreenDetector` 中严格区分“最大化浏览器”与“真全屏独占应用”，并在主/副屏 Dock 中补齐无阻塞顶层自愈与失焦回弹，主屏 Edge 与副屏 UU 远程最大化时移至底边均毫秒级呼出。

## 【Finder 控制栏音频切换、字体视觉统一与输入法防跑偏】
- **Finder 控制区新增快捷音频输出设备切换**：在顶部菜单栏控制中心面板内置实时音量与音频输出设备列表（基于 Windows Core Audio `IMMDeviceEnumerator` + `IPolicyConfig`），隐藏 Dock 栏后也能随时在顶栏查看当前扬声器/耳机并一键切换，同时支持状态图标随输出类型实时变化。
- **修复顶栏“窗口”和“前往”字体不一致及右侧裁切异常**：统一 `FontManager` 与 `MenuBarWindow` 中英文字重、字号与 `DirectWrite` 精确文本宽度测量，杜绝图 1 中右侧“前往”边缘被截断及 `Admin` / `Antigravity` 与中文菜单按钮粗细、基线不统一的问题。
- **修复微信打字时收到通知导致输入法候选框跳到右上角**：为通知横幅（`NotificationCenterWindow`）与灵动岛（`MacDockIsland`）全链路补齐 `WS_EX_NOACTIVATE` + `WM_MOUSEACTIVATE(MA_NOACTIVATE)` + `ImmAssociateContext(hwnd, nullptr)`，彻底杜绝通知弹出抢占当前输入法上下文或拉偏候选框坐标。

## 【全库自绘输入框光标重做与启动台可见光标】
- **全新统一自绘文本编辑引擎（`TextEditLogic`）**：覆盖偏好设置（问题反馈标题/详细描述多行框、联系方式、管理员密钥等全部 13 处输入框）、启动台搜索框、Spotlight 聚焦搜索、桌面便签与桌面收纳筐重命名；全面支持鼠标点击/拖拽定位光标、左右/上下方向键、`Home`/`End`、`Delete` 向前删除（彻底移除此前误清空全文逻辑）、`Shift` 选区、`Ctrl+A/C/X/V` 与中文 IME 组合态随光标跟随。
- **修复启动台搜索输入框光标不可见**：启动台搜索栏采用独立顶栏局部重绘（`RedrawChromeOnly`）驱动矢量光标闪烁，在空内容默认态、聚焦输入态以及深色/浅色/液态透明主题下均高对比清晰可见且零图标网格闪烁。

## 【动态壁纸永不卡死静态与云端缓存自愈】
- **根治动态壁纸卡顿后变静止及缓存为 JPG 误解**：重构 `LiveDynamicWallpaperEngine` 宿主挂载与自愈逻辑——为 `WorkerW` 渲染子窗启用分层合成与 90 帧周期性 Z 序巡检、`IDesktopWallpaper::SetWallpaper` 后自动延迟重挂、彻底消除 `WM_DESTROY` 僵尸句柄与每帧 COM 画刷泄漏，并在任何 Direct2D 设备丢失或分辨率变化后自动重建；同时为云端/本地 4K JPG 底图 + GPU 实时光效合成架构补充清晰说明，支持一键「重新加载动态壁纸」与缓存删除后的自动校验重下。

## 【问题反馈闭环：管理台与客户端“BUG已修复”一对一回复】
- **升级云端反馈管理台与客户端双端闭环**：在网页管理台（`/admin`）与偏好设置管理员清单中新增「✅ 回复『BUG已修复』」快捷操作（支持附带回复正文与修复版本号）；客户端自动生成持久化匿名反馈人编号（`U-XXXX`），在偏好设置 Tab 9 新增「📋 我的反馈记录与修复进度」并支持后台推送开发者修复回复通知，严格保证每位反馈人与处理结果一一对应、互不串号。
