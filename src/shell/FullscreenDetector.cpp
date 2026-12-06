#include "pch.h"

#include "dock/DockHideAndMonitorLogic.h"
#include "shell/FullscreenDetector.h"
#include "shell/WorkAreaLogic.h"

namespace {

std::mutex g_customGamesMutex;
std::vector<std::wstring> g_customGameTokens;

bool IsInCustomGameExecutables(const wchar_t* exePathOrName) {
    if (!exePathOrName || !exePathOrName[0]) return false;
    std::lock_guard<std::mutex> lk(g_customGamesMutex);
    if (g_customGameTokens.empty()) return false;
    return workarea_logic::IsCustomGameExecutable(exePathOrName, g_customGameTokens);
}

bool IsDesktopOrShellClass(HWND hwnd) {
    wchar_t cls[96]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (dock_hide_logic::IsIgnoredOcclusionWindowClass(cls)) return true;
    return false;
}

HWND FindDesktopLayerHwnd() {
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (progman && FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
        return progman;
    }
    HWND worker = nullptr;
    while ((worker = FindWindowExW(nullptr, worker, L"WorkerW", nullptr)) != nullptr) {
        if (FindWindowExW(worker, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
            return worker;
        }
    }
    return progman;
}

std::wstring QueryProcessBaseNameLower(DWORD pid, std::unordered_map<DWORD, std::wstring>& cache) {
    if (pid == 0) return {};
    if (auto it = cache.find(pid); it != cache.end()) return it->second;
    std::wstring base = workarea_logic::QueryProcessExeNameSafe(pid);
    for (wchar_t& ch : base) {
        ch = static_cast<wchar_t>(towlower(ch));
    }
    cache.emplace(pid, base);
    return base;
}

bool HasVisibleUwpChildWindow(HWND frameHwnd, DWORD framePid) {
    struct Ctx {
        DWORD framePid = 0;
        bool found = false;
    } ctx{framePid, false};
    EnumChildWindows(
        frameHwnd,
        [](HWND child, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            DWORD cpid = 0;
            GetWindowThreadProcessId(child, &cpid);
            if (cpid == 0 || cpid == c->framePid) return TRUE;
            DWORD cloaked = 0;
            const bool isCloaked =
                SUCCEEDED(DwmGetWindowAttribute(child, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
            if (IsWindowVisible(child) && !isCloaked) {
                c->found = true;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

std::wstring FormatOcclusionReason(HWND hwnd, const std::wstring& exeBase, const wchar_t* cls, const RECT& rc) {
    wchar_t titleBuf[40]{};
    if (hwnd) {
        InternalGetWindowText(hwnd, titleBuf, ARRAYSIZE(titleBuf));
        for (wchar_t* p = titleBuf; *p; ++p) {
            if (*p == L'\r' || *p == L'\n') *p = L' ';
        }
    }
    wchar_t buf[320]{};
    swprintf_s(buf, L"%s/%s(0x%p,\"%s\")[%ld,%ld,%ld,%ld]", exeBase.empty() ? L"?" : exeBase.c_str(),
               (cls && cls[0]) ? cls : L"?", hwnd, titleBuf, rc.left, rc.top, rc.right, rc.bottom);
    return buf;
}

thread_local winrt::com_ptr<IVirtualDesktopManager> g_tlsVdm;

bool IsOnCurrentVirtualDesktop(HWND hwnd) {
    if (!hwnd) return true;
    if (!g_tlsVdm) {
        CoCreateInstance(CLSID_VirtualDesktopManager, nullptr, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(g_tlsVdm.put()));
    }
    if (g_tlsVdm) {
        BOOL onCurrent = TRUE;
        if (SUCCEEDED(g_tlsVdm->IsWindowOnCurrentVirtualDesktop(hwnd, &onCurrent)) && !onCurrent) {
            return false;
        }
    }
    return true;
}

bool GetVisualWindowRect(HWND hwnd, RECT& outRc) {
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &outRc, sizeof(outRc)))) {
        return true;
    }
    return GetWindowRect(hwnd, &outRc) != FALSE;
}

bool IsHwndMaximizedState(HWND hwnd) {
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd) != FALSE) return false;
    if (IsZoomed(hwnd) != FALSE) return true;
    WINDOWPLACEMENT wp{sizeof(wp)};
    if (GetWindowPlacement(hwnd, &wp) && wp.showCmd == SW_SHOWMAXIMIZED) {
        return true;
    }
    return false;
}

struct OcclusionQuery {
    DWORD selfPid = 0;
    HWND desktopLayerHwnd = nullptr;
    HMONITOR monitor = nullptr;
    RECT monitorRect{};
    RECT workRect{};
    RECT dockRect{};
    int topBarHeightPx = 0;
    bool needOcclusion = false;
    bool needMaximized = false;
    bool occluded = false;
    bool hasMaximized = false;
    bool topBarOverlapped = false;
    std::wstring occludedReason;
    std::wstring maximizedReason;
    std::unordered_map<DWORD, std::wstring> pidExeCache;
};

BOOL CALLBACK CheckOcclusionProc(HWND hwnd, LPARAM lParam) {
    auto* q = reinterpret_cast<OcclusionQuery*>(lParam);
    // Win+D 显示桌面保护：EnumWindows 严格按 Z 序从顶向下遍历，一旦抵达桌面图标宿主层 (Progman/WorkerW+SHELLDLL_DefView)，
    // 其下方的所有窗口均被桌面遮盖处于不可见态，立即停止枚举，根治“无窗口/显示桌面后程序坞依旧隐藏”！
    if (q->desktopLayerHwnd && hwnd == q->desktopLayerHwnd) {
        return FALSE;
    }
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == q->selfPid) return TRUE;

    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((style & WS_CHILD) != 0) return TRUE;
    if ((ex & WS_EX_TOOLWINDOW) != 0 && (ex & WS_EX_APPWINDOW) == 0) return TRUE;
    if ((ex & WS_EX_TRANSPARENT) != 0) return TRUE;
    if ((ex & WS_EX_NOACTIVATE) != 0 && (ex & WS_EX_APPWINDOW) == 0) return TRUE;

    bool hasLwaAlpha = false;
    BYTE lwaAlpha = 255;
    if ((ex & WS_EX_LAYERED) != 0) {
        DWORD lwaFlags = 0;
        if (GetLayeredWindowAttributes(hwnd, nullptr, &lwaAlpha, &lwaFlags) && (lwaFlags & LWA_ALPHA) != 0) {
            hasLwaAlpha = true;
        }
    }
    wchar_t titleChk[16]{};
    const bool hasWindowTitle = (InternalGetWindowText(hwnd, titleChk, ARRAYSIZE(titleChk)) > 0);
    if (dock_hide_logic::IsFramelessTransparentOverlayStyle(style, ex, hasLwaAlpha, lwaAlpha, hasWindowTitle)) {
        return TRUE;
    }

    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return TRUE;
    }

    wchar_t cls[96]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (dock_hide_logic::IsIgnoredOcclusionWindowClass(cls) || workarea_logic::IsScreenshotWindowClass(cls)) {
        return TRUE;
    }
    const bool isRdpClass =
        (_wcsicmp(cls, L"TscShellContainerClass") == 0 || _wcsicmp(cls, L"TscShellAxHostClassName") == 0);
    const bool zoomed = IsHwndMaximizedState(hwnd);

    // 过滤附属子弹出窗/浮层（如阴影宿窗、搜索浮条、工具提示），同时兼容 Delphi/Qt 隐藏 0x0 宿主 Owner 的主窗口；
    // 若子窗口本身已最大化，则绝不作为小浮层跳过！
    if (!zoomed) {
        if (HWND owner = GetWindow(hwnd, GW_OWNER); owner != nullptr && (ex & WS_EX_APPWINDOW) == 0) {
            HWND rootOwner = GetAncestor(owner, GA_ROOTOWNER);
            if (!rootOwner) rootOwner = owner;
            if (IsWindowVisible(rootOwner)) {
                RECT orc{};
                if (GetWindowRect(rootOwner, &orc) && (orc.right - orc.left > 8) && (orc.bottom - orc.top > 8)) {
                    return TRUE;
                }
            }
        }
    }

    RECT rc{};
    if (!GetVisualWindowRect(hwnd, rc)) return TRUE;
    const LONG w = rc.right - rc.left;
    const LONG h = rc.bottom - rc.top;
    if (w < 64 || h < 48) return TRUE;

    // 过滤落在虚拟屏幕之外的离屏辅助宿窗
    const int vLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vTop = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vRight = vLeft + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vBottom = vTop + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (rc.right <= vLeft - 16 || rc.left >= vRight + 16 || rc.bottom <= vTop - 16 || rc.top >= vBottom + 16) {
        return TRUE;
    }

    // 进程级过滤：跳过系统壳宿主、小组件、动态壁纸、桌面宠物（如 Mochi.Desktop.exe）与空 UWP 宿窗
    const std::wstring exeBase = QueryProcessBaseNameLower(pid, q->pidExeCache);
    if (dock_hide_logic::IsIgnoredOcclusionProcessName(exeBase.c_str())) {
        return TRUE;
    }
    if (exeBase == L"explorer.exe" && wcscmp(cls, L"CabinetWClass") != 0) {
        return TRUE;
    }
    if (exeBase == L"applicationframehost.exe" && !HasVisibleUwpChildWindow(hwnd, pid)) {
        return TRUE;
    }
    // 跳过无标题的 Chromium/Electron 隐藏宿主窗（此处窗口已通过 !IsIconic 且 DWMWA_CLOAKED==0 校验，
    // 在 Windows 10/11 下 100% 位于当前虚拟桌面，免去对全部顶层窗同步发起数十次 Explorer COM RPC！）
    if (!hasWindowTitle && (wcscmp(cls, L"Chrome_WidgetWin_1") == 0 || wcscmp(cls, L"Chrome_WidgetWin_0") == 0 ||
                            wcscmp(cls, L"Chrome_WidgetWin_2") == 0)) {
        return TRUE;
    }

    const bool onThisMon = (MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) == q->monitor);
    const bool spansMulti = !isRdpClass && workarea_logic::IsSpanningMultipleMonitors(rc, q->monitorRect);
    const bool isMaxOnMon =
        onThisMon && !spansMulti &&
        dock_hide_logic::IsWindowMaximizedOnMonitor(zoomed, rc, q->workRect, q->monitorRect);

    if (q->needOcclusion && !q->occluded) {
        RECT inter{};
        const bool touchesDock = IntersectRect(&inter, &rc, &q->dockRect) &&
                                 (inter.right - inter.left) >= 2 && (inter.bottom - inter.top) >= 2;
        if (touchesDock || isMaxOnMon) {
            q->occluded = true;
            q->occludedReason = FormatOcclusionReason(hwnd, exeBase, cls, rc);
        }
    }

    if (q->needMaximized && !q->hasMaximized && isMaxOnMon) {
        q->hasMaximized = true;
        q->maximizedReason = FormatOcclusionReason(hwnd, exeBase, cls, rc);
    }
    // Item 17：检测本屏是否存在顶边实际侵入顶部 Finder 栏物理带的最大化/贴顶窗口（如副屏/无边框/Qt/Electron 最大化盖住右上角三按钮）
    if (q->topBarHeightPx > 0 && !q->topBarOverlapped && onThisMon && !spansMulti) {
        const LONG monW = std::max<LONG>(1, q->monitorRect.right - q->monitorRect.left);
        const bool intrudesTopBar = (rc.top < q->monitorRect.top + q->topBarHeightPx - 2);
        const bool coversRightButtons = (rc.right >= q->monitorRect.right - 96) &&
                                        ((rc.right - rc.left) >= monW * 3 / 5);
        if (intrudesTopBar && (isMaxOnMon || zoomed || coversRightButtons)) {
            q->topBarOverlapped = true;
        }
    }

    const bool occDone = !q->needOcclusion || q->occluded;
    const bool maxDone = !q->needMaximized || q->hasMaximized;
    const bool topDone = (q->topBarHeightPx <= 0) || q->topBarOverlapped;
    return (occDone && maxDone && topDone) ? FALSE : TRUE;
}

}  // namespace

void FullscreenDetector::SetCustomGameExecutables(const std::vector<std::wstring>& apps) {
    std::vector<std::wstring> norm;
    norm.reserve(apps.size());
    for (const auto& a : apps) {
        const std::wstring tok = workarea_logic::NormalizeGameExeToken(a);
        if (!tok.empty() && std::find(norm.begin(), norm.end(), tok) == norm.end()) {
            norm.push_back(tok);
        }
    }
    std::lock_guard<std::mutex> lk(g_customGamesMutex);
    g_customGameTokens = std::move(norm);
}

OcclusionState FullscreenDetector::Detect(HMONITOR monitor, const RECT& dockScreenRectPx,
                                          bool checkDockOcclusion, bool checkMaximized,
                                          int topBarHeightPx) {
    OcclusionState res{};

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(monitor, &mi)) return res;

    // 针对全屏游戏场景的瞬态焦点切换消抖保护（按 HMONITOR 独立隔离，彻底消除双屏轮询互相覆盖！）
    struct LastFsState {
        HWND hwnd = nullptr;
        uint64_t tickMs = 0;
        bool gameMode = false;
    };
    static std::unordered_map<HMONITOR, LastFsState> s_lastFsByMon;
    const uint64_t nowMs = GetTickCount64();

    HWND fg = GetForegroundWindow();
    // 关键多屏截图保护：当前台处于微信/QQ/Snipaste/系统截图的跨双屏或全屏截图遮罩态时，
    // 绝不判定为全屏游戏触发 AppBar 注销、SPI_SETWORKAREA 广播或 RefitMaximizedWindowsToWorkArea！
    if (fg && workarea_logic::IsLiveScreenshotOverlayWindow(fg)) {
        return res;
    }

    // 预判定前台窗口是否位于本显示器，以及是否为最大化标准浏览器/现代窗口（防止 Edge 最大化 DXGI MPO 误触发 QUNS 全屏！）
    const HMONITOR fgMon = fg ? MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST) : nullptr;
    const bool fgOnThisMon = (fg != nullptr && fgMon == monitor);
    bool fgIsStandardMaximizedBrowser = false;
    if (fg && !IsIconic(fg)) {
        const bool fgZoomed = (IsZoomed(fg) != FALSE);
        wchar_t fgClsPre[64]{};
        GetClassNameW(fg, fgClsPre, ARRAYSIZE(fgClsPre));
        fgIsStandardMaximizedBrowser =
            fgZoomed && (wcscmp(fgClsPre, L"Chrome_WidgetWin_1") == 0 ||
                         wcscmp(fgClsPre, L"MozillaWindowClass") == 0 ||
                         wcscmp(fgClsPre, L"ApplicationFrameWindow") == 0);
    }

    // 0. 已知大型/竞技游戏进程（如 LOL / Valorant / CS2 / 三角洲 / 永劫无间等，含反作弊保护进程）及用户自定义游戏名单检测：
    // 一旦进入前台且位于当前屏幕，立即激活游戏模式并标记全屏遮挡（含窗口化/无边框游戏），彻底防止鼠标移至屏幕底边无故唤出 Dock！
    if (fg && fgOnThisMon) {
        DWORD fgPid = 0;
        GetWindowThreadProcessId(fg, &fgPid);
        if (fgPid != 0 && fgPid != GetCurrentProcessId() && !IsIconic(fg)) {
            static DWORD s_cachedGamePid = 0;
            static uint64_t s_cachedGamePidMs = 0;
            static std::wstring s_cachedGameExe;
            if (fgPid != s_cachedGamePid || (nowMs - s_cachedGamePidMs >= 2500ULL)) {
                s_cachedGamePid = fgPid;
                s_cachedGamePidMs = nowMs;
                s_cachedGameExe = workarea_logic::QueryProcessExeNameSafe(fgPid);
            }
            if (!s_cachedGameExe.empty() &&
                (workarea_logic::IsKnownGameExecutable(s_cachedGameExe.c_str()) ||
                 IsInCustomGameExecutables(s_cachedGameExe.c_str()))) {
                res.gameMode = true;
                res.fullscreen = true;
                res.occluded = true;
                s_lastFsByMon[monitor] = {fg, nowMs, true};
                return res;
            }
        }
    }

    // 1. 系统通知状态检测（仅当前台窗口属于本显示器且非最大化常规浏览器时才生效，根治主屏 Edge 最大化播放视频/MPO 被误判全屏杀死 Dock 触边条！）
    QUERY_USER_NOTIFICATION_STATE quns{};
    if (SUCCEEDED(SHQueryUserNotificationState(&quns))) {
        if ((quns == QUNS_RUNNING_D3D_FULL_SCREEN || quns == QUNS_PRESENTATION_MODE) &&
            fgOnThisMon && !fgIsStandardMaximizedBrowser) {
            res.fullscreen = true;
            res.occluded = true;
            if (quns == QUNS_RUNNING_D3D_FULL_SCREEN) res.gameMode = true;
            s_lastFsByMon[monitor] = {fg, nowMs, res.gameMode};
            return res;
        }
    }

    // 2. 前台真正全屏应用检测（覆盖 F11 浏览器全屏 / 视频全屏 / 无边框全屏游戏 / 伪带 WS_CAPTION 的全屏客户区游戏）
    std::unordered_map<DWORD, std::wstring> fgExeCache;
    if (fg && IsWindowVisible(fg)) {
        DWORD fgPid = 0;
        GetWindowThreadProcessId(fg, &fgPid);
        wchar_t fgClsCheck[96]{};
        GetClassNameW(fg, fgClsCheck, ARRAYSIZE(fgClsCheck));
        const LONG_PTR fgStyle = GetWindowLongPtrW(fg, GWL_STYLE);
        const LONG_PTR fgEx = GetWindowLongPtrW(fg, GWL_EXSTYLE);
        bool fgHasLwa = false;
        BYTE fgLwaAlpha = 255;
        if ((fgEx & WS_EX_LAYERED) != 0) {
            DWORD lwaFlags = 0;
            if (GetLayeredWindowAttributes(fg, nullptr, &fgLwaAlpha, &lwaFlags) && (lwaFlags & LWA_ALPHA) != 0) {
                fgHasLwa = true;
            }
        }
        const std::wstring fgExeBase = QueryProcessBaseNameLower(fgPid, fgExeCache);
        wchar_t fgTitleChk[16]{};
        const bool fgHasTitle = (InternalGetWindowText(fg, fgTitleChk, ARRAYSIZE(fgTitleChk)) > 0);
        const bool fgIsZeroTitleChromium =
            !fgHasTitle && (wcscmp(fgClsCheck, L"Chrome_WidgetWin_1") == 0 ||
                            wcscmp(fgClsCheck, L"Chrome_WidgetWin_0") == 0 ||
                            wcscmp(fgClsCheck, L"Chrome_WidgetWin_2") == 0);
        DWORD fgCloaked = 0;
        const bool fgIsCloaked =
            SUCCEEDED(DwmGetWindowAttribute(fg, DWMWA_CLOAKED, &fgCloaked, sizeof(fgCloaked))) && fgCloaked != 0;
        const bool isTrayOrPopupFg =
            fgIsCloaked ||
            dock_hide_logic::IsIgnoredOcclusionWindowClass(fgClsCheck) ||
            dock_hide_logic::IsIgnoredOcclusionProcessName(fgExeBase.c_str()) ||
            dock_hide_logic::IsFramelessTransparentOverlayStyle(fgStyle, fgEx, fgHasLwa, fgLwaAlpha, fgHasTitle) ||
            fgIsZeroTitleChromium ||
            (IsIconic(fg) && !IsOnCurrentVirtualDesktop(fg)) ||
            (fgExeBase == L"explorer.exe" && wcscmp(fgClsCheck, L"CabinetWClass") != 0) ||
            (fgExeBase == L"applicationframehost.exe" && !HasVisibleUwpChildWindow(fg, fgPid)) ||
            wcsstr(fgClsCheck, L"TrayIcon") != nullptr ||
            wcsstr(fgClsCheck, L"Popup") != nullptr;
        if (fgPid != GetCurrentProcessId() && !IsIconic(fg) && !IsDesktopOrShellClass(fg) && !isTrayOrPopupFg) {
            RECT fgRect{};
            if (GetVisualWindowRect(fg, fgRect)) {
                // 跨多屏窗口不属于单屏全屏视频/游戏，严禁误触发全屏工作区切换
                if (!workarea_logic::IsSpanningMultipleMonitors(fgRect, mi.rcMonitor)) {
                    const bool zoomed = IsHwndMaximizedState(fg);
                    const bool isStandardBrowserMaximized = fgIsStandardMaximizedBrowser;
                    const bool coversMonitor =
                        fgRect.left <= mi.rcMonitor.left + 1 && fgRect.top <= mi.rcMonitor.top + 1 &&
                        fgRect.right >= mi.rcMonitor.right - 1 && fgRect.bottom >= mi.rcMonitor.bottom - 1;

                    // 额外检测客户区是否 100% 铺满显示器（兼容部分 Unity/UE 游戏保留 WS_CAPTION 却将标题栏推到屏幕外做无边框全屏）
                    // Item 11 修复：凡 IsZoomed(fg) 为真的常规/无边框自绘窗口（包括 Flutter 的 Karing、Tauri/Electron 的 Clash、Chrome/Edge），
                    // 一律归类为最大化窗口而非独占全屏，避免提前 return 导致 hideOnMaximized 失效或锁死 Dock 触边！
                    const bool isMaximizedDesktopWindow = zoomed || isStandardBrowserMaximized;
                    const bool isFramelessMaximized =
                        !isMaximizedDesktopWindow &&
                        dock_hide_logic::IsWindowMaximizedOnMonitor(false, fgRect, mi.rcWork, mi.rcMonitor);
                    bool clientCoversMonitor = false;
                    if (!isMaximizedDesktopWindow) {
                        RECT cliRc{};
                        if (GetClientRect(fg, &cliRc) && cliRc.right > 0 && cliRc.bottom > 0) {
                            POINT tl{0, 0}, br{cliRc.right, cliRc.bottom};
                            if (ClientToScreen(fg, &tl) && ClientToScreen(fg, &br)) {
                                clientCoversMonitor =
                                    (tl.x <= mi.rcMonitor.left + 1 && tl.y <= mi.rcMonitor.top + 1 &&
                                     br.x >= mi.rcMonitor.right - 1 && br.y >= mi.rcMonitor.bottom - 1);
                            }
                        }
                    }

                    if ((clientCoversMonitor || (coversMonitor && !isMaximizedDesktopWindow)) &&
                        fgOnThisMon) {
                        res.fullscreen = true;
                        res.occluded = true;
                        res.occludedReason = FormatOcclusionReason(fg, fgExeBase, fgClsCheck, fgRect);
                        if (checkMaximized) {
                            res.hasMaximized = true;
                            res.maximizedReason = res.occludedReason;
                        }
                        if (topBarHeightPx > 0) res.topBarOverlapped = true;
                        s_lastFsByMon[monitor] = {fg, nowMs, res.gameMode};
                        return res;
                    }
                    // 前台任意有效窗口（含非最大化拖拽窗口）靠近或接触 Dock 感知区，或处于本屏最大化态时立即触发智能隐藏！
                    if (checkDockOcclusion && !res.occluded) {
                        RECT inter{};
                        const bool touchesDock = IntersectRect(&inter, &fgRect, &dockScreenRectPx) &&
                                                 (inter.right - inter.left) >= 2 && (inter.bottom - inter.top) >= 2;
                        if (touchesDock || ((isMaximizedDesktopWindow || isFramelessMaximized) && fgOnThisMon)) {
                            res.occluded = true;
                            res.occludedReason = FormatOcclusionReason(fg, fgExeBase, fgClsCheck, fgRect);
                        }
                    }
                    if ((isMaximizedDesktopWindow || isFramelessMaximized) && fgOnThisMon) {
                        if (checkMaximized) {
                            res.hasMaximized = true;
                            res.maximizedReason = FormatOcclusionReason(fg, fgExeBase, fgClsCheck, fgRect);
                        }
                        if (topBarHeightPx > 0 && fgRect.top < mi.rcMonitor.top + topBarHeightPx - 2) {
                            res.topBarOverlapped = true;
                        }
                    } else if (fgOnThisMon && topBarHeightPx > 0 &&
                               fgRect.top < mi.rcMonitor.top + topBarHeightPx - 2 &&
                               (fgRect.right - fgRect.left) >= (mi.rcMonitor.right - mi.rcMonitor.left) * 55 / 100) {
                        // O(1) 快速路径：前台普通窗口主动拖入顶栏安全区时同样避让 Finder 顶栏
                        res.topBarOverlapped = true;
                    }
                }
            }
        }
    } else {
        auto itLast = s_lastFsByMon.find(monitor);
        if (itLast != s_lastFsByMon.end() && itLast->second.hwnd && (nowMs - itLast->second.tickMs <= 800) &&
            IsWindow(itLast->second.hwnd) && IsWindowVisible(itLast->second.hwnd) &&
            !IsIconic(itLast->second.hwnd)) {
            // GetForegroundWindow() 短暂为空（全屏游戏切场景/分辨率瞬间）且原全屏窗口仍存活可见时保持全屏态防闪烁
            res.fullscreen = true;
            res.occluded = true;
            res.gameMode = itLast->second.gameMode;
            if (checkMaximized) res.hasMaximized = true;
            if (topBarHeightPx > 0) res.topBarOverlapped = true;
            return res;
        }
    }

    // 关键性能优化（v3.5.5）：当智能隐藏与最大化隐藏均关闭时，仅依赖上述 O(1) 前台窗口检测即可满足 Finder 顶栏避让，
    // 绝不在每 260ms 强制全量 EnumWindows 遍历数百窗口导致掉帧！
    if (!checkDockOcclusion && !checkMaximized) {
        return res;
    }

    // 3. 普通窗口遮挡 Dock 区域检测 + 任意可见最大化窗口检测 + 顶部 Finder 栏侵入检测
    OcclusionQuery q;
    q.selfPid = GetCurrentProcessId();
    q.desktopLayerHwnd = FindDesktopLayerHwnd();
    q.monitor = monitor;
    q.monitorRect = mi.rcMonitor;
    q.workRect = mi.rcWork;
    q.dockRect = dockScreenRectPx;
    q.topBarHeightPx = topBarHeightPx;
    q.needOcclusion = checkDockOcclusion && !res.occluded;
    q.needMaximized = checkMaximized && !res.hasMaximized;
    q.pidExeCache = std::move(fgExeCache);
    if (q.needOcclusion || q.needMaximized || (topBarHeightPx > 0 && !res.topBarOverlapped)) {
        EnumWindows(&CheckOcclusionProc, reinterpret_cast<LPARAM>(&q));
    }
    if (q.occluded && !res.occluded) {
        res.occluded = true;
        res.occludedReason = std::move(q.occludedReason);
    }
    if (q.hasMaximized && !res.hasMaximized) {
        res.hasMaximized = true;
        res.maximizedReason = std::move(q.maximizedReason);
    }
    res.topBarOverlapped = res.topBarOverlapped || q.topBarOverlapped;
    return res;
}

void FullscreenDetector::ReleaseThreadComCache() {
    g_tlsVdm = nullptr;
}
