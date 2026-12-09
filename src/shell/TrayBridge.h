#pragma once

#include <functional>
#include <string>
#include <vector>

#include "shell/IconExtractor.h"
#include "ui/ContextMenuWindow.h"

struct TrayIconEntry {
    std::wstring name;
    std::wstring automationId;
    RECT bounds{};
    bool fromOverflow = false;
};

struct BackgroundTrayApp {
    std::wstring name;          // 友好名称（如 "WorkBuddy" / "KeyBuddy" / "微信" / "Clash Verge"）
    std::wstring pinKey;        // 稳定的小写固定键（去除版本号后缀，如 "weixin" / "keybuddy"）
    std::wstring tooltip;       // 托盘初始提示文本
    std::wstring exePath;       // 完整可执行文件路径
    DWORD pid = 0;              // 主进程 PID
    std::vector<DWORD> pids;    // 同应用家族全部存活 PID（支持多进程软件彻底安全退出）
    HWND mainHwnd = nullptr;    // 可见或隐藏主窗口句柄（若有）
    HWND trayCallbackHwnd = nullptr; // 实例专属托盘消息回调窗口（支持千牛等多账号双开精准唤醒）
    DWORD notifyUid = 0;        // Windows NotifyIconSettings 注册的 uID
    bool isMultiInstanceAccount = false; // 是否为多开/双开独立账号实例（如千牛多账号同时在线）
    bool isVirtualGameWindow = false;    // 是否为无系统托盘图标的独立游戏窗口直达入口（如英雄联盟对局窗口）
    uint64_t iconRevision = 0;  // 动态托盘图标版本哈希（当 Clash/v2rayN 切换代理状态或图标变化时自动递增刷新）
    bool proxyActive = false;   // 代理类工具（Clash / v2rayN）当前是否已开启系统代理或 TUN 节点
    IconBitmap colorIcon;       // 原始或动态着色后的彩色图标
    IconBitmap monoWhiteIcon;   // 单色图标缓存（备用）
    IconBitmap monoDarkIcon;    // 深色单色图标缓存（备用）
};

namespace TrayBridge {

// 通过 Windows UI Automation 安全枚举系统托盘图标（零 Explorer 进程注入，兼容 Win10/11）。
std::vector<TrayIconEntry> EnumerateTrayIcons();

// 枚举当前电脑全部正在后台运行的真实托盘应用（四源融合，兼容 Win10/11 与桌面态），保留原始彩色图标及动态代理状态着色。
std::vector<BackgroundTrayApp> EnumerateBackgroundApps(size_t maxCount = 64, bool forceRefresh = false);

// 零阻塞读取最近一次枚举到的后台托盘应用缓存快照。
std::vector<BackgroundTrayApp> GetCachedBackgroundApps();

// 点击后台应用图标：优先唤起/切换到其主窗口，或重新拉起单实例托盘主界面（如 WorkBuddy / KeyBuddy）。
bool ActivateOrLaunchBackgroundApp(const BackgroundTrayApp& app);

// v2rayN 等 Avalonia 应用不适合跨进程 ShowWindow 强显（会破坏其窗口状态机，导致关闭失效、恢复后客户区透明）。
// 改用应用自身的单实例入口（再次运行 exe）恢复窗口；异步执行，返回 true 表示已接管本次唤醒。
bool TryWakeAppByNativeRelaunch(HWND hwnd);

// 捕获后台托盘应用的原生右键 HMENU 菜单树（含多级子菜单、勾选状态与命令 ID），供 MacDock 液态玻璃菜单直接渲染。
std::vector<ContextMenuItem> CaptureNativeTrayMenu(const BackgroundTrayApp& app, HWND& outCallbackHwnd);

// 触发由 CaptureNativeTrayMenu 捕获到的原生托盘菜单命令项（WM_COMMAND）。
bool InvokeNativeTrayMenuCommand(HWND callbackHwnd, int commandId);

// 在指定屏幕坐标处直接唤醒目标后台应用的原生自绘托盘右键菜单（兼容 Qt / Avalonia 等非 HMENU 托盘菜单）。
bool TriggerNativeTrayContextMenuAt(const BackgroundTrayApp& app, int screenX, int screenY);

// 记录用户主动点击/右击顶部菜单栏后台托盘图标的时间戳，在交互抑制窗口期内屏蔽由 SetForegroundWindow 派生的虚假 HSHELL_FLASH 闪烁。
void RecordUserTrayInteraction();
bool IsWithinUserTrayClickSuppressionWindow(uint64_t windowMs = 2800);
bool IsExplorerTrayProxyActive();

// 关闭当前屏幕上可能正打开的第三方原生托盘右键菜单（#32768 或 Qt5/Qt6 QWindowPopupSaveBits），防止切换点击时菜单残留重叠。
void DismissActiveNativeTrayPopup();

// 切换系统代理状态（供 v2rayN 等代理工具在玻璃菜单中一键开启/关闭系统代理）。
bool SetSystemProxyEnabled(bool enable, const std::wstring& exePath = {});

// 安全优雅退出后台托盘应用：先发送窗口/主线程退出信号触发应用清理（代理复位/删托盘图标），超时后清理残留进程家族。
void QuitBackgroundApp(const BackgroundTrayApp& app, std::function<void()> onCompleted = {});

// 触发指定托盘项（优先调用 UIA InvokePattern，失败则安全跳过）。
bool InvokeTrayIcon(const std::wstring& name);

// 将彩色应用图标转换为 macOS 顶部菜单栏单色剪影/线框镂空图标（纯函数，便于测试）。
IconBitmap MakeMonochromeMenuIcon(const IconBitmap& src, bool pureWhite);

}  // namespace TrayBridge
