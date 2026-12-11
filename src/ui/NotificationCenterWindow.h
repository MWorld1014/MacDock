#pragma once

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "app/Theme.h"
#include "core/Spring.h"
#include "render/GlassSurfaceWindow.h"
#include "shell/IconExtractor.h"
#include "shell/NotificationFeed.h"
#include "shell/SystemAudio.h"
#include "ui/TextEditLogic.h"

class CompositionHost;
class GraphicsDevice;

// 100% MacDock 自有 UI 通知中心 + 顶部实时毛玻璃通知横幅（v3.5.3 全链路 240Hz 零重绘 + 真实应用图标）：
// • 绝不唤起 Windows 原生通知界面（Win+N）
// • 支持实时系统通知列表（240Hz 惯性滚轮滚动）、真实应用图标（0 阻塞两级提取）、单条并发清除与瀑布流一键清空
// • 弹出与清除动画全部接入主循环 240Hz FrameClock + DirectComposition 纯 GPU 硬件变换，0 次 SetWindowPos、0 次全量重绘
class NotificationCenterWindow {
public:
    using NoteChangedCallback = std::function<void(const std::wstring&)>;
    using ItemActivateCallback = std::function<void(const SystemNotificationItem&)>;
    using WakeCallback = std::function<void()>;
    using IconLookupCallback = std::function<IconBitmap(const SystemNotificationItem&)>;
    using MuteAppCallback = std::function<void(const std::wstring&)>;
    // 面板内小组件数据源：高度测量与绘制均由桌面组件管理器（DesktopWidgetsWindow）离屏提供。
    using PanelWidgetsHeightFn = std::function<float(float availWDip)>;
    using PanelWidgetsDrawFn = std::function<void(ID2D1DeviceContext* ctx, float originXDip, float originYDip,
                                                  float availWDip, float scrollDip)>;
    // 点击命中处理：区域坐标(相对组件区左上角)、可用宽度、滚动偏移、对话框父窗口；返回是否已消费该点击。
    using PanelWidgetsClickFn =
        std::function<bool(float xDipInRegion, float yDipInRegion, float availWDip, float scrollDip,
                           HWND dialogOwner)>;
    using PanelWidgetsHitFn = std::function<int(float xDipInRegion, float yDipInRegion, float availWDip,
                                                float scrollDip)>;
    using PanelWidgetsMoveFn = std::function<bool(int fromIndex, int toIndex)>;
    using PanelWidgetsCommitFn = std::function<void()>;
    using PanelWidgetsContextFn =
        std::function<bool(float xDipInRegion, float yDipInRegion, float availWDip, float scrollDip, HWND owner)>;
    using PanelWidgetsTextModeFn = std::function<int()>;
    using PanelWidgetsTextCharFn = std::function<void(wchar_t ch)>;
    using PanelWidgetsTextKeyFn = std::function<void(int vk, bool ctrl, bool shift)>;
    using PanelWidgetsTextImeFn = std::function<void(const std::wstring& text)>;
    using PanelWidgetsTextCommitFn = std::function<void(bool commit)>;
    // 通知卡片右键菜单：由 Dock 使用 ContextMenuWindow 弹出 macOS 风格玻璃菜单，
    // 菜单选中后回调 onSelect(id)，动作仍由本类执行（定位/静默/清除）。
    using NotificationMenuFn = std::function<bool(const SystemNotificationItem& item, int screenX, int screenY,
                                                  std::function<void(int)> onSelect)>;

    NotificationCenterWindow() = default;
    NotificationCenterWindow(const NotificationCenterWindow&) = delete;
    NotificationCenterWindow& operator=(const NotificationCenterWindow&) = delete;
    ~NotificationCenterWindow();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx, NotificationFeed& feed,
                    NoteChangedCallback onNoteChanged, ItemActivateCallback onActivateItem,
                    WakeCallback onWake = {}, IconLookupCallback onLookupIcon = {});
    void SetSilenceCallbacks(MuteAppCallback onMuteApp);
    void SetSilenceState(bool dndEnabled, bool quietHoursActive);
    // 通知卡片 / 同应用卡片组的背景浓度：0 全透 ~ 1 实心（面板底图透明时由卡片自垫底色）
    void SetCardOpacity(float opacity);
    void Toggle(const std::wstring& quickNote, HMONITOR monitor, float dpiScale, const Theme& theme,
                float menuBarHeightDip = 34.0f);
    void Show(const std::wstring& quickNote, HMONITOR monitor, float dpiScale, const Theme& theme,
              float menuBarHeightDip = 34.0f);
    void SyncQuickNote(const std::wstring& quickNote);
    void Hide(bool animate = true);
    void InvalidateGpuResources();
    // 注入面板内小组件数据源（打开面板前由 DockWindow 保证已按当前配置/DPI/主题配置好离屏组件）
    // heightFn 量内容高度，drawFn 绘制网格，refreshFn 在面板打开期间按定时器拉取最新数据
    void SetPanelWidgetSource(PanelWidgetsHeightFn heightFn, PanelWidgetsDrawFn drawFn,
                              std::function<void()> refreshFn = {}, PanelWidgetsClickFn clickFn = {});
    // 面板内组件拖拽排序与右键菜单数据源（命中/移动/提交顺序/右键菜单）
    void SetPanelWidgetDragSource(PanelWidgetsHitFn hitFn, PanelWidgetsMoveFn moveFn, PanelWidgetsCommitFn commitFn,
                                  PanelWidgetsContextFn contextFn = {});
    // 面板内组件文本输入数据源（便签 / 天气城市）
    void SetPanelWidgetTextSource(PanelWidgetsTextModeFn modeFn, PanelWidgetsTextCharFn charFn,
                                  PanelWidgetsTextKeyFn keyFn, PanelWidgetsTextImeFn imeFn,
                                  PanelWidgetsTextCommitFn commitFn);
    void SetNotificationMenuSource(NotificationMenuFn fn) { m_notificationMenu = std::move(fn); }

    // 接入主循环 240Hz VSync 硬件合成时钟（返回 true 表示仍有通知横幅/面板/卡片动画在进行中）
    bool Step(float dt);
    bool IsVisible() const { return m_visible && !m_panelClosing; }
    // 面板内小组件右键菜单（ContextMenuWindow 异步弹出）的可见性由 Dock 回调同步进来，
    // 菜单开启期间抑制「失焦即隐藏」，菜单关闭后恢复正常窗口激活属性。
    void SetContextMenuOpen(bool open);
    // 判断全应用自绘右键菜单当前是否可见：WA_INACTIVE 时据此决定是否隐藏面板，
    // 避免「旧菜单关闭回调」与「新菜单打开」的时序竞争误隐藏面板。
    void SetContextMenuVisibleQuery(std::function<bool()> fn) { m_contextMenuVisibleQuery = std::move(fn); }
    bool IsAnimating() const;

    // 弹出 MacDock 自有右上角毛玻璃实时通知横幅（240Hz 纯 GPU 滑入与左滑清除，点击直达对应窗口）。
    void ShowBanner(const SystemNotificationItem& item, HMONITOR monitor, float dpiScale, const Theme& theme);
    void HideBanner(bool animate = true);
    void HideBannerImmediate();

private:
    enum class BannerAnimPhase { None, Entering, Idle, ExitingLeft };

    struct RectF {
        float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
        bool Contains(float px, float py) const {
            return px >= x && px <= x + w && py >= y && py <= y + h;
        }
    };

    // 独立 GPU 卡片视觉槽：每张通知卡片拥有独立 SpriteVisual + 预烘焙 Surface，清除/补位/滚动全程 0 次 D2D 重绘！
    struct CardVisualSlot {
        uint64_t id = 0;
        SystemNotificationItem item{};
        std::wstring cleanBody;
        float rawMeasuredBodyHeightDip = 0.0f;  // DirectWrite 原始实测正文高度
        float layoutBodyHeightDip = 0.0f;       // 经 ComputeListLayout 夹紧后的布局正文高度
        float bodyTopOffsetDip = 48.0f;
        float cardHeightDip = 76.0f;
        Spring yDip{0.0f, 0.0f, 0.0f};
        bool yInitialized = false;
        bool dismissing = false;
        float dismissElapsedSec = 0.0f;
        float dismissDelaySec = 0.0f;
        bool hovered = false;
        bool hoverClose = false;
        bool hoverMute = false;
        bool hoverShowLess = false;
        // 同应用通知组（macOS 通知分组）：组顶卡片额外携带组标识、组内条数与展开态；
        // 收起时只在底部留 extraBottomDip 画下层卡片边缘，展开后逐条平铺。
        std::wstring groupKey;
        int groupCount = 1;
        bool groupTop = false;
        bool groupExpanded = false;
        // 展开组的最后一张卡片：底部预留一行常驻「收起」，对应 macOS 的 Show less。
        bool groupBottom = false;
        float showLessDip = 0.0f;
        float stackChromeDip = 0.0f;
        bool surfaceDirty = true;
        int surfWPx = 0;
        int surfHPx = 0;
        wuc::SpriteVisual visual{nullptr};
        wuc::CompositionDrawingSurface surface{nullptr};
    };

    struct SharedIconState {
        std::atomic<bool> shuttingDown{false};
        mutable std::mutex iconMutex;
        std::unordered_map<std::wstring, IconBitmap> iconCache;
        std::unordered_set<std::wstring> iconPendingKeys;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK BannerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleBannerMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void WakeAnimLoop();
    void EnsurePanelFormats();
    void EnsureBannerFormats();
    void RefreshNotifications(bool triggerAsyncFetch = false);
    float MeasureBodyHeightDip(const std::wstring& body, float maxWidthDip) const;
    void SyncCardSlots(bool snapPositions);
    void RedrawSingleCardSlot(CardVisualSlot& slot);
    void ApplyCardSlotTransforms();
    void ClearCardSlotVisuals();
    void FinishHideImmediate();

    std::wstring BuildIconCacheKey(const SystemNotificationItem& item) const;
    bool ResolveNotificationIcon(const SystemNotificationItem& item, IconBitmap& outBmp);
    void RequestAsyncIconExtract(const std::wstring& cacheKey, const SystemNotificationItem& item);

    struct PendingBanner {
        SystemNotificationItem item{};
        HMONITOR monitor = nullptr;
        float dpiScale = 1.0f;
        Theme theme{};
    };

    void ShowBannerInternal(const SystemNotificationItem& item, HMONITOR monitor, float dpiScale, const Theme& theme);
    void Redraw();
    void RedrawBanner();
    // 单列流式布局（macOS 通知中心）：通知卡片在上，组件紧跟在通知内容之后；
    // 两者共用同一个滚动偏移，通知多时把组件整体往下推，滚动可越过通知看到组件。
    float NotifTopDip() const { return 14.0f; }
    float NotifContentHeightDip() const;
    float WidgetsTopDip() const;  // 组件区在当前滚动偏移下的屏幕顶边
    float WidgetsBottomDip() const;
    float WidgetsContentHeightDip() const;
    // 光标纵坐标（面板 DIP）是否落在组件内容的当前屏幕范围内
    bool InWidgetRegion(float ly) const;
    bool HasPanelWidgets() const;
    // 同应用通知分组：组键（优先应用名，其次 AUMID/EXE，兜底为系统通知组）
    static std::wstring GroupKeyForItem(const SystemNotificationItem& item);
    // 当前应显示的条目下标（收起组只显示最新一条；展开组显示组内全部，组序/组内序均为到达时间倒序）
    std::vector<size_t> BuildDisplayItemIndices() const;
    void ClearNotificationGroup(const std::wstring& groupKey);
    // 展开组折回一叠（不删除通知），并把滚动固定归零回到列表最上面（不计算该组位置）。
    void CollapseNotificationGroup(const std::wstring& groupKey);

    HWND m_hwnd = nullptr;
    HWND m_bannerHwnd = nullptr;
    CompositionHost* m_host = nullptr;
    GraphicsDevice* m_gfx = nullptr;
    NotificationFeed* m_feed = nullptr;
    GlassSurfaceWindow m_glass;
    GlassSurfaceWindow m_bannerGlass;
    wuc::ContainerVisual m_cardsViewport{nullptr};
    wuc::InsetClip m_cardsClip{nullptr};
    NoteChangedCallback m_onNoteChanged;
    ItemActivateCallback m_onActivateItem;
    WakeCallback m_onWake;
    IconLookupCallback m_onLookupIcon;
    MuteAppCallback m_onMuteApp;
    bool m_dndEnabled = false;
    bool m_quietHoursActive = false;
    bool m_contextMenuOpen = false;
    std::function<bool()> m_contextMenuVisibleQuery;

    SystemAudio m_metricsSampler;
    SystemMetrics m_metrics{};

    winrt::com_ptr<IDWriteTextFormat> m_bigClockFmt;
    winrt::com_ptr<IDWriteTextFormat> m_titleFmt;
    winrt::com_ptr<IDWriteTextFormat> m_bodyFmt;
    winrt::com_ptr<IDWriteTextFormat> m_centerFmt;
    winrt::com_ptr<IDWriteTextFormat> m_smallFmt;
    winrt::com_ptr<IDWriteTextFormat> m_smallLeadFmt;
    winrt::com_ptr<IDWriteTextFormat> m_clearGlyphFmt;
    winrt::com_ptr<IDWriteTextFormat> m_calDayFmt;
    winrt::com_ptr<IDWriteTextFormat> m_lunarFmt;
    winrt::com_ptr<IDWriteTextFormat> m_badgeFmt;
    winrt::com_ptr<IDWriteTextFormat> m_bannerTitleFmt;
    winrt::com_ptr<IDWriteTextFormat> m_bannerBodyFmt;
    winrt::com_ptr<IDWriteTextFormat> m_bannerBadgeFmt;
    float m_panelFormatsDpi = 0.0f;
    float m_bannerFormatsDpi = 0.0f;

    Theme m_theme{};
    float m_dpiScale = 1.0f;
    float m_panelHDip = 640.0f;
    bool m_panelConfigured = false;
    bool m_bannerConfigured = false;
    bool m_visible = false;
    bool m_panelClosing = false;
    bool m_panelAnimating = false;
    bool m_panelPointerOver = false;
    Spring m_panelSlide{0.0f, 0.0f, 1.0f};
    float m_panelCloseSec = 0.0f;

    bool m_bannerVisible = false;
    bool m_bannerExitExpanded = false;
    int m_activeTab = 0;  // 0=系统通知列表, 1=小组件与便签
    bool m_editingNote = false;
    int m_calYear = 2026;
    int m_calMonth = 1;
    std::wstring m_note;
    text_edit::TextEditState m_noteEdit{};
    std::wstring m_noteImeComp;

    std::vector<SystemNotificationItem> m_items;
    std::vector<CardVisualSlot> m_cardSlots;
    // 右上角清除按钮：点 × 先展开成「全部清除」，再次点击才真正清除（防误触）
    bool m_clearAllExpanded = false;
    // 已展开的同应用通知组（组键）；每次打开面板重置为全部收起
    std::unordered_set<std::wstring> m_expandedGroups;
    float m_notifContentHeightDip = 0.0f;  // 最近一次布局得到的通知内容总高（含组堆叠装饰）
    float m_cardOpacity = 0.60f;           // 通知卡片/卡片组背景浓度（0 全透 ~ 1 实心）
    Spring m_scrollSpring{0.0f, 0.0f, 0.0f};
    float m_maxScrollDip = 0.0f;
    bool m_scrollingAnim = false;
    PanelWidgetsHeightFn m_panelWidgetsHeight;
    PanelWidgetsDrawFn m_panelWidgetsDraw;
    PanelWidgetsClickFn m_panelWidgetsClick;
    PanelWidgetsHitFn m_panelWidgetsHit;
    PanelWidgetsMoveFn m_panelWidgetsMove;
    PanelWidgetsCommitFn m_panelWidgetsCommit;
    PanelWidgetsContextFn m_panelWidgetsContext;
    PanelWidgetsTextModeFn m_panelWidgetsTextMode;
    PanelWidgetsTextCharFn m_panelWidgetsTextChar;
    PanelWidgetsTextKeyFn m_panelWidgetsTextKey;
    PanelWidgetsTextImeFn m_panelWidgetsTextIme;
    PanelWidgetsTextCommitFn m_panelWidgetsTextCommit;
    NotificationMenuFn m_notificationMenu;
    int m_panelTextEdit = 0;  // 面板内文本编辑中：0 无 / 1 便签 / 2 天气城市
    std::function<void()> m_panelWidgetsRefresh;
    // 面板组件拖拽状态
    bool m_widgetDragCandidate = false;
    bool m_widgetDragging = false;
    int m_widgetDragIndex = -1;
    POINT m_widgetDragStartScreen{};
    float m_widgetDragStartYDip = 0.0f;
    bool m_hasDetail = false;
    SystemNotificationItem m_detailItem{};

    SystemNotificationItem m_bannerItem{};
    std::deque<PendingBanner> m_bannerQueue;
    bool m_bannerHoverClose = false;
    bool m_bannerPointerOver = false;
    int m_bannerTargetLeftPx = 0;
    int m_bannerTargetTopPx = 0;
    BannerAnimPhase m_bannerPhase = BannerAnimPhase::None;
    Spring m_bannerSlide{0.0f, 0.0f, 1.0f};
    float m_bannerExitSec = 0.0f;

    // 0 阻塞两级图标缓存（内存缓存 + 后台异步提取队列；由 shared_ptr 托管防止后台线程析构 UAF）
    std::shared_ptr<SharedIconState> m_iconState = std::make_shared<SharedIconState>();
};
