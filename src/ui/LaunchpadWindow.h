#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "app/Config.h"
#include "app/Theme.h"
#include "core/Spring.h"
#include "render/GlassSurfaceWindow.h"
#include "shell/IconExtractor.h"

class CompositionHost;
class ContextMenuWindow;
class GraphicsDevice;

// 1:1 macOS Sequoia 旗舰级启动台（Launchpad v3.1）：
// • 零卡顿：后台异步预提取应用图标 + 常驻 ID2D1Bitmap1 GPU 纹理缓存（悬停/翻页零磁盘 I/O、零重复上传）
// • 真交互搜索框：点击聚焦光标、一键清空、完整中文输入法 (IME) 支持、中英文及汉字拼音首字母智能检索（如 wx->微信, jsq->计算器）
// • 高级视觉：Windows 系统内置应用自动采用 macOS 原生超椭圆图标，小尺寸传统图标自动包裹精致柔光超椭圆底板，120Hz 翻页滑动与缩放动画
// • 完整右键菜单：右击任意应用支持「打开」「打开文件所在位置」「固定/取消固定到程序坞」「卸载…」
class LaunchpadWindow {
public:
    struct Callbacks {
        std::function<bool(const std::wstring& target)> isPinned;
        std::function<bool(const DockItemConfig& item)> onTogglePin;
    };

    LaunchpadWindow() = default;
    LaunchpadWindow(const LaunchpadWindow&) = delete;
    LaunchpadWindow& operator=(const LaunchpadWindow&) = delete;
    ~LaunchpadWindow();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                    ContextMenuWindow& contextMenu, Callbacks callbacks);
    void Toggle(const std::vector<DockItemConfig>& pinned, HMONITOR monitor, float dpiScale,
                const Theme& theme, bool useMacIcons = true);
    void Hide();
    void InvalidateGpuIcons();
    bool IsVisible() const { return m_visible; }
    size_t AppCount() const;

    // 提取中文字符串拼音首字母（支持 GB2312 常用汉字，供单元测试验证）。
    static std::wstring ExtractPinyinInitials(const std::wstring& text);

private:
    struct AppEntry {
        std::wstring name;
        std::wstring nameLower;
        std::wstring pinyinInitials;
        std::wstring targetStemLower;
        std::wstring target;
        std::wstring args;
        IconBitmap icon;
        winrt::com_ptr<ID2D1Bitmap1> gpuBitmap;
        bool isMacReplaced = false;
        bool needsSquirclePlate = false;
        bool iconReady = false;
    };

    struct CellSlot {
        size_t appIndex = 0;
        float xDip = 0.0f;
        float yDip = 0.0f;
        float wDip = 112.0f;
        float hDip = 112.0f;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void EnsureAppsScanned(const std::vector<DockItemConfig>& pinned);
    void StartBackgroundIconLoader();
    void RebuildFiltered();
    void RebuildPageSlots();
    void StepAnim();
    void Redraw();
    int HitTestCell(float dipX, float dipY) const;
    bool IsPointInSearchBox(float dipX, float dipY, bool& outHitClear) const;
    void ShowAppContextMenu(size_t appIdx, int screenX, int screenY);
    int TotalPages() const;

    HWND m_hwnd = nullptr;
    GraphicsDevice* m_gfx = nullptr;
    ContextMenuWindow* m_contextMenu = nullptr;
    GlassSurfaceWindow m_glass;
    Callbacks m_callbacks;

    winrt::com_ptr<IDWriteTextFormat> m_searchFmt;
    winrt::com_ptr<IDWriteTextFormat> m_labelFmt;
    winrt::com_ptr<IDWriteTextFormat> m_hintFmt;

    mutable std::mutex m_iconMutex;
    std::atomic<bool> m_shuttingDown{false};
    std::atomic<bool> m_bgLoading{false};

    Theme m_theme{};
    float m_dpiScale = 1.0f;
    float m_widthDip = 1280.0f;
    float m_heightDip = 800.0f;
    int m_monLeftPx = 0;
    int m_monTopPx = 0;
    bool m_useMacIcons = true;
    bool m_visible = false;
    bool m_scanned = false;
    bool m_suppressDeactivateHide = false;

    bool m_searchFocused = true;
    bool m_caretBlinkOn = true;
    std::wstring m_query;
    std::wstring m_toastText;
    int m_page = 0;
    int m_hoverCell = -1;

    Spring m_openScale{0.93f, 0.0f, 1.0f};
    Spring m_pageOffsetDip{0.0f, 0.0f, 0.0f};

    std::vector<AppEntry> m_allApps;
    std::vector<size_t> m_filtered;
    std::vector<CellSlot> m_pageSlots;
};
