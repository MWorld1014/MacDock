# MacDock v3.4.2 旗舰升级版开发者日志（2026-11-24）

【核心稳定性根治与架构精简】
• 彻底根治微信（Weixin.exe 4.x Qt6）与网易云音乐（cloudmusic.exe）偶发无响应、红色关闭按钮冻住、无法最小化或关闭的顽疾：移除对隐藏托盘窗口的外部强制 ShowWindowAsync(SW_SHOW)，统一走中完整性单实例唤醒与 WM_SYSCOMMAND(SC_RESTORE / SC_MINIMIZE)，豁免无边框 WS_POPUP 自绘窗口工作区重排，禁用 Win11 跨进程 UIAutomation 托盘探测与高频 LOCATIONCHANGE 钩子。
• 正式下线并移除顶部灵动岛（Dynamic Island）模块，系统与微信/邮箱通知统一由右上角液态玻璃通知横幅与通知中心原生接管。

【全新交互与视觉升级】
• 启动台（Launchpad）交互全量升级：修复点击桌面空白处或其他页面偶发无法自动收回的问题；新增 Dock 级高斯鱼眼弹簧放大与邻位弹性礼让动效；顶部新增「✂️ 批量移除」多选模式与「♻️ 回收站」功能，支持单选或多选一键恢复已移除图标。
• 程序坞新增 iOS / iPhone 桌面级未读消息红点条数角标：1~9 显示正圆红底白字，多位数（如 80、2,289）自动扩展为圆角胶囊并支持千分位格式，点击或切回前台自动清零。
• 右上角实时通知横幅与通知中心卡片清除新增丝滑「从右侧滑向左侧」动画移出效果。
• 桌面文件夹收纳框支持点击标题栏「✎」或右键直接自定义重命名（支持中文输入法与折叠小文件夹态），图标下方文字全面采用苹果字体栈渲染。

【安装包防误杀加固】
• 移除安装包内嵌的 PowerShell ExecutionPolicy Bypass 解压回退与 Toolhelp32 + TerminateProcess 进程扫描导入，改用系统原生 tar.exe / Shell COM 解压与微软标准 Restart Manager 释放占用，并补齐 PE /RELEASE 校验和与 /CETCOMPAT 硬件防护标志，消除杀软启发式误报。
