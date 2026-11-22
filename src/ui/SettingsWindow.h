#pragma once

#include <functional>
#include <string>
#include <vector>

#include "app/Config.h"
#include "app/Theme.h"
#include "render/GlassSurfaceWindow.h"

class CompositionHost;
class GraphicsDevice;

struct SettingsCallbacks {
    std::function<void(const DockConfig& updated, bool persist)> onConfigChanged;
    std::function<void()> onOpenConfigFile;
    std::function<void()> onRestoreDefaults;
    std::function<void()> onOpenControlCenter;
    std::function<void()> onOpenNotificationCenter;
    std::function<void()> onOpenLaunchpad;
    std::function<void()> onOpenSpotlight;
    std::function<void()> onOpenMissionControl;
    std::function<void()> onRestoreSystemTaskbar;
    std::function<void()> onRefreshWeather;
    std::function<void()> onAddDockItem;
    std::function<void()> onChooseMusicApp;
    std::function<void()> onResetMusicApp;
    std::function<void(HWND settingsHwnd)> onMinimizeSettings;
};

// 1:1 仿 macOS 分栏侧边栏系统偏好设置窗口（MacDock v3.1 · 爱运动的Cc）：
// • 非置顶普通窗口（不强占当前桌面顶层，支持自由遮挡与虚拟桌面切换）
// • 左上角完整红/黄/绿三色交通灯按钮（关闭 / 最小化 / 居中缩放）
// • 右侧内容区支持鼠标滚轮丝滑滚动与滚动条指示
class SettingsWindow {
public:
    SettingsWindow() = default;
    SettingsWindow(const SettingsWindow&) = delete;
    SettingsWindow& operator=(const SettingsWindow&) = delete;
    ~SettingsWindow();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                    SettingsCallbacks callbacks);
    void Show(const DockConfig& config, const Theme& theme, float dpiScale, int initialTab = -1);
    void Minimize();
    void Hide();
    void ApplyTheme(const Theme& theme);
    void SyncConfig(const DockConfig& config);
    bool IsVisible() const { return m_visible; }
    bool IsWindowMinimized() const { return m_hwnd && ::IsIconic(m_hwnd) != FALSE; }
    HWND Hwnd() const { return m_hwnd; }

private:
    struct RectF {
        float x = 0.0f;
        float y = 0.0f;
        float w = 0.0f;
        float h = 0.0f;
        bool Contains(float px, float py) const {
            return px >= x && px <= x + w && py >= y && py <= y + h;
        }
    };

    enum class ControlKind { TrafficBtn, TabBtn, Slider, Toggle, Segment, ActionBtn };

    struct ControlItem {
        ControlKind kind = ControlKind::Toggle;
        int id = 0;
        std::wstring label;
        RectF rect{};
        RectF interactiveRect{};
        float minVal = 0.0f;
        float maxVal = 1.0f;
        float step = 0.0f;
        int segmentIndex = 0;
        bool primary = false;
        bool fixedSidebar = false;
    };

    struct InfoLine {
        std::wstring text;
        float yDip = 0.0f;
        bool dim = true;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void BuildLayout();
    void CenterOnCurrentMonitor();
    void RedrawContent();
    float GetSliderValue(int id) const;
    void SetSliderValue(int id, float value, bool persist);
    bool GetToggleValue(int id) const;
    void ToggleItem(int id);
    bool IsWidgetTypeActive(const std::wstring& type) const;
    void ToggleWidgetType(const std::wstring& type);
    int GetSegmentSelected(int id) const;
    void SelectSegment(int id, int segIndex);
    std::wstring FormatSliderValue(int id, float value) const;
    void UpdateSliderFromDipX(int controlIdx, float dipX, bool persist);
    int HitTestControl(float dipX, float dipY) const;

    HWND m_hwnd = nullptr;
    GlassSurfaceWindow m_glass;
    SettingsCallbacks m_callbacks;

    winrt::com_ptr<IDWriteTextFormat> m_titleFmt;
    winrt::com_ptr<IDWriteTextFormat> m_sectionFmt;
    winrt::com_ptr<IDWriteTextFormat> m_labelFmt;
    winrt::com_ptr<IDWriteTextFormat> m_valueFmt;
    winrt::com_ptr<IDWriteTextFormat> m_centerFmt;
    winrt::com_ptr<IDWriteTextFormat> m_tabFmt;

    bool m_visible = false;
    bool m_autoStart = false;
    int m_activeTab = 0;  // 0=程序坞与美化, 1=窗口与台前调度, 2=灵动岛与通知, 3=桌面小组件, 4=启动台与快捷键
    Theme m_theme{};
    DockConfig m_config{};
    float m_dpiScale = 1.0f;

    float m_panelW = 716.0f;
    float m_panelH = 656.0f;
    float m_sidebarW = 184.0f;
    float m_shadowPad = 14.0f;
    float m_scrollDip = 0.0f;
    float m_maxScrollDip = 0.0f;

    std::vector<RectF> m_cardRects;
    std::vector<std::pair<std::wstring, float>> m_sectionHeaders;
    std::vector<InfoLine> m_infoLines;
    std::vector<ControlItem> m_controls;

    int m_hoverCtrl = -1;
    bool m_hoverTrafficGroup = false;
    int m_activeSliderCtrl = -1;
    bool m_draggingWindow = false;
    POINT m_dragWindowOffset{};
};
