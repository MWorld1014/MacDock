#include "pch.h"

#include "shell/WatchdogGuard.h"

#include <shellapi.h>

#include <algorithm>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <vector>

#include "app/Config.h"
#include "core/StringUtil.h"

namespace {

HANDLE g_gracefulExitEvent = nullptr;
HANDLE g_watchdogChildProc = nullptr;

UINT QueryNativeTaskbarStateRaw() {
    HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!primary || IsHungAppWindow(primary)) return 0;
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = primary;
    return static_cast<UINT>(SHAppBarMessage(ABM_GETSTATE, &abd));
}

void RestoreTaskbarHwnd(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    SetWindowRgn(hwnd, nullptr, TRUE);
    EnableWindow(hwnd, TRUE);
    ShowWindowAsync(hwnd, SW_SHOW);
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_ASYNCWINDOWPOS);
}

}  // namespace

WatchdogCommandArgs WatchdogGuard::ParseCommandLine(const wchar_t* cmdLine) {
    WatchdogCommandArgs out{};
    if (!cmdLine || cmdLine[0] == L'\0') return out;

    const wchar_t* wdPos = wcsstr(cmdLine, L"--watchdog");
    if (!wdPos) return out;
    const wchar_t afterWd = wdPos[10];
    if (afterWd != L'\0' && !iswspace(afterWd)) return out;

    const wchar_t* p = wdPos + 10;
    while (*p && iswspace(*p)) ++p;
    wchar_t* endPtr = nullptr;
    const unsigned long pidVal = wcstoul(p, &endPtr, 10);
    if (endPtr == p || pidVal == 0) return out;

    out.isWatchdogMode = true;
    out.parentPid = static_cast<uint32_t>(pidVal);

    if (const wchar_t* tbPos = wcsstr(cmdLine, L"--orig-tb")) {
        const wchar_t* q = tbPos + 9;
        while (*q && iswspace(*q)) ++q;
        wchar_t* tbEnd = nullptr;
        const unsigned long stVal = wcstoul(q, &tbEnd, 10);
        if (tbEnd != q) {
            out.origTaskbarState = static_cast<uint32_t>(stVal);
        }
    }
    return out;
}

std::string WatchdogGuard::ExtractLastLinesUtf8(const std::string& rawUtf8, size_t maxLines) {
    if (rawUtf8.empty() || maxLines == 0) return {};

    size_t startOff = 0;
    if (rawUtf8.size() >= 3 &&
        static_cast<uint8_t>(rawUtf8[0]) == 0xEF &&
        static_cast<uint8_t>(rawUtf8[1]) == 0xBB &&
        static_cast<uint8_t>(rawUtf8[2]) == 0xBF) {
        startOff = 3;
    }
    if (startOff >= rawUtf8.size()) return {};

    size_t endPos = rawUtf8.size();
    // 忽略文件最末尾的一个换行符以免算作空行
    size_t scanPos = endPos;
    if (scanPos > startOff && rawUtf8[scanPos - 1] == '\n') {
        --scanPos;
    }

    size_t linesFound = 0;
    size_t cutPos = startOff;
    while (scanPos > startOff) {
        --scanPos;
        if (rawUtf8[scanPos] == '\n') {
            ++linesFound;
            if (linesFound >= maxLines) {
                cutPos = scanPos + 1;
                break;
            }
        }
    }
    return rawUtf8.substr(cutPos, endPos - cutPos);
}

std::wstring WatchdogGuard::SnapshotRecentLogTail(const std::wstring& sourceLogPath,
                                                  const std::wstring& destSnapshotPath,
                                                  size_t maxLines) {
    if (sourceLogPath.empty() || destSnapshotPath.empty() || maxLines == 0) return {};

    HANDLE hSrc = CreateFileW(sourceLogPath.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hSrc == INVALID_HANDLE_VALUE) return {};

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hSrc, &fileSize) || fileSize.QuadPart <= 0) {
        CloseHandle(hSrc);
        return {};
    }

    // 最多读取日志末尾 256 KB，既足够容纳 200+ 行又确保崩溃路径微秒级零内存膨胀
    constexpr LONGLONG kMaxTailBytes = 256LL * 1024LL;
    const LONGLONG readBytes64 = std::min<LONGLONG>(fileSize.QuadPart, kMaxTailBytes);
    if (fileSize.QuadPart > readBytes64) {
        LARGE_INTEGER seekPos{};
        seekPos.QuadPart = fileSize.QuadPart - readBytes64;
        SetFilePointerEx(hSrc, seekPos, nullptr, FILE_BEGIN);
    }

    std::string raw(static_cast<size_t>(readBytes64), '\0');
    DWORD got = 0;
    const BOOL okRead = ReadFile(hSrc, raw.data(), static_cast<DWORD>(readBytes64), &got, nullptr);
    CloseHandle(hSrc);
    if (!okRead || got == 0) return {};
    raw.resize(got);

    const std::string tail = ExtractLastLinesUtf8(raw, maxLines);
    if (tail.empty()) return {};

    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(destSnapshotPath).parent_path(), ec);
    HANDLE hDst = CreateFileW(destSnapshotPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hDst == INVALID_HANDLE_VALUE) return {};

    static constexpr uint8_t kUtf8Bom[3] = {0xEF, 0xBB, 0xBF};
    DWORD bw = 0;
    WriteFile(hDst, kUtf8Bom, sizeof(kUtf8Bom), &bw, nullptr);
    WriteFile(hDst, tail.data(), static_cast<DWORD>(tail.size()), &bw, nullptr);
    CloseHandle(hDst);
    return destSnapshotPath;
}

RECT WatchdogGuard::ComputeRestoredPrimaryWorkArea(const RECT& monitorRc,
                                                   const RECT& trayRc,
                                                   bool trayValid,
                                                   bool trayAutoHide) {
    RECT work = monitorRc;
    if (!trayValid || trayAutoHide) return work;

    const int monW = monitorRc.right - monitorRc.left;
    const int monH = monitorRc.bottom - monitorRc.top;
    const int trayW = trayRc.right - trayRc.left;
    const int trayH = trayRc.bottom - trayRc.top;
    if (monW <= 0 || monH <= 0 || trayW <= 0 || trayH <= 0) return work;

    // 校验任务栏确实位于当前主显示器内且合理贴边（厚度不超过屏幕 25%）
    if (trayRc.right <= monitorRc.left || trayRc.left >= monitorRc.right ||
        trayRc.bottom <= monitorRc.top || trayRc.top >= monitorRc.bottom) {
        return work;
    }

    if (trayW >= (monW * 3) / 4 && trayH <= monH / 4) {
        // 水平贴底或贴顶任务栏
        const int distBottom = std::abs(monitorRc.bottom - trayRc.bottom);
        const int distTop = std::abs(trayRc.top - monitorRc.top);
        if (distBottom <= 8) {
            work.bottom = std::max(work.top + 100L, trayRc.top);
        } else if (distTop <= 8) {
            work.top = std::min(work.bottom - 100L, trayRc.bottom);
        }
    } else if (trayH >= (monH * 3) / 4 && trayW <= monW / 4) {
        // 垂直贴左或贴右任务栏
        const int distLeft = std::abs(trayRc.left - monitorRc.left);
        const int distRight = std::abs(monitorRc.right - trayRc.right);
        if (distLeft <= 8) {
            work.left = std::min(work.right - 100L, trayRc.right);
        } else if (distRight <= 8) {
            work.right = std::max(work.left + 100L, trayRc.left);
        }
    }
    return work;
}

std::wstring WatchdogGuard::GracefulExitEventName(DWORD pid) {
    wchar_t tag[64]{};
    wchar_t buf[160]{};
    if (GetEnvironmentVariableW(L"MACDOCK_INSTANCE_TAG", tag, ARRAYSIZE(tag)) > 0 && tag[0] != L'\0') {
        _snwprintf_s(buf, ARRAYSIZE(buf), _TRUNCATE, L"Local\\MacDockGracefulExit_%s_%lu",
                     tag, static_cast<unsigned long>(pid));
    } else {
        _snwprintf_s(buf, ARRAYSIZE(buf), _TRUNCATE, L"Local\\MacDockGracefulExit_%lu",
                     static_cast<unsigned long>(pid));
    }
    return buf;
}

void WatchdogGuard::StartForCurrentProcess() {
    wchar_t disableBuf[16]{};
    if (GetEnvironmentVariableW(L"MACDOCK_DISABLE_WATCHDOG", disableBuf, ARRAYSIZE(disableBuf)) > 0 &&
        wcscmp(disableBuf, L"1") == 0) {
        return;
    }
    if (g_watchdogChildProc != nullptr) return;

    const DWORD selfPid = GetCurrentProcessId();
    const std::wstring evName = GracefulExitEventName(selfPid);
    if (!g_gracefulExitEvent) {
        g_gracefulExitEvent = CreateEventW(nullptr, TRUE, FALSE, evName.c_str());
    } else {
        ResetEvent(g_gracefulExitEvent);
    }

    wchar_t exePath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exePath, ARRAYSIZE(exePath)) == 0) return;

    const UINT origTbState = QueryNativeTaskbarStateRaw();
    wchar_t cmdLine[1024]{};
    _snwprintf_s(cmdLine, ARRAYSIZE(cmdLine), _TRUNCATE, L"\"%s\" --watchdog %lu --orig-tb %u",
                 exePath, static_cast<unsigned long>(selfPid), static_cast<unsigned int>(origTbState));

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exePath, cmdLine, nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                       nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        g_watchdogChildProc = pi.hProcess;
    }
}

void WatchdogGuard::NotifyGracefulExit() {
    if (g_gracefulExitEvent) {
        SetEvent(g_gracefulExitEvent);
    } else {
        const std::wstring evName = GracefulExitEventName(GetCurrentProcessId());
        if (HANDLE hEv = OpenEventW(EVENT_MODIFY_STATE, FALSE, evName.c_str())) {
            SetEvent(hEv);
            CloseHandle(hEv);
        }
    }
    if (g_watchdogChildProc) {
        WaitForSingleObject(g_watchdogChildProc, 250);
        CloseHandle(g_watchdogChildProc);
        g_watchdogChildProc = nullptr;
    }
}

void WatchdogGuard::EmergencyRecoverDesktop(UINT origTaskbarState) {
    HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (primary && !IsHungAppWindow(primary)) {
        APPBARDATA abd{};
        abd.cbSize = sizeof(abd);
        abd.hWnd = primary;
        abd.lParam = static_cast<LPARAM>(origTaskbarState & ABS_AUTOHIDE);
        SHAppBarMessage(ABM_SETSTATE, &abd);
    }

    if (primary) {
        RestoreTaskbarHwnd(primary);
    }
    HWND secondary = nullptr;
    while ((secondary = FindWindowExW(nullptr, secondary, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) {
        RestoreTaskbarHwnd(secondary);
    }

    // 还原主显示器 SPI_SETWORKAREA（消除顶栏 Finder 预留空隙与底部 Dock 预留空隙残留）
    HMONITOR hPrimaryMon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (hPrimaryMon && GetMonitorInfoW(hPrimaryMon, &mi)) {
        RECT trayRc{};
        const bool trayValid = primary && IsWindow(primary) && GetWindowRect(primary, &trayRc);
        const bool trayAutoHide = (origTaskbarState & ABS_AUTOHIDE) != 0;
        RECT restoredWork = ComputeRestoredPrimaryWorkArea(mi.rcMonitor, trayRc, trayValid, trayAutoHide);
        if (!EqualRect(&restoredWork, &mi.rcWork)) {
            SystemParametersInfoW(SPI_SETWORKAREA, 0, &restoredWork, 0);
            SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, SPI_SETWORKAREA, 0);
        }
    }
}

int WatchdogGuard::RunWatchdogMain(const WatchdogCommandArgs& args) {
    if (!args.isWatchdogMode || args.parentPid == 0) return 0;

    HANDLE hParent = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, args.parentPid);
    if (!hParent) return 0;

    // 极轻量纯内核阻塞等待：0 窗口、0 线程、0 GPU 上下文、0.00% CPU
    const DWORD waitRes = WaitForSingleObject(hParent, INFINITE);
    DWORD exitCode = 0;
    GetExitCodeProcess(hParent, &exitCode);
    CloseHandle(hParent);

    if (waitRes != WAIT_OBJECT_0) return 0;
    if (GetSystemMetrics(SM_SHUTTINGDOWN) != 0) return 0;

    // 检查是否为主进程主动优雅退出（含退出菜单、设置退出、安装器平滑热升级关闭）
    const std::wstring evName = GracefulExitEventName(args.parentPid);
    bool graceful = false;
    if (HANDLE hEv = OpenEventW(SYNCHRONIZE, FALSE, evName.c_str())) {
        graceful = (WaitForSingleObject(hEv, 0) == WAIT_OBJECT_0);
        CloseHandle(hEv);
    }
    if (graceful) return 0;

    // 非正常退出（崩溃 / 任务管理器强杀 / 杀软拦截 / 显卡 TDR fastfail）：立即无条件防砖还原！
    EmergencyRecoverDesktop(args.origTaskbarState);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    const std::wstring localDir = Str::LocalDataDir();
    const std::wstring logsDir = localDir + L"\\logs";
    const std::wstring crashDir = localDir + L"\\crashes";
    SHCreateDirectoryExW(nullptr, logsDir.c_str(), nullptr);
    SHCreateDirectoryExW(nullptr, crashDir.c_str(), nullptr);

    wchar_t tailPath[1024]{};
    _snwprintf_s(tailPath, ARRAYSIZE(tailPath), _TRUNCATE,
                 L"%s\\watchdog_%04u%02u%02u_%02u%02u%02u_tail.log",
                 crashDir.c_str(), st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    const std::wstring savedTail = SnapshotRecentLogTail(logsDir + L"\\macdock.log", tailPath, 200);

    const std::wstring crashLogPath = logsDir + L"\\crash.log";
    HANDLE hFile = CreateFileW(crashLogPath.c_str(), FILE_APPEND_DATA,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER fsz{};
        if (GetFileSizeEx(hFile, &fsz) && fsz.QuadPart == 0) {
            static constexpr uint8_t kBom[3] = {0xEF, 0xBB, 0xBF};
            DWORD bw = 0;
            WriteFile(hFile, kBom, sizeof(kBom), &bw, nullptr);
        }
        wchar_t line[1024]{};
        _snwprintf_s(line, ARRAYSIZE(line), _TRUNCATE,
                     L"[%04u-%02u-%02u %02u:%02u:%02u.%03u] [Watchdog] MacDock v%s abnormal exit detected "
                     L"(pid=%lu exitCode=0x%08lX) -> native taskbar & workarea restored | logTail=%s\r\n",
                     st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                     kMacDockVersionStr, static_cast<unsigned long>(args.parentPid),
                     static_cast<unsigned long>(exitCode),
                     savedTail.empty() ? L"none" : savedTail.c_str());
        const std::string utf8 = Str::ToUtf8(line);
        if (!utf8.empty()) {
            DWORD bw = 0;
            WriteFile(hFile, utf8.data(), static_cast<DWORD>(utf8.size()), &bw, nullptr);
        }
        CloseHandle(hFile);
    }
    return 0;
}
