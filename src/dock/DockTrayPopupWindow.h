#pragma once

#include <functional>
#include <string>
#include <vector>

#include "app/Theme.h"
#include "core/Spring.h"
#include "render/GlassSurfaceWindow.h"
#include "shell/TrayBridge.h"

class CompositionHost;
class ContextMenuWindow;
class GraphicsDevice;

// iOS 26 / macOS 液态玻璃后台应用与系统托盘抽屉（v3.4.1 升级）：
// • 三源融合完整枚举全部后台运行中应用（支持鼠标滚轮流畅滚动，绝不截断、绝不漏报为 0！）
// • 恢复所有后台应用原始彩色高清图标（STA 套间提取 + 防白块保护）
// • 每个后台应用右侧自带「固定到顶栏图钉」+「× 退出应用按钮」及右键完整菜单，支持安全优雅退出多进程应用
// • 精确锚定在触发按钮正下方（顶部菜单栏/顶部 Dock 点击）或正上方（底部 Dock 点击）
class DockTrayPopupWindow {
public:
    struct Callbacks {
        std::function<void()> onOpenWifiPanel;
        std::function<void()> onOpenBluetoothPanel;
        std::function<void()> onOpenControlCenter;
        std::function<void()> onOpenPreferences;
        std::function<void()> onOpenNotificationCenter;
        std::function<void()> onToggleNativeTaskbar;
        std::function<bool()> isNativeTaskbarHidden;
        std::function<bool(const std::wstring& pinKey)> isTrayAppPinned;
        std::function<void(const std::wstring& pinKey)> onTogglePinTrayApp;
        // 系统应用分组：is 判断归属，onSet 归组（true=系统应用，false=我的应用）
        std::function<bool(const std::wstring& pinKey)> isTrayAppSystem;
        std::function<void(const std::wstring& pinKey, bool)> onSetTrayAppSystem;
        std::function<bool()> isTrayCollapsed;
        std::function<void()> onToggleTrayCollapsed;
        std::function<void()> onBgAppQuit;
        // 手动排序支持：返回 pinKey 在用户自定义顺序中的排名（未列入返回 INT_MAX，按名称排在其后）
        std::function<int(const std::wstring& pinKey)> trayAppOrderIndex;
        // 拖拽排序结束回调：提交完整的 pinKey 顺序，供上层持久化到配置
        std::function<void(const std::vector<std::wstring>& orderedPinKeys)> onReorderTrayApps;
    };

    enum class AnchorSource { MenuBar, Dock };

    DockTrayPopupWindow() = default;
    DockTrayPopupWindow(const DockTrayPopupWindow&) = delete;
    DockTrayPopupWindow& operator=(const DockTrayPopupWindow&) = delete;
    ~DockTrayPopupWindow();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx, Callbacks callbacks,
                    ContextMenuWindow* contextMenu = nullptr);
    void Toggle(int anchorScreenX, int anchorScreenY, bool dropFromTop, const Theme& theme, float dpiScale,
                AnchorSource anchorSource = AnchorSource::Dock, int sideMode = -1);
    void Hide();
    bool IsVisible() const { return m_visible; }
    bool IsDockAnchored() const { return m_visible && m_anchorSource == AnchorSource::Dock; }
    HWND Hwnd() const { return m_hwnd; }

private:
    struct RectF {
        float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
        bool Contains(float px, float py) const {
            return px >= x && px <= x + w && py >= y && py <= y + h;
        }
    };

    struct QuickTile {
        int id = 0;
        std::wstring label;
        RectF rc{};
    };

    struct VisibleTrayHit {
        size_t appIndex = 0;
        RectF cardRc{};
        RectF pinRc{};
        RectF groupRc{};
    };

    struct GroupHeaderHit {
        bool system = false;
        RectF rc{};
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void RefreshIcons(bool useCacheFirst = false);
    bool IsSystemApp(const std::wstring& pinKey) const;
    // 二次点击同一托盘图标收起：若面板刚因「点在触发图标上的外部点击/失焦」被收起，则吞掉本次重开请求。
    bool ConsumeCollapseForSameTrigger(int anchorScreenX, int anchorScreenY, AnchorSource anchorSource);
    void ShowAppContextMenu(const BackgroundTrayApp& app, int screenX, int screenY);
    void ShowGroupActionMenu(const BackgroundTrayApp& app, int screenX, int screenY);
    void RebuildVisibleTrayRects();
    float MaxListScrollDip() const;
    void StepPopAnim();
    void Redraw();

    HWND m_hwnd = nullptr;
    GlassSurfaceWindow m_glass;
    Callbacks m_callbacks;
    ContextMenuWindow* m_contextMenu = nullptr;

    winrt::com_ptr<IDWriteTextFormat> m_titleFmt;
    winrt::com_ptr<IDWriteTextFormat> m_itemFmt;
    winrt::com_ptr<IDWriteTextFormat> m_centerFmt;
    winrt::com_ptr<IDWriteTextFormat> m_smallFmt;

    Theme m_theme{};
    float m_dpiScale = 1.0f;
    bool m_visible = false;
    bool m_outsideGuardPrevDown = false;
    AnchorSource m_anchorSource = AnchorSource::Dock;
    int m_targetLeftPx = 0;
    int m_targetTopPx = 0;
    bool m_popFromTop = false;
    Spring m_animProgress{0.0f, 0.0f, 1.0f};

    // 二次点击同一托盘图标状态：本次打开时的锚点，以及最近一次「外部点击/失焦」自动收起的落点与来源。
    // 仅当「再次点击落点仍在该触发图标锚点附近且来源一致」时判为收起，避免先关再开，也避免误吞别处的重新打开。
    int m_anchorScreenX = 0;
    int m_anchorScreenY = 0;
    POINT m_lastOutsideHidePt{};
    ULONGLONG m_lastOutsideHideTick = 0;
    AnchorSource m_lastOutsideHideSource = AnchorSource::Dock;

    float m_scrollDip = 0.0f;
    int m_hoverTray = -1;
    bool m_hoverPin = false;
    bool m_hoverGroup = false;
    int m_hoverTile = -1;
    bool m_hoverFooter = false;
    bool m_hoverRefresh = false;
    bool m_hoverCollapse = false;
    bool m_hoverClose = false;
    bool m_systemExpanded = false;      // 「系统应用」分组默认收起
    // 悬停自动弹出的分组菜单：同一应用短时间不重复弹，避免操作后鼠标一动又出现
    std::wstring m_lastGroupMenuPin;
    ULONGLONG m_lastGroupMenuTick = 0;
    // 右键菜单弹出瞬间会抢走激活，这段时间内禁止面板自动收起（毫秒时间戳）
    ULONGLONG m_autoHideSuppressUntil = 0;

    // 拖拽排序状态
    bool m_dragCandidate = false;   // 已在卡片上按下，未超过拖拽阈值
    bool m_dragActive = false;      // 已进入拖拽排序
    size_t m_dragIndex = 0;         // 被拖拽项在 m_bgApps 中的当前索引
    POINT m_dragDownClient{};       // 按下点（客户区像素）
    int m_dragOverGroup = -1;       // 拖拽悬停的分组标题：0=我的应用，1=系统应用，-1=无

    std::shared_ptr<std::atomic<bool>> m_asyncBusy = std::make_shared<std::atomic<bool>>(false);
    std::vector<BackgroundTrayApp> m_bgApps;
    std::vector<VisibleTrayHit> m_trayHits;
    std::vector<GroupHeaderHit> m_groupHits;
    std::vector<QuickTile> m_tiles;
    RectF m_rcCollapse{};
    RectF m_rcRefresh{};
    RectF m_rcClose{};
    RectF m_rcFooter{};
    RectF m_rcListViewport{};
};
