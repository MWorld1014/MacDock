#pragma once

#include <functional>
#include <string>
#include <vector>

#include "app/Config.h"
#include "app/Theme.h"
#include "render/GlassSurfaceWindow.h"
#include "shell/IconExtractor.h"
#include "ui/TextEditLogic.h"

class CompositionHost;
class GraphicsDevice;

// macOS Spotlight 聚焦搜索（Alt+Q / 点击顶部菜单栏放大镜）：
// • 600 DIP 液态毛玻璃居中命令栏，支持完整中文输入法 (IME)
// • 内置四则运算实时计算器（如 128*45+360，回车一键复制结果）
// • 支持全电脑应用模糊检索启动 + 常用桌面系统命令（隐藏桌面图标/台前调度/夜览/锁屏/清空回收站等）
class SpotlightWindow {
public:
    struct Callbacks {
        std::function<void()> onToggleStageManager;
        std::function<void()> onToggleDarkTheme;
        std::function<void()> onToggleDesktopIcons;
        std::function<void()> onOpenPreferences;
        std::function<void()> onOpenLaunchpad;
    };

    SpotlightWindow() = default;
    SpotlightWindow(const SpotlightWindow&) = delete;
    SpotlightWindow& operator=(const SpotlightWindow&) = delete;
    ~SpotlightWindow();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx, Callbacks callbacks);
    void Toggle(const std::vector<DockItemConfig>& pinned, HMONITOR monitor, float dpiScale,
                const Theme& theme, bool useMacIcons,
                const std::vector<DockItemConfig>& customApps = {});
    void InvalidateIndex() { m_indexed = false; }
    void Hide();
    bool IsVisible() const { return m_visible; }

    // 纯函数计算数学表达式（供单元测试验证）。
    static bool TryEvaluateMath(const std::wstring& expr, double& outValue);
    // 纯函数计算应用检索相关度得分（排除完整磁盘/UWP路径干扰，支持名称/拼音首字母/全拼/可执行名分级排序）。
    static int ScoreAppMatch(const std::wstring& appName, const std::wstring& target, const std::wstring& queryLower);

private:
    struct ResultItem {
        int kind = 0;  // 0=App, 1=MathResult, 2=SystemCommand, 3=WebSearch
        std::wstring title;
        std::wstring subtitle;
        std::wstring payload;
        std::wstring args;
        int cmdId = 0;
        IconBitmap icon;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void EnsureAppsIndexed(const std::vector<DockItemConfig>& pinned,
                           const std::vector<DockItemConfig>& customApps);
    void RebuildResults();
    void ReconfigureCardHeight();
    void Redraw();
    void SyncImePos();
    void ExecuteSelected(int index);

    HWND m_hwnd = nullptr;
    CompositionHost* m_host = nullptr;
    GraphicsDevice* m_gfx = nullptr;
    GlassSurfaceWindow m_glass;
    Callbacks m_callbacks;

    winrt::com_ptr<IDWriteTextFormat> m_inputFmt;
    winrt::com_ptr<IDWriteTextFormat> m_inputEditFmt;
    winrt::com_ptr<IDWriteTextFormat> m_titleFmt;
    winrt::com_ptr<IDWriteTextFormat> m_subFmt;
    winrt::com_ptr<IDWriteTextFormat> m_badgeFmt;

    HMONITOR m_monitor = nullptr;
    float m_dpiScale = 1.0f;
    Theme m_theme{};
    bool m_useMacIcons = true;
    bool m_visible = false;
    bool m_indexed = false;
    ULONGLONG m_lastFullIndexMs = 0;
    bool m_caretBlinkOn = true;
    bool m_selectingQuery = false;
    text_edit::TextEditState m_editState;
    text_edit::DrawEditResult m_caretRes{};

    std::wstring m_query;
    int m_selectedIndex = 0;
    std::vector<DockItemConfig> m_appIndex;
    std::vector<ResultItem> m_results;
};
