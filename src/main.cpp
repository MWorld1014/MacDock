#include "pch.h"

#include "app/App.h"
#include "app/Config.h"
#include "core/Log.h"
#include "core/StringUtil.h"
#include "shell/FullscreenDetector.h"
#include "shell/StartMenuShortcut.h"
#include "shell/SystemControl.h"
#include "shell/TaskbarController.h"
#include "shell/WatchdogGuard.h"
#include "shell/WindowTracker.h"
#include "stage/StageManager.h"

namespace {

struct MinidumpExcParam {
    DWORD threadId;
    EXCEPTION_POINTERS* exceptionPointers;
    BOOL clientPointers;
};

using MiniDumpWriteDumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, DWORD, const MinidumpExcParam*, const void*,
                                          const void*);

void PruneOldCrashDumps(const std::wstring& crashDir, size_t maxKeep) {
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW((crashDir + L"\\crash_*.dmp").c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    struct Entry {
        uint64_t mtime = 0;
        std::wstring path;
    };
    std::vector<Entry> files;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const uint64_t ft = (static_cast<uint64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
                            fd.ftLastWriteTime.dwLowDateTime;
        files.push_back({ft, crashDir + L"\\" + fd.cFileName});
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    if (files.size() <= maxKeep) return;
    std::sort(files.begin(), files.end(), [](const Entry& a, const Entry& b) { return a.mtime < b.mtime; });
    for (size_t i = 0; i + maxKeep < files.size(); ++i) {
        DeleteFileW(files[i].path.c_str());
    }
}

std::wstring WriteCrashMinidump(EXCEPTION_POINTERS* ep, const SYSTEMTIME& st) {
    const std::wstring crashDir = Str::LocalDataDir() + L"\\crashes";
    SHCreateDirectoryExW(nullptr, crashDir.c_str(), nullptr);

    HMODULE hDbgHelp = LoadLibraryW(L"dbghelp.dll");
    if (!hDbgHelp) return {};
    auto pMiniDumpWriteDump =
        reinterpret_cast<MiniDumpWriteDumpFn>(GetProcAddress(hDbgHelp, "MiniDumpWriteDump"));
    if (!pMiniDumpWriteDump) {
        FreeLibrary(hDbgHelp);
        return {};
    }

    wchar_t dmpPath[1024]{};
    _snwprintf_s(dmpPath, ARRAYSIZE(dmpPath), _TRUNCATE, L"%s\\crash_%04u%02u%02u_%02u%02u%02u.dmp",
                 crashDir.c_str(), st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    HANDLE hDmp = CreateFileW(dmpPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    std::wstring writtenPath;
    if (hDmp != INVALID_HANDLE_VALUE) {
        MinidumpExcParam mdei{GetCurrentThreadId(), ep, FALSE};
        // MiniDumpWithIndirectlyReferencedMemory (0x40) | MiniDumpWithThreadInfo (0x1000)
        constexpr DWORD kDumpType = 0x00000040u | 0x00001000u;
        if (pMiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), hDmp, kDumpType,
                               ep ? &mdei : nullptr, nullptr, nullptr)) {
            writtenPath = dmpPath;
        }
        CloseHandle(hDmp);
        if (writtenPath.empty()) {
            DeleteFileW(dmpPath);
        } else {
            PruneOldCrashDumps(crashDir, 5);
        }
    }
    FreeLibrary(hDbgHelp);
    return writtenPath;
}

void WriteCrashBreadcrumb(EXCEPTION_POINTERS* ep) {
    const std::wstring dir = Str::LocalDataDir() + L"\\logs";
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    const std::wstring path = dir + L"\\crash.log";

    SYSTEMTIME st{};
    GetLocalTime(&st);
    const std::wstring dmpPath = WriteCrashMinidump(ep, st);

    wchar_t tailSnapPath[1024]{};
    _snwprintf_s(tailSnapPath, ARRAYSIZE(tailSnapPath), _TRUNCATE,
                 L"%s\\crashes\\crash_%04u%02u%02u_%02u%02u%02u_tail.log",
                 Str::LocalDataDir().c_str(), st.wYear, st.wMonth, st.wDay,
                 st.wHour, st.wMinute, st.wSecond);
    const std::wstring tailWritten = WatchdogGuard::SnapshotRecentLogTail(dir + L"\\macdock.log", tailSnapPath, 200);

    HANDLE hFile = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return;

    LARGE_INTEGER fileSize{};
    if (GetFileSizeEx(hFile, &fileSize) && fileSize.QuadPart == 0) {
        static constexpr uint8_t kUtf8Bom[3] = {0xEF, 0xBB, 0xBF};
        DWORD bw = 0;
        WriteFile(hFile, kUtf8Bom, sizeof(kUtf8Bom), &bw, nullptr);
    }

    DWORD code = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0;
    void* addr = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionAddress : nullptr;

    HMODULE hMod = nullptr;
    wchar_t modPath[1024]{};
    uintptr_t rva = 0;
    if (addr && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCWSTR>(addr), &hMod) &&
        hMod) {
        GetModuleFileNameW(hMod, modPath, ARRAYSIZE(modPath));
        rva = reinterpret_cast<uintptr_t>(addr) - reinterpret_cast<uintptr_t>(hMod);
    }

    wchar_t wline[1024]{};
    _snwprintf_s(wline, ARRAYSIZE(wline), _TRUNCATE,
                 L"[%04u-%02u-%02u %02u:%02u:%02u.%03u] MacDock v%s CRASH code=0x%08lX tid=%lu "
                 L"addr=%p base=%p rva=0x%llX module=%s dmp=%s logTail=%s\r\n",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                 kMacDockVersionW, static_cast<unsigned long>(code), static_cast<unsigned long>(GetCurrentThreadId()),
                 addr, static_cast<void*>(hMod), static_cast<unsigned long long>(rva), modPath,
                 dmpPath.empty() ? L"none" : dmpPath.c_str(),
                 tailWritten.empty() ? L"none" : tailWritten.c_str());
    const std::string utf8 = Str::ToUtf8(wline);
    if (!utf8.empty()) {
        DWORD written = 0;
        WriteFile(hFile, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    }
    CloseHandle(hFile);
}

LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep) {
    // 优先执行紧急恢复，防止写 minidump / 加载 dbghelp 时二次异常导致任务栏或窗口无法恢复
    SystemControl::RestoreGammaRamp();
    StageManager::EmergencyRestoreWindows();
    TaskbarController::EmergencyRestoreTaskbar();
    WriteCrashBreadcrumb(ep);
    return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR cmdLine, int) {
    // 极轻量防砖守护子模式：零窗口、零 GPU、阻塞监听主进程句柄并在崩溃/强杀时无条件还原系统任务栏与工作区
    const WatchdogCommandArgs wdArgs = WatchdogGuard::ParseCommandLine(cmdLine);
    if (wdArgs.isWatchdogMode) {
        return WatchdogGuard::RunWatchdogMain(wdArgs);
    }

    const bool isUpgradeNotify = (cmdLine && wcsstr(cmdLine, L"--upgrade-notify") != nullptr);
    if (isUpgradeNotify) {
        SetEnvironmentVariableW(L"MACDOCK_UPGRADE_NOTIFY", L"1");
    }

    // 开始菜单「MacDock 偏好设置」快捷方式会以 --settings 启动本程序。
    const std::wstring_view cmdLineView =
        cmdLine ? std::wstring_view(cmdLine) : std::wstring_view{};
    const bool isOpenSettings = start_menu_shortcut::IsOpenSettingsCommandLine(cmdLineView);

    // 防止多开实例冲突（允许通过环境变量指定隔离测试实例，不干扰日常单实例保护）。
    wchar_t mutexName[128] = L"Local\\MacDockSingleInstanceMutex";
    wchar_t customMutex[64]{};
    if (GetEnvironmentVariableW(L"MACDOCK_INSTANCE_TAG", customMutex, ARRAYSIZE(customMutex)) > 0) {
        _snwprintf_s(mutexName, ARRAYSIZE(mutexName), _TRUNCATE, L"Local\\MacDockSingleInstanceMutex_%s",
                     customMutex);
    }

    HANDLE singleMutex = CreateMutexW(nullptr, TRUE, mutexName);
    DWORD mutexErr = GetLastError();
    if (singleMutex && mutexErr == ERROR_ALREADY_EXISTS && isUpgradeNotify) {
        // 跨权限热升级瞬间旧进程可能尚未释放互斥锁：最多退避重试 3 秒（30 × 100ms）
        for (int attempt = 0; attempt < 30; ++attempt) {
            CloseHandle(singleMutex);
            singleMutex = nullptr;
            Sleep(100);
            singleMutex = CreateMutexW(nullptr, TRUE, mutexName);
            mutexErr = GetLastError();
            if (!singleMutex || mutexErr != ERROR_ALREADY_EXISTS) {
                break;
            }
        }
    }
    if (singleMutex && mutexErr == ERROR_ALREADY_EXISTS) {
        CloseHandle(singleMutex);
        if (isOpenSettings) {
            // MacDock 已在运行：把「打开偏好设置」请求转给主实例，而不是静默退出。
            if (HWND mainHwnd = FindWindowW(L"MacDockRenderWindow", nullptr)) {
                PostMessageW(mainHwnd,
                             RegisterWindowMessageW(start_menu_shortcut::kOpenSettingsMessageName), 0, 0);
            }
        }
        return 0;
    }

    // 首次启动且由快捷方式带 --settings：启动完成后自动打开偏好设置。
    if (isOpenSettings) SetEnvironmentVariableW(start_menu_shortcut::kOpenSettingsEnvVar, L"1");

    SetUnhandledExceptionFilter(&CrashFilter);
    WatchdogGuard::StartForCurrentProcess();

    const HRESULT oleHr = OleInitialize(nullptr);
    bool winrtInited = false;

    int exitCode = 0;
    try {
        if (FAILED(oleHr)) {
            winrt::init_apartment(winrt::apartment_type::single_threaded);
            winrtInited = true;
        }
        App app;
        exitCode = app.Run(hInst);
    } catch (const winrt::hresult_error& e) {
        LOG(L"Fatal WinRT error 0x%08X: %s", static_cast<unsigned>(e.code().value), e.message().c_str());
        MessageBoxW(nullptr, e.message().c_str(), L"MacDock 启动失败", MB_ICONERROR | MB_OK);
        exitCode = 1;
    } catch (const std::exception& e) {
        const std::wstring msg = Str::FromUtf8(e.what() ? e.what() : "");
        LOG(L"Fatal exception: %s", msg.c_str());
        MessageBoxW(nullptr, msg.empty() ? L"Unknown exception" : msg.c_str(), L"MacDock 启动失败",
                    MB_ICONERROR | MB_OK);
        exitCode = 1;
    }

    WatchdogGuard::NotifyGracefulExit();
    SystemControl::RestoreGammaRamp();
    StageManager::EmergencyRestoreWindows();
    TaskbarController::EmergencyRestoreTaskbar();
    // 在退出 COM/WinRT 套间前显式释放主线程 thread_local COM 缓存，防止 CRT 析构阶段崩溃
    WindowTracker::ReleaseThreadComCache();
    FullscreenDetector::ReleaseThreadComCache();
    if (winrtInited) winrt::uninit_apartment();
    if (SUCCEEDED(oleHr)) OleUninitialize();
    if (singleMutex) CloseHandle(singleMutex);
    return exitCode;
}
