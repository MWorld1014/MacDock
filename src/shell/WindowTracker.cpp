#include "pch.h"

#include "shell/AppResolver.h"
#include "shell/GameWindowLogic.h"
#include "shell/WindowTracker.h"
#include "shell/WorkAreaLogic.h"

WindowTracker* WindowTracker::s_instance = nullptr;

namespace {

struct PidMeta {
    std::wstring exePath;
    std::wstring exeLower;
    std::wstring aumid;
};

std::wstring QueryProcessImagePathFallback(DWORD pid) {
    return workarea_logic::QueryProcessImagePathSafe(pid);
}

struct WindowAppModelProps {
    std::wstring aumid;
    std::wstring relaunchCommand;
    std::wstring relaunchIcon;
    std::wstring relaunchDisplayName;
};

// 单次 SHGetPropertyStoreForWindow 读取窗口级 AppUserModel 属性（精准区分 Edge/Chrome PWA 并获取图标与重启命令）
// 内置 (HWND, PID) 15s 缓存，彻底避免高频 Refresh 时对每个顶层窗口重复执行 Shell COM IPC！
WindowAppModelProps QueryWindowAppModelProps(HWND hwnd) {
    WindowAppModelProps out;
    if (!hwnd) return out;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    struct CachedProps {
        DWORD pid = 0;
        ULONGLONG tickMs = 0;
        WindowAppModelProps props;
    };
    static std::unordered_map<HWND, CachedProps> s_cache;
    const ULONGLONG nowMs = GetTickCount64();
    if (auto it = s_cache.find(hwnd); it != s_cache.end()) {
        if (it->second.pid == pid && nowMs >= it->second.tickMs && (nowMs - it->second.tickMs) < 15000ULL) {
            return it->second.props;
        }
    }

    static constexpr GUID kFmtAppUserModel = {
        0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}};
    static constexpr PROPERTYKEY kPkeyRelaunchCmd{kFmtAppUserModel, 2};
    static constexpr PROPERTYKEY kPkeyRelaunchIcon{kFmtAppUserModel, 3};
    static constexpr PROPERTYKEY kPkeyRelaunchName{kFmtAppUserModel, 4};
    static constexpr PROPERTYKEY kPkeyAumid{kFmtAppUserModel, 5};

    winrt::com_ptr<IPropertyStore> store;
    if (SUCCEEDED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(store.put()))) && store) {
        auto readStr = [&](const PROPERTYKEY& pk) -> std::wstring {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            std::wstring val;
            if (SUCCEEDED(store->GetValue(pk, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal && pv.pwszVal[0]) {
                val = pv.pwszVal;
            }
            PropVariantClear(&pv);
            return val;
        };

        out.aumid = readStr(kPkeyAumid);
        out.relaunchCommand = readStr(kPkeyRelaunchCmd);
        out.relaunchIcon = readStr(kPkeyRelaunchIcon);
        out.relaunchDisplayName = readStr(kPkeyRelaunchName);
    }

    if (s_cache.size() >= 256) {
        for (auto it = s_cache.begin(); it != s_cache.end();) {
            if (!IsWindow(it->first) || nowMs < it->second.tickMs || (nowMs - it->second.tickMs) >= 15000ULL) {
                it = s_cache.erase(it);
            } else {
                ++it;
            }
        }
        if (s_cache.size() >= 256) s_cache.clear();
    }
    s_cache[hwnd] = CachedProps{pid, nowMs, out};
    return out;
}

std::wstring QueryWindowAumid(HWND hwnd) {
    return QueryWindowAppModelProps(hwnd).aumid;
}

// 递归解包 ApplicationFrameWindow（兼容最小化/挂起的 UWP 及 WinUI 3 / XAML Island 非 CoreWindow 子窗）
DWORD FindRealUwpChildPid(HWND frameHwnd, DWORD framePid, bool frameIconic) {
    struct UwpChildCtx {
        DWORD framePid = 0;
        bool frameIconic = false;
        DWORD bestVisibleCorePid = 0;
        DWORD bestVisibleAnyPid = 0;
        DWORD bestAnyPid = 0;
    } ctx{framePid, frameIconic, 0, 0, 0};

    EnumChildWindows(
        frameHwnd,
        [](HWND child, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<UwpChildCtx*>(lp);
            DWORD cpid = 0;
            GetWindowThreadProcessId(child, &cpid);
            if (cpid == 0 || cpid == c->framePid) return TRUE;
            if (c->bestAnyPid == 0) c->bestAnyPid = cpid;
            DWORD cloaked = 0;
            const bool isCloaked =
                SUCCEEDED(DwmGetWindowAttribute(child, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
            const bool vis = (IsWindowVisible(child) != FALSE) && !isCloaked;
            if (vis) {
                wchar_t cls[64]{};
                GetClassNameW(child, cls, ARRAYSIZE(cls));
                if (wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0) {
                    c->bestVisibleCorePid = cpid;
                    return FALSE;
                }
                if (c->bestVisibleAnyPid == 0) c->bestVisibleAnyPid = cpid;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    if (ctx.bestVisibleCorePid != 0) return ctx.bestVisibleCorePid;
    if (ctx.bestVisibleAnyPid != 0) return ctx.bestVisibleAnyPid;
    if (frameIconic) return ctx.bestAnyPid;
    return 0;
}

void QueryPidMetaCached(DWORD pid, std::unordered_map<DWORD, PidMeta>& cache, PidMeta& out) {
    if (pid == 0) return;
    auto it = cache.find(pid);
    if (it != cache.end()) {
        out = it->second;
        return;
    }

    struct TimedPidMeta {
        ULONGLONG tickMs = 0;
        PidMeta meta;
    };
    static std::unordered_map<DWORD, TimedPidMeta> s_globalPidCache;
    const ULONGLONG nowMs = GetTickCount64();
    if (auto gIt = s_globalPidCache.find(pid); gIt != s_globalPidCache.end()) {
        if (nowMs >= gIt->second.tickMs && (nowMs - gIt->second.tickMs) < 3000ULL) {
            cache.emplace(pid, gIt->second.meta);
            out = gIt->second.meta;
            return;
        }
    }

    PidMeta m;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buf[MAX_PATH * 2]{};
        DWORD len = ARRAYSIZE(buf);
        if (QueryFullProcessImageNameW(h, 0, buf, &len) && len > 0) {
            m.exePath.assign(buf, len);
            m.exeLower = AppResolver::NormalizeLower(m.exePath);
        }
        UINT32 aLen = 0;
        if (GetApplicationUserModelId(h, &aLen, nullptr) == ERROR_INSUFFICIENT_BUFFER && aLen > 1) {
            m.aumid.resize(aLen);
            if (GetApplicationUserModelId(h, &aLen, m.aumid.data()) == ERROR_SUCCESS) {
                if (!m.aumid.empty() && m.aumid.back() == L'\0') m.aumid.pop_back();
            } else {
                m.aumid.clear();
            }
        }
        CloseHandle(h);
    }
    if (m.exePath.empty()) {
        m.exePath = QueryProcessImagePathFallback(pid);
        if (!m.exePath.empty()) {
            m.exeLower = AppResolver::NormalizeLower(m.exePath);
        }
    }
    if (s_globalPidCache.size() >= 256) {
        for (auto gIt = s_globalPidCache.begin(); gIt != s_globalPidCache.end();) {
            if (nowMs < gIt->second.tickMs || (nowMs - gIt->second.tickMs) >= 3000ULL) {
                gIt = s_globalPidCache.erase(gIt);
            } else {
                ++gIt;
            }
        }
        if (s_globalPidCache.size() >= 256) s_globalPidCache.clear();
    }
    s_globalPidCache[pid] = TimedPidMeta{nowMs, m};
    cache.emplace(pid, m);
    out = std::move(m);
}

bool IsIgnoredWindowClass(const wchar_t* cls) {
    if (wcsncmp(cls, L"MacDock", 7) == 0) return true;
    // 彻底过滤 GDI+ 隐藏钩子窗 ("GDI+ Hook Window Class" / "GDI+ Window (douyin...)")、截图选区遮罩及系统辅助输入窗！
    if (wcsncmp(cls, L"GDI+", 4) == 0) return true;
    if (workarea_logic::IsScreenshotWindowClass(cls)) return true;
    return wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
           wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
           wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0 ||
           wcscmp(cls, L"ApplicationManager_DesktopShellWindow") == 0 ||
           wcscmp(cls, L"MultitaskingViewFrame") == 0 || wcscmp(cls, L"ForegroundStaging") == 0 ||
           wcscmp(cls, L"Xaml_WindowedPopupClass") == 0 ||
           wcscmp(cls, L"DummyDWMListenerWindow") == 0 || wcscmp(cls, L"IME") == 0 ||
           wcscmp(cls, L"MSCTFIME UI") == 0 || wcscmp(cls, L"CiceroUIWndFrame") == 0 ||
           wcscmp(cls, L"CEF-OSC-WIDGET") == 0;
}

bool IsIgnoredHelperTitle(const std::wstring& title) {
    if (title.empty()) return false;
    return _wcsnicmp(title.c_str(), L"GDI+ Window", 11) == 0 ||
           _wcsicmp(title.c_str(), L"ListaryPreviewPopup") == 0 ||
           _wcsicmp(title.c_str(), L"Default IME") == 0 ||
           _wcsicmp(title.c_str(), L"MSCTFIME UI") == 0 ||
           _wcsicmp(title.c_str(), L"NvSvc") == 0;
}

std::wstring_view ExtractFileNameLower(const std::wstring& pathLower) {
    const size_t pos = pathLower.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? std::wstring_view(pathLower)
                                       : std::wstring_view(pathLower).substr(pos + 1);
}

thread_local winrt::com_ptr<IVirtualDesktopManager> g_tlsVdm;

bool IsIgnoredProcessExeLower(const std::wstring& exeLower) {
    if (exeLower.empty()) return false;
    if (workarea_logic::IsScreenshotOverlayHostProcessName(exeLower.c_str())) return true;
    const std::wstring_view name = ExtractFileNameLower(exeLower);
    return name == L"searchhost.exe" || name == L"searchapp.exe" || name == L"startmenuexperiencehost.exe" ||
           name == L"shellexperiencehost.exe" || name == L"textinputhost.exe" || name == L"lockapp.exe" ||
           name == L"widgets.exe" || name == L"widgetboard.exe" || name == L"widgetservice.exe" ||
           name == L"microsoftstartfeedprovider.exe" || name == L"crossdeviceresume.exe" ||
           name == L"mirror_dock.exe" || name == L"scrcpy.exe" || name == L"adb.exe";
}

bool IsAppWindow(HWND hwnd, DWORD selfPid) {
    if (!IsWindowVisible(hwnd)) return false;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == selfPid) return false;

    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TOOLWINDOW) != 0 && (exStyle & WS_EX_APPWINDOW) == 0) return false;
    if ((exStyle & WS_EX_NOACTIVATE) != 0 && (exStyle & WS_EX_APPWINDOW) == 0) return false;

    wchar_t cls[128]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (IsIgnoredWindowClass(cls)) return false;
    const bool isKnownGameCls = game_logic::IsKnownGameWindowClass(cls);

    // 兼容 Delphi/VCL/Qt/WPF/MFC 等挂载不可见或 0x0 隐藏宿主 Owner 窗的主界面，以及 RiotWindowClass 游戏窗，绝不误杀！
    if (!isKnownGameCls) {
        if (HWND owner = GetWindow(hwnd, GW_OWNER); owner != nullptr && (exStyle & WS_EX_APPWINDOW) == 0) {
            HWND rootOwner = GetAncestor(owner, GA_ROOTOWNER);
            if (!rootOwner) rootOwner = owner;
            bool ownerVisibleLarge = false;
            if (IsWindowVisible(rootOwner)) {
                RECT orc{};
                if (GetWindowRect(rootOwner, &orc) && (orc.right - orc.left > 8) && (orc.bottom - orc.top > 8)) {
                    ownerVisibleLarge = true;
                }
            }
            if (ownerVisibleLarge) return false;
            // 隐藏 Owner 下的子窗需具备主窗最小尺寸（避免放行极小气泡/提示窗）
            if (!IsIconic(hwnd)) {
                RECT wr{};
                if (!GetWindowRect(hwnd, &wr) || (wr.right - wr.left < 160) || (wr.bottom - wr.top < 100)) {
                    return false;
                }
            }
        }
    }

    // 复用线程局部缓存的 IVirtualDesktopManager，仅对 Cloaked / 最小化窗口执行跨进程虚拟桌面校验并缓存 1.2s：
    // Windows 10/11 处于其他虚拟桌面的非最小化窗口必然带 DWM_CLOAKED_SHELL 标记，未 Cloaked 的正常可见窗 100% 位于当前桌面，
    // 省去每次 Refresh 对数十个可见窗同步发起 Explorer COM RPC（彻底消除 kTimerWindowSync 25ms 掉帧毛刺）！
    auto isOnCurrentVirtualDesktop = [](HWND h) -> bool {
        struct VdmCacheEntry {
            bool onCurrent = true;
            ULONGLONG tickMs = 0;
        };
        static std::unordered_map<HWND, VdmCacheEntry> s_vdmCache;
        const ULONGLONG nowMs = GetTickCount64();
        if (auto it = s_vdmCache.find(h); it != s_vdmCache.end()) {
            if (nowMs >= it->second.tickMs && (nowMs - it->second.tickMs) < 1200ULL) {
                return it->second.onCurrent;
            }
        }
        if (!g_tlsVdm) {
            CoCreateInstance(CLSID_VirtualDesktopManager, nullptr, CLSCTX_INPROC_SERVER,
                             IID_PPV_ARGS(g_tlsVdm.put()));
        }
        bool res = true;
        if (g_tlsVdm) {
            BOOL onCurrent = TRUE;
            if (SUCCEEDED(g_tlsVdm->IsWindowOnCurrentVirtualDesktop(h, &onCurrent)) && !onCurrent) {
                res = false;
            }
        }
        if (s_vdmCache.size() >= 128) {
            for (auto it = s_vdmCache.begin(); it != s_vdmCache.end();) {
                if (!IsWindow(it->first) || nowMs < it->second.tickMs || (nowMs - it->second.tickMs) >= 1200ULL) {
                    it = s_vdmCache.erase(it);
                } else {
                    ++it;
                }
            }
            if (s_vdmCache.size() >= 128) s_vdmCache.clear();
        }
        s_vdmCache[h] = VdmCacheEntry{res, nowMs};
        return res;
    };

    const bool iconic = (IsIconic(hwnd) != FALSE);
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        // Item 10 + v4.0.0：计算器等 UWP 与拼多多商家版等现代 Electron/CEF 应用最小化时会被框架或 Shell 标记
        // DWM_CLOAKED_APP(1) / DWM_CLOAKED_SHELL(2)，只要仍在当前虚拟桌面且正常尺寸有效即放行追踪以便一键唤起！
        if (!iconic || !isOnCurrentVirtualDesktop(hwnd)) {
            return false;
        }
        const bool isMinimizedUwpFrame = (wcscmp(cls, L"ApplicationFrameWindow") == 0);
        if (!isMinimizedUwpFrame) {
            WINDOWPLACEMENT wp{sizeof(wp)};
            const bool validNormalRect =
                GetWindowPlacement(hwnd, &wp) &&
                (wp.rcNormalPosition.right - wp.rcNormalPosition.left) >= 160 &&
                (wp.rcNormalPosition.bottom - wp.rcNormalPosition.top) >= 100;
            if (!validNormalRect) return false;
        }
    } else if (iconic && !isOnCurrentVirtualDesktop(hwnd)) {
        return false;
    }

    if (!iconic) {
        // 过滤完全不可见的透明占位/阴影壳窗（如 WPS/Qt/Electron 隐藏透明度 0 宿窗）
        if ((exStyle & WS_EX_LAYERED) != 0) {
            BYTE alpha = 255;
            DWORD lwaFlags = 0;
            if (GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &lwaFlags) &&
                (lwaFlags & LWA_ALPHA) != 0 && alpha == 0) {
                return false;
            }
        }
        RECT rc{};
        if (GetWindowRect(hwnd, &rc)) {
            if (rc.right - rc.left < 32 || rc.bottom - rc.top < 24) {
                return false;
            }
            // 过滤完全落在虚拟屏幕之外的离屏辅助宿窗（防止 WPS/个人程序离屏渲染窗污染窗口列表）
            const int vLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
            const int vTop = GetSystemMetrics(SM_YVIRTUALSCREEN);
            const int vRight = vLeft + GetSystemMetrics(SM_CXVIRTUALSCREEN);
            const int vBottom = vTop + GetSystemMetrics(SM_CYVIRTUALSCREEN);
            if (rc.right <= vLeft - 16 || rc.left >= vRight + 16 ||
                rc.bottom <= vTop - 16 || rc.top >= vBottom + 16) {
                return false;
            }
        }
        // 排除微信/QQ跨多屏全虚拟桌面截图覆盖窗，防止截图期间被纳入普通应用跟踪触发 StageManager 自动最小化其他窗口！
        if (workarea_logic::IsLiveScreenshotOverlayWindow(hwnd)) {
            return false;
        }
    } else {
        // 过滤完全透明且无标准交互样式的最小化后台辅助宿窗；保留带标题/正常尺寸的自绘/CEF 商业应用（如拼多多商家版）
        if ((exStyle & WS_EX_LAYERED) != 0) {
            BYTE alpha = 255;
            DWORD lwaFlags = 0;
            if (GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &lwaFlags) &&
                (lwaFlags & LWA_ALPHA) != 0 && alpha < 16) {
                const LONG_PTR stMin = GetWindowLongPtrW(hwnd, GWL_STYLE);
                const bool hasAppHint = ((stMin & (WS_CAPTION | WS_MINIMIZEBOX)) != 0) ||
                                        ((exStyle & WS_EX_APPWINDOW) != 0);
                WINDOWPLACEMENT wp{sizeof(wp)};
                const bool hasRealSize =
                    GetWindowPlacement(hwnd, &wp) &&
                    (wp.rcNormalPosition.right - wp.rcNormalPosition.left) >= 200 &&
                    (wp.rcNormalPosition.bottom - wp.rcNormalPosition.top) >= 140;
                if (!hasAppHint || !hasRealSize) {
                    return false;
                }
            }
        }
        // 兼容无边框自绘应用（Electron/Tauri/Qt/Flutter/CEF 去掉 WS_MINIMIZEBOX）与全屏游戏窗口（如 RiotWindowClass）：
        // 已知游戏窗口切屏最小化后一律无条件保留，不因 rcNormalPosition 暂小或缺少 WS_MINIMIZEBOX 被吞！
        if (!isKnownGameCls) {
            const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
            WINDOWPLACEMENT wp{sizeof(wp)};
            int nw = 0, nh = 0;
            if (GetWindowPlacement(hwnd, &wp)) {
                nw = wp.rcNormalPosition.right - wp.rcNormalPosition.left;
                nh = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top;
            }
            const bool hasMinStyle = ((style & WS_MINIMIZEBOX) != 0) || ((exStyle & WS_EX_APPWINDOW) != 0);
            if (hasMinStyle) {
                if (nw < 64 || nh < 48) return false;
            } else {
                if (nw < 160 || nh < 100) return false;
            }
        }
    }
    return true;
}

struct EnumContext {
    DWORD selfPid = 0;
    HWND foreground = nullptr;
    std::unordered_map<DWORD, PidMeta> pidCache;
    std::unordered_map<std::wstring, size_t> indexByKey;
    std::vector<TrackedApp> apps;
};

BOOL CALLBACK EnumTopWindowProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<EnumContext*>(lParam);
    if (!IsAppWindow(hwnd, ctx->selfPid)) return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);

    PidMeta meta;
    QueryPidMetaCached(pid, ctx->pidCache, meta);

    // 历史 UWP 窗口身份缓存：防止计算器等 UWP 最小化几秒进入 PLM 挂起后 CoreWindow detach 导致失去真实子进程信息
    static std::unordered_map<HWND, PidMeta> s_uwpHwndMetaCache;
    static std::unordered_map<HWND, DWORD> s_uwpHwndPidCache;

    if (ExtractFileNameLower(meta.exeLower) == L"applicationframehost.exe") {
        const bool iconic = (IsIconic(hwnd) != FALSE);
        const DWORD childPid = FindRealUwpChildPid(hwnd, pid, iconic);
        if (childPid != 0 && childPid != pid) {
            pid = childPid;
            QueryPidMetaCached(childPid, ctx->pidCache, meta);
            if (s_uwpHwndMetaCache.size() > 128) {
                s_uwpHwndMetaCache.clear();
                s_uwpHwndPidCache.clear();
            }
            s_uwpHwndMetaCache[hwnd] = meta;
            s_uwpHwndPidCache[hwnd] = childPid;
        } else if (iconic) {
            // UWP 挂起态回退：先查窗口级 AUMID，再查历史缓存，确保存活于 Dock 列表支持一键恢复！
            if (auto itM = s_uwpHwndMetaCache.find(hwnd); itM != s_uwpHwndMetaCache.end()) {
                meta = itM->second;
                if (auto itP = s_uwpHwndPidCache.find(hwnd); itP != s_uwpHwndPidCache.end()) pid = itP->second;
            } else {
                const std::wstring wAumid = QueryWindowAumid(hwnd);
                if (wAumid.empty()) return TRUE;
                meta.aumid = wAumid;
                meta.exePath.clear();
                meta.exeLower.clear();
            }
        } else {
            return TRUE;
        }
    }

    if (IsIgnoredProcessExeLower(meta.exeLower)) return TRUE;

    // 优先读取窗口级 AppUserModel 属性（让 Edge/Chrome 真 PWA 拥有独立稳定身份、真实名称、原生图标与准确启动指令，
    // 普通浏览器及多 Profile 仍归并回主图标）
    WindowAppModelProps winProps = QueryWindowAppModelProps(hwnd);
    std::wstring effectiveAumid = !winProps.aumid.empty() ? winProps.aumid : meta.aumid;

    wchar_t winCls[64]{};
    GetClassNameW(hwnd, winCls, ARRAYSIZE(winCls));

    // 访达 (explorer.exe) 严格仅将真实文件资源管理器窗口 (CabinetWClass) 视为应用窗口，
    // 杜绝系统隐藏壳窗被归入访达导致点击 Dock 访达图标无法弹出资源管理器！
    if (ExtractFileNameLower(meta.exeLower) == L"explorer.exe") {
        if (wcscmp(winCls, L"CabinetWClass") != 0) return TRUE;
    }

    // 严禁跨进程调用 GetWindowTextW（会发送同步 WM_GETTEXT，若外部程序未响应将拖死 MacDock UI 线程！）
    // 改用内核直读窗口标题的 InternalGetWindowText，微秒级返回、永不阻塞！
    wchar_t titleBuf[256]{};
    InternalGetWindowText(hwnd, titleBuf, ARRAYSIZE(titleBuf));
    std::wstring title(titleBuf);
    if (IsIgnoredHelperTitle(title)) return TRUE;

    // 彻底过滤 Chrome/Edge/Electron 后台驻留进程的无标题幽灵宿主窗（关闭浏览器后后台进程保留空标题 Chrome_WidgetWin_*），
    // 根治关闭 Chrome 后 Dock 仍残留最小化卡片及蓝色运行胶囊的缺陷！
    const bool isChromiumWidgetCls =
        (wcscmp(winCls, L"Chrome_WidgetWin_1") == 0 || wcscmp(winCls, L"Chrome_WidgetWin_0") == 0 ||
         wcscmp(winCls, L"Chrome_WidgetWin_2") == 0);
    if (title.empty() && isChromiumWidgetCls) {
        return TRUE;
    }
    const bool isKnownGameWin =
        game_logic::IsKnownGameWindowClass(winCls) || workarea_logic::IsKnownGameExecutable(meta.exePath.c_str());
    const bool isLolGameWin = game_logic::IsLolGameWindowOrExe(winCls, meta.exePath);
    const bool isLolClientWin = !isLolGameWin && game_logic::IsLolClientExecutable(meta.exePath);

    if (title.empty() && IsIconic(hwnd) && !isKnownGameWin) {
        const LONG_PTR minStyle = GetWindowLongPtrW(hwnd, GWL_STYLE);
        const LONG_PTR minExStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        // 放行具备最小化/系统菜单/WS_EX_APPWINDOW 且正常尺寸达标的无边框最小化应用（如拼多多商家版）；
        // 仅过滤无交互样式或尺寸过小的后台辅助宿窗（Chrome 无标题幽灵已由上方 isChromiumWidgetCls 拦截）。
        if ((minStyle & (WS_CAPTION | WS_MINIMIZEBOX | WS_SYSMENU)) == 0 &&
            (minExStyle & WS_EX_APPWINDOW) == 0) {
            return TRUE;
        }
        WINDOWPLACEMENT wp{sizeof(wp)};
        if (!GetWindowPlacement(hwnd, &wp) ||
            (wp.rcNormalPosition.right - wp.rcNormalPosition.left) < 180 ||
            (wp.rcNormalPosition.bottom - wp.rcNormalPosition.top) < 120) {
            return TRUE;
        }
    }
    if (title.empty()) {
        if (isLolGameWin) {
            title = L"英雄联盟 (游戏窗口)";
        } else if (isLolClientWin) {
            title = L"英雄联盟 (主页)";
        } else {
            title = !meta.exePath.empty()
                        ? AppResolver::FriendlyNameForPath(meta.exePath)
                        : (!effectiveAumid.empty() ? effectiveAumid : (L"应用 #" + std::to_wstring(pid)));
        }
    }

    std::wstring exeNameLow;
    if (!meta.exeLower.empty()) {
        const size_t sl = meta.exeLower.find_last_of(L"\\/");
        exeNameLow = (sl == std::wstring::npos) ? meta.exeLower : meta.exeLower.substr(sl + 1);
    }
    const bool isBrowserExe =
        (exeNameLow == L"msedge.exe" || exeNameLow == L"chrome.exe" ||
         exeNameLow == L"brave.exe" || exeNameLow == L"vivaldi.exe" ||
         AppResolver::IsBrowserProxyExe(exeNameLow));
    const bool cmdIsPwa = isBrowserExe && AppResolver::IsBrowserPwaCommandLine(winProps.relaunchCommand);
    const bool isPwa = isBrowserExe
                           ? (AppResolver::IsBrowserPwaAumid(effectiveAumid, exeNameLow) || cmdIsPwa)
                           : (!effectiveAumid.empty() && effectiveAumid != meta.aumid);
    if (isPwa && effectiveAumid.empty()) {
        const std::wstring pwaId = AppResolver::ExtractBrowserPwaAppId(winProps.relaunchCommand);
        if (!pwaId.empty()) {
            effectiveAumid = L"pwa:" + pwaId;
        }
    }
    const std::wstring aumidLower = AppResolver::NormalizeLower(effectiveAumid);

    std::wstring key;
    if (isBrowserExe && !isPwa && !meta.exeLower.empty()) {
        // 普通 Edge / Chrome（含多 Profile 窗口）统一归并到主浏览器 exe 键，彻底根治重复图标！
        key = L"exe:" + meta.exeLower;
    } else if (!aumidLower.empty()) {
        key = L"aumid:" + aumidLower;
    } else if (!meta.exeLower.empty()) {
        key = L"exe:" + meta.exeLower;
    } else {
        key = L"pid:" + std::to_wstring(pid);
    }

    auto it = ctx->indexByKey.find(key);
    size_t idx = 0;
    if (it == ctx->indexByKey.end()) {
        idx = ctx->apps.size();
        ctx->indexByKey.emplace(key, idx);

        TrackedApp app;
        app.key = key;
        app.exePath = meta.exePath;
        app.exePathLower = meta.exeLower;
        app.aumid = (isBrowserExe && !isPwa) ? L"" : effectiveAumid;
        app.aumidLower = (isBrowserExe && !isPwa) ? L"" : aumidLower;
        app.isBrowserPwa = (isBrowserExe && isPwa);
        if (app.isBrowserPwa) {
            app.relaunchCommand = winProps.relaunchCommand;
            app.relaunchIconResource = winProps.relaunchIcon;
        }
        // 仅真 PWA 优先采用 RelaunchDisplayNameResource（非 @ 资源路径时）再回退窗口标题；普通浏览器始终用浏览器友好名；
        // 英雄联盟双窗口（主页大厅 + 对局游戏窗）清晰标注中文角色，彻底消除识别混淆！
        if (isLolGameWin) {
            app.displayName = L"英雄联盟 · 游戏窗口";
        } else if (isLolClientWin) {
            app.displayName = L"英雄联盟 · 主页";
        } else if (app.isBrowserPwa && !winProps.relaunchDisplayName.empty() && winProps.relaunchDisplayName[0] != L'@') {
            app.displayName = winProps.relaunchDisplayName;
        } else {
            app.displayName = (!isPwa && !meta.exePath.empty()) ? AppResolver::FriendlyNameForPath(meta.exePath) : title;
        }
        if (app.displayName.empty()) app.displayName = title;
        ctx->apps.push_back(std::move(app));
    } else {
        idx = it->second;
    }

    auto& app = ctx->apps[idx];
    TrackedWindow win;
    win.hwnd = hwnd;
    win.pid = pid;
    win.title = std::move(title);
    win.minimized = IsIconic(hwnd) != FALSE;
    win.foreground = (hwnd == ctx->foreground);
    app.windows.push_back(std::move(win));

    if (std::find(app.pids.begin(), app.pids.end(), pid) == app.pids.end()) {
        app.pids.push_back(pid);
    }
    return TRUE;
}

}  // namespace

WindowTracker::~WindowTracker() {
    Stop();
}

void WindowTracker::Start(HWND notifyHwnd, UINT notifyMsg) {
    Stop();
    m_notifyHwnd = notifyHwnd;
    m_notifyMsg = notifyMsg;
    s_instance = this;

    constexpr DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    m_hookSystem = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_MINIMIZEEND, nullptr,
                                   &WindowTracker::WinEventProc, 0, 0, flags);
    // 精确订阅 CREATE..HIDE (0x8000..0x8003) 与 NAMECHANGE (0x800C)，跳过 LOCATIONCHANGE (0x800B) 高频风暴！
    m_hookObject = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_HIDE, nullptr,
                                   &WindowTracker::WinEventProc, 0, 0, flags);
    m_hookName = SetWinEventHook(EVENT_OBJECT_NAMECHANGE, EVENT_OBJECT_NAMECHANGE, nullptr,
                                 &WindowTracker::WinEventProc, 0, 0, flags);
    m_hookCloak = SetWinEventHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED, nullptr,
                                  &WindowTracker::WinEventProc, 0, 0, flags);
    Refresh();
}

void WindowTracker::Stop() {
    if (m_hookSystem) {
        UnhookWinEvent(m_hookSystem);
        m_hookSystem = nullptr;
    }
    if (m_hookObject) {
        UnhookWinEvent(m_hookObject);
        m_hookObject = nullptr;
    }
    if (m_hookName) {
        UnhookWinEvent(m_hookName);
        m_hookName = nullptr;
    }
    if (m_hookCloak) {
        UnhookWinEvent(m_hookCloak);
        m_hookCloak = nullptr;
    }
    if (s_instance == this) s_instance = nullptr;
}

void CALLBACK WindowTracker::WinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject,
                                          LONG idChild, DWORD, DWORD) {
    if (!s_instance || !hwnd) return;

    static const DWORD s_selfPid = GetCurrentProcessId();
    if (event == EVENT_SYSTEM_MINIMIZESTART) {
        if (idObject == OBJID_WINDOW && idChild == CHILDID_SELF) {
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid == s_selfPid) return;
            s_instance->m_lastMinimizedHwnd.store(hwnd);
            if (s_instance->m_notifyHwnd) {
                PostMessageW(s_instance->m_notifyHwnd, s_instance->m_notifyMsg, 1,
                             reinterpret_cast<LPARAM>(hwnd));
            }
            s_instance->SignalDirty();
        }
        return;
    }

    if (event == EVENT_SYSTEM_MINIMIZEEND) {
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == s_selfPid) return;
        s_instance->SignalDirty();
        return;
    }

    if (event == EVENT_SYSTEM_FOREGROUND) {
        if (idObject == OBJID_WINDOW && idChild == CHILDID_SELF && s_instance->m_notifyHwnd) {
            PostMessageW(s_instance->m_notifyHwnd, s_instance->m_notifyMsg, 3,
                         reinterpret_cast<LPARAM>(hwnd));
        }
        s_instance->SignalDirty();
        return;
    }

    if (event >= EVENT_OBJECT_CREATE) {
        if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return;
        if (event != EVENT_OBJECT_CREATE && event != EVENT_OBJECT_DESTROY &&
            event != EVENT_OBJECT_SHOW && event != EVENT_OBJECT_HIDE &&
            event != EVENT_OBJECT_NAMECHANGE && event != EVENT_OBJECT_CLOAKED &&
            event != EVENT_OBJECT_UNCLOAKED) {
            return;
        }
        // 高频 WinEvent 风暴拦截：立即丢弃 MacDock 自身窗口、所有 WS_CHILD 子控件（浏览器/Electron 内部控件）
        // 以及不可见/工具窗的标题变动；对顶层应用标题变动 (NAMECHANGE) 做 350ms 节流，彻底根治空载高 CPU 与动画期重型刷新风暴！
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == s_selfPid) return;
        if (event != EVENT_OBJECT_DESTROY) {
            const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
            if ((style & WS_CHILD) != 0) return;
            if (event == EVENT_OBJECT_NAMECHANGE) {
                if (!IsWindowVisible(hwnd)) return;
                const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                if ((ex & WS_EX_TOOLWINDOW) != 0 && (ex & WS_EX_APPWINDOW) == 0) return;
                static std::atomic<ULONGLONG> s_lastNameChangePostMs{0};
                const ULONGLONG nowMs = GetTickCount64();
                ULONGLONG prevMs = s_lastNameChangePostMs.load(std::memory_order_relaxed);
                if (nowMs >= prevMs && (nowMs - prevMs) < 350ULL) {
                    return;
                }
                s_lastNameChangePostMs.store(nowMs, std::memory_order_relaxed);
            }
        }
    } else if (event != EVENT_SYSTEM_MOVESIZEEND) {
        return;
    }

    s_instance->SignalDirty();
}

void WindowTracker::SignalDirty() {
    if (!m_notifyHwnd) return;
    bool expected = false;
    if (m_dirtyPosted.compare_exchange_strong(expected, true)) {
        PostMessageW(m_notifyHwnd, m_notifyMsg, 0, 0);
    }
}

void WindowTracker::Refresh() {
    m_dirtyPosted.store(false);
    const DWORD selfPid = GetCurrentProcessId();
    HWND rawFg = GetForegroundWindow();

    // 若当前前台窗口是 MacDock 自身的弹出菜单/顶栏/输入层（点击菜单栏时 ContextMenu 会短暂获取焦点），
    // 保留点击前最后一个有效的外部前台应用窗口，彻底杜绝将 MacDock 菜单窗或桌面 Progman/WorkerW 误当作当前活动窗口最小化/关闭！
    DWORD fgPid = 0;
    if (rawFg) GetWindowThreadProcessId(rawFg, &fgPid);
    if (fgPid == selfPid) {
        if (m_lastTrackedActiveHwnd && IsWindow(m_lastTrackedActiveHwnd) &&
            IsWindowVisible(m_lastTrackedActiveHwnd) && !IsIconic(m_lastTrackedActiveHwnd)) {
            rawFg = m_lastTrackedActiveHwnd;
        } else {
            rawFg = nullptr;
        }
    }

    EnumContext ctx;
    ctx.selfPid = selfPid;
    ctx.foreground = rawFg;
    EnumWindows(&EnumTopWindowProc, reinterpret_cast<LPARAM>(&ctx));

    // 反作弊路径补全：当 Tencent ACE / Riot Vanguard 剥离句柄导致 League of Legends.exe 仅拿到裸文件名时，
    // 利用同机存活的英雄联盟主页客户端路径推导出 ...\Game\League of Legends.exe 完整路径，保证图标与启动匹配 100% 完整！
    std::wstring lolClientExePath;
    for (const auto& a : ctx.apps) {
        if (game_logic::IsLolClientExecutable(a.exePath) && a.exePath.find_first_of(L"\\/") != std::wstring::npos) {
            lolClientExePath = a.exePath;
            break;
        }
    }
    if (!lolClientExePath.empty()) {
        for (auto& a : ctx.apps) {
            if (game_logic::IsLolGameExecutable(a.exePath) && a.exePath.find_first_of(L"\\/") == std::wstring::npos) {
                for (const auto& cand : game_logic::BuildSiblingLolGameExeCandidates(lolClientExePath)) {
                    if (GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES) {
                        a.exePath = cand;
                        a.exePathLower = AppResolver::NormalizeLower(cand);
                        break;
                    }
                }
            }
        }
    }

    m_apps = std::move(ctx.apps);

    HWND verifiedFg = nullptr;
    for (const auto& app : m_apps) {
        for (const auto& w : app.windows) {
            if (w.foreground && !w.minimized && w.hwnd && IsWindow(w.hwnd)) {
                verifiedFg = w.hwnd;
                break;
            }
        }
        if (verifiedFg) break;
    }

    m_foregroundHwnd = verifiedFg;
    if (verifiedFg) {
        m_lastTrackedActiveHwnd = verifiedFg;
    }
}

HWND WindowTracker::LastMinimizedOrActiveWindow() const {
    if (m_foregroundHwnd && IsWindow(m_foregroundHwnd) && !IsIconic(m_foregroundHwnd)) {
        return m_foregroundHwnd;
    }
    HWND lastMin = m_lastMinimizedHwnd.load();
    if (lastMin && IsWindow(lastMin) && IsIconic(lastMin)) {
        return lastMin;
    }
    if (m_lastTrackedActiveHwnd && IsWindow(m_lastTrackedActiveHwnd)) {
        return m_lastTrackedActiveHwnd;
    }
    for (const auto& app : m_apps) {
        for (const auto& w : app.windows) {
            if (w.minimized && w.hwnd && IsWindow(w.hwnd)) {
                return w.hwnd;
            }
        }
    }
    return nullptr;
}

std::wstring WindowTracker::ForegroundAppName() const {
    for (const auto& app : m_apps) {
        if (app.HasForeground()) return app.displayName;
    }
    return L"桌面";
}

HWND WindowTracker::TakeLastMinimizedHwnd() {
    return m_lastMinimizedHwnd.exchange(nullptr);
}

void WindowTracker::ReleaseThreadComCache() {
    g_tlsVdm = nullptr;
}
