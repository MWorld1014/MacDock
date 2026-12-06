#include "pch.h"

#include "core/Log.h"
#include "core/MathUtil.h"
#include "core/StringUtil.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "ui/IPhoneMirrorWindow.h"

namespace {

constexpr wchar_t kMirrorWndClass[] = L"MacDockIPhoneMirrorWnd";
constexpr UINT_PTR kTimerMirrorPoll = 910;
constexpr UINT kMsgIpResolved = WM_APP + 91;
constexpr UINT kMsgAdbScanDone = WM_APP + 92;
constexpr UINT kMsgAndroidToast = WM_APP + 93;

constexpr float kFullCardWDip = 424.0f;
constexpr float kFullCardHDip = 678.0f;
constexpr float kFoldCardWDip = 418.0f;
constexpr float kFoldCardHDip = 52.0f;
constexpr float kPadDip = 18.0f;

struct AdbScanPayload {
    IPhoneMirrorWindow::MirrorPlatform originTab = IPhoneMirrorWindow::MirrorPlatform::Android;
    std::vector<android_mirror::AdbDeviceInfo> devices;
    std::wstring statusOverride;
    std::wstring discoveredWirelessEndpoint;
    bool autoStart = false;
};

std::wstring QueryLocalIpv4Hint() {
    char hostName[256]{};
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return L"同一局域网 Wi-Fi";
    std::wstring ipStr = L"同一局域网 Wi-Fi";
    if (gethostname(hostName, sizeof(hostName)) == 0) {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        addrinfo* res = nullptr;
        if (getaddrinfo(hostName, nullptr, &hints, &res) == 0 && res) {
            for (addrinfo* p = res; p; p = p->ai_next) {
                auto* sin = reinterpret_cast<sockaddr_in*>(p->ai_addr);
                wchar_t buf[64]{};
                if (InetNtopW(AF_INET, &sin->sin_addr, buf, ARRAYSIZE(buf))) {
                    if (wcsncmp(buf, L"127.", 4) != 0 && wcsncmp(buf, L"169.254.", 8) != 0) {
                        ipStr = buf;
                        break;
                    }
                }
            }
            freeaddrinfo(res);
        }
    }
    WSACleanup();
    return ipStr;
}

void PopLastWideChar(std::wstring& s) {
    if (s.empty()) return;
    if (s.size() >= 2 && s.back() >= 0xDC00 && s.back() <= 0xDFFF) {
        const wchar_t prev = s[s.size() - 2];
        if (prev >= 0xD800 && prev <= 0xDBFF) s.pop_back();
    }
    s.pop_back();
}

}  // namespace

IPhoneMirrorWindow::~IPhoneMirrorWindow() {
    m_visible = false;
    StopEngine(true);
    if (m_jobHandle) {
        CloseHandle(m_jobHandle);
        m_jobHandle = nullptr;
    }
    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerMirrorPoll);
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
}

std::wstring IPhoneMirrorWindow::LocateMirrorEngineExe() {
    return Str::ResolveBundledPath(L"tools\\MirrorDock\\mirror_dock.exe");
}

std::wstring IPhoneMirrorWindow::LocateAndroidScrcpyExe() {
    return Str::ResolveBundledPath(L"tools\\AndroidMirror\\scrcpy.exe");
}

std::wstring IPhoneMirrorWindow::LocateAndroidAdbExe() {
    return Str::ResolveBundledPath(L"tools\\AndroidMirror\\adb.exe");
}

std::wstring IPhoneMirrorWindow::LocateHarmonyHdcExe() {
    const std::wstring bundled = Str::ResolveBundledPath(L"tools\\HarmonyMirror\\hdc.exe");
    if (!bundled.empty() && GetFileAttributesW(bundled.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return bundled;
    }
    wchar_t foundBuf[MAX_PATH * 2]{};
    if (SearchPathW(nullptr, L"hdc.exe", nullptr, ARRAYSIZE(foundBuf), foundBuf, nullptr) > 0) {
        return foundBuf;
    }
    const std::wstring localSdk =
        Str::ExpandEnv(L"%LOCALAPPDATA%\\OpenHarmony\\Sdk\\toolchains\\hdc.exe");
    if (GetFileAttributesW(localSdk.c_str()) != INVALID_FILE_ATTRIBUTES) return localSdk;
    return {};
}

bool IPhoneMirrorWindow::LaunchWindowsWirelessDisplayReceiver() {
    // 纯血鸿蒙 HarmonyOS NEXT / 鸿蒙 5 原生无线投屏直连 Windows 内置「投影到此电脑（无线显示器 / Miracast）」
    const wchar_t* kProjectionAumid = L"Microsoft.PPIProjection_cw5n1h2txyewy!Microsoft.PPIProjection";
    winrt::com_ptr<IApplicationActivationManager> aam;
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(CLSID_ApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER,
                                   IID_PPV_ARGS(aam.put()))) &&
        aam) {
        DWORD pid = 0;
        ok = SUCCEEDED(aam->ActivateApplication(kProjectionAumid, nullptr, AO_NONE, &pid));
    }
    if (!ok) {
        HINSTANCE r = ShellExecuteW(nullptr, L"open", L"explorer.exe",
                                    L"shell:AppsFolder\\Microsoft.PPIProjection_cw5n1h2txyewy!Microsoft.PPIProjection",
                                    nullptr, SW_SHOWNORMAL);
        ok = reinterpret_cast<intptr_t>(r) > 32;
    }
    if (!ok) {
        // 若系统尚未安装「无线显示器」可选功能，自动直达 Windows「投影到此电脑」设置页引导一键安装
        ShellExecuteW(nullptr, L"open", L"ms-settings:project", nullptr, nullptr, SW_SHOWNORMAL);
    }
    return ok;
}

bool IPhoneMirrorWindow::RunCommandCaptureUtf8(const std::wstring& exePath, const std::wstring& cmdArgs,
                                               std::string& outStdout, DWORD timeoutMs) {
    outStdout.clear();
    if (exePath.empty()) return false;

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE hRead = nullptr;
    HANDLE hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return false;
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOEXW siEx{};
    siEx.StartupInfo.cb = sizeof(siEx);
    siEx.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    siEx.StartupInfo.hStdOutput = hWrite;
    siEx.StartupInfo.hStdError = hWrite;
    siEx.StartupInfo.wShowWindow = SW_HIDE;

    // BUG-P2-27：精确限定子进程仅继承当前管道写端句柄，防止被常驻 adb server 继承泄漏导致卡死
    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<BYTE> attrBuf(attrSize);
    LPPROC_THREAD_ATTRIBUTE_LIST attrList =
        attrSize > 0 ? reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data()) : nullptr;
    bool attrReady = false;
    HANDLE inheritHandles[1] = {hWrite};
    if (attrList && InitializeProcThreadAttributeList(attrList, 1, 0, &attrSize)) {
        if (UpdateProcThreadAttribute(attrList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inheritHandles,
                                      sizeof(inheritHandles), nullptr, nullptr)) {
            siEx.lpAttributeList = attrList;
            attrReady = true;
        } else {
            DeleteProcThreadAttributeList(attrList);
        }
    }

    std::wstring fullCmd = android_mirror::QuoteCommandArg(exePath);
    if (!cmdArgs.empty()) {
        fullCmd += L" " + cmdArgs;
    }
    const std::wstring workDir = Str::ParentDirectory(exePath);

    PROCESS_INFORMATION pi{};
    const DWORD createFlags = CREATE_NO_WINDOW | (attrReady ? EXTENDED_STARTUPINFO_PRESENT : 0);
    if (!attrReady) {
        siEx.StartupInfo.cb = sizeof(STARTUPINFOW);
    }
    const BOOL ok = CreateProcessW(exePath.c_str(), fullCmd.data(), nullptr, nullptr, TRUE, createFlags,
                                   nullptr, workDir.empty() ? nullptr : workDir.c_str(),
                                   &siEx.StartupInfo, &pi);
    if (attrReady) {
        DeleteProcThreadAttributeList(attrList);
    }
    CloseHandle(hWrite);
    if (!ok) {
        CloseHandle(hRead);
        return false;
    }

    const uint64_t startMs = GetTickCount64();
    char buf[2048];
    for (;;) {
        DWORD avail = 0;
        while (PeekNamedPipe(hRead, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            DWORD nRead = 0;
            if (ReadFile(hRead, buf, std::min<DWORD>(avail, sizeof(buf)), &nRead, nullptr) && nRead > 0) {
                outStdout.append(buf, nRead);
            } else {
                break;
            }
        }
        if (WaitForSingleObject(pi.hProcess, 25) == WAIT_OBJECT_0) {
            while (PeekNamedPipe(hRead, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                DWORD nRead = 0;
                if (ReadFile(hRead, buf, std::min<DWORD>(avail, sizeof(buf)), &nRead, nullptr) && nRead > 0) {
                    outStdout.append(buf, nRead);
                } else {
                    break;
                }
            }
            break;
        }
        if (GetTickCount64() - startMs >= timeoutMs) {
            TerminateProcess(pi.hProcess, 1);
            break;
        }
    }

    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(hRead);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return exitCode == 0;
}

void IPhoneMirrorWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                    Callbacks callbacks) {
    m_callbacks = std::move(callbacks);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &IPhoneMirrorWindow::WndProc;
    wc.lpszClassName = kMirrorWndClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        kMirrorWndClass, L"手机屏幕镜像 - MacDock", WS_POPUP, 0, 0, 460, 668, nullptr, nullptr, hInst, this);
    if (!m_hwnd) return;

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(m_hwnd, 17 /*DWMWA_USE_HOSTBACKDROPBRUSH*/, &enableBackdrop, sizeof(enableBackdrop));
    m_glass.Attach(m_hwnd, host, gfx, true);

    m_jobHandle = CreateJobObjectW(nullptr, nullptr);
    if (m_jobHandle) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(m_jobHandle, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    }

    HWND targetHwnd = m_hwnd;
    std::thread([targetHwnd]() {
        const std::wstring ip = QueryLocalIpv4Hint();
        if (targetHwnd && IsWindow(targetHwnd)) {
            auto* heapStr = new std::wstring(ip);
            if (!PostMessageW(targetHwnd, kMsgIpResolved, 0, reinterpret_cast<LPARAM>(heapStr))) {
                delete heapStr;
            }
        }
    }).detach();
}

bool IPhoneMirrorWindow::IsEngineRunning() const {
    if (!m_procHandle) return false;
    DWORD code = 0;
    return GetExitCodeProcess(m_procHandle, &code) && code == STILL_ACTIVE;
}

bool IPhoneMirrorWindow::HasActiveVideoWindow() const {
    if (!IsEngineRunning() || m_enginePid == 0) return false;
    struct FindVideoCtx {
        DWORD targetPid = 0;
        bool found = false;
    } ctx{m_enginePid, false};

    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<FindVideoCtx*>(lp);
            if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid != c->targetPid) return TRUE;
            RECT rc{};
            if (GetWindowRect(hwnd, &rc) && (rc.right - rc.left) >= 160 && (rc.bottom - rc.top) >= 160) {
                c->found = true;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

void IPhoneMirrorWindow::AdaptIPhoneVideoWindowOrientation() {
    if (!IsEngineRunning() || m_runningPlatform != MirrorPlatform::IPhone || m_enginePid == 0) {
        m_lastAdaptedVideoOrientation = 0;
        return;
    }

    struct VideoWndCtx {
        DWORD targetPid = 0;
        HWND videoHwnd = nullptr;
    } ctx{m_enginePid, nullptr};

    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<VideoWndCtx*>(lp);
            if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid != c->targetPid) return TRUE;
            RECT rc{};
            if (GetWindowRect(hwnd, &rc) && (rc.right - rc.left) >= 160 && (rc.bottom - rc.top) >= 160) {
                c->videoHwnd = hwnd;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    if (!ctx.videoHwnd) {
        m_lastAdaptedVideoOrientation = 0;
        return;
    }

    RECT clientRc{};
    RECT winRc{};
    if (!GetClientRect(ctx.videoHwnd, &clientRc) || !GetWindowRect(ctx.videoHwnd, &winRc)) return;
    const int cw = std::max(1, static_cast<int>(clientRc.right - clientRc.left));
    const int ch = std::max(1, static_cast<int>(clientRc.bottom - clientRc.top));
    const int frameExtraW = std::max(0, static_cast<int>((winRc.right - winRc.left) - cw));
    const int frameExtraH = std::max(0, static_cast<int>((winRc.bottom - winRc.top) - ch));

    HMONITOR mon = MonitorFromWindow(ctx.videoHwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    const int workW = std::max(640, static_cast<int>(mi.rcWork.right - mi.rcWork.left));
    const int workH = std::max(480, static_cast<int>(mi.rcWork.bottom - mi.rcWork.top));

    const bool isLandscape = (cw > ch);
    const int orient = isLandscape ? 2 : 1;

    if (!isLandscape) {
        // 竖屏模式：保留完整的长手机页面（绝不裁剪），并确保长窗口完整显示在工作区内不被上下边缘截断
        const int maxClientH = std::max(360, workH - frameExtraH - 24);
        if (m_lastAdaptedVideoOrientation != orient || ch > maxClientH ||
            winRc.top < mi.rcWork.top || winRc.bottom > mi.rcWork.bottom) {
            const float aspect = std::clamp(static_cast<float>(cw) / static_cast<float>(ch), 0.42f, 0.75f);
            const int targetClientH = std::min(ch > maxClientH ? maxClientH : std::max(ch, static_cast<int>(maxClientH * 0.88f)),
                                               maxClientH);
            const int targetClientW = std::max(220, static_cast<int>(std::lround(targetClientH * aspect)));
            const int targetWinW = targetClientW + frameExtraW;
            const int targetWinH = targetClientH + frameExtraH;
            const int targetX = mi.rcWork.left + (workW - targetWinW) / 2;
            const int targetY = mi.rcWork.top + std::max(8, (workH - targetWinH) / 2);
            SetWindowPos(ctx.videoHwnd, nullptr, targetX, targetY, targetWinW, targetWinH,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            m_lastAdaptedVideoOrientation = orient;
        }
    } else {
        // 横屏模式：仅在横屏时自动适配横向宽屏显示并居中
        if (m_lastAdaptedVideoOrientation != orient) {
            const float aspect = std::clamp(static_cast<float>(cw) / static_cast<float>(ch), 1.33f, 2.35f);
            const int targetClientW = std::min(static_cast<int>(workW * 0.76f), workW - frameExtraW - 40);
            const int targetClientH = std::clamp(static_cast<int>(std::lround(targetClientW / aspect)),
                                                 240, workH - frameExtraH - 40);
            const int targetWinW = targetClientW + frameExtraW;
            const int targetWinH = targetClientH + frameExtraH;
            const int targetX = mi.rcWork.left + (workW - targetWinW) / 2;
            const int targetY = mi.rcWork.top + std::max(12, (workH - targetWinH) / 2);
            SetWindowPos(ctx.videoHwnd, nullptr, targetX, targetY, targetWinW, targetWinH,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            m_lastAdaptedVideoOrientation = orient;
        }
    }
}

bool IPhoneMirrorWindow::ConfigureFirewallRuleElevated(HWND ownerHwnd, const std::wstring& exePath) {
    if (exePath.empty()) return false;
    wchar_t sysDir[MAX_PATH]{};
    GetSystemDirectoryW(sysDir, ARRAYSIZE(sysDir));
    const std::wstring netsh = std::wstring(sysDir) + L"\\netsh.exe";
    const std::wstring cmdLine =
        L"/c \"\"" + netsh +
        L"\" advfirewall firewall delete rule name=\"MacDock Phone Mirroring\" >nul 2>&1 & \"" + netsh +
        L"\" advfirewall firewall add rule name=\"MacDock Phone Mirroring\" dir=in action=allow program=" +
        android_mirror::QuoteCommandArg(exePath) + L" enable=yes\"";

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.hwnd = ownerHwnd;
    sei.lpVerb = L"runas";
    sei.lpFile = L"cmd.exe";
    sei.lpParameters = cmdLine.c_str();
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) {
        return false;
    }
    DWORD exitCode = 1;
    if (sei.hProcess) {
        WaitForSingleObject(sei.hProcess, 8000);
        GetExitCodeProcess(sei.hProcess, &exitCode);
        CloseHandle(sei.hProcess);
    }
    return exitCode == 0;
}

void IPhoneMirrorWindow::ApplyVideoWindowStayOnTop(bool stayOnTop) {
    if (!IsEngineRunning() || m_enginePid == 0) return;
    struct FindCtx {
        DWORD pid = 0;
        std::vector<HWND> hwnds;
    } ctx{m_enginePid, {}};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<FindCtx*>(lp);
            if (!IsWindowVisible(hwnd)) return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid == c->pid) {
                RECT rc{};
                if (GetWindowRect(hwnd, &rc) && (rc.right - rc.left) >= 120 && (rc.bottom - rc.top) >= 120) {
                    c->hwnds.push_back(hwnd);
                }
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    for (HWND vh : ctx.hwnds) {
        SetWindowPos(vh, stayOnTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

void IPhoneMirrorWindow::EnsureFirewallRuleAsync(const std::wstring& exePath) {
    if (m_firewallConfigured || exePath.empty()) return;
    m_firewallConfigured = true;
    std::thread([exePath]() {
        wchar_t sysDir[MAX_PATH]{};
        GetSystemDirectoryW(sysDir, ARRAYSIZE(sysDir));
        const std::wstring netsh = std::wstring(sysDir) + L"\\netsh.exe";
        std::wstring cmd = android_mirror::QuoteCommandArg(netsh) +
                           L" advfirewall firewall add rule name=\"MacDock Phone Mirroring\" dir=in "
                           L"action=allow program=" +
                           android_mirror::QuoteCommandArg(exePath) + L" enable=yes";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(netsh.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                           nullptr, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 4000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }).detach();
}

void IPhoneMirrorWindow::RefreshAndroidDevicesAsync(bool autoStartIfAuthorized) {
    bool expected = false;
    if (!m_adbBusy || !m_adbBusy->compare_exchange_strong(expected, true)) return;

    const std::wstring adbExe = LocateAndroidAdbExe();
    const std::wstring hdcExe = LocateHarmonyHdcExe();
    const MirrorPlatform originTab = ActivePlatform();
    const bool harmonyMode = (originTab == MirrorPlatform::Harmony);
    HWND targetHwnd = m_hwnd;
    if (adbExe.empty() && hdcExe.empty()) {
        m_adbBusy->store(false);
        if (harmonyMode) {
            m_harmonyStatusMsg = L"未找到 ADB/HDC 引擎 · 纯血鸿蒙 5/NEXT 可直接点击下方「无线投屏接收」";
        } else {
            m_androidStatusMsg = L"未找到内置安卓引擎 tools\\AndroidMirror\\adb.exe";
        }
        if (m_visible) Redraw();
        return;
    }

    auto busy = m_adbBusy;
    std::thread([busy, adbExe, hdcExe, targetHwnd, autoStartIfAuthorized, originTab]() {
        auto* payload = new AdbScanPayload();
        payload->originTab = originTab;
        if (!adbExe.empty()) {
            std::string out;
            RunCommandCaptureUtf8(adbExe, L"devices -l", out, 5000);
            payload->devices = android_mirror::ParseAdbDevicesOutput(out);
        }
        if (!hdcExe.empty()) {
            std::string hdcOut;
            RunCommandCaptureUtf8(hdcExe, L"list targets", hdcOut, 3500);
            auto hdcDevs = android_mirror::ParseHdcTargetsOutput(hdcOut);
            for (auto& hd : hdcDevs) payload->devices.push_back(std::move(hd));
        }
        payload->autoStart = autoStartIfAuthorized;
        busy->store(false);
        if (!targetHwnd || !IsWindow(targetHwnd) ||
            !PostMessageW(targetHwnd, kMsgAdbScanDone, 0, reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

void IPhoneMirrorWindow::ConnectAndroidWirelessAsync(const std::wstring& rawAddr) {
    const std::wstring endpoint = android_mirror::NormalizeWirelessEndpoint(rawAddr);
    const MirrorPlatform originTab = ActivePlatform();
    const bool harmonyMode = (originTab == MirrorPlatform::Harmony);
    if (endpoint.empty()) {
        if (harmonyMode) {
            m_harmonyStatusMsg = L"请输入有效的 IP:端口（如 192.168.1.88:38421）或点下方无线投屏接收";
        } else {
            m_androidStatusMsg = L"请输入手机「无线调试」页面显示的 IP:端口（如 192.168.1.88:38421）";
        }
        if (m_visible) Redraw();
        return;
    }
    const std::wstring adbExe = LocateAndroidAdbExe();
    if (adbExe.empty()) {
        (harmonyMode ? m_harmonyStatusMsg : m_androidStatusMsg) = L"未找到内置安卓引擎 tools\\AndroidMirror\\adb.exe";
        if (m_visible) Redraw();
        return;
    }

    m_preferredWirelessEndpoint = endpoint;
    HWND targetHwnd = m_hwnd;
    if (harmonyMode) m_harmonyStatusMsg = L"正在无线连接鸿蒙设备 " + endpoint + L" …";
    else m_androidStatusMsg = L"正在连接无线设备 " + endpoint + L" …";
    if (m_visible) Redraw();

    auto busy = m_adbBusy;
    std::thread([busy, adbExe, endpoint, targetHwnd, originTab]() {
        // 需求 5 修复：不再因 1.6s 后台定时扫描持锁而静默吞掉用户点击，最多等待 3.5s 接管锁立即执行！
        bool acquired = false;
        for (int w = 0; w < 70; ++w) {
            bool expected = false;
            if (busy && busy->compare_exchange_strong(expected, true)) {
                acquired = true;
                break;
            }
            Sleep(50);
        }
        if (!acquired) return;

        // 若旧连接残留为 offline 僵尸态，先 adb disconnect 清理后再重连
        std::string preDevOut;
        RunCommandCaptureUtf8(adbExe, L"devices -l", preDevOut, 4500);
        for (const auto& d : android_mirror::ParseAdbDevicesOutput(preDevOut)) {
            if (d.serial == endpoint && d.state == L"offline") {
                std::string discOut;
                RunCommandCaptureUtf8(adbExe, L"disconnect " + android_mirror::QuoteCommandArg(endpoint), discOut,
                                      3500);
                Sleep(150);
                break;
            }
        }

        // 放宽超时至 12000ms，兼容首次冷启 adb daemon 与 Android 11+ 无线 TLS 握手
        std::string connOut;
        RunCommandCaptureUtf8(adbExe, L"connect " + android_mirror::QuoteCommandArg(endpoint), connOut, 12000);
        std::string devOut;
        RunCommandCaptureUtf8(adbExe, L"devices -l", devOut, 5000);

        auto* payload = new AdbScanPayload();
        payload->originTab = originTab;
        payload->devices = android_mirror::ParseAdbDevicesOutput(devOut);
        payload->discoveredWirelessEndpoint = endpoint;

        bool endpointAuthorized = false;
        bool endpointUnauthorized = false;
        bool endpointOffline = false;
        for (const auto& d : payload->devices) {
            if (d.serial == endpoint) {
                if (d.IsAuthorized()) endpointAuthorized = true;
                else if (d.state == L"unauthorized") endpointUnauthorized = true;
                else if (d.state == L"offline") endpointOffline = true;
            }
        }
        // 兼容 Android 11+ 配对后 ADB 自动通过 mDNS 建立 TLS 通道并上线的情况
        if (!endpointAuthorized && !endpointUnauthorized) {
            for (const auto& d : payload->devices) {
                if (d.IsAuthorized() && d.isWireless) {
                    if (connOut.find("connected to") != std::string::npos ||
                        connOut.find("already connected") != std::string::npos) {
                        endpointAuthorized = true;
                        break;
                    }
                }
            }
        }

        if (endpointAuthorized) {
            payload->statusOverride = L"✓ 已成功无线连接 " + endpoint + L" · 正在启动投屏";
            payload->autoStart = true;
        } else if (endpointUnauthorized) {
            payload->statusOverride = L"🔒 已连上 " + endpoint + L" · 请解锁手机点击「允许无线调试」后点启动";
            payload->autoStart = false;
        } else if (endpointOffline) {
            payload->statusOverride = L"⚪ 设备处于离线态 (" + endpoint + L") · 请在手机重新开关「无线调试」并核对最新端口";
            payload->autoStart = false;
        } else {
            payload->statusOverride = android_mirror::FormatAdbWirelessErrorHint(connOut, endpoint);
            payload->autoStart = false;
        }

        busy->store(false);
        if (!targetHwnd || !IsWindow(targetHwnd) ||
            !PostMessageW(targetHwnd, kMsgAdbScanDone, 0, reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

void IPhoneMirrorWindow::PairAndroidWirelessAsync(const std::wstring& rawPairAddr, const std::wstring& rawPairCode) {
    const MirrorPlatform originTab = ActivePlatform();
    const bool harmonyMode = (originTab == MirrorPlatform::Harmony);
    std::wstring& statusRef = harmonyMode ? m_harmonyStatusMsg : m_androidStatusMsg;
    const std::wstring& baseConn = harmonyMode ? m_cfg.harmonyWirelessAddr : m_cfg.androidWirelessAddr;

    const std::wstring pairEp = android_mirror::ResolvePairingEndpoint(rawPairAddr, baseConn);
    const std::wstring code = android_mirror::NormalizePairingCode(rawPairCode);
    if (pairEp.empty()) {
        statusRef = L"请填写手机「使用配对码配对设备」弹窗中的 IP:配对端口（如 192.168.1.5:41235）";
        if (m_visible) Redraw();
        return;
    }
    if (code.empty()) {
        statusRef = L"请输入手机弹窗中显示的 6 位无线配对码";
        if (m_visible) Redraw();
        return;
    }
    const std::wstring adbExe = LocateAndroidAdbExe();
    if (adbExe.empty()) {
        statusRef = L"未找到内置安卓引擎 tools\\AndroidMirror\\adb.exe";
        if (m_visible) Redraw();
        return;
    }

    HWND targetHwnd = m_hwnd;
    statusRef = L"正在无线配对 " + pairEp + L" …";
    if (m_visible) Redraw();

    auto busy = m_adbBusy;
    std::thread([busy, adbExe, pairEp, code, targetHwnd, originTab]() {
        bool acquired = false;
        for (int w = 0; w < 70; ++w) {
            bool expected = false;
            if (busy && busy->compare_exchange_strong(expected, true)) {
                acquired = true;
                break;
            }
            Sleep(50);
        }
        if (!acquired) return;

        std::string pairOut;
        const std::wstring args =
            L"pair " + android_mirror::QuoteCommandArg(pairEp) + L" " + android_mirror::QuoteCommandArg(code);
        RunCommandCaptureUtf8(adbExe, args, pairOut, 12000);
        std::string devOut;
        RunCommandCaptureUtf8(adbExe, L"devices -l", devOut, 5000);

        auto* payload = new AdbScanPayload();
        payload->originTab = originTab;
        payload->devices = android_mirror::ParseAdbDevicesOutput(devOut);
        const bool pairOk = (pairOut.find("Successfully paired") != std::string::npos ||
                             pairOut.find("successfully paired") != std::string::npos);
        bool hasAutoOnlineWireless = false;
        for (const auto& d : payload->devices) {
            if (d.IsAuthorized() && d.isWireless) {
                hasAutoOnlineWireless = true;
                break;
            }
        }
        if (pairOk) {
            payload->statusOverride =
                hasAutoOnlineWireless
                    ? L"✓ 无线调试配对成功并已自动上线 · 正在启动 120Hz 投屏！"
                    : L"✓ 无线配对成功！请在上方填入无线调试主页的 IP:连接端口 并点「连接无线」";
            payload->autoStart = hasAutoOnlineWireless;
        } else {
            payload->statusOverride = android_mirror::FormatAdbWirelessErrorHint(pairOut, pairEp);
            payload->autoStart = false;
        }

        busy->store(false);
        if (!targetHwnd || !IsWindow(targetHwnd) ||
            !PostMessageW(targetHwnd, kMsgAdbScanDone, 0, reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

void IPhoneMirrorWindow::SwitchAndroidUsbToWirelessAsync() {
    bool expected = false;
    if (!m_adbBusy || !m_adbBusy->compare_exchange_strong(expected, true)) return;

    const std::wstring adbExe = LocateAndroidAdbExe();
    const MirrorPlatform originTab = ActivePlatform();
    HWND targetHwnd = m_hwnd;
    if (originTab == MirrorPlatform::Harmony) m_harmonyStatusMsg = L"正在将 USB 鸿蒙设备切换为 5555 局域网无线投屏…";
    else m_androidStatusMsg = L"正在将 USB 安卓设备切换为 5555 局域网无线投屏…";
    if (m_visible) Redraw();

    auto busy = m_adbBusy;
    std::thread([busy, adbExe, targetHwnd, originTab]() {
        std::string listOut;
        RunCommandCaptureUtf8(adbExe, L"devices -l", listOut, 4500);
        const auto devs = android_mirror::ParseAdbDevicesOutput(listOut);
        std::wstring usbSerial;
        for (const auto& d : devs) {
            if (d.IsAuthorized() && !d.isWireless) {
                usbSerial = d.serial;
                break;
            }
        }

        auto* payload = new AdbScanPayload();
        payload->originTab = originTab;
        if (usbSerial.empty()) {
            payload->devices = devs;
            payload->statusOverride =
                L"请先用 USB 线连接手机并开启「USB 调试」（华为鸿蒙需同时开启「仅充电模式下允许 ADB 调试」）";
        } else {
            const std::wstring quotedSerial = android_mirror::QuoteCommandArg(usbSerial);
            std::string routeOut;
            RunCommandCaptureUtf8(adbExe, L"-s " + quotedSerial + L" shell ip route", routeOut, 4000);
            const std::wstring phoneIp = android_mirror::ExtractAndroidIpv4FromRoute(routeOut);

            std::string tcpOut;
            RunCommandCaptureUtf8(adbExe, L"-s " + quotedSerial + L" tcpip 5555", tcpOut, 4500);
            Sleep(650);

            if (!phoneIp.empty()) {
                const std::wstring ep = android_mirror::NormalizeWirelessEndpoint(phoneIp + L":5555");
                if (!ep.empty()) {
                    std::string connOut;
                    RunCommandCaptureUtf8(adbExe, L"connect " + android_mirror::QuoteCommandArg(ep), connOut, 5000);
                    payload->discoveredWirelessEndpoint = ep;
                    payload->statusOverride = L"✓ 已开启无线投屏 (" + ep + L")，现在可拔掉 USB 数据线！";
                    payload->autoStart = true;
                }
            } else {
                payload->statusOverride = L"已开启手机 5555 无线端口，请确认手机连接同一 Wi-Fi 后填入手机 IP";
            }
            std::string finalOut;
            RunCommandCaptureUtf8(adbExe, L"devices -l", finalOut, 4000);
            payload->devices = android_mirror::ParseAdbDevicesOutput(finalOut);
        }

        busy->store(false);
        if (!targetHwnd || !IsWindow(targetHwnd) ||
            !PostMessageW(targetHwnd, kMsgAdbScanDone, 0, reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

void IPhoneMirrorWindow::SendAndroidKeyEventAsync(int androidKeyCode) {
    const std::wstring adbExe = LocateAndroidAdbExe();
    if (adbExe.empty()) return;
    const std::wstring serial = m_activeAndroidSerial;
    std::thread([adbExe, serial, androidKeyCode]() {
        std::wstring args = serial.empty() ? L"" : (L"-s " + android_mirror::QuoteCommandArg(serial) + L" ");
        args += L"shell input keyevent " + std::to_wstring(androidKeyCode);
        std::string dummy;
        RunCommandCaptureUtf8(adbExe, args, dummy, 2500);
    }).detach();
}

bool IPhoneMirrorWindow::StartEngine(const DockConfig& cfg) {
    if (cfg.phoneMirrorTab == L"android") return StartAndroidEngine(cfg, false);
    if (cfg.phoneMirrorTab == L"harmony") return StartAndroidEngine(cfg, true);
    return StartIPhoneEngine(cfg);
}

bool IPhoneMirrorWindow::StartIPhoneEngine(const DockConfig& cfg) {
    StopEngine(true);
    const std::wstring engineExe = LocateMirrorEngineExe();
    if (engineExe.empty()) {
        m_statusMsg = L"未找到内置镜像引擎 tools\\MirrorDock\\mirror_dock.exe";
        if (m_visible) Redraw();
        return false;
    }

    EnsureFirewallRuleAsync(engineExe);

    const std::wstring srvName = cfg.iphoneMirrorName.empty() ? L"MacDock AirPlay" : cfg.iphoneMirrorName;
    const std::wstring mode = (cfg.iphoneMirrorMode == L"balanced" || cfg.iphoneMirrorMode == L"performance")
                                  ? cfg.iphoneMirrorMode
                                  : L"quality";
    const std::wstring crop = L"off";

    std::wstring cmd = android_mirror::QuoteCommandArg(engineExe) + L" -n " +
                       android_mirror::QuoteCommandArg(srvName) + L" -mode " + mode + L" -crop " + crop;
    m_lastAdaptedVideoOrientation = 0;
    const std::wstring workDir = Str::ParentDirectory(engineExe);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(engineExe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        workDir.c_str(), &si, &pi)) {
        m_statusMsg = L"启动 iPhone 镜像接收服务失败，请检查系统安全软件拦截";
        if (m_visible) Redraw();
        return false;
    }

    if (m_jobHandle) AssignProcessToJobObject(m_jobHandle, pi.hProcess);
    CloseHandle(pi.hThread);
    m_procHandle = pi.hProcess;
    m_enginePid = pi.dwProcessId;
    m_runningPlatform = MirrorPlatform::IPhone;
    m_statusMsg = L"正在广播「" + srvName + L"」（IP: " + m_cachedLocalIp + L"）";
    LOG(L"IPhoneMirrorWindow: started mirror_dock.exe (%s)", cmd.c_str());
    if (m_visible) Redraw();
    return true;
}

bool IPhoneMirrorWindow::StartAndroidEngine(const DockConfig& cfg, bool isHarmony, bool allowWirelessFallback) {
    StopEngine(true);
    std::wstring& statusRef = isHarmony ? m_harmonyStatusMsg : m_androidStatusMsg;
    const std::wstring scrcpyExe = LocateAndroidScrcpyExe();
    const std::wstring adbExe = LocateAndroidAdbExe();
    if (scrcpyExe.empty() || adbExe.empty()) {
        statusRef = isHarmony
                        ? L"未找到内置触控引擎 · 纯血鸿蒙 5/NEXT 请点击下方「📡 无线投屏接收」"
                        : L"未找到内置安卓镜像引擎 tools\\AndroidMirror\\scrcpy.exe";
        if (m_visible) Redraw();
        return false;
    }

    const std::wstring& wireAddr = isHarmony ? cfg.harmonyWirelessAddr : cfg.androidWirelessAddr;
    const std::wstring preferredEp = !m_preferredWirelessEndpoint.empty()
                                         ? m_preferredWirelessEndpoint
                                         : android_mirror::NormalizeWirelessEndpoint(wireAddr);

    std::wstring chosenSerial;
    std::wstring chosenModel;
    bool hasUnauthorized = false;
    bool hasHdcOnly = false;
    // 优先精准命中用户刚连接的无线调试 IP:端口，避免多设备或模拟器场景选错目标！
    for (const auto& d : m_adbDevices) {
        if (d.isHdc) {
            hasHdcOnly = true;
            continue;
        }
        if (d.state == L"unauthorized") hasUnauthorized = true;
        if (d.IsAuthorized() && !preferredEp.empty() && d.serial == preferredEp) {
            chosenSerial = d.serial;
            chosenModel = d.model;
            break;
        }
    }
    if (chosenSerial.empty()) {
        for (const auto& d : m_adbDevices) {
            if (d.isHdc) continue;
            if (d.IsAuthorized()) {
                chosenSerial = d.serial;
                chosenModel = d.model;
                if (d.isWireless) break;
            }
        }
    }

    if (chosenSerial.empty()) {
        if (isHarmony && hasHdcOnly) {
            LaunchWindowsWirelessDisplayReceiver();
            statusRef = L"🌀 检测到 HarmonyOS NEXT (HDC) 设备：已为您开启 Windows 无线投屏接收，请在手机下拉控制中心点「无线投屏」";
        } else if (hasUnauthorized) {
            statusRef = isHarmony
                            ? L"🔒 请在华为手机解锁并在弹窗勾选「始终允许 USB 调试」（同时开启「仅充电模式下允许 ADB 调试」）"
                            : L"🔒 检测到手机未授权：请解锁手机并在弹窗勾选「始终允许 USB 调试」后重试！";
        } else if (allowWirelessFallback && !wireAddr.empty()) {
            ConnectAndroidWirelessAsync(wireAddr);
            return true;
        } else if (isHarmony) {
            LaunchWindowsWirelessDisplayReceiver();
            statusRef = L"📡 未检测到 ADB 有线鸿蒙设备：已自动拉起 Windows 无线投屏接收，纯血鸿蒙 5/NEXT 可直接无线投屏！";
            RefreshAndroidDevicesAsync(false);
        } else {
            statusRef = L"未检测到已连接安卓手机 · 请插入 USB 数据线（开启 USB 调试）或填入无线 IP:端口";
            RefreshAndroidDevicesAsync(false);
        }
        if (m_visible) Redraw();
        return false;
    }

    const std::wstring title =
        isHarmony ? (chosenModel.empty() ? L"鸿蒙手机镜像 - MacDock" : (chosenModel + L" · 鸿蒙镜像"))
                  : (chosenModel.empty() ? L"安卓手机镜像 - MacDock" : (chosenModel + L" · 安卓镜像"));
    const std::wstring& mode = isHarmony ? cfg.harmonyMirrorMode : cfg.androidMirrorMode;
    const bool screenOff = isHarmony ? cfg.harmonyTurnScreenOff : cfg.androidTurnScreenOff;
    const bool stayTop = isHarmony ? cfg.harmonyStayOnTop : cfg.androidStayOnTop;
    std::wstring cmd =
        android_mirror::BuildScrcpyCommandLine(scrcpyExe, chosenSerial, mode, screenOff, stayTop, title);
    const std::wstring workDir = Str::ParentDirectory(scrcpyExe);

    // 需求 5 核心防线：强制给 scrcpy 注入内置 ADB=<bundled adb.exe> 环境变量，
    // 防止 scrcpy 读到系统 PATH/环境变量里的旧版 adb.exe 触发 server 版本冲突把刚建立的无线连接当场杀掉！
    wchar_t prevAdbEnv[MAX_PATH * 2]{};
    const DWORD prevAdbLen = GetEnvironmentVariableW(L"ADB", prevAdbEnv, ARRAYSIZE(prevAdbEnv));
    SetEnvironmentVariableW(L"ADB", adbExe.c_str());

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;
    PROCESS_INFORMATION pi{};
    const BOOL created = CreateProcessW(scrcpyExe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                                        nullptr, workDir.c_str(), &si, &pi);

    if (prevAdbLen > 0 && prevAdbLen < ARRAYSIZE(prevAdbEnv)) {
        SetEnvironmentVariableW(L"ADB", prevAdbEnv);
    } else {
        SetEnvironmentVariableW(L"ADB", nullptr);
    }

    if (!created) {
        statusRef = L"启动触控镜像引擎 scrcpy 失败，请检查安全软件拦截";
        if (m_visible) Redraw();
        return false;
    }

    if (m_jobHandle) AssignProcessToJobObject(m_jobHandle, pi.hProcess);
    CloseHandle(pi.hThread);
    m_procHandle = pi.hProcess;
    m_enginePid = pi.dwProcessId;
    m_runningPlatform = isHarmony ? MirrorPlatform::Harmony : MirrorPlatform::Android;
    m_activeAndroidSerial = chosenSerial;
    statusRef = (isHarmony ? L"✓ 正在 120Hz 实时镜像鸿蒙手机：" : L"✓ 正在 120Hz 超低延迟镜像：") +
                (chosenModel.empty() ? chosenSerial : chosenModel);
    LOG(L"IPhoneMirrorWindow: started scrcpy.exe (%s)", cmd.c_str());
    if (m_visible) Redraw();
    return true;
}

void IPhoneMirrorWindow::StopEngine(bool syncWait) {
    if (m_procHandle) {
        HANDLE hToClose = m_procHandle;
        m_procHandle = nullptr;
        m_enginePid = 0;
        if (syncWait) {
            DWORD code = 0;
            if (GetExitCodeProcess(hToClose, &code) && code == STILL_ACTIVE) {
                TerminateProcess(hToClose, 0);
                WaitForSingleObject(hToClose, 300);
            }
            CloseHandle(hToClose);
        } else {
            std::thread([hToClose]() {
                DWORD code = 0;
                if (GetExitCodeProcess(hToClose, &code) && code == STILL_ACTIVE) {
                    TerminateProcess(hToClose, 0);
                    WaitForSingleObject(hToClose, 400);
                }
                CloseHandle(hToClose);
            }).detach();
        }
    }
    if (IsHarmonyTab()) {
        m_harmonyStatusMsg = L"鸿蒙投屏已停止 · 点击下方按钮随时重新连接";
    } else if (IsAndroidTab()) {
        m_androidStatusMsg = L"安卓投屏已停止 · 点击下方按钮随时重新连接";
    } else {
        m_statusMsg = L"镜像接收服务已停止 · 点击按钮随时重新开启";
    }
    if (!m_visible) return;
    if (m_folded) {
        SetFoldedState(false, false);
    } else {
        Redraw();
    }
}

void IPhoneMirrorWindow::SyncConfig(const DockConfig& cfg) {
    m_cfg = cfg;
    if (m_visible) {
        Redraw();
    }
}

void IPhoneMirrorWindow::ReconfigureCardGeometry(bool preserveTopRight) {
    if (!m_hwnd) return;
    RECT prevRc{};
    const bool hadPos = preserveTopRight && IsWindowVisible(m_hwnd) && GetWindowRect(m_hwnd, &prevRc);

    const float cardW = m_folded ? kFoldCardWDip : kFullCardWDip;
    const float cardH = m_folded ? kFoldCardHDip : kFullCardHDip;
    const float rad = m_folded ? 18.0f : 26.0f;

    m_glass.ConfigureCard(cardW, cardH, kPadDip, rad, m_dpiScale, m_theme, 34.0f, 0.78f);
    m_titleFmt = m_glass.CreateTextFormat(15.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    m_subFmt = m_glass.CreateTextFormat(11.3f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, true);
    m_bodyFmt = m_glass.CreateTextFormat(11.2f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_guideFmt = m_glass.CreateTextFormat(10.8f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    if (m_guideFmt) {
        m_guideFmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        m_guideFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    }
    m_btnFmt = m_glass.CreateTextFormat(12.2f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    m_smallFmt = m_glass.CreateTextFormat(10.5f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, true);

    const int winW = m_glass.WindowWidthPx();
    const int winH = m_glass.WindowHeightPx();

    int x = 0, y = 0;
    if (hadPos) {
        x = prevRc.right - winW;
        y = prevRc.top;
    } else {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
        x = mi.rcWork.right - winW - static_cast<int>(std::lround(24.0f * m_dpiScale));
        y = mi.rcWork.top + static_cast<int>(std::lround(14.0f * m_dpiScale));
    }

    Redraw();
    if (m_visible) {
        SetWindowPos(m_hwnd, HWND_TOPMOST, x, y, winW, winH,
                     (preserveTopRight ? SWP_NOACTIVATE : 0) | SWP_SHOWWINDOW);
    }
}

void IPhoneMirrorWindow::SetFoldedState(bool folded, bool byUser) {
    if (byUser) {
        m_userExpandedOverride = !folded;
    }
    if (m_folded == folded) return;
    m_folded = folded;
    m_editingAndroidIp = false;
    if (m_visible) {
        ReconfigureCardGeometry(true);
    }
}

void IPhoneMirrorWindow::Show(const DockConfig& cfg, HMONITOR monitor, float dpiScale, const Theme& theme) {
    if (!m_hwnd) return;
    m_cfg = cfg;
    m_monitor = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    m_dpiScale = std::max(1.0f, dpiScale);
    m_theme = theme;
    m_folded = false;
    m_userExpandedOverride = true;
    m_editingAndroidIp = false;

    if (IsScrcpyTab()) {
        RefreshAndroidDevicesAsync(false);
    } else {
        if (!IsEngineRunning() || m_runningPlatform != MirrorPlatform::IPhone) {
            StartIPhoneEngine(m_cfg);
        } else {
            const std::wstring srvName =
                m_cfg.iphoneMirrorName.empty() ? L"MacDock AirPlay" : m_cfg.iphoneMirrorName;
            m_statusMsg = L"正在广播「" + srvName + L"」（IP: " + m_cachedLocalIp + L"）";
        }
    }

    m_visible = true;
    ReconfigureCardGeometry(false);
    SetForegroundWindow(m_hwnd);
    SetTimer(m_hwnd, kTimerMirrorPoll, 1600, nullptr);
}

void IPhoneMirrorWindow::Hide() {
    if (!m_hwnd || !m_visible) return;
    m_visible = false;
    m_dragging = false;
    m_editingAndroidIp = false;
    KillTimer(m_hwnd, kTimerMirrorPoll);
    ShowWindow(m_hwnd, SW_HIDE);
    m_glass.ReleaseSurfaces();
}

void IPhoneMirrorWindow::Toggle(const DockConfig& cfg, HMONITOR monitor, float dpiScale, const Theme& theme) {
    if (m_visible) {
        if (m_folded) {
            SetFoldedState(false, true);
            SetForegroundWindow(m_hwnd);
        } else {
            Hide();
        }
    } else {
        Show(cfg, monitor, dpiScale, theme);
    }
}

void IPhoneMirrorWindow::ApplyTheme(const Theme& theme) {
    m_theme = theme;
    if (m_visible) {
        ReconfigureCardGeometry(true);
    }
}

void IPhoneMirrorWindow::Redraw() {
    if (!m_hwnd) return;
    const float s = m_dpiScale;
    const float W = m_folded ? kFoldCardWDip : kFullCardWDip;
    const float H = m_folded ? kFoldCardHDip : kFullCardHDip;
    const MirrorPlatform plat = ActivePlatform();
    const bool isAndroid = (plat == MirrorPlatform::Android);
    const bool isHarmony = (plat == MirrorPlatform::Harmony);
    const bool isScrcpy = (isAndroid || isHarmony);
    const bool running = IsEngineRunning() && (m_runningPlatform == plat);
    const bool streaming = running && HasActiveVideoWindow();
    m_zones.clear();

    m_glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        const bool dark = m_theme.dark;

        winrt::com_ptr<ID2D1SolidColorBrush> fgB, dimB, accentB, androidGreenB, harmonyBlueB, greenB, redB,
            cardB, hoverB, borderB, phoneBezelB, phoneScreenB, whiteB, inputBgB;
        ctx->CreateSolidColorBrush(dark ? D2D1::ColorF(0.97f, 0.98f, 1.0f, 0.98f)
                                        : D2D1::ColorF(0.08f, 0.10f, 0.14f, 0.96f),
                                   fgB.put());
        ctx->CreateSolidColorBrush(dark ? D2D1::ColorF(0.76f, 0.80f, 0.88f, 0.82f)
                                        : D2D1::ColorF(0.28f, 0.32f, 0.40f, 0.84f),
                                   dimB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.08f, 0.52f, 1.0f, 0.95f), accentB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.14f, 0.74f, 0.46f, 0.95f), androidGreenB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 89 / 255.0f, 247 / 255.0f, 0.96f),
                                   harmonyBlueB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.18f, 0.82f, 0.42f, 0.96f), greenB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.27f, 0.24f, 0.95f), redB.put());
        ctx->CreateSolidColorBrush(dark ? D2D1::ColorF(1, 1, 1, 0.08f) : D2D1::ColorF(0, 0, 0, 0.05f),
                                   cardB.put());
        ctx->CreateSolidColorBrush(dark ? D2D1::ColorF(1, 1, 1, 0.16f) : D2D1::ColorF(0, 0, 0, 0.10f),
                                   hoverB.put());
        ctx->CreateSolidColorBrush(dark ? D2D1::ColorF(1, 1, 1, 0.18f) : D2D1::ColorF(0, 0, 0, 0.12f),
                                   borderB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.18f, 0.20f, 0.24f, 0.98f), phoneBezelB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.06f, 0.08f, 0.14f, 0.98f), phoneScreenB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());
        ctx->CreateSolidColorBrush(dark ? D2D1::ColorF(0, 0, 0, 0.28f) : D2D1::ColorF(1, 1, 1, 0.78f),
                                   inputBgB.put());

        ID2D1SolidColorBrush* brandB =
            isHarmony ? harmonyBlueB.get() : (isAndroid ? androidGreenB.get() : accentB.get());

        const float rad = m_folded ? 18.0f : 26.0f;
        ctx->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(0.5f * s, 0.5f * s, (W - 0.5f) * s, (H - 0.5f) * s),
                              rad * s, rad * s),
            borderB.get(), 1.0f * s);

        if (m_folded) {
            // ---- 精简悬浮导航状态条（安卓 / 鸿蒙 2·3·4 均支持 ◁返回 / ○主页 / □多任务 / 🌙息屏 四大按键！）----
            const D2D1_RECT_F closeRc{10.0f, 14.0f, 28.0f, 38.0f};
            m_zones.push_back({HitId::CloseBtn, closeRc});
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(19.0f * s, 26.0f * s), 6.0f * s, 6.0f * s), redB.get());

            if (isScrcpy) {
                const struct {
                    HitId id;
                    const wchar_t* label;
                } navBtns[4] = {
                    {HitId::AndroidNavBack, L"◁ 返回"},
                    {HitId::AndroidNavHome, L"○ 主页"},
                    {HitId::AndroidNavRecents, L"□ 多任务"},
                    {HitId::AndroidNavPower, L"🌙 息屏"},
                };
                float nx = 34.0f;
                for (const auto& nb : navBtns) {
                    const D2D1_RECT_F nr{nx, 10.0f, nx + 56.0f, 42.0f};
                    m_zones.push_back({nb.id, nr});
                    ctx->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(nr.left * s, nr.top * s, nr.right * s, nr.bottom * s),
                                          8.0f * s, 8.0f * s),
                        m_hoverId == nb.id ? hoverB.get() : cardB.get());
                    if (m_smallFmt) {
                        ctx->DrawTextW(nb.label, static_cast<UINT32>(wcslen(nb.label)), m_smallFmt.get(),
                                       D2D1::RectF(nr.left * s, nr.top * s, nr.right * s, nr.bottom * s),
                                       fgB.get());
                    }
                    nx += 60.0f;
                }

                const D2D1_RECT_F expBtn{276.0f, 10.0f, 344.0f, 42.0f};
                const D2D1_RECT_F stopBtn{348.0f, 10.0f, W - 10.0f, 42.0f};
                m_zones.push_back({HitId::FoldToggleBtn, expBtn});
                m_zones.push_back({HitId::StartStopBtn, stopBtn});
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(
                        D2D1::RectF(expBtn.left * s, expBtn.top * s, expBtn.right * s, expBtn.bottom * s),
                        8.0f * s, 8.0f * s),
                    m_hoverId == HitId::FoldToggleBtn ? hoverB.get() : cardB.get());
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(
                        D2D1::RectF(stopBtn.left * s, stopBtn.top * s, stopBtn.right * s, stopBtn.bottom * s),
                        8.0f * s, 8.0f * s),
                    running ? redB.get() : brandB);
                if (m_smallFmt) {
                    ctx->DrawTextW(L"▾ 展开", 4, m_smallFmt.get(),
                                   D2D1::RectF(expBtn.left * s, expBtn.top * s, expBtn.right * s, expBtn.bottom * s),
                                   fgB.get());
                    const wchar_t* actTxt = running ? L"■ 停止" : L"▶ 启动";
                    ctx->DrawTextW(
                        actTxt, static_cast<UINT32>(wcslen(actTxt)), m_smallFmt.get(),
                        D2D1::RectF(stopBtn.left * s, stopBtn.top * s, stopBtn.right * s, stopBtn.bottom * s),
                        whiteB.get());
                }
            } else {
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(40.0f * s, 26.0f * s), 4.5f * s, 4.5f * s),
                                 running ? greenB.get() : dimB.get());
                if (m_bodyFmt) {
                    const wchar_t* st = streaming ? L"iPhone 镜像投屏中"
                                                  : (running ? L"iPhone 镜像监听中" : L"iPhone 镜像已暂停");
                    ctx->DrawTextW(st, static_cast<UINT32>(wcslen(st)), m_bodyFmt.get(),
                                   D2D1::RectF(50.0f * s, 8.0f * s, 236.0f * s, 44.0f * s), fgB.get());
                }
                const D2D1_RECT_F expBtn{242.0f, 10.0f, 330.0f, 42.0f};
                const D2D1_RECT_F stopBtn{336.0f, 10.0f, W - 12.0f, 42.0f};
                m_zones.push_back({HitId::FoldToggleBtn, expBtn});
                m_zones.push_back({HitId::StartStopBtn, stopBtn});
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(
                        D2D1::RectF(expBtn.left * s, expBtn.top * s, expBtn.right * s, expBtn.bottom * s),
                        8.0f * s, 8.0f * s),
                    m_hoverId == HitId::FoldToggleBtn ? hoverB.get() : cardB.get());
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(
                        D2D1::RectF(stopBtn.left * s, stopBtn.top * s, stopBtn.right * s, stopBtn.bottom * s),
                        8.0f * s, 8.0f * s),
                    running ? redB.get() : brandB);
                if (m_smallFmt) {
                    ctx->DrawTextW(L"▾ 展开面板", 6, m_smallFmt.get(),
                                   D2D1::RectF(expBtn.left * s, expBtn.top * s, expBtn.right * s, expBtn.bottom * s),
                                   fgB.get());
                    const wchar_t* actTxt = running ? L"■ 停止" : L"▶ 启动";
                    ctx->DrawTextW(
                        actTxt, static_cast<UINT32>(wcslen(actTxt)), m_smallFmt.get(),
                        D2D1::RectF(stopBtn.left * s, stopBtn.top * s, stopBtn.right * s, stopBtn.bottom * s),
                        whiteB.get());
                }
            }
            return;
        }

        // ---- 完整三生态镜像控制面板（iPhone · 安卓 · 鸿蒙 HarmonyOS） ----
        const D2D1_RECT_F closeRc{16.0f, 15.0f, 36.0f, 35.0f};
        m_zones.push_back({HitId::CloseBtn, closeRc});
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(25.0f * s, 25.0f * s), 6.5f * s, 6.5f * s), redB.get());

        if (m_titleFmt) {
            const wchar_t* ttl = isHarmony ? L"鸿蒙 HarmonyOS 屏幕镜像"
                                           : (isAndroid ? L"安卓手机 120Hz 触控镜像" : L"iPhone 屏幕镜像");
            ctx->DrawTextW(ttl, static_cast<UINT32>(wcslen(ttl)), m_titleFmt.get(),
                           D2D1::RectF(48.0f * s, 11.0f * s, (W - 88.0f) * s, 38.0f * s), fgB.get());
        }

        const D2D1_RECT_F foldRc{W - 82.0f, 13.0f, W - 16.0f, 37.0f};
        m_zones.push_back({HitId::FoldToggleBtn, foldRc});
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(foldRc.left * s, foldRc.top * s, foldRc.right * s, foldRc.bottom * s),
                              7.5f * s, 7.5f * s),
            m_hoverId == HitId::FoldToggleBtn ? hoverB.get() : cardB.get());
        if (m_smallFmt) {
            const wchar_t* foldTxt = L"▴ 精简条";
            ctx->DrawTextW(foldTxt, static_cast<UINT32>(wcslen(foldTxt)), m_smallFmt.get(),
                           D2D1::RectF(foldRc.left * s, foldRc.top * s, foldRc.right * s, foldRc.bottom * s),
                           fgB.get());
        }

        // 顶部三生态切换栏：[ 🍎 iPhone | 🤖 安卓 | 🌀 鸿蒙 ]
        const float ecoY = 44.0f;
        const float ecoGap = 6.0f;
        const float ecoW = (W - 36.0f - ecoGap * 2.0f) / 3.0f;
        const D2D1_RECT_F ipTabRc{18.0f, ecoY, 18.0f + ecoW, ecoY + 32.0f};
        const D2D1_RECT_F adTabRc{18.0f + ecoW + ecoGap, ecoY, 18.0f + ecoW * 2.0f + ecoGap, ecoY + 32.0f};
        const D2D1_RECT_F hmTabRc{18.0f + (ecoW + ecoGap) * 2.0f, ecoY, W - 18.0f, ecoY + 32.0f};
        m_zones.push_back({HitId::TabIPhone, ipTabRc});
        m_zones.push_back({HitId::TabAndroid, adTabRc});
        m_zones.push_back({HitId::TabHarmony, hmTabRc});

        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(ipTabRc.left * s, ipTabRc.top * s, ipTabRc.right * s, ipTabRc.bottom * s),
                              9.0f * s, 9.0f * s),
            (!isScrcpy) ? accentB.get() : (m_hoverId == HitId::TabIPhone ? hoverB.get() : cardB.get()));
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(adTabRc.left * s, adTabRc.top * s, adTabRc.right * s, adTabRc.bottom * s),
                              9.0f * s, 9.0f * s),
            isAndroid ? androidGreenB.get() : (m_hoverId == HitId::TabAndroid ? hoverB.get() : cardB.get()));
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(hmTabRc.left * s, hmTabRc.top * s, hmTabRc.right * s, hmTabRc.bottom * s),
                              9.0f * s, 9.0f * s),
            isHarmony ? harmonyBlueB.get() : (m_hoverId == HitId::TabHarmony ? hoverB.get() : cardB.get()));
        if (m_smallFmt) {
            const wchar_t* t1 = L"🍎 iPhone 镜像";
            const wchar_t* t2 = L"🤖 安卓 120Hz";
            const wchar_t* t3 = L"🌀 鸿蒙 Harmony";
            ctx->DrawTextW(t1, static_cast<UINT32>(wcslen(t1)), m_smallFmt.get(),
                           D2D1::RectF(ipTabRc.left * s, ipTabRc.top * s, ipTabRc.right * s, ipTabRc.bottom * s),
                           (!isScrcpy) ? whiteB.get() : fgB.get());
            ctx->DrawTextW(t2, static_cast<UINT32>(wcslen(t2)), m_smallFmt.get(),
                           D2D1::RectF(adTabRc.left * s, adTabRc.top * s, adTabRc.right * s, adTabRc.bottom * s),
                           isAndroid ? whiteB.get() : fgB.get());
            ctx->DrawTextW(t3, static_cast<UINT32>(wcslen(t3)), m_smallFmt.get(),
                           D2D1::RectF(hmTabRc.left * s, hmTabRc.top * s, hmTabRc.right * s, hmTabRc.bottom * s),
                           isHarmony ? whiteB.get() : fgB.get());
        }

        // 中央手机预览框
        const float pw = 186.0f;
        const float ph = 186.0f;
        const float px = (W - pw) * 0.5f;
        const float py = 84.0f;
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(px * s, py * s, (px + pw) * s, (py + ph) * s), 24.0f * s, 24.0f * s),
            phoneBezelB.get());
        ctx->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(px * s, py * s, (px + pw) * s, (py + ph) * s), 24.0f * s, 24.0f * s),
            running ? brandB : borderB.get(), 1.8f * s);
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF((px + 5.0f) * s, (py + 5.0f) * s, (px + pw - 5.0f) * s,
                                          (py + ph - 5.0f) * s),
                              19.5f * s, 19.5f * s),
            phoneScreenB.get());

        if (isHarmony) {
            // 华为 Mate / Pura 居中三孔岛风格
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF((W * 0.5f - 18.0f) * s, (py + 11.0f) * s, (W * 0.5f + 18.0f) * s,
                                              (py + 19.0f) * s),
                                  4.0f * s, 4.0f * s),
                phoneBezelB.get());
        } else if (isAndroid) {
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(W * 0.5f * s, (py + 14.0f) * s), 3.6f * s, 3.6f * s),
                             phoneBezelB.get());
        } else {
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF((W * 0.5f - 22.0f) * s, (py + 11.0f) * s, (W * 0.5f + 22.0f) * s,
                                              (py + 20.0f) * s),
                                  4.5f * s, 4.5f * s),
                phoneBezelB.get());
        }

        const bool hasReadyAndroid = !m_adbDevices.empty() && m_adbDevices.front().IsAuthorized();
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(W * 0.5f * s, (py + 66.0f) * s), 15.0f * s, 15.0f * s),
                         (running || (isScrcpy && hasReadyAndroid)) ? greenB.get() : borderB.get());

        if (m_smallFmt) {
            if (isHarmony) {
                std::wstring line1 = running ? L"正在 120Hz 实时镜像鸿蒙"
                                             : (m_adbDevices.empty() ? L"鸿蒙 2·3·4 / 5 NEXT 全兼容"
                                                                     : m_adbDevices.front().DisplayLabel());
                std::wstring line2 = L"鸿蒙 2/3/4：USB/无线 120Hz 触控";
                std::wstring line3 = L"纯血鸿蒙 5：一键 Miracast 无线投屏";
                ctx->DrawTextW(line1.c_str(), static_cast<UINT32>(line1.size()), m_smallFmt.get(),
                               D2D1::RectF((px + 8.0f) * s, (py + 92.0f) * s, (px + pw - 8.0f) * s,
                                           (py + 114.0f) * s),
                               whiteB.get());
                ctx->DrawTextW(line2.c_str(), static_cast<UINT32>(line2.size()), m_smallFmt.get(),
                               D2D1::RectF((px + 8.0f) * s, (py + 118.0f) * s, (px + pw - 8.0f) * s,
                                           (py + 140.0f) * s),
                               dimB.get());
                ctx->DrawTextW(line3.c_str(), static_cast<UINT32>(line3.size()), m_smallFmt.get(),
                               D2D1::RectF((px + 8.0f) * s, (py + 150.0f) * s, (px + pw - 8.0f) * s,
                                           (py + 172.0f) * s),
                               dimB.get());
            } else if (isAndroid) {
                std::wstring line1 = running ? L"正在 120Hz 实时镜像操控"
                                             : (m_adbDevices.empty() ? L"等待连接安卓手机"
                                                                     : m_adbDevices.front().DisplayLabel());
                std::wstring line2 = L"支持电脑鼠标触控 · 键盘打字粘贴";
                std::wstring line3 = L"快捷键：Alt+O 息屏 · Alt+F 全屏";
                ctx->DrawTextW(line1.c_str(), static_cast<UINT32>(line1.size()), m_smallFmt.get(),
                               D2D1::RectF((px + 8.0f) * s, (py + 92.0f) * s, (px + pw - 8.0f) * s,
                                           (py + 114.0f) * s),
                               whiteB.get());
                ctx->DrawTextW(line2.c_str(), static_cast<UINT32>(line2.size()), m_smallFmt.get(),
                               D2D1::RectF((px + 8.0f) * s, (py + 118.0f) * s, (px + pw - 8.0f) * s,
                                           (py + 140.0f) * s),
                               dimB.get());
                ctx->DrawTextW(line3.c_str(), static_cast<UINT32>(line3.size()), m_smallFmt.get(),
                               D2D1::RectF((px + 8.0f) * s, (py + 150.0f) * s, (px + pw - 8.0f) * s,
                                           (py + 172.0f) * s),
                               dimB.get());
            } else {
                const wchar_t* st1 =
                    streaming ? L"正在同步 iPhone 画面" : (running ? L"AirPlay + USB 监听中" : L"接收器已暂停");
                ctx->DrawTextW(st1, static_cast<UINT32>(wcslen(st1)), m_smallFmt.get(),
                               D2D1::RectF((px + 10.0f) * s, (py + 92.0f) * s, (px + pw - 10.0f) * s,
                                           (py + 114.0f) * s),
                               whiteB.get());
                const std::wstring srvTxt = L"设备名：" + m_cfg.iphoneMirrorName;
                ctx->DrawTextW(srvTxt.c_str(), static_cast<UINT32>(srvTxt.size()), m_smallFmt.get(),
                               D2D1::RectF((px + 10.0f) * s, (py + 118.0f) * s, (px + pw - 10.0f) * s,
                                           (py + 140.0f) * s),
                               dimB.get());
                const wchar_t* hkTxt = L"快捷键：F8触控 · F9截图";
                ctx->DrawTextW(hkTxt, static_cast<UINT32>(wcslen(hkTxt)), m_smallFmt.get(),
                               D2D1::RectF((px + 10.0f) * s, (py + 150.0f) * s, (px + pw - 10.0f) * s,
                                           (py + 172.0f) * s),
                               dimB.get());
            }
        }

        if (m_subFmt) {
            const std::wstring& curSt =
                isHarmony ? m_harmonyStatusMsg : (isAndroid ? m_androidStatusMsg : m_statusMsg);
            ctx->DrawTextW(curSt.c_str(), static_cast<UINT32>(curSt.size()), m_subFmt.get(),
                           D2D1::RectF(16.0f * s, 276.0f * s, (W - 16.0f) * s, 300.0f * s), fgB.get());
        }

        float curY = 306.0f;

        if (isScrcpy) {
            // 1) 安卓 / 鸿蒙 2·3·4 局域网无线调试 IP:连接端口 输入框 + [连接无线]
            const D2D1_RECT_F ipBox{18.0f, curY, W - 108.0f, curY + 30.0f};
            const D2D1_RECT_F connBtn{W - 102.0f, curY, W - 18.0f, curY + 30.0f};
            m_zones.push_back({HitId::AndroidIpInput, ipBox});
            m_zones.push_back({HitId::AndroidConnectWifiBtn, connBtn});

            const bool editingIp = m_editingAndroidIp && m_editingAndroidField == 1;
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(ipBox.left * s, ipBox.top * s, ipBox.right * s, ipBox.bottom * s),
                                  8.0f * s, 8.0f * s),
                inputBgB.get());
            ctx->DrawRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(ipBox.left * s, ipBox.top * s, ipBox.right * s, ipBox.bottom * s),
                                  8.0f * s, 8.0f * s),
                editingIp ? brandB : borderB.get(), (editingIp ? 1.6f : 1.0f) * s);

            const std::wstring& wireAddr = isHarmony ? m_cfg.harmonyWirelessAddr : m_cfg.androidWirelessAddr;
            if (m_bodyFmt) {
                const bool emptyIp = wireAddr.empty();
                std::wstring dispIp = emptyIp
                                          ? (editingIp ? L"|" : L"无线调试 IP:端口（如 192.168.1.5:38421）")
                                          : (wireAddr + (editingIp ? L"|" : L""));
                ctx->DrawTextW(
                    dispIp.c_str(), static_cast<UINT32>(dispIp.size()), m_bodyFmt.get(),
                    D2D1::RectF((ipBox.left + 10.0f) * s, ipBox.top * s, (ipBox.right - 8.0f) * s, ipBox.bottom * s),
                    (emptyIp && !editingIp) ? dimB.get() : fgB.get());
            }

            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(
                    D2D1::RectF(connBtn.left * s, connBtn.top * s, connBtn.right * s, connBtn.bottom * s),
                    8.0f * s, 8.0f * s),
                m_hoverId == HitId::AndroidConnectWifiBtn ? hoverB.get() : cardB.get());
            if (m_smallFmt) {
                ctx->DrawTextW(
                    L"连接无线", 4, m_smallFmt.get(),
                    D2D1::RectF(connBtn.left * s, connBtn.top * s, connBtn.right * s, connBtn.bottom * s),
                    fgB.get());
            }
            curY += 35.0f;

            // 2) Android 11+ 无线调试首次配对行：[配对 IP:端口] + [6位配对码] + [配对]
            const D2D1_RECT_F pairAddrBox{18.0f, curY, W - 188.0f, curY + 28.0f};
            const D2D1_RECT_F pairCodeBox{W - 182.0f, curY, W - 92.0f, curY + 28.0f};
            const D2D1_RECT_F pairBtn{W - 86.0f, curY, W - 18.0f, curY + 28.0f};
            m_zones.push_back({HitId::AndroidPairAddrInput, pairAddrBox});
            m_zones.push_back({HitId::AndroidPairCodeInput, pairCodeBox});
            m_zones.push_back({HitId::AndroidPairBtn, pairBtn});

            const bool editingPairAddr = m_editingAndroidIp && m_editingAndroidField == 2;
            const bool editingPairCode = m_editingAndroidIp && m_editingAndroidField == 3;
            auto drawSubInput = [&](const D2D1_RECT_F& rc, const std::wstring& val, const wchar_t* ph, bool active) {
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(rc.left * s, rc.top * s, rc.right * s, rc.bottom * s), 7.5f * s,
                                      7.5f * s),
                    inputBgB.get());
                ctx->DrawRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(rc.left * s, rc.top * s, rc.right * s, rc.bottom * s), 7.5f * s,
                                      7.5f * s),
                    active ? brandB : borderB.get(), (active ? 1.5f : 1.0f) * s);
                if (m_smallFmt) {
                    const std::wstring txt = val.empty() ? (active ? L"|" : ph) : (val + (active ? L"|" : L""));
                    ctx->DrawTextW(
                        txt.c_str(), static_cast<UINT32>(txt.size()), m_smallFmt.get(),
                        D2D1::RectF((rc.left + 6.0f) * s, rc.top * s, (rc.right - 6.0f) * s, rc.bottom * s),
                        (val.empty() && !active) ? dimB.get() : fgB.get());
                }
            };
            drawSubInput(pairAddrBox, m_androidPairAddr, L"配对 IP:端口（首次配对）", editingPairAddr);
            drawSubInput(pairCodeBox, m_androidPairCode, L"6位配对码", editingPairCode);

            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(
                    D2D1::RectF(pairBtn.left * s, pairBtn.top * s, pairBtn.right * s, pairBtn.bottom * s),
                    7.5f * s, 7.5f * s),
                m_hoverId == HitId::AndroidPairBtn ? hoverB.get() : cardB.get());
            if (m_smallFmt) {
                ctx->DrawTextW(
                    L"无线配对", 4, m_smallFmt.get(),
                    D2D1::RectF(pairBtn.left * s, pairBtn.top * s, pairBtn.right * s, pairBtn.bottom * s),
                    fgB.get());
            }
            curY += 34.0f;
        }

        // 画质与帧率档位分段选择
        const float segW = (W - 36.0f - 12.0f) / 3.0f;
        const std::wstring& activeMode =
            isHarmony ? m_cfg.harmonyMirrorMode : (isAndroid ? m_cfg.androidMirrorMode : m_cfg.iphoneMirrorMode);
        const struct {
            HitId id;
            const wchar_t* label;
            const wchar_t* key;
        } modes[3] = {
            {HitId::ModeQuality, isScrcpy ? L"120Hz 超清" : L"超清原画", L"quality"},
            {HitId::ModeBalanced, isScrcpy ? L"60Hz 均衡" : L"均衡流畅", L"balanced"},
            {HitId::ModePerf, L"极速低延迟", L"performance"},
        };
        for (int i = 0; i < 3; ++i) {
            const float x0 = 18.0f + i * (segW + 6.0f);
            const D2D1_RECT_F rc{x0, curY, x0 + segW, curY + 30.0f};
            m_zones.push_back({modes[i].id, rc});
            const bool sel = (activeMode == modes[i].key);
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(rc.left * s, rc.top * s, rc.right * s, rc.bottom * s),
                                  8.0f * s, 8.0f * s),
                sel ? brandB : (m_hoverId == modes[i].id ? hoverB.get() : cardB.get()));
            if (m_smallFmt) {
                ctx->DrawTextW(modes[i].label, static_cast<UINT32>(wcslen(modes[i].label)), m_smallFmt.get(),
                               D2D1::RectF(rc.left * s, rc.top * s, rc.right * s, rc.bottom * s),
                               sel ? whiteB.get() : fgB.get());
            }
        }
        curY += 36.0f;

        // 选项行 1
        const D2D1_RECT_F opt1Rc{18.0f, curY, W - 18.0f, curY + 29.0f};
        m_zones.push_back({HitId::ToggleOpt1, opt1Rc});
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(opt1Rc.left * s, opt1Rc.top * s, opt1Rc.right * s, opt1Rc.bottom * s),
                              8.0f * s, 8.0f * s),
            m_hoverId == HitId::ToggleOpt1 ? hoverB.get() : cardB.get());
        if (m_bodyFmt) {
            const bool scOff = isHarmony ? m_cfg.harmonyTurnScreenOff : m_cfg.androidTurnScreenOff;
            const std::wstring txt1 =
                isScrcpy
                    ? (scOff ? L"  ✓ 投屏时自动熄灭手机屏幕（省电防窥 · 电脑照常操控）"
                             : L"    投屏时保持手机屏幕点亮（点击可开启自动息屏）")
                    : (!m_cfg.iphoneMirrorAutoCrop
                           ? L"  ✓ 竖屏保留完整长手机页面（不自动裁剪） · 横屏适配横向显示"
                           : L"  ✓ 仅横屏时自动去黑边适配横向显示（竖屏完整保留长页面）");
            ctx->DrawTextW(txt1.c_str(), static_cast<UINT32>(txt1.size()), m_bodyFmt.get(),
                           D2D1::RectF(opt1Rc.left * s, opt1Rc.top * s, opt1Rc.right * s, opt1Rc.bottom * s),
                           fgB.get());
        }
        curY += 34.0f;

        // 选项行 2
        const D2D1_RECT_F opt2Rc{18.0f, curY, W - 18.0f, curY + 29.0f};
        m_zones.push_back({HitId::ToggleOpt2, opt2Rc});
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(opt2Rc.left * s, opt2Rc.top * s, opt2Rc.right * s, opt2Rc.bottom * s),
                              8.0f * s, 8.0f * s),
            m_hoverId == HitId::ToggleOpt2 ? hoverB.get() : cardB.get());
        if (m_bodyFmt) {
            const bool stayTop = isHarmony ? m_cfg.harmonyStayOnTop : m_cfg.androidStayOnTop;
            const std::wstring txt2 =
                isScrcpy
                    ? (stayTop ? L"  ✓ 投屏画面窗口置顶 & 上屏自动折叠为导航悬浮条"
                               : L"    投屏画面普通层级显示（不强制置顶）")
                    : (m_cfg.iphoneMirrorAutoFold ? L"  ✓ 画面上屏后自动收起为精简悬浮条（防挡画面）"
                                                  : L"    画面上屏后保持完整面板展开（不自动折叠）");
            ctx->DrawTextW(txt2.c_str(), static_cast<UINT32>(txt2.size()), m_bodyFmt.get(),
                           D2D1::RectF(opt2Rc.left * s, opt2Rc.top * s, opt2Rc.right * s, opt2Rc.bottom * s),
                           fgB.get());
        }
        curY += 36.0f;

        // 主启动 / 停止按钮
        const D2D1_RECT_F mainBtn{18.0f, curY, W - 18.0f, curY + 38.0f};
        m_zones.push_back({HitId::StartStopBtn, mainBtn});
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(
                D2D1::RectF(mainBtn.left * s, mainBtn.top * s, mainBtn.right * s, mainBtn.bottom * s),
                11.0f * s, 11.0f * s),
            running ? redB.get() : brandB);
        if (m_btnFmt) {
            const wchar_t* btnTxt =
                isHarmony ? (running ? L"■ 停止鸿蒙手机屏幕镜像" : L"▶ 立即启动鸿蒙 120Hz / 无线投屏")
                          : (isAndroid ? (running ? L"■ 停止安卓手机屏幕镜像" : L"▶ 立即启动安卓 120Hz 触控镜像")
                                       : (running ? L"■ 停止 iPhone 屏幕镜像服务" : L"▶ 启动无线 / USB 屏幕镜像服务"));
            ctx->DrawTextW(btnTxt, static_cast<UINT32>(wcslen(btnTxt)), m_btnFmt.get(),
                           D2D1::RectF(mainBtn.left * s, mainBtn.top * s, mainBtn.right * s, mainBtn.bottom * s),
                           whiteB.get());
        }
        curY += 45.0f;

        // 底部双功能辅助按钮（鸿蒙页左键直接为「📡 纯血鸿蒙 5 无线投屏接收」，右键为「⇄ 转无线 / ↻ 扫描」！）
        const float halfW = (W - 36.0f - 8.0f) * 0.5f;
        const D2D1_RECT_F leftAux{18.0f, curY, 18.0f + halfW, curY + 31.0f};
        const D2D1_RECT_F rightAux{18.0f + halfW + 8.0f, curY, W - 18.0f, curY + 31.0f};
        const HitId leftHit = isHarmony ? HitId::HarmonyWirelessDisplayBtn
                                        : (isAndroid ? HitId::AndroidUsbToWifiBtn : HitId::InstallUsbBtn);
        const HitId rightHit = isScrcpy ? HitId::AndroidRefreshDevicesBtn : HitId::FirewallBtn;
        m_zones.push_back({leftHit, leftAux});
        m_zones.push_back({rightHit, rightAux});

        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(
                D2D1::RectF(leftAux.left * s, leftAux.top * s, leftAux.right * s, leftAux.bottom * s),
                8.5f * s, 8.5f * s),
            m_hoverId == leftHit ? hoverB.get() : cardB.get());
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(
                D2D1::RectF(rightAux.left * s, rightAux.top * s, rightAux.right * s, rightAux.bottom * s),
                8.5f * s, 8.5f * s),
            m_hoverId == rightHit ? hoverB.get() : cardB.get());
        if (m_smallFmt) {
            const wchar_t* lTxt = isHarmony ? L"📡 纯血鸿蒙 5 无线投屏接收"
                                            : (isAndroid ? L"⇄ USB 一键转无线投屏" : L"配置 USB 有线镜像驱动");
            const wchar_t* rTxt = isHarmony ? L"↻ 扫描鸿蒙设备 (ADB/HDC)"
                                            : (isAndroid ? L"↻ 重新扫描安卓设备" : L"放行局域网防火墙");
            ctx->DrawTextW(lTxt, static_cast<UINT32>(wcslen(lTxt)), m_smallFmt.get(),
                           D2D1::RectF(leftAux.left * s, leftAux.top * s, leftAux.right * s, leftAux.bottom * s),
                           fgB.get());
            ctx->DrawTextW(rTxt, static_cast<UINT32>(wcslen(rTxt)), m_smallFmt.get(),
                           D2D1::RectF(rightAux.left * s, rightAux.top * s, rightAux.right * s, rightAux.bottom * s),
                           fgB.get());
        }
        curY += 38.0f;

        // 三步引导说明
        if (m_guideFmt) {
            const wchar_t* guide =
                isHarmony
                    ? L"① 鸿蒙 2/3/4：设置 → 关于手机连点版本号开开发者选项 → 打开「USB 调试」与「仅充电模式下允许 ADB 调试」\n"
                      L"② 插线允许授权后即可 120Hz 键鼠直控，也可输入无线 IP:端口享受同 Wi-Fi 无线投屏\n"
                      L"③ 纯血鸿蒙 5 / HarmonyOS NEXT：点左侧「📡 无线投屏接收」，手机下拉控制中心选「无线投屏」即刻上屏！"
                    : (isAndroid
                           ? L"① Android 11+ 免线无线调试：打开手机「开发者选项 → 无线调试」→ 点「使用配对码配对设备」，将配对 IP:端口与 6 位码填入上方点「无线配对」\n"
                             L"② 配对成功后，填入无线调试主页面的「IP 地址和端口」点「连接无线」即可 120Hz 触控直投\n"
                             L"③ 有线方式：开启「USB 调试」插线允许授权即可直投，并可点「USB 一键转无线投屏」拔线使用"
                           : L"① 确保 iPhone 与电脑连接同一 Wi-Fi（或插入 USB 数据线）\n"
                             L"② 下拉 iPhone 右上角「控制中心」→ 点击「屏幕镜像」\n"
                             L"③ 点击列表中的「MacDock AirPlay」，画面与声音即刻同步上屏");
            ctx->DrawTextW(guide, static_cast<UINT32>(wcslen(guide)), m_guideFmt.get(),
                           D2D1::RectF(20.0f * s, curY * s, (W - 20.0f) * s, (H - 10.0f) * s), dimB.get());
        }
    });
}

LRESULT CALLBACK IPhoneMirrorWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    IPhoneMirrorWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<IPhoneMirrorWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<IPhoneMirrorWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT IPhoneMirrorWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == kMsgIpResolved) {
        auto* ipPtr = reinterpret_cast<std::wstring*>(lParam);
        if (ipPtr) {
            m_cachedLocalIp = *ipPtr;
            delete ipPtr;
            if (IsEngineRunning() && m_runningPlatform == MirrorPlatform::IPhone) {
                const std::wstring srvName =
                    m_cfg.iphoneMirrorName.empty() ? L"MacDock AirPlay" : m_cfg.iphoneMirrorName;
                m_statusMsg = L"正在广播「" + srvName + L"」（IP: " + m_cachedLocalIp + L"）";
                if (m_visible) Redraw();
            }
        }
        return 0;
    }

    if (msg == kMsgAdbScanDone) {
        std::unique_ptr<AdbScanPayload> payload(reinterpret_cast<AdbScanPayload*>(lParam));
        if (payload) {
            m_adbDevices = std::move(payload->devices);
            // BUG-P1-32：严格按发起异步任务时的 originTab 落盘配置、更新状态与启动引擎，杜绝切页串写！
            const bool originIsHarmony = (payload->originTab == MirrorPlatform::Harmony);
            if (!payload->discoveredWirelessEndpoint.empty()) {
                if (originIsHarmony) m_cfg.harmonyWirelessAddr = payload->discoveredWirelessEndpoint;
                else m_cfg.androidWirelessAddr = payload->discoveredWirelessEndpoint;
                if (m_callbacks.onConfigChanged) m_callbacks.onConfigChanged(m_cfg, true);
            }
            std::wstring& stRef = originIsHarmony ? m_harmonyStatusMsg : m_androidStatusMsg;
            if (!payload->statusOverride.empty()) {
                stRef = payload->statusOverride;
            } else if (!IsEngineRunning() || m_runningPlatform != payload->originTab) {
                if (m_adbDevices.empty()) {
                    stRef = originIsHarmony
                                ? L"未检测到 USB 鸿蒙设备 · 纯血鸿蒙 5 可直接点下方「📡 无线投屏接收」"
                                : L"未检测到安卓手机 · 请插入 USB 数据线（开启 USB 调试）或输入无线 IP";
                } else {
                    stRef = m_adbDevices.front().DisplayLabel();
                }
            }
            if (payload->autoStart && ActivePlatform() == payload->originTab && IsScrcpyTab()) {
                // 传 allowWirelessFallback=false 彻底切断 offline 无线设备引发的自动重连死循环
                StartAndroidEngine(m_cfg, originIsHarmony, false);
            } else if (m_visible) {
                Redraw();
            }
        }
        return 0;
    }

    switch (msg) {
        case WM_TIMER:
            if (wParam == kTimerMirrorPoll && m_visible) {
                if (IsScrcpyTab() && !IsEngineRunning()) {
                    RefreshAndroidDevicesAsync(false);
                }
                if (m_runningPlatform == MirrorPlatform::IPhone && IsEngineRunning()) {
                    AdaptIPhoneVideoWindowOrientation();
                }
                const bool streaming = HasActiveVideoWindow();
                const bool wantAutoFold = IsHarmonyTab() ? m_cfg.harmonyStayOnTop
                                                         : (IsAndroidTab() ? m_cfg.androidStayOnTop
                                                                           : m_cfg.iphoneMirrorAutoFold);
                if (streaming && wantAutoFold && !m_folded && !m_userExpandedOverride) {
                    SetFoldedState(true, false);
                } else if (!streaming && m_folded && wantAutoFold) {
                    SetFoldedState(false, false);
                } else {
                    Redraw();
                }
            }
            return 0;

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                if (m_editingAndroidIp) {
                    m_editingAndroidIp = false;
                    m_editingAndroidField = 0;
                    m_editSelectAll = false;
                    Redraw();
                } else {
                    Hide();
                }
                return 0;
            }
            if (m_editingAndroidIp && m_editingAndroidField >= 1 && m_editingAndroidField <= 3) {
                std::wstring& fieldRef =
                    (m_editingAndroidField == 2)
                        ? m_androidPairAddr
                        : ((m_editingAndroidField == 3)
                               ? m_androidPairCode
                               : (IsHarmonyTab() ? m_cfg.harmonyWirelessAddr : m_cfg.androidWirelessAddr));
                const bool isConfigAddr = (m_editingAndroidField == 1);
                if (wParam == VK_TAB) {
                    m_editingAndroidField = (m_editingAndroidField % 3) + 1;
                    m_editSelectAll = false;
                    Redraw();
                    return 0;
                }
                if (wParam == 'A' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
                    m_editSelectAll = true;
                    return 0;
                }
                if (wParam == VK_BACK) {
                    if (m_editSelectAll) {
                        fieldRef.clear();
                        m_editSelectAll = false;
                    } else {
                        PopLastWideChar(fieldRef);
                    }
                    if (isConfigAddr && m_callbacks.onConfigChanged) m_callbacks.onConfigChanged(m_cfg, true);
                    Redraw();
                    return 0;
                }
                if (wParam == VK_RETURN) {
                    const int curField = m_editingAndroidField;
                    m_editingAndroidIp = false;
                    m_editingAndroidField = 0;
                    m_editSelectAll = false;
                    if (curField == 1) {
                        ConnectAndroidWirelessAsync(fieldRef);
                    } else {
                        PairAndroidWirelessAsync(m_androidPairAddr, m_androidPairCode);
                    }
                    return 0;
                }
                if (wParam == 'V' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
                    if (OpenClipboard(hwnd)) {
                        if (HANDLE hClip = GetClipboardData(CF_UNICODETEXT)) {
                            if (const auto* wtxt = static_cast<const wchar_t*>(GlobalLock(hClip))) {
                                std::wstring sanitized;
                                const size_t maxLen = (m_editingAndroidField == 3) ? 6 : 64;
                                for (const wchar_t* p = wtxt; *p && sanitized.size() < maxLen; ++p) {
                                    const wchar_t norm = android_mirror::NormalizeEndpointInputChar(*p);
                                    if (m_editingAndroidField == 3) {
                                        if (norm >= L'0' && norm <= L'9') sanitized.push_back(norm);
                                    } else if (android_mirror::IsAllowedWirelessEndpointChar(norm)) {
                                        sanitized.push_back(norm);
                                    }
                                }
                                GlobalUnlock(hClip);
                                fieldRef = std::move(sanitized);
                                m_editSelectAll = false;
                                if (isConfigAddr && m_callbacks.onConfigChanged) {
                                    m_callbacks.onConfigChanged(m_cfg, true);
                                }
                                Redraw();
                            }
                        }
                        CloseClipboard();
                    }
                    return 0;
                }
            }
            return 0;

        case WM_CHAR:
            if (m_editingAndroidIp && m_editingAndroidField >= 1 && m_editingAndroidField <= 3) {
                std::wstring& fieldRef =
                    (m_editingAndroidField == 2)
                        ? m_androidPairAddr
                        : ((m_editingAndroidField == 3)
                               ? m_androidPairCode
                               : (IsHarmonyTab() ? m_cfg.harmonyWirelessAddr : m_cfg.androidWirelessAddr));
                const bool isConfigAddr = (m_editingAndroidField == 1);
                const wchar_t rawCh = static_cast<wchar_t>(wParam);
                const wchar_t normCh = android_mirror::NormalizeEndpointInputChar(rawCh);
                const bool validCh = (m_editingAndroidField == 3)
                                         ? (normCh >= L'0' && normCh <= L'9')
                                         : android_mirror::IsAllowedWirelessEndpointChar(normCh);
                const size_t maxLen = (m_editingAndroidField == 3) ? 6 : 64;
                if (validCh) {
                    if (m_editSelectAll) {
                        fieldRef.clear();
                        m_editSelectAll = false;
                    }
                    if (fieldRef.size() < maxLen) {
                        fieldRef.push_back(normCh);
                        if (isConfigAddr && m_callbacks.onConfigChanged) m_callbacks.onConfigChanged(m_cfg, false);
                        Redraw();
                    }
                }
                return 0;
            }
            break;

        case WM_CAPTURECHANGED:
            m_dragging = false;
            return 0;

        case WM_MOUSEMOVE: {
            if (m_dragging) {
                POINT cur{};
                GetCursorPos(&cur);
                const int nx = m_dragStartWndRc.left + (cur.x - m_dragStartPt.x);
                const int ny = m_dragStartWndRc.top + (cur.y - m_dragStartPt.y);
                SetWindowPos(hwnd, HWND_TOPMOST, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
                return 0;
            }
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            const float lx = (static_cast<float>(GET_X_LPARAM(lParam)) - m_glass.ShadowPadPx()) / m_dpiScale;
            const float ly = (static_cast<float>(GET_Y_LPARAM(lParam)) - m_glass.ShadowPadPx()) / m_dpiScale;
            HitId hit = HitId::None;
            for (const auto& z : m_zones) {
                if (lx >= z.rc.left && lx <= z.rc.right && ly >= z.rc.top && ly <= z.rc.bottom) {
                    hit = z.id;
                    break;
                }
            }
            if (hit == HitId::AndroidIpInput) {
                SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
            } else {
                SetCursor(LoadCursorW(nullptr, hit != HitId::None ? IDC_HAND : IDC_ARROW));
            }
            if (hit != m_hoverId) {
                m_hoverId = hit;
                Redraw();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (m_hoverId != HitId::None) {
                m_hoverId = HitId::None;
                Redraw();
            }
            return 0;

        case WM_LBUTTONDOWN: {
            SetFocus(hwnd);
            const float lx = (static_cast<float>(GET_X_LPARAM(lParam)) - m_glass.ShadowPadPx()) / m_dpiScale;
            const float ly = (static_cast<float>(GET_Y_LPARAM(lParam)) - m_glass.ShadowPadPx()) / m_dpiScale;
            HitId hit = HitId::None;
            for (const auto& z : m_zones) {
                if (lx >= z.rc.left && lx <= z.rc.right && ly >= z.rc.top && ly <= z.rc.bottom) {
                    hit = z.id;
                    break;
                }
            }
            if (hit == HitId::AndroidIpInput) {
                m_editingAndroidIp = true;
                m_editingAndroidField = 1;
                m_editSelectAll = false;
                Redraw();
                return 0;
            }
            if (hit == HitId::AndroidPairAddrInput) {
                m_editingAndroidIp = true;
                m_editingAndroidField = 2;
                m_editSelectAll = false;
                Redraw();
                return 0;
            }
            if (hit == HitId::AndroidPairCodeInput) {
                m_editingAndroidIp = true;
                m_editingAndroidField = 3;
                m_editSelectAll = false;
                Redraw();
                return 0;
            }
            if (m_editingAndroidIp) {
                m_editingAndroidIp = false;
                m_editingAndroidField = 0;
                m_editSelectAll = false;
                if (m_callbacks.onConfigChanged) m_callbacks.onConfigChanged(m_cfg, true);
                Redraw();
            }
            if (hit == HitId::None && ly >= 0.0f && ly <= 44.0f) {
                m_dragging = true;
                GetCursorPos(&m_dragStartPt);
                GetWindowRect(hwnd, &m_dragStartWndRc);
                SetCapture(hwnd);
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (m_dragging) {
                m_dragging = false;
                ReleaseCapture();
                return 0;
            }
            const float lx = (static_cast<float>(GET_X_LPARAM(lParam)) - m_glass.ShadowPadPx()) / m_dpiScale;
            const float ly = (static_cast<float>(GET_Y_LPARAM(lParam)) - m_glass.ShadowPadPx()) / m_dpiScale;
            HitId hit = HitId::None;
            for (const auto& z : m_zones) {
                if (lx >= z.rc.left && lx <= z.rc.right && ly >= z.rc.top && ly <= z.rc.bottom) {
                    hit = z.id;
                    break;
                }
            }

            if (hit == HitId::CloseBtn) {
                Hide();
            } else if (hit == HitId::FoldToggleBtn) {
                SetFoldedState(!m_folded, true);
            } else if (hit == HitId::TabIPhone && ActivePlatform() != MirrorPlatform::IPhone) {
                m_cfg.phoneMirrorTab = L"iphone";
                m_editingAndroidIp = false;
                if (m_callbacks.onConfigChanged) m_callbacks.onConfigChanged(m_cfg, true);
                Redraw();
            } else if (hit == HitId::TabAndroid && ActivePlatform() != MirrorPlatform::Android) {
                m_cfg.phoneMirrorTab = L"android";
                m_editingAndroidIp = false;
                if (m_callbacks.onConfigChanged) m_callbacks.onConfigChanged(m_cfg, true);
                RefreshAndroidDevicesAsync(false);
                Redraw();
            } else if (hit == HitId::TabHarmony && ActivePlatform() != MirrorPlatform::Harmony) {
                m_cfg.phoneMirrorTab = L"harmony";
                m_editingAndroidIp = false;
                if (m_callbacks.onConfigChanged) m_callbacks.onConfigChanged(m_cfg, true);
                RefreshAndroidDevicesAsync(false);
                Redraw();
            } else if (hit == HitId::StartStopBtn) {
                if (IsEngineRunning() && (m_runningPlatform == ActivePlatform())) {
                    StopEngine();
                } else {
                    m_userExpandedOverride = false;
                    StartEngine(m_cfg);
                }
            } else if (hit == HitId::ModeQuality || hit == HitId::ModeBalanced || hit == HitId::ModePerf) {
                const wchar_t* nextMode =
                    (hit == HitId::ModeBalanced) ? L"balanced" : (hit == HitId::ModePerf ? L"performance" : L"quality");
                if (IsHarmonyTab()) m_cfg.harmonyMirrorMode = nextMode;
                else if (IsAndroidTab()) m_cfg.androidMirrorMode = nextMode;
                else m_cfg.iphoneMirrorMode = nextMode;
                if (m_callbacks.onConfigChanged) m_callbacks.onConfigChanged(m_cfg, true);
                m_userExpandedOverride = false;
                if (IsEngineRunning() && (m_runningPlatform == ActivePlatform())) StartEngine(m_cfg);
                else Redraw();
            } else if (hit == HitId::ToggleOpt1) {
                if (IsHarmonyTab()) {
                    m_cfg.harmonyTurnScreenOff = !m_cfg.harmonyTurnScreenOff;
                } else if (IsAndroidTab()) {
                    m_cfg.androidTurnScreenOff = !m_cfg.androidTurnScreenOff;
                } else {
                    m_cfg.iphoneMirrorAutoCrop = !m_cfg.iphoneMirrorAutoCrop;
                }
                if (m_callbacks.onConfigChanged) m_callbacks.onConfigChanged(m_cfg, true);
                if (IsEngineRunning() && (m_runningPlatform == ActivePlatform())) StartEngine(m_cfg);
                else Redraw();
            } else if (hit == HitId::ToggleOpt2) {
                bool newStayTop = false;
                bool isScrcpyToggle = false;
                if (IsHarmonyTab()) {
                    m_cfg.harmonyStayOnTop = !m_cfg.harmonyStayOnTop;
                    m_userExpandedOverride = !m_cfg.harmonyStayOnTop;
                    newStayTop = m_cfg.harmonyStayOnTop;
                    isScrcpyToggle = true;
                } else if (IsAndroidTab()) {
                    m_cfg.androidStayOnTop = !m_cfg.androidStayOnTop;
                    m_userExpandedOverride = !m_cfg.androidStayOnTop;
                    newStayTop = m_cfg.androidStayOnTop;
                    isScrcpyToggle = true;
                } else {
                    m_cfg.iphoneMirrorAutoFold = !m_cfg.iphoneMirrorAutoFold;
                    m_userExpandedOverride = !m_cfg.iphoneMirrorAutoFold;
                }
                if (m_callbacks.onConfigChanged) m_callbacks.onConfigChanged(m_cfg, true);
                if (isScrcpyToggle && IsEngineRunning() && (m_runningPlatform == ActivePlatform())) {
                    // BUG-P2-27：运行中切换 StayOnTop 立即对现有投屏窗口生效
                    ApplyVideoWindowStayOnTop(newStayTop);
                }
                Redraw();
            } else if (hit == HitId::AndroidConnectWifiBtn) {
                ConnectAndroidWirelessAsync(IsHarmonyTab() ? m_cfg.harmonyWirelessAddr : m_cfg.androidWirelessAddr);
            } else if (hit == HitId::AndroidPairBtn) {
                PairAndroidWirelessAsync(m_androidPairAddr, m_androidPairCode);
            } else if (hit == HitId::AndroidUsbToWifiBtn) {
                SwitchAndroidUsbToWirelessAsync();
            } else if (hit == HitId::HarmonyWirelessDisplayBtn) {
                LaunchWindowsWirelessDisplayReceiver();
                m_harmonyStatusMsg =
                    L"📡 已开启 Windows 无线投屏接收 · 请在鸿蒙手机下拉控制中心点「无线投屏」选择本电脑";
                Redraw();
            } else if (hit == HitId::AndroidRefreshDevicesBtn) {
                if (IsHarmonyTab()) m_harmonyStatusMsg = L"正在扫描 USB / 局域网鸿蒙设备 (ADB & HDC)…";
                else m_androidStatusMsg = L"正在扫描 USB 与局域网安卓设备…";
                Redraw();
                RefreshAndroidDevicesAsync(false);
            } else if (hit == HitId::AndroidNavBack) {
                SendAndroidKeyEventAsync(4);    // KEYCODE_BACK
            } else if (hit == HitId::AndroidNavHome) {
                SendAndroidKeyEventAsync(3);    // KEYCODE_HOME
            } else if (hit == HitId::AndroidNavRecents) {
                SendAndroidKeyEventAsync(187);  // KEYCODE_APP_SWITCH
            } else if (hit == HitId::AndroidNavPower) {
                SendAndroidKeyEventAsync(26);   // KEYCODE_POWER
            } else if (hit == HitId::InstallUsbBtn) {
                const std::wstring exe = LocateMirrorEngineExe();
                if (!exe.empty()) {
                    const std::wstring script = Str::ParentDirectory(exe) + L"\\install_apple_usb_support.cmd";
                    if (GetFileAttributesW(script.c_str()) != INVALID_FILE_ATTRIBUTES) {
                        const std::wstring cmdParams = L"/c \"\"" + script + L"\"\"";
                        ShellExecuteW(hwnd, L"runas", L"cmd.exe", cmdParams.c_str(),
                                      Str::ParentDirectory(exe).c_str(), SW_SHOWNORMAL);
                    }
                }
            } else if (hit == HitId::FirewallBtn) {
                const std::wstring exe = LocateMirrorEngineExe();
                if (exe.empty()) {
                    m_statusMsg = L"未找到镜像引擎程序，无法配置防火墙规则";
                } else if (ConfigureFirewallRuleElevated(hwnd, exe)) {
                    m_firewallConfigured = true;
                    m_statusMsg = L"✓ 已通过管理员权限放行 Windows 局域网镜像防火墙规则！";
                } else {
                    m_firewallConfigured = false;
                    m_statusMsg = L"未能配置防火墙放行规则（已取消 UAC 授权或系统拦截）";
                }
                Redraw();
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
