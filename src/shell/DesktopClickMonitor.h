#pragma once

#include <functional>

// 仿 macOS Sonoma「点按墙纸以显示桌面」：
// 通过 Raw Input（RIDEV_INPUTSINK）被动接收全局鼠标左键抬起，判断点击是否落在桌面墙纸区域，
// 并尽力区分「空白墙纸」与「桌面图标」。不安装任何 WH_MOUSE_LL 全局钩子，也不拦截、不吞掉点击。
class DesktopClickMonitor {
public:
    // onBlankWallpaper=true 表示点的确是桌面空白墙纸（不是图标、不是其他窗口）
    using ClickCallback = std::function<void(bool onBlankWallpaper)>;

    DesktopClickMonitor() = default;
    DesktopClickMonitor(const DesktopClickMonitor&) = delete;
    DesktopClickMonitor& operator=(const DesktopClickMonitor&) = delete;
    ~DesktopClickMonitor();

    void Initialize(HINSTANCE hInst, ClickCallback onClick);
    void Shutdown();
    void SetEnabled(bool enabled);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void SyncRawInputRegistration();
    static HWND FindDesktopListView();
    // 返回桌面图标列表中被选中的图标数：>0 表示这次点击落在图标上；0 表示空白墙纸
    static int DesktopSelectedIconCount();

    HWND m_hwnd = nullptr;
    ClickCallback m_onClick;
    bool m_enabled = false;
    bool m_registered = false;
    // 拖拽/框选保护：按下与抬起位移过大或距上次触发过近时忽略，避免拖动图标/框选误触
    POINT m_downPt{};
    bool m_pressed = false;
    uint64_t m_lastFireMs = 0;
    // 延迟 40ms 再读取图标选中态，确保 Explorer 已处理完本次按钮抬起
    POINT m_pendingClickPt{};
};