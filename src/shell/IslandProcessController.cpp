#include "pch.h"

#include "core/Log.h"
#include "core/StringUtil.h"
#include "shell/IslandProcessController.h"

namespace {

constexpr wchar_t kIslandWndClass[] = L"MacDockStandaloneIslandWindow";
constexpr wchar_t kIslandStopEvent[] = L"Local\\MacDockStandaloneIslandStopEvent";
constexpr UINT kIslandMsgReloadConfig = WM_APP + 107;

std::wstring ResolveIslandStopEventName() {
    wchar_t tag[64]{};
    if (GetEnvironmentVariableW(L"MACDOCK_INSTANCE_TAG", tag, ARRAYSIZE(tag)) > 0) {
        return std::wstring(kIslandStopEvent) + L"_" + tag;
    }
    return kIslandStopEvent;
}

}  // namespace

IslandProcessController::~IslandProcessController() {
    Stop();
    if (m_jobHandle) {
        CloseHandle(m_jobHandle);
        m_jobHandle = nullptr;
    }
}

std::wstring IslandProcessController::ResolveExecutablePath() {
    wchar_t modBuf[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, modBuf, ARRAYSIZE(modBuf));
    const std::wstring exeDir = Str::ParentDirectory(modBuf);
    const std::wstring candidate1 = exeDir + L"\\tools\\DynamicIsland\\MacDockIsland.exe";
    if (GetFileAttributesW(candidate1.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return candidate1;
    }
    const std::wstring candidate2 = exeDir + L"\\MacDockIsland.exe";
    if (GetFileAttributesW(candidate2.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return candidate2;
    }
    return candidate1;
}

bool IslandProcessController::IsRunning() const {
    if (HWND hWnd = FindWindowW(kIslandWndClass, nullptr); hWnd && IsWindow(hWnd)) {
        return true;
    }
    if (m_procHandle) {
        DWORD code = 0;
        if (GetExitCodeProcess(m_procHandle, &code) && code == STILL_ACTIVE) {
            return true;
        }
    }
    return false;
}

void IslandProcessController::NotifyConfigChanged() const {
    if (HWND hWnd = FindWindowW(kIslandWndClass, nullptr); hWnd && IsWindow(hWnd)) {
        PostMessageW(hWnd, kIslandMsgReloadConfig, 0, 0);
    }
}

void IslandProcessController::SyncState(bool enabled) {
    if (!enabled) {
        Stop();
        return;
    }
    if (IsRunning()) {
        NotifyConfigChanged();
        return;
    }

    if (m_procHandle) {
        CloseHandle(m_procHandle);
        m_procHandle = nullptr;
    }

    const std::wstring exePath = ResolveExecutablePath();
    if (GetFileAttributesW(exePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        LOG(L"IslandProcessController: MacDockIsland.exe not found at %s", exePath.c_str());
        return;
    }

    if (!m_jobHandle) {
        m_jobHandle = CreateJobObjectW(nullptr, nullptr);
        if (m_jobHandle) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(m_jobHandle, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        }
    }

    std::wstring cmdLine = L"\"" + exePath + L"\"";
    const std::wstring workDir = Str::ParentDirectory(exePath);
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exePath.c_str(), cmdLine.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                       workDir.empty() ? nullptr : workDir.c_str(), &si, &pi)) {
        if (m_jobHandle) {
            AssignProcessToJobObject(m_jobHandle, pi.hProcess);
        }
        CloseHandle(pi.hThread);
        m_procHandle = pi.hProcess;
        LOG(L"IslandProcessController: launched standalone MacDockIsland.exe (PID=%lu)",
            static_cast<unsigned long>(pi.dwProcessId));
    } else {
        LOG(L"IslandProcessController: CreateProcessW failed (%lu) for %s", GetLastError(), exePath.c_str());
    }
}

void IslandProcessController::Stop() {
    const std::wstring evName = ResolveIslandStopEventName();
    if (HANDLE hEv = OpenEventW(EVENT_MODIFY_STATE, FALSE, evName.c_str())) {
        SetEvent(hEv);
        CloseHandle(hEv);
    }
    HWND hWnd = FindWindowW(kIslandWndClass, nullptr);
    DWORD orphanPid = 0;
    if (hWnd) {
        GetWindowThreadProcessId(hWnd, &orphanPid);
        PostMessageW(hWnd, WM_CLOSE, 0, 0);
    }
    if (m_procHandle) {
        if (WaitForSingleObject(m_procHandle, 1200) == WAIT_TIMEOUT) {
            TerminateProcess(m_procHandle, 0);
            WaitForSingleObject(m_procHandle, 300);
        }
        CloseHandle(m_procHandle);
        m_procHandle = nullptr;
    } else if (orphanPid != 0 && orphanPid != GetCurrentProcessId()) {
        if (HANDLE hOrphan = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, orphanPid)) {
            if (WaitForSingleObject(hOrphan, 1200) == WAIT_TIMEOUT) {
                TerminateProcess(hOrphan, 0);
                WaitForSingleObject(hOrphan, 300);
            }
            CloseHandle(hOrphan);
        } else if (HANDLE hSync = OpenProcess(SYNCHRONIZE, FALSE, orphanPid)) {
            WaitForSingleObject(hSync, 1200);
            CloseHandle(hSync);
        }
    }
}
