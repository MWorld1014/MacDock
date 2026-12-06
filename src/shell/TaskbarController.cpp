#include "pch.h"

#include "core/Log.h"
#include "shell/TaskbarController.h"
#include "shell/TrayBridge.h"
#include "shell/WorkAreaLogic.h"

namespace {

constexpr wchar_t kGuardClass[] = L"MacDockTaskbarGuard";

std::atomic<bool> g_taskbarHidden{false};
std::atomic<bool> g_savedAutoHideValid{false};
std::atomic<UINT> g_savedAutoHideState{0};

bool IsSystemTaskbarClass(HWND hwnd) {
    if (!hwnd) return false;
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) == 0) return false;
    return wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0;
}

void SuppressSingleTaskbar(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    ShowWindowAsync(hwnd, SW_HIDE);
    SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_HIDEWINDOW | SWP_ASYNCWINDOWPOS);
}

void RestoreSingleTaskbar(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    SetWindowRgn(hwnd, nullptr, TRUE);
    EnableWindow(hwnd, TRUE);
    ShowWindowAsync(hwnd, SW_SHOW);
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_ASYNCWINDOWPOS);
}

void SetExplorerAutoHideState(bool enableAutoHide) {
    HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!primary || IsHungAppWindow(primary)) return;

    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = primary;

    if (enableAutoHide) {
        if (!g_savedAutoHideValid.exchange(true)) {
            const UINT cur = static_cast<UINT>(SHAppBarMessage(ABM_GETSTATE, &abd));
            g_savedAutoHideState.store(cur);
        }
        abd.lParam = ABS_AUTOHIDE;
        SHAppBarMessage(ABM_SETSTATE, &abd);
    } else if (g_savedAutoHideValid.exchange(false)) {
        abd.lParam = static_cast<LPARAM>(g_savedAutoHideState.load());
        SHAppBarMessage(ABM_SETSTATE, &abd);
    }
}

void SetAllTaskbarWindowsVisible(bool visible) {
    if (!visible) {
        g_taskbarHidden.store(true);
        SetExplorerAutoHideState(true);
        if (HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
            SuppressSingleTaskbar(primary);
        }
        HWND secondary = nullptr;
        while ((secondary = FindWindowExW(nullptr, secondary, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) {
            SuppressSingleTaskbar(secondary);
        }
    } else {
        g_taskbarHidden.store(false);
        SetExplorerAutoHideState(false);
        if (HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
            RestoreSingleTaskbar(primary);
        }
        HWND secondary = nullptr;
        while ((secondary = FindWindowExW(nullptr, secondary, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) {
            RestoreSingleTaskbar(secondary);
        }
    }
}

}  // namespace

TaskbarController::~TaskbarController() {
    RestoreAll();
    if (m_guardHwnd) {
        DestroyWindow(m_guardHwnd);
        m_guardHwnd = nullptr;
    }
}

void TaskbarController::EmergencyRestoreTaskbar() {
    if (g_taskbarHidden.exchange(false)) {
        SetAllTaskbarWindowsVisible(true);
    }
}

bool TaskbarController::IsGlobalTaskbarSuppressed() {
    return g_taskbarHidden.load(std::memory_order_acquire);
}

void TaskbarController::SuppressTaskbarsIfHidden() {
    if (!g_taskbarHidden.load(std::memory_order_acquire)) return;
    if (TrayBridge::IsExplorerTrayProxyActive()) return;
    if (HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        if (IsWindowVisible(primary)) {
            SuppressSingleTaskbar(primary);
        }
    }
    HWND secondary = nullptr;
    while ((secondary = FindWindowExW(nullptr, secondary, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) {
        if (IsWindowVisible(secondary)) {
            SuppressSingleTaskbar(secondary);
        }
    }
}

void TaskbarController::Initialize(HINSTANCE hInst, HWND dockInputHwnd) {
    m_hInst = hInst;
    m_dockInputHwnd = dockInputHwnd;
    if (m_guardHwnd || !hInst) return;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &TaskbarController::GuardWndProc;
    wc.lpszClassName = kGuardClass;
    RegisterClassExW(&wc);

    // 关键兼容性修复：无 DComp 视觉树的隐形防唤起边缘窗口必须采用 WS_EX_LAYERED (alpha=1)，
    // 禁止使用空 WS_EX_NOREDIRECTIONBITMAP，彻底消除 Intel Arc / 双显卡 MPO 翻转闪屏！
    m_guardHwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kGuardClass, L"MacDockTaskbarGuard", WS_POPUP, 0, 0, 100, 3, nullptr, nullptr, hInst, this);
    if (m_guardHwnd) {
        SetLayeredWindowAttributes(m_guardHwnd, 0, 1, LWA_ALPHA);
    }
}

void TaskbarController::Apply(TaskbarMode mode, bool reserveWorkArea, HWND ownerHwnd, HMONITOR monitor,
                              int reserveExtentPx, UINT edge, int menuReservePx, UINT menuEdge) {
    m_ownerHwnd = ownerHwnd;
    m_monitor = monitor;
    m_reserveExtentPx = std::max(32, reserveExtentPx);
    m_menuReservePx = std::max(0, menuReservePx);
    m_menuEdge = menuEdge;
    m_edge = edge;

    const bool wantHideSystemTaskbar = (mode == TaskbarMode::Hide);
    const bool wantAppBar = (mode == TaskbarMode::AppBar) || reserveWorkArea;

    if (!wantAppBar && m_appBarRegistered) {
        UnregisterAppBar();
    }
    if (!wantHideSystemTaskbar && m_hiddenByUs) {
        UninstallWatchdog();
        SetSystemTaskbarsVisible(true);
    }

    m_mode = mode;
    m_reserveWorkArea = reserveWorkArea;

    if (wantHideSystemTaskbar) {
        if (!m_hiddenByUs) {
            SetSystemTaskbarsVisible(false);
        }
        InstallWatchdog();
    } else {
        UninstallWatchdog();
    }

    if (wantAppBar && !m_fullscreenPaused) {
        m_lastAppBarRect = {};
        RegisterAppBar();
    } else if (m_appBarRegistered) {
        UnregisterAppBar();
    } else if (m_hiddenByUs && m_monitor && !m_fullscreenPaused) {
        // 未预留 Dock 但顶部菜单栏可能仍需预留（或释放）工作区
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(m_monitor, &mi) && (mi.dwFlags & MONITORINFOF_PRIMARY) != 0) {
            const RECT workRc =
                workarea_logic::ComputeDesiredWorkArea(mi.rcMonitor, false, m_edge, 0, m_menuReservePx, m_menuEdge);
            if (!EqualRect(&workRc, &mi.rcWork)) {
                SyncWorkAreaAsync(workRc);
                RefitMaximizedWindowsToWorkArea(m_monitor);
            }
        }
    }

    UpdateEdgeGuard();
}

void TaskbarController::EnforceHidden() {
    if (!m_hiddenByUs) return;
    if (TrayBridge::IsExplorerTrayProxyActive()) return;
    // 防死锁保护：当用户正在按住鼠标左键（例如在原生托盘溢出框拖拽图标 OLE DoDragDrop 或框选截图）时，
    // 严禁中途对 Shell_TrayWnd 执行强制 SW_HIDE，否则会导致 Explorer 鼠标捕获无法释放而卡死！
    if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) return;

    // 仅在窗口真正重新变为可见时才异步隐藏，绝不在每 260ms 无条件触发 SetWindowPos！
    if (HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        if (IsWindowVisible(primary)) {
            SuppressSingleTaskbar(primary);
        }
    }
    HWND secondary = nullptr;
    while ((secondary = FindWindowExW(nullptr, secondary, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) {
        if (IsWindowVisible(secondary)) {
            SuppressSingleTaskbar(secondary);
        }
    }
    UpdateEdgeGuard();
}

void TaskbarController::SetFullscreenPaused(bool fullscreen) {
    if (m_fullscreenPaused == fullscreen) return;
    m_fullscreenPaused = fullscreen;
    // UX-03：全屏视频/游戏本身铺满物理屏 rcMonitor（不受 rcWork 限制）；
    // 进出全屏时仅控制底部防唤起 EdgeGuard，严禁注销/重建 AppBar 或改动 SPI_SETWORKAREA 导致桌面图标反复重排！
    UpdateEdgeGuard();
}

void TaskbarController::SetSystemTaskbarTemporaryVisible(bool visible) {
    if (visible) {
        UninstallWatchdog();
        SetSystemTaskbarsVisible(true);
    } else {
        SetSystemTaskbarsVisible(false);
        InstallWatchdog();
    }
    UpdateEdgeGuard();
}

void TaskbarController::RestoreAll() {
    UninstallWatchdog();
    const bool wasHidden = m_hiddenByUs;
    HMONITOR mon = m_monitor;
    if (m_appBarRegistered) UnregisterAppBar();
    if (m_hiddenByUs) SetSystemTaskbarsVisible(true);
    if (wasHidden && mon) {
        bool nativeAutoHide = false;
        HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (primary && !IsHungAppWindow(primary)) {
            APPBARDATA abd{};
            abd.cbSize = sizeof(abd);
            abd.hWnd = primary;
            const UINT state = static_cast<UINT>(SHAppBarMessage(ABM_GETSTATE, &abd));
            nativeAutoHide = ((state & ABS_AUTOHIDE) != 0);
        }

        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi) && (mi.dwFlags & MONITORINFOF_PRIMARY) != 0) {
            if (nativeAutoHide) {
                // 仅当原生任务栏本身处于自动隐藏模式时，才恢复完整屏幕工作区
                RECT fullRc = mi.rcMonitor;
                SyncWorkAreaAsync(fullRc);
            } else if (primary && IsWindow(primary)) {
                // 常驻原生任务栏：严禁以 mi.rcMonitor 覆盖任务栏工作区预留，改为异步通知 Explorer 重算工作区
                PostMessageW(primary, WM_SETTINGCHANGE, SPI_SETWORKAREA, 0);
            }
        }
    }
    m_mode = TaskbarMode::Keep;
    UpdateEdgeGuard();
}

void TaskbarController::HandleTaskbarCreated() {
    LOG(L"TaskbarController: Explorer restarted, reapplying mode %d (reserve=%d)",
        static_cast<int>(m_mode), m_reserveWorkArea ? 1 : 0);
    if (m_mode == TaskbarMode::Hide) {
        SetSystemTaskbarsVisible(false);
        InstallWatchdog();
    }
    const bool wantAppBar = (m_mode == TaskbarMode::AppBar) || m_reserveWorkArea;
    if (wantAppBar && !m_fullscreenPaused) {
        m_appBarRegistered = false;
        m_lastAppBarRect = {};
        RegisterAppBar();
    }
    UpdateEdgeGuard();
}

void TaskbarController::HandleAppBarCallback(WPARAM wParam, LPARAM) {
    if (wParam != ABN_POSCHANGED) return;
    const uint64_t nowMs = GetTickCount64();
    if (!workarea_logic::ShouldProcessAppBarPosChanged(m_appBarRegistered, m_inAppBarUpdate,
                                                       m_fullscreenPaused, nowMs, m_lastAppBarCallbackMs)) {
        return;
    }
    m_lastAppBarCallbackMs = nowMs;
    RegisterAppBar(true);
}

void TaskbarController::SetSystemTaskbarsVisible(bool visible) {
    SetAllTaskbarWindowsVisible(visible);
    m_hiddenByUs = !visible;
}

void TaskbarController::InstallWatchdog() {
    if (m_watchdogHook) return;
    constexpr DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    m_watchdogHook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr,
                                     &TaskbarController::TaskbarWatchdogProc, 0, 0, flags);
}

void TaskbarController::UninstallWatchdog() {
    if (m_watchdogHook) {
        UnhookWinEvent(m_watchdogHook);
        m_watchdogHook = nullptr;
    }
}

void CALLBACK TaskbarController::TaskbarWatchdogProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject,
                                                     LONG idChild, DWORD, DWORD) {
    if (!g_taskbarHidden.load() || !hwnd) return;
    if (TrayBridge::IsExplorerTrayProxyActive()) return;
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return;
    if (event != EVENT_OBJECT_SHOW) return;
    if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) return;
    if (IsWindowVisible(hwnd) && IsSystemTaskbarClass(hwnd)) {
        SuppressSingleTaskbar(hwnd);
    }
}

LRESULT CALLBACK TaskbarController::GuardWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_MOUSEMOVE) {
        // 关键修复：防止主屏 3px 防任务栏唤起条静默吞噬底边鼠标移动导致自动隐藏 Dock 无法唤出！
        // 继续拦截原生 Windows 任务栏的同时，即时向 m_dockInputHwnd 转发底边触碰唤醒信号！
        auto* self = reinterpret_cast<TaskbarController*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self && self->m_dockInputHwnd && IsWindow(self->m_dockInputHwnd)) {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ClientToScreen(hwnd, &pt);
            PostMessageW(self->m_dockInputHwnd, EdgeGuardHoverMessage(), static_cast<WPARAM>(pt.x),
                         static_cast<LPARAM>(pt.y));
        }
        return 0;
    }
    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP ||
        msg == WM_CONTEXTMENU) {
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void TaskbarController::RefreshEdgeGuardOrder() {
    m_lastGuardAfter = nullptr;
    UpdateEdgeGuard();
}

void TaskbarController::UpdateEdgeGuard() {
    if (!m_guardHwnd) return;
    if (!m_hiddenByUs || m_fullscreenPaused) {
        if (m_lastGuardVisible) {
            ShowWindow(m_guardHwnd, SW_HIDE);
            m_lastGuardVisible = false;
        }
        return;
    }

    HMONITOR mon = m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;

    const int width = std::max(320, static_cast<int>(mi.rcMonitor.right - mi.rcMonitor.left));
    // BUG-16 优化：将防系统任务栏唤起边缘条压缩至 1px，既 100% 拦截自动隐藏任务栏，又不吃掉底层窗口 4–8px 底部缩放边框！
    constexpr int kGuardHeight = 1;
    const RECT nextRc{mi.rcMonitor.left, mi.rcMonitor.bottom - kGuardHeight, mi.rcMonitor.left + width,
                      mi.rcMonitor.bottom};
    const HWND insertAfter = (m_dockInputHwnd && IsWindow(m_dockInputHwnd)) ? m_dockInputHwnd : HWND_TOPMOST;

    // 脏检查：如果防唤起条矩形与层级未变化，跳过 SetWindowPos，杜绝 260ms 周期性 DWM MPO 闪烁！
    if (m_lastGuardVisible && EqualRect(&nextRc, &m_lastGuardRect) && insertAfter == m_lastGuardAfter) {
        return;
    }

    m_lastGuardRect = nextRc;
    m_lastGuardAfter = insertAfter;
    m_lastGuardVisible = true;
    SetWindowPos(m_guardHwnd, insertAfter, nextRc.left, nextRc.top, width, kGuardHeight,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void TaskbarController::SyncWorkAreaAsync(const RECT& desired) {
    RECT rc = desired;
    // 严禁使用 SPIF_SENDCHANGE（内部会同步 SendMessageTimeout 广播至全部顶层窗口并同步重入本线程 WndProc，
    // 切换顶部菜单栏开关时极易引发卡死/乒乓死循环）；改为先微秒级更新 win32k 工作区再异步通知！
    SystemParametersInfoW(SPI_SETWORKAREA, 0, &rc, 0);
    SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, SPI_SETWORKAREA, 0);
}

void TaskbarController::RegisterAppBar(bool fromCallback) {
    if (!m_ownerHwnd || !m_monitor || m_inAppBarUpdate) return;
    HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (primary && IsHungAppWindow(primary)) return;

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(m_monitor, &mi)) return;

    m_inAppBarUpdate = true;
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = m_ownerHwnd;
    abd.uCallbackMessage = AppBarCallbackMessage();

    if (!m_appBarRegistered) {
        if (SHAppBarMessage(ABM_NEW, &abd)) {
            m_appBarRegistered = true;
        } else {
            LOG(L"TaskbarController: ABM_NEW failed");
            m_inAppBarUpdate = false;
            return;
        }
    }

    abd.uEdge = m_edge;
    abd.rc = mi.rcMonitor;
    const int sameEdgeOffset = (m_edge == m_menuEdge) ? std::max(0, m_menuReservePx) : 0;
    auto clampEdge = [&]() {
        if (m_edge == ABE_LEFT) {
            abd.rc.left = mi.rcMonitor.left + sameEdgeOffset;
            abd.rc.right = abd.rc.left + m_reserveExtentPx;
        } else if (m_edge == ABE_RIGHT) {
            abd.rc.right = mi.rcMonitor.right - sameEdgeOffset;
            abd.rc.left = abd.rc.right - m_reserveExtentPx;
        } else if (m_edge == ABE_TOP) {
            abd.rc.top = mi.rcMonitor.top + sameEdgeOffset;
            abd.rc.bottom = abd.rc.top + m_reserveExtentPx;
        } else {
            abd.rc.top = abd.rc.bottom - m_reserveExtentPx;
        }
    };
    clampEdge();
    if (!EqualRect(&abd.rc, &m_lastAppBarRect)) {
        SHAppBarMessage(ABM_QUERYPOS, &abd);
        clampEdge();
        SHAppBarMessage(ABM_SETPOS, &abd);
        m_lastAppBarRect = abd.rc;
    }

    // 关键防死循环与工作区同步：仅在主动配置调用（非 ABN_POSCHANGED 回调）时同步 SPI_SETWORKAREA，
    // 且从 rcMonitor 重新计算目标工作区（确保关闭或移动菜单栏时能立即释放边缘工作区而不会被旧值锁死）！
    if (!fromCallback) {
        MONITORINFO miAfter{};
        miAfter.cbSize = sizeof(miAfter);
        if (GetMonitorInfoW(m_monitor, &miAfter)) {
            if (m_hiddenByUs && (miAfter.dwFlags & MONITORINFOF_PRIMARY) != 0) {
                const RECT desired = workarea_logic::ComputeDesiredWorkArea(
                    miAfter.rcMonitor, true, m_edge, m_reserveExtentPx, m_menuReservePx, m_menuEdge);
                if (!EqualRect(&desired, &miAfter.rcWork)) {
                    SyncWorkAreaAsync(desired);
                }
            }
            RefitMaximizedWindowsToWorkArea(m_monitor);
        }
    }

    m_inAppBarUpdate = false;
}

void TaskbarController::UnregisterAppBar() {
    if (!m_appBarRegistered || !m_ownerHwnd) return;
    m_inAppBarUpdate = true;
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = m_ownerHwnd;
    SHAppBarMessage(ABM_REMOVE, &abd);
    m_appBarRegistered = false;
    m_lastAppBarRect = {};

    if (m_hiddenByUs && m_monitor) {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(m_monitor, &mi) && (mi.dwFlags & MONITORINFOF_PRIMARY) != 0) {
            const RECT workRc =
                workarea_logic::ComputeDesiredWorkArea(mi.rcMonitor, false, m_edge, 0, m_menuReservePx, m_menuEdge);
            if (!EqualRect(&workRc, &mi.rcWork)) {
                SyncWorkAreaAsync(workRc);
            }
        }
    }
    m_inAppBarUpdate = false;
    if (m_monitor) RefitMaximizedWindowsToWorkArea(m_monitor);
}

void TaskbarController::RefitMaximizedWindowsToWorkArea(HMONITOR monitor) {
    if (!monitor) return;
    if (HWND fg = GetForegroundWindow(); fg && workarea_logic::IsLiveScreenshotOverlayWindow(fg)) {
        return;
    }
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(monitor, &mi)) return;

    struct RefitCtx {
        HMONITOR mon;
        RECT work;
        RECT monRc;
        DWORD selfPid;
    } ctx{monitor, mi.rcWork, mi.rcMonitor, GetCurrentProcessId()};

    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            const auto* c = reinterpret_cast<const RefitCtx*>(lp);
            if (!IsWindowVisible(hwnd) || !IsZoomed(hwnd) || IsHungAppWindow(hwnd)) return TRUE;

            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid == 0 || pid == c->selfPid) return TRUE;

            if (MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) != c->mon) return TRUE;

            wchar_t cls[96]{};
            GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
            if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
                wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
                wcsncmp(cls, L"MacDock", 7) == 0 || workarea_logic::IsScreenshotWindowClass(cls) ||
                // 需求 4 防线：Electron (VS Code / ChatGPT / 飞书)、UWP/MSIX 与 Qt/WPS 自绘标题栏最大化窗口
                // 严禁被周期性跨进程 SetWindowPos 强改尺寸，防止周期闪黑、界面错位或 GPU 异常崩溃！
                wcscmp(cls, L"Chrome_WidgetWin_1") == 0 ||
                wcscmp(cls, L"ApplicationFrameWindow") == 0 ||
                wcsncmp(cls, L"Qt", 2) == 0 ||
                wcsncmp(cls, L"KSO", 3) == 0 ||
                wcsstr(cls, L"WPS") != nullptr) {
                return TRUE;
            }
            if (workarea_logic::IsLiveScreenshotOverlayWindow(hwnd)) return TRUE;

            RECT winRc{};
            if (!GetWindowRect(hwnd, &winRc)) return TRUE;
            RECT extRc = winRc;
            DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &extRc, sizeof(extRc));

            const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
            if (!workarea_logic::ShouldRefitMaximizedWindow(extRc, c->monRc, c->work, style)) {
                return TRUE;
            }

            const int padL = std::max<LONG>(0, extRc.left - winRc.left);
            const int padT = std::max<LONG>(0, extRc.top - winRc.top);
            const int padR = std::max<LONG>(0, winRc.right - extRc.right);
            const int padB = std::max<LONG>(0, winRc.bottom - extRc.bottom);

            const int newX = c->work.left - padL;
            const int newY = c->work.top - padT;
            const int newW = (c->work.right - c->work.left) + padL + padR;
            const int newH = (c->work.bottom - c->work.top) + padT + padB;
            if (newW > 200 && newH > 150) {
                // 移除 SWP_FRAMECHANGED：避免破坏微信 Qt / 网易云 CEF 自绘标题栏窗口的客户区按钮热区映射！
                SetWindowPos(hwnd, nullptr, newX, newY, newW, newH,
                             SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
}
