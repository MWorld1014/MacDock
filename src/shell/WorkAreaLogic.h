#pragma once

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "shell/GameWindowLogic.h"

namespace workarea_logic {

// 根据显示器边界、菜单栏预留边缘（支持顶/左/右）与底部/左右/顶部 Dock 预留厚度，精确计算目标工作区：
// 关键修复：从 monitorRect 重新推导而非对旧 rcWork 取 std::max，确保关闭或移位菜单栏时立即无损释放对应边缘工作区！
inline RECT ComputeDesiredWorkArea(const RECT& monitorRect, bool reserveDock, UINT dockEdge,
                                   int dockReservePx, int menuReservePx, UINT menuEdge = ABE_TOP) {
    RECT desired = monitorRect;
    const int safeMenu = std::max(0, menuReservePx);
    const int safeDock = std::max(0, dockReservePx);

    if (safeMenu > 0) {
        if (menuEdge == ABE_LEFT) {
            desired.left = monitorRect.left + safeMenu;
        } else if (menuEdge == ABE_RIGHT) {
            desired.right = monitorRect.right - safeMenu;
        } else {
            desired.top = monitorRect.top + safeMenu;
        }
    }

    if (reserveDock && safeDock > 0) {
        if (dockEdge == ABE_LEFT) {
            desired.left = monitorRect.left + ((menuEdge == ABE_LEFT) ? safeMenu : 0) + safeDock;
        } else if (dockEdge == ABE_RIGHT) {
            desired.right = monitorRect.right - ((menuEdge == ABE_RIGHT) ? safeMenu : 0) - safeDock;
        } else if (dockEdge == ABE_TOP) {
            desired.top = monitorRect.top + ((menuEdge == ABE_TOP) ? safeMenu : 0) + safeDock;
        } else {
            desired.bottom = monitorRect.bottom - safeDock;
        }
    }

    // 防止极端小分辨率下工作区被压缩反转
    if (desired.right - desired.left < 320) {
        desired.left = monitorRect.left;
        desired.right = monitorRect.right;
    }
    if (desired.bottom - desired.top < 200) {
        desired.top = monitorRect.top;
        desired.bottom = monitorRect.bottom;
    }
    return desired;
}

// 过滤 WM_SETTINGCHANGE：只有系统主题/颜色切换才应触发全套窗口 ApplyTheme()，
// 严禁在 SPI_SETWORKAREA 广播时重入 ApplyTheme() 拖死当前设置窗口或引发死循环！
inline bool IsThemeSettingChange(WPARAM wParam, LPARAM lParam) {
    if (wParam == SPI_SETWORKAREA) return false;
    if (lParam == 0) return false;
    const auto* name = reinterpret_cast<const wchar_t*>(lParam);
    return wcscmp(name, L"ImmersiveColorSet") == 0 || wcscmp(name, L"WindowsThemeElement") == 0 ||
           wcscmp(name, L"ColorizationColor") == 0;
}

// AppBar 回调防抖与防重入闸门：杜绝 Explorer ABN_POSCHANGED <-> SPI_SETWORKAREA 乒乓死循环。
inline bool ShouldProcessAppBarPosChanged(bool appBarRegistered, bool inUpdate, bool fullscreenPaused,
                                          uint64_t nowMs, uint64_t lastHandledMs,
                                          uint64_t cooldownMs = 450) {
    if (!appBarRegistered || inUpdate || fullscreenPaused) return false;
    if (lastHandledMs != 0 && nowMs >= lastHandledMs && (nowMs - lastHandledMs) < cooldownMs) {
        return false;
    }
    return true;
}

// 判定窗口矩形是否跨越了多个显示器（超出单个显示器边界超过 36px 阴影容差）：
// 常见于微信 Alt+A / QQ / Snipaste / Win+Shift+S 的跨双屏全虚拟桌面截图覆盖遮罩窗。
inline bool IsSpanningMultipleMonitors(const RECT& winRc, const RECT& monRc, int shadowSlackPx = 36) {
    if (winRc.right <= winRc.left || winRc.bottom <= winRc.top) return false;
    const bool overLeft = (winRc.left < monRc.left - shadowSlackPx);
    const bool overRight = (winRc.right > monRc.right + shadowSlackPx);
    const bool overTop = (winRc.top < monRc.top - shadowSlackPx);
    const bool overBottom = (winRc.bottom > monRc.bottom + shadowSlackPx);
    return overLeft || overRight || overTop || overBottom;
}

// 仅纯系统全屏截图覆盖宿主（无常规工具主界面），WindowTracker 可安全直接按进程名跳过
inline bool IsScreenshotOverlayHostProcessName(const wchar_t* exeNameLower) {
    if (!exeNameLower || !exeNameLower[0]) return false;
    const wchar_t* base = exeNameLower;
    for (const wchar_t* p = exeNameLower; *p; ++p) {
        if (*p == L'\\' || *p == L'/') base = p + 1;
    }
    return _wcsicmp(base, L"screenclippinghost.exe") == 0 ||
           _wcsicmp(base, L"screencapturehost.exe") == 0;
}

inline bool IsScreenshotProcessName(const wchar_t* exeNameLower) {
    if (!exeNameLower || !exeNameLower[0]) return false;
    const wchar_t* base = exeNameLower;
    for (const wchar_t* p = exeNameLower; *p; ++p) {
        if (*p == L'\\' || *p == L'/') base = p + 1;
    }
    return _wcsicmp(base, L"screenclippinghost.exe") == 0 ||
           _wcsicmp(base, L"screencapturehost.exe") == 0 ||
           _wcsicmp(base, L"snippingtool.exe") == 0 ||
           _wcsicmp(base, L"screensketch.exe") == 0 ||
           _wcsicmp(base, L"snipaste.exe") == 0 ||
           _wcsicmp(base, L"pixpin.exe") == 0 ||
           _wcsicmp(base, L"sharex.exe") == 0 ||
           _wcsicmp(base, L"fscapture.exe") == 0 ||
           _wcsicmp(base, L"picpick.exe") == 0 ||
           _wcsicmp(base, L"flameshot.exe") == 0;
}

inline bool IsScreenshotWindowClass(const wchar_t* cls) {
    if (!cls || !cls[0]) return false;
    return _wcsicmp(cls, L"SnapshotWnd") == 0 ||
           _wcsicmp(cls, L"WeChatSnapshotWnd") == 0 ||
           _wcsicmp(cls, L"ScreenClippingHostWindowClass") == 0 ||
           _wcsicmp(cls, L"Snipaste_Overlay") == 0 ||
           wcsstr(cls, L"Snapshot") != nullptr ||
           wcsstr(cls, L"ScreenCapture") != nullptr ||
           wcsstr(cls, L"ScreenClip") != nullptr;
}

// 判定是否允许将最大化窗口贴合单屏工作区：
// 1) 严禁裁切跨多屏虚拟桌面窗口（防止双屏截图遮罩被拉回主屏或砍掉副屏画面）；
// 2) 严禁强改 WS_POPUP 自绘无边框窗口（微信 4.0 Qt6 / 网易云 CEF / Electron 自处理 WM_GETMINMAXINFO，
//    外部 SetWindowPos 会破坏 Qt6 QWindowsGeometryHint 状态机导致右上角最小化/关闭按钮热区失灵或假死！）；
// 3) 仅当带标准 WS_CAPTION 的传统 Win32 最大化窗口确实溢出或未填满目标工作区时才返回 true。
inline bool ShouldRefitMaximizedWindow(const RECT& extRc, const RECT& monRc, const RECT& workRc,
                                       LONG_PTR style) {
    if (IsSpanningMultipleMonitors(extRc, monRc)) return false;
    if ((style & WS_POPUP) != 0) return false;
    if ((style & WS_CAPTION) != WS_CAPTION) return false;

    const bool overflows = (extRc.top < workRc.top - 2) || (extRc.bottom > workRc.bottom + 2) ||
                           (extRc.left < workRc.left - 2) || (extRc.right > workRc.right + 2);
    const bool underfills = (std::abs(extRc.bottom - workRc.bottom) > 6 &&
                             extRc.bottom < workRc.bottom &&
                             extRc.top <= workRc.top + 4);
    return overflows || underfills;
}

inline std::wstring QueryProcessImagePathSafe(DWORD pid);
inline std::wstring QueryProcessExeNameSafe(DWORD pid);
inline bool IsKnownGameExecutable(const wchar_t* exePathOrName);

// 实时检测指定窗口是否为截图选区遮罩层（供 FullscreenDetector / StageManager / MultiMonitorFollow 统一豁免）
inline bool IsLiveScreenshotOverlayWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;

    wchar_t cls[128]{};
    if (GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) > 0) {
        if (IsScreenshotWindowClass(cls)) return true;
        // 明确豁免远程桌面 (mstsc.exe)、英雄联盟对局窗口 (RiotWindowClass) 及主流游戏/非截图无边框客户端，
        // 防止无边框/全屏游戏或远程桌面被误判成截图遮罩导致 Dock/WindowTracker 遗漏或隐藏失效！
        if (_wcsicmp(cls, L"TscShellContainerClass") == 0 ||
            _wcsicmp(cls, L"TscShellAxHostClassName") == 0 ||
            game_logic::IsKnownGameWindowClass(cls)) {
            return false;
        }
    }

    // 使用免句柄内核回退查询进程名，穿透反作弊（ACE / Vanguard）权限剥离，优先识别并豁免已知游戏进程；
    // 仅对纯截图覆盖宿主进程直接判定，Snipaste/ShareX/SnippingTool 正常编辑器主窗结合选区特征判断。
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    bool isScreenshotToolProc = false;
    if (pid != 0) {
        const std::wstring exeName = QueryProcessExeNameSafe(pid);
        if (!exeName.empty()) {
            if (IsKnownGameExecutable(exeName.c_str())) {
                return false;
            }
            if (IsScreenshotOverlayHostProcessName(exeName.c_str())) {
                return true;
            }
            isScreenshotToolProc = IsScreenshotProcessName(exeName.c_str());
        }
    }

    // 微信 4.0 Qt / QQ NT / 截图工具跨双屏或全屏选区遮罩：无标准标题栏、置顶且覆盖整屏或跨多屏大面积区域
    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) return false;
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return false;

    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    const bool framelessPopup = ((style & WS_POPUP) != 0) && ((style & WS_CAPTION) != WS_CAPTION);
    const bool coversMon = (wr.left <= mi.rcMonitor.left + 2 && wr.top <= mi.rcMonitor.top + 2 &&
                            wr.right >= mi.rcMonitor.right - 2 && wr.bottom >= mi.rcMonitor.bottom - 2);
    if (isScreenshotToolProc && (framelessPopup || coversMon)) {
        return true;
    }
    const LONG monW = std::max<LONG>(1, mi.rcMonitor.right - mi.rcMonitor.left);
    const LONG monH = std::max<LONG>(1, mi.rcMonitor.bottom - mi.rcMonitor.top);
    const bool largeSpan = ((wr.right - wr.left) >= monW * 9 / 10) && ((wr.bottom - wr.top) >= monH * 8 / 10);
    if (IsSpanningMultipleMonitors(wr, mi.rcMonitor) && framelessPopup &&
        (largeSpan || (exStyle & WS_EX_TOPMOST) != 0)) {
        return true;
    }
    if (framelessPopup && (exStyle & WS_EX_TOPMOST) != 0 && (exStyle & WS_EX_TOOLWINDOW) != 0 && coversMon) {
        return true;
    }
    return false;
}

// 常见大型 PC / 竞技游戏进程识别（支持 LOL 等无边框全屏或独占游戏，进入游戏模式防切回桌面）
inline bool IsKnownGameExecutable(const wchar_t* exePathOrName) {
    if (!exePathOrName || !exePathOrName[0]) return false;
    const wchar_t* base = exePathOrName;
    for (const wchar_t* p = exePathOrName; *p; ++p) {
        if (*p == L'\\' || *p == L'/') base = p + 1;
    }
    static constexpr const wchar_t* kGameExes[] = {
        L"league of legends.exe",
        L"valorant-win64-shipping.exe",
        L"cs2.exe",
        L"csgo.exe",
        L"dota2.exe",
        L"yuanshen.exe",
        L"genshinimpact.exe",
        L"starrail.exe",
        L"zenlesszonezero.exe",
        L"narakabladepoint.exe",
        L"r5apex.exe",
        L"tslgame.exe",
        L"overwatch.exe",
        L"crossfire.exe",
        L"dnf.exe",
        L"b1-win64-shipping.exe",
        L"deltaforceclient-win64-shipping.exe",
        L"gtav.exe",
        L"gta5.exe",
        L"eldenring.exe",
        L"cyberpunk2077.exe",
        L"wow.exe",
        L"wowclassic.exe",
        L"wegame_tgp_game.exe",
        L"wuthering waves.exe",
        L"client-win64-shipping.exe",
    };
    for (const wchar_t* g : kGameExes) {
        if (_wcsicmp(base, g) == 0) return true;
    }
    return false;
}

// 规范化用户自定义游戏名单条目（支持完整路径、带/不带 .exe 后缀的进程名）为小写文件名
inline std::wstring NormalizeGameExeToken(const std::wstring& raw) {
    size_t start = 0;
    size_t end = raw.size();
    while (start < end && (raw[start] == L' ' || raw[start] == L'\t' || raw[start] == L'"')) ++start;
    while (end > start && (raw[end - 1] == L' ' || raw[end - 1] == L'\t' || raw[end - 1] == L'"')) --end;
    if (start >= end) return {};
    std::wstring s = raw.substr(start, end - start);
    if (const size_t slash = s.find_last_of(L"\\/"); slash != std::wstring::npos) {
        s = s.substr(slash + 1);
    }
    for (wchar_t& ch : s) {
        ch = static_cast<wchar_t>(towlower(ch));
    }
    if (!s.empty() && (s.size() < 4 || s.compare(s.size() - 4, 4, L".exe") != 0)) {
        s += L".exe";
    }
    return s;
}

// 匹配用户自定义游戏名单（前台窗口属于名单内游戏时，无论独占全屏还是无边框/窗口化，均激活游戏模式并默认隐藏 Dock 栏）
inline bool IsCustomGameExecutable(const wchar_t* exePathOrName,
                                   const std::vector<std::wstring>& customList) {
    if (!exePathOrName || !exePathOrName[0] || customList.empty()) return false;
    const std::wstring target = NormalizeGameExeToken(exePathOrName);
    if (target.empty()) return false;
    for (const auto& entry : customList) {
        const std::wstring norm = NormalizeGameExeToken(entry);
        if (!norm.empty() && norm == target) {
            return true;
        }
    }
    return false;
}

namespace detail {

struct ProcessPathCacheEntry {
    std::wstring path;
    ULONGLONG tickMs = 0;
};

struct ProcessPathCacheState {
    std::mutex mutex;
    std::unordered_map<DWORD, ProcessPathCacheEntry> pidToPath;
    std::vector<std::pair<std::wstring, std::wstring>> driveDevices;
    ULONGLONG driveDevicesTickMs = 0;
};

inline ProcessPathCacheState& GetProcessPathCacheState() {
    static ProcessPathCacheState s_state;
    return s_state;
}

}  // namespace detail

inline void ClearProcessImagePathCacheForTests() {
    auto& st = detail::GetProcessPathCacheState();
    std::lock_guard<std::mutex> lk(st.mutex);
    st.pidToPath.clear();
    st.driveDevices.clear();
    st.driveDevicesTickMs = 0;
}

// 将内核 NT 设备路径 (\Device\HarddiskVolume3\...) 转换为标准 Win32 盘符路径 (D:\...)
// 内置 30 秒盘符设备表缓存，避免高频回退时重复枚举 26 个盘符触发内核对象查询开销！
inline std::wstring NtDevicePathToWin32(const std::wstring& ntPath) {
    if (ntPath.empty()) return {};
    if (ntPath.size() >= 2 && ntPath[1] == L':') return ntPath;

    auto& st = detail::GetProcessPathCacheState();
    const ULONGLONG nowMs = GetTickCount64();
    std::vector<std::pair<std::wstring, std::wstring>> table;
    {
        std::lock_guard<std::mutex> lk(st.mutex);
        if (st.driveDevices.empty() || (nowMs - st.driveDevicesTickMs) >= 30000ULL) {
            st.driveDevices.clear();
            wchar_t drives[512]{};
            const DWORD len = GetLogicalDriveStringsW(ARRAYSIZE(drives) - 1, drives);
            if (len > 0) {
                for (const wchar_t* p = drives; *p; p += wcslen(p) + 1) {
                    const wchar_t drive[3]{p[0], L':', L'\0'};
                    wchar_t devBuf[MAX_PATH * 2]{};
                    if (QueryDosDeviceW(drive, devBuf, ARRAYSIZE(devBuf)) > 0 && devBuf[0]) {
                        st.driveDevices.emplace_back(drive, devBuf);
                    }
                }
            }
            st.driveDevicesTickMs = nowMs;
        }
        table = st.driveDevices;
    }

    for (const auto& [drive, dev] : table) {
        const size_t devLen = dev.size();
        if (devLen > 0 && ntPath.size() > devLen &&
            _wcsnicmp(ntPath.c_str(), dev.c_str(), devLen) == 0 &&
            (ntPath[devLen] == L'\\' || ntPath[devLen] == L'/')) {
            return drive + ntPath.substr(devLen);
        }
    }
    return ntPath;
}

// 兼容反作弊保护进程（Tencent ACE / Riot Vanguard / EAC / BattlEye 会剥离 OpenProcess 权限）的零句柄回退全路径查询：
// 1) 线程安全短时 PID 缓存（命中 3.5s / 未命中 1.5s），彻底消除对受保护系统/远程进程反复触发内核回退与 Toolhelp 快照卡顿；
// 2) 首选 OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION) + QueryFullProcessImageNameW（微秒级）；
// 3) 遭反作弊拒绝时，回退至 ntdll!NtQuerySystemInformation(SystemProcessIdInformation=88) 并支持缓冲区扩容重试 + 设备路径转换；
// 4) 最终兜底 CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS) 返回进程文件名。
inline std::wstring QueryProcessImagePathSafe(DWORD pid) {
    if (pid <= 4) return {};

    auto& st = detail::GetProcessPathCacheState();
    const ULONGLONG nowMs = GetTickCount64();
    {
        std::lock_guard<std::mutex> lk(st.mutex);
        auto it = st.pidToPath.find(pid);
        if (it != st.pidToPath.end()) {
            const ULONGLONG ttl = it->second.path.empty() ? 1500ULL : 3500ULL;
            if (nowMs >= it->second.tickMs && (nowMs - it->second.tickMs) < ttl) {
                return it->second.path;
            }
        }
    }

    std::wstring resolved;
    if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t exeBuf[MAX_PATH * 2]{};
        DWORD sz = ARRAYSIZE(exeBuf);
        const bool ok = (QueryFullProcessImageNameW(hp, 0, exeBuf, &sz) != FALSE) && sz > 0;
        CloseHandle(hp);
        if (ok) resolved.assign(exeBuf, sz);
    }

    if (resolved.empty()) {
        struct NtUnicodeString {
            USHORT Length;
            USHORT MaximumLength;
            PWSTR Buffer;
        };
        struct SystemProcessIdInfo {
            PVOID ProcessId;
            NtUnicodeString ImageName;
        };
        using FnNtQuerySysInfo = LONG(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
        static FnNtQuerySysInfo fnNtQuery = []() -> FnNtQuerySysInfo {
            HMODULE hNt = GetModuleHandleW(L"ntdll.dll");
            return hNt ? reinterpret_cast<FnNtQuerySysInfo>(GetProcAddress(hNt, "NtQuerySystemInformation")) : nullptr;
        }();
        if (fnNtQuery) {
            size_t capChars = 512;
            for (int attempt = 0; attempt < 2; ++attempt) {
                std::vector<wchar_t> ntBuf(capChars, L'\0');
                SystemProcessIdInfo info{};
                info.ProcessId = reinterpret_cast<PVOID>(static_cast<uintptr_t>(pid));
                info.ImageName.Length = 0;
                info.ImageName.MaximumLength =
                    static_cast<USHORT>(std::min<size_t>(capChars * sizeof(wchar_t), 65534));
                info.ImageName.Buffer = ntBuf.data();
                ULONG retLen = 0;
                const LONG status = fnNtQuery(88 /* SystemProcessIdInformation */, &info, sizeof(info), &retLen);
                if (status >= 0 && info.ImageName.Length > 0 && info.ImageName.Buffer) {
                    std::wstring ntPath(info.ImageName.Buffer, info.ImageName.Length / sizeof(wchar_t));
                    while (!ntPath.empty() && ntPath.back() == L'\0') ntPath.pop_back();
                    resolved = NtDevicePathToWin32(ntPath);
                    break;
                }
                if (static_cast<ULONG>(status) == 0xC0000004UL /* STATUS_INFO_LENGTH_MISMATCH */ &&
                    info.ImageName.MaximumLength > 0) {
                    capChars = std::max<size_t>(capChars * 2, (info.ImageName.MaximumLength / sizeof(wchar_t)) + 16);
                    continue;
                }
                break;
            }
        }
    }

    if (resolved.empty()) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe{sizeof(pe)};
            if (Process32FirstW(snap, &pe)) {
                do {
                    if (pe.th32ProcessID == pid && pe.szExeFile[0]) {
                        resolved = pe.szExeFile;
                        break;
                    }
                } while (Process32NextW(snap, &pe));
            }
            CloseHandle(snap);
        }
    }

    {
        std::lock_guard<std::mutex> lk(st.mutex);
        if (st.pidToPath.size() >= 512) {
            for (auto it = st.pidToPath.begin(); it != st.pidToPath.end();) {
                const ULONGLONG ttl = it->second.path.empty() ? 1500ULL : 3500ULL;
                if (nowMs < it->second.tickMs || (nowMs - it->second.tickMs) >= ttl) {
                    it = st.pidToPath.erase(it);
                } else {
                    ++it;
                }
            }
            if (st.pidToPath.size() >= 512) {
                st.pidToPath.clear();
            }
        }
        st.pidToPath[pid] = detail::ProcessPathCacheEntry{resolved, nowMs};
    }
    return resolved;
}

inline std::wstring QueryProcessExeNameSafe(DWORD pid) {
    const std::wstring full = QueryProcessImagePathSafe(pid);
    if (full.empty()) return {};
    const size_t pos = full.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? full : full.substr(pos + 1);
}

}  // namespace workarea_logic
