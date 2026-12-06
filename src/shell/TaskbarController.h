#pragma once

enum class TaskbarMode {
    Keep,    // 保留原生任务栏共存
    Hide,    // 彻底隐藏原生任务栏并禁止鼠标触底唤起（退出/崩溃自动恢复）
    AppBar,  // 保留任务栏或单独注册 AppBar
};

class TaskbarController {
public:
    TaskbarController() = default;
    TaskbarController(const TaskbarController&) = delete;
    TaskbarController& operator=(const TaskbarController&) = delete;
    ~TaskbarController();

    void Initialize(HINSTANCE hInst, HWND dockInputHwnd);
    void Apply(TaskbarMode mode, bool reserveWorkArea, HWND ownerHwnd, HMONITOR monitor, int reserveExtentPx,
               UINT edge = ABE_BOTTOM, int menuReservePx = 0, UINT menuEdge = ABE_TOP);
    void EnforceHidden();
    void SetFullscreenPaused(bool fullscreen);
    void RestoreAll();
    void HandleTaskbarCreated();
    void HandleAppBarCallback(WPARAM wParam, LPARAM lParam);

    // 将目标显示器上已处于最大化状态的外部窗口（如 Chrome / Edge 浏览器）重新贴合最新工作区，防止顶部/底部内容被遮挡
    static void RefitMaximizedWindowsToWorkArea(HMONITOR monitor);

    bool IsSystemTaskbarHidden() const { return m_hiddenByUs; }
    void SetSystemTaskbarTemporaryVisible(bool visible);

    TaskbarMode Mode() const { return m_mode; }
    UINT TaskbarCreatedMessage() const { return m_taskbarCreatedMsg; }
    static UINT AppBarCallbackMessage() { return WM_APP + 20; }
    static UINT EdgeGuardHoverMessage() { return WM_APP + 21; }

    static void EmergencyRestoreTaskbar();
    static bool IsGlobalTaskbarSuppressed();
    static void SuppressTaskbarsIfHidden();
    void RefreshEdgeGuardOrder();

private:
    static void CALLBACK TaskbarWatchdogProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject,
                                             LONG idChild, DWORD eventThread, DWORD eventTime);
    static LRESULT CALLBACK GuardWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void SetSystemTaskbarsVisible(bool visible);
    void InstallWatchdog();
    void UninstallWatchdog();
    void UpdateEdgeGuard();
    void SyncWorkAreaAsync(const RECT& desired);
    void RegisterAppBar(bool fromCallback = false);
    void UnregisterAppBar();

    HINSTANCE m_hInst = nullptr;
    HWND m_dockInputHwnd = nullptr;
    HWND m_guardHwnd = nullptr;
    HWINEVENTHOOK m_watchdogHook = nullptr;

    TaskbarMode m_mode = TaskbarMode::Keep;
    bool m_reserveWorkArea = true;
    HWND m_ownerHwnd = nullptr;
    HMONITOR m_monitor = nullptr;
    int m_reserveExtentPx = 76;
    int m_menuReservePx = 0;
    UINT m_menuEdge = ABE_TOP;
    UINT m_edge = ABE_BOTTOM;
    bool m_appBarRegistered = false;
    bool m_hiddenByUs = false;
    bool m_fullscreenPaused = false;
    bool m_inAppBarUpdate = false;
    uint64_t m_lastAppBarCallbackMs = 0;
    RECT m_lastAppBarRect{};
    RECT m_lastGuardRect{};
    HWND m_lastGuardAfter = nullptr;
    bool m_lastGuardVisible = false;
    UINT m_taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");
};
