#pragma once

#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "app/Theme.h"
#include "core/Spring.h"
#include "shell/IconExtractor.h"
#include "shell/WindowTracker.h"
#include "stage/StageLogic.h"

class CompositionHost;
class GraphicsDevice;

// MacDock v3.3 120Hz~240Hz 原生高刷 3D 台前调度（Stage Manager）：
// • 直连 FrameClock VSync 主循环：卡片悬停 3D 回正放大、纵向重排顺滑位移、贴边抽屉弹性滑入滑出
// • 点击切换舞台时触发 120Hz~240Hz 全屏 GPU 3D 透视双向飞入飞出过渡动画（旧舞台侧倾退回左栏 + 新舞台展开飞入中央）
// • GPU ID2D1Bitmap1 纹理常驻缓存，单帧重绘 < 0.2ms；完整防死锁保护（IsHungAppWindow 守卫）
class StageManager {
public:
    StageManager() = default;
    StageManager(const StageManager&) = delete;
    StageManager& operator=(const StageManager&) = delete;
    ~StageManager();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                    std::function<void()> onWakeAnimation = {});
    void Configure(bool enabled, bool autoHide, int maxGroups, HMONITOR monitor, float dpiScale,
                   const Theme& theme, bool menuBarVisible, bool useMacIcons = true);
    void ApplyTheme(const Theme& theme);
    void SetFullscreenHidden(bool hidden);
    // 问题 3 修复：当顶部菜单栏/右键菜单弹出时，严格让 3D 舞台退居菜单下方并柔化退让、禁止抢占 Z-order 或拦截点击
    void SetMenuOverlayActive(bool active, HWND menuHwnd);
    void ReleaseSurfaces();

    // 由 DockWindow::Step(dt) 以显示器原生 60~240Hz 驱动
    bool Step(float dt);

    void UpdateApps(const std::vector<TrackedApp>& apps);
    bool ActivateAppGroup(const std::wstring& appKey, bool addToStage = false, bool skipFlyAnim = false,
                          HWND preferredHwnd = nullptr);
    // macOS 台前调度语义：窗口最小化应收进左侧最近应用条，而不是 Dock。
    // 捕获窗口快照后播放“旧窗口飞向左侧卡片槽位”的单向过渡，并同步最小化真窗口；返回 false 表示不适用（调用方回退）。
    bool AnimateMinimizeToStage(HWND hwnd);
    // Item 1：将左侧台前调度卡片拖入桌面后与当前前台应用合并同屏双窗并排显示（且不被自动最小化或右推）
    void MergeAndSnapCardWithForeground(const std::wstring& cardAppKey, bool placeDraggedOnLeft);
    // 注册已被快捷分屏贴靠的窗口，豁免台前调度 176 DIP 左避让右推
    void RegisterSnappedWindowExempt(HWND hwnd);
    void CheckAutoHide();
    void RestoreAllManagedWindows();
    // 显示桌面托管：壁纸点击藏下去的应用也要在左侧条建卡（点卡即可恢复），不混入常规最小化账本。
    void NotifyShowDesktopHidden(const std::vector<HWND>& hwnds);
    // 回显开始：先把这批应用的卡片从左侧条撤下，避免异步 SW_RESTORE 期间卡片先留后删闪一下。
    void NotifyShowDesktopRestoring(const std::vector<HWND>& hwnds);
    void NotifyShowDesktopRestored();

    bool IsEnabled() const { return m_enabled; }
    bool IsFlyAnimating() const { return m_fly.active; }
    bool WasRecentlyMinimizedByStage(HWND hwnd) const;
    // 最近一次被用户/台前调度收进左侧条、且仍处于最小化态的窗口（用于“无可见窗口时点桌面回显”）。
    HWND LastStowedWindow() const;
    static void EmergencyRestoreWindows();

private:
    struct CardAnimState {
        Spring yDip{10.0f, 0.0f, 10.0f};
        Spring hover{0.0f, 0.0f, 0.0f};   // 0 -> 1 悬停前探与 3D 透视微回正
        Spring appear{0.0f, 0.0f, 1.0f};  // 新卡片入场弹性缩放
        bool initialized = false;
    };

    struct GroupCard {
        std::wstring appKey;
        std::wstring appName;
        std::wstring exePath;
        std::wstring aumid;
        std::vector<HWND> hwnds;
        IconBitmap windowSnap;
        IconBitmap backWindowSnap;
        IconBitmap appIcon;
        winrt::com_ptr<ID2D1Bitmap1> gpuWinBmp;
        winrt::com_ptr<ID2D1Bitmap1> gpuBackBmp;
        winrt::com_ptr<ID2D1Bitmap1> gpuIconBmp;
        float xDip = 0.0f;
        float targetYDip = 0.0f;
        float yDip = 0.0f;
        float wDip = 148.0f;
        float hDip = 112.0f;
        float hoverVal = 0.0f;
        float appearVal = 1.0f;
    };

    struct FlySwapAnim {
        bool active = false;
        bool restoreTriggered = false;
        bool waitingRestoreCommit = false;
        ULONGLONG restoreCommitStartMs = 0;
        float handoffFade = 1.0f;  // 1 -> 0 在真窗口已完全恢复后 45ms 内柔化淡出，零闪屏！
        Spring progress{0.0f, 0.0f, 1.0f};
        IconBitmap outSnap;
        IconBitmap inSnap;
        winrt::com_ptr<ID2D1Bitmap1> outGpuBmp;
        winrt::com_ptr<ID2D1Bitmap1> inGpuBmp;
        D2D1_RECT_F outStartPx{};
        D2D1_RECT_F outEndPx{};
        D2D1_RECT_F inStartPx{};
        D2D1_RECT_F inEndPx{};
        std::vector<HWND> pendingRestoreHwnds;
        std::wstring pendingTargetKey;
        std::wstring launchingKey;
        // 最小化收纳用单向收缩：真窗口尺寸大，3D 透视会让卡片严重变形；
        // 此处改为纯缩放平移，保持与 macOS 一致的干净“缩进左侧条”观感。
        bool shrinkToStage = false;
    };

    static LRESULT CALLBACK StripWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK TriggerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK FlyWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    LRESULT HandleStripMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleTriggerMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void CaptureLiveStageSnapshots();
    void RefreshExistingCardSnapshotsInPlace();
    void NudgeActiveStageWindowsAwayFromStrip();
    void SuppressDwmTransitionFor(HWND hwnd);
    void RestoreAllDwmTransitions();
    void FinishFlySwapAndCommit();
    void RebuildCards();
    void ApplyStageVisibility();
    bool ReconcileStageWindowVisibility();  // 收敛式收窗：已有卡片的应用若窗口仍可见则强制收起，直到“有卡即已收窗”
    bool StartFlySwapTransition(const GroupCard& clickedCard, const TrackedApp& targetApp);
    bool EnsureFlySurfaceForMonitor(HMONITOR mon);
    void Redraw();
    void RedrawFlyOverlay();
    void UpdateStripPlacement();
    void RequestWake();
    int HitTestCard(float lx, float ly) const;

    HWND m_stripHwnd = nullptr;
    HWND m_triggerHwnd = nullptr;
    HWND m_flyHwnd = nullptr;
    CompositionHost* m_host = nullptr;
    GraphicsDevice* m_gfx = nullptr;
    std::function<void()> m_onWake;

    wuc::Desktop::DesktopWindowTarget m_target{nullptr};
    wuc::ContainerVisual m_root{nullptr};
    wuc::SpriteVisual m_canvas{nullptr};
    wuc::CompositionDrawingSurface m_surface{nullptr};

    wuc::Desktop::DesktopWindowTarget m_flyTarget{nullptr};
    wuc::ContainerVisual m_flyRoot{nullptr};
    wuc::SpriteVisual m_flyCanvas{nullptr};
    wuc::CompositionDrawingSurface m_flySurface{nullptr};
    int m_flyW = 0;
    int m_flyH = 0;
    int m_monLeftPx = 0;
    int m_monTopPx = 0;

    winrt::com_ptr<IDWriteTextFormat> m_badgeFmt;
    winrt::com_ptr<IDWriteTextFormat> m_tipFmt;

    bool m_enabled = false;
    bool m_fullscreenHidden = false;
    bool m_autoHide = true;
    bool m_useMacIcons = true;
    int m_maxGroups = 5;
    bool m_menuBarVisible = true;
    HMONITOR m_monitor = nullptr;
    float m_dpiScale = 1.0f;
    Theme m_theme{};
    int m_winW = 196;
    int m_winH = 560;
    float m_canvasHDip = 560.0f;
    float m_textFmtDpi = 0.0f;
    int m_surfaceW = 0;
    int m_surfaceH = 0;
    int m_flySurfaceW = 0;
    int m_flySurfaceH = 0;
    int m_stripScreenX = 0;
    int m_stripScreenY = 0;
    bool m_deferredUpdateAfterFly = false;
    std::vector<HWND> m_dwmSuppressedHwnds;

    bool m_stripHiddenByAutoHide = false;
    Spring m_stripHideProgress{0.0f, 0.0f, 0.0f};  // 0=完全展开, 1=平滑向左收起隐藏
    bool m_menuOverlayActive = false;
    HWND m_menuOverlayHwnd = nullptr;
    Spring m_menuDimOpacity{1.0f, 0.0f, 1.0f};     // 菜单栏下拉时柔和降至 0.42，视觉让位不抢焦
    uint64_t m_snapshotRev = 0;
    std::wstring m_lastCardsSig;
    uint64_t m_removalSettleStartMs = 0;  // [沉降防抖] 纯删除重排的起始时刻(ms)，0=未挂起
    int m_lastStripX = 0;
    int m_lastStripY = 0;
    int m_lastStripW = 0;
    int m_lastStripH = 0;
    bool m_stripShownOnce = false;
    bool m_pointerOverStrip = false;
    int m_hoverIndex = -1;

    StageSelectionLogic m_logic;
    std::vector<TrackedApp> m_apps;
    std::vector<GroupCard> m_cards;
    std::unordered_map<std::wstring, CardAnimState> m_cardAnims;
    FlySwapAnim m_fly;
    std::unordered_map<HWND, IconBitmap> m_liveWindowSnapshots;
    std::unordered_map<std::wstring, IconBitmap> m_iconCache;
    std::unordered_set<HWND> m_minimizedByUs;
    std::unordered_set<std::wstring> m_desktopHiddenKeys;  // 显示桌面藏下去、仍需在左侧条建卡的应用键
    ULONGLONG m_desktopHiddenRebuildDueMs = 0;  // 壁纸藏窗是异步最小化，卡片补建截止时间（0=无事等）
    ULONGLONG m_lastReconcileMs = 0;            // 收敛式收窗上次执行时刻(ms)，用于节流异步收窗重试
    int m_reconcileTries = 0;                   // 本轮切换内已发起的收窗尝试次数，防个别不可最小化窗口造成死循环
    std::unordered_set<HWND> m_snappedBypassNudgeHwnds;
    std::unordered_map<HWND, ULONGLONG> m_recentlyMinimizedByStageMs;
    HWND m_lastStowedHwnd = nullptr;  // 最近一次飞向左栏的窗口，供“桌面无可隐藏窗口”时回显
    std::wstring m_lastStowedKey;     // 最近一次收纳的应用组：固定排在卡片列表首位，与飞入落点一致
    std::wstring m_forcedInactiveKey; // 收缩动画开始时预放行的应用：窗口尚未报告最小化也先建卡，保证让位与落点同步
    std::unordered_set<std::wstring> m_restoringKeys;  // 正在从显示桌面恢复的应用：本轮重建不画卡
    ULONGLONG m_restoringDeadlineMs = 0;  // 回显抑制兜底截止：异步 SW_RESTORE 长期未落地时强制解除，避免卡片永久缺席
    ULONGLONG m_lastCaptureMs = 0;
    ULONGLONG m_activationGraceUntilMs = 0;
    std::wstring m_pendingActiveKey;
    std::wstring m_prevActiveKey;

    // 拖拽台前调度卡片到桌面左右半屏双窗并排状态
    bool m_dragCardDown = false;
    bool m_draggingCard = false;
    int m_dragCardIdx = -1;
    std::wstring m_dragCardKey;
    POINT m_dragStartPt{};
};
