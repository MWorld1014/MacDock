#pragma once

// 设置窗口分类页签编号。菜单、深链与快捷入口统一使用这里的常量，
// 避免各处散落魔法数字；增删分类时只需改这一处和 SettingsWindow.cpp 的显示顺序。
namespace settings_tabs {

enum Index : int {
    General = 0,        // 通用外观：开机启动、液态玻璃外观、苹果字体
    Dock,               // 程序坞：停靠位置、尺寸、显示模块与音乐胶囊
    MenuBar,            // 菜单栏：Finder 栏外观与右侧系统图标
    Notifications,      // 通知：横幅、角标与免打扰
    Behavior,           // 行为模式：最小化动效与台前调度
    Island,             // 灵动岛
    AiMail,             // AI 与邮箱：额度管家与 IMAP 提醒
    GameMode,           // 游戏模式与全屏保护
    Launchpad,          // 启动台
    SearchHotkeys,      // 搜索与快捷键：全局索引、剪贴板、算式、热键
    PhoneMirror,        // 手机屏幕镜像
    DesktopWidgets,     // 桌面与小组件：收纳筐、小组件与天气
    Wallpaper,          // 壁纸中心
    Updates,            // 版本更新与日志
    Donate,             // 赞助打赏支持
    Feedback,           // 问题反馈与建议

    Count
};

}  // namespace settings_tabs