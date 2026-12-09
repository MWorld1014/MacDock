#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <exdisp.h>
#include <shellapi.h>
#include <shlguid.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <servprov.h>
#include <objbase.h>
#include <oleauto.h>
#include <restartmanager.h>
#include <shldisp.h>
#include <taskschd.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "FlagshipInstallerUI.h"

#pragma comment(lib, "version.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "taskschd.lib")
#pragma comment(lib, "rstrtmgr.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "windowscodecs.lib")

namespace {

constexpr int kResAppIcon = 101;
constexpr int kResPayload = 201;
constexpr int kResIconPng = 202;
constexpr int kResGlassBg = 203;
constexpr wchar_t kVersion[] = L"4.0.2";
constexpr wchar_t kPublisher[] = L"爱运动的Cc";
constexpr wchar_t kUninstallKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\MacDock";
constexpr wchar_t kAppSettingsKey[] = L"Software\\MacDock";
constexpr wchar_t kLegacyInnoKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\MacDock_is1";
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kTaskName[] = L"MacDockAutoStart";

using PFN_MessageBoxTimeoutW = int(WINAPI*)(HWND, LPCWSTR, LPCWSTR, UINT, WORD, DWORD);

struct BstrGuard {
    BSTR p = nullptr;
    explicit BstrGuard(const wchar_t* s) : p(s ? SysAllocString(s) : nullptr) {}
    ~BstrGuard() {
        if (p) SysFreeString(p);
    }
};

void ShowAutoClosePrompt(const std::wstring& text, const std::wstring& title, DWORD timeoutMs = 4200) {
    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
    if (hUser32) {
        auto fn = reinterpret_cast<PFN_MessageBoxTimeoutW>(GetProcAddress(hUser32, "MessageBoxTimeoutW"));
        if (fn) {
            fn(nullptr, text.c_str(), title.c_str(),
               MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND | MB_TOPMOST, 0, timeoutMs);
            return;
        }
    }
    MessageBoxW(nullptr, text.c_str(), title.c_str(), MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
}

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &raw)) && raw) out = raw;
    CoTaskMemFree(raw);
    return out;
}

std::wstring QueryKnownFolderNoCreate(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &raw)) && raw) out = raw;
    CoTaskMemFree(raw);
    return out;
}

std::wstring TrimPathQuotes(std::wstring s) {
    while (!s.empty() && std::iswspace(s.front())) s.erase(s.begin());
    while (!s.empty() && std::iswspace(s.back())) s.pop_back();
    if (s.size() >= 2 && s.front() == L'"' && s.back() == L'"') {
        s = s.substr(1, s.size() - 2);
    }
    while (s.size() > 3 && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    return s;
}

std::wstring NormalizeDirPathForCompare(const std::wstring& dir) {
    std::wstring s = TrimPathQuotes(dir);
    if (s.empty()) return {};
    for (wchar_t& ch : s) {
        if (ch == L'/') ch = L'\\';
    }
    if (s.size() == 2 && s[1] == L':') {
        s.push_back(L'\\');
    }
    std::error_code ec;
    std::filesystem::path p(s);
    p = p.lexically_normal();
    std::wstring out = p.wstring();
    while (out.size() > 3 && out.back() == L'\\') {
        out.pop_back();
    }
    if (out.size() == 2 && out[1] == L':') {
        out.push_back(L'\\');
    }
    return out;
}

bool IsPathSameOrChildOf(const std::wstring& normPath, const std::wstring& normBase) {
    if (normPath.empty() || normBase.empty()) return false;
    if (_wcsicmp(normPath.c_str(), normBase.c_str()) == 0) return true;
    const size_t baseLen = normBase.size();
    if (normPath.size() > baseLen && _wcsnicmp(normPath.c_str(), normBase.c_str(), baseLen) == 0) {
        return normBase.back() == L'\\' || normPath[baseLen] == L'\\';
    }
    return false;
}

// 严禁安装进系统核心禁区（Windows / System32 / SysWOW64 及其任意子目录）
bool IsForbiddenSystemInstallDir(const std::wstring& dir) {
    const std::wstring norm = NormalizeDirPathForCompare(dir);
    if (norm.empty()) return true;

    wchar_t winDirBuf[MAX_PATH]{};
    if (GetWindowsDirectoryW(winDirBuf, ARRAYSIZE(winDirBuf)) > 0) {
        if (IsPathSameOrChildOf(norm, NormalizeDirPathForCompare(winDirBuf))) return true;
    }
    wchar_t sysDirBuf[MAX_PATH]{};
    if (GetSystemDirectoryW(sysDirBuf, ARRAYSIZE(sysDirBuf)) > 0) {
        if (IsPathSameOrChildOf(norm, NormalizeDirPathForCompare(sysDirBuf))) return true;
    }
    const std::wstring kfWin = NormalizeDirPathForCompare(QueryKnownFolderNoCreate(FOLDERID_Windows));
    const std::wstring kfSys = NormalizeDirPathForCompare(QueryKnownFolderNoCreate(FOLDERID_System));
    const std::wstring kfSys86 = NormalizeDirPathForCompare(QueryKnownFolderNoCreate(FOLDERID_SystemX86));
    if (IsPathSameOrChildOf(norm, kfWin) || IsPathSameOrChildOf(norm, kfSys) || IsPathSameOrChildOf(norm, kfSys86)) {
        return true;
    }
    return false;
}

// 校验安装目录必须为合法本地磁盘路径（X:\...），拒绝 UNC、相对路径、盘符相对路径与非法路径字符
bool IsValidLocalInstallPathFormat(const std::wstring& rawDir) {
    const std::wstring trimmed = TrimPathQuotes(rawDir);
    if (trimmed.size() < 2) return false;
    if ((trimmed[0] == L'\\' && trimmed[1] == L'\\') || (trimmed[0] == L'/' && trimmed[1] == L'/')) {
        return false;
    }
    const wchar_t drive = trimmed[0];
    const bool isAsciiDrive = (drive >= L'A' && drive <= L'Z') || (drive >= L'a' && drive <= L'z');
    if (!isAsciiDrive || trimmed[1] != L':') return false;
    if (trimmed.size() >= 3 && trimmed[2] != L'\\' && trimmed[2] != L'/') {
        return false;
    }
    for (size_t i = 2; i < trimmed.size(); ++i) {
        const wchar_t ch = trimmed[i];
        if (ch < 32 || ch == L':' || ch == L'<' || ch == L'>' || ch == L'"' || ch == L'|' || ch == L'?' ||
            ch == L'*') {
            return false;
        }
    }
    const std::wstring norm = NormalizeDirPathForCompare(trimmed);
    return norm.size() >= 3 && norm[1] == L':' && norm[2] == L'\\';
}

// 目录白名单防护（BUG-P0-16）：拦截盘符根目录及系统/用户核心目录，严防卸载或升级误删用户文件
bool IsUnsafeCleanRootDir(const std::wstring& dir) {
    const std::wstring norm = NormalizeDirPathForCompare(dir);
    if (norm.empty()) return true;

    // 1. 盘符根目录（如 C:\、D:\）或无有效盘符前缀的根路径
    if (norm.size() <= 3 && norm.size() >= 2 && norm[1] == L':') return true;
    if (norm == L"\\") return true;

    // 2. 系统目录（Windows / System32 / SysWOW64）本身及子目录均禁止清理
    if (IsForbiddenSystemInstallDir(norm)) return true;

    // 3. 拦截用户/程序/临时根目录本身（不拦截其下的专属 MacDock 子目录，如 LocalAppData\Programs\MacDock）
    std::vector<std::wstring> protectedRoots;
    auto addRoot = [&](const std::wstring& raw) {
        const std::wstring n = NormalizeDirPathForCompare(raw);
        if (!n.empty()) protectedRoots.push_back(n);
    };

    addRoot(QueryKnownFolderNoCreate(FOLDERID_Desktop));
    addRoot(QueryKnownFolderNoCreate(FOLDERID_Downloads));
    addRoot(QueryKnownFolderNoCreate(FOLDERID_Documents));
    addRoot(QueryKnownFolderNoCreate(FOLDERID_Profile));
    addRoot(QueryKnownFolderNoCreate(FOLDERID_ProgramFiles));
    addRoot(QueryKnownFolderNoCreate(FOLDERID_ProgramFilesX86));

    const std::wstring roaming = QueryKnownFolderNoCreate(FOLDERID_RoamingAppData);
    addRoot(roaming);
    if (!roaming.empty()) {
        addRoot(std::filesystem::path(roaming).parent_path().wstring());  // %USERPROFILE%\AppData
    }
    const std::wstring localApp = QueryKnownFolderNoCreate(FOLDERID_LocalAppData);
    addRoot(localApp);
    if (!localApp.empty()) {
        addRoot(localApp + L"\\Programs");
    }

    wchar_t tmpBuf[MAX_PATH]{};
    if (GetTempPathW(ARRAYSIZE(tmpBuf), tmpBuf) > 0) {
        addRoot(tmpBuf);
    }

    for (const auto& r : protectedRoots) {
        if (_wcsicmp(norm.c_str(), r.c_str()) == 0) return true;
    }
    return false;
}

bool HasMacDockInstallMarker(const std::wstring& dir) {
    if (dir.empty()) return false;
    const std::wstring norm = NormalizeDirPathForCompare(dir);
    if (norm.empty()) return false;
    const std::wstring sep = (norm.back() == L'\\') ? L"" : L"\\";
    return GetFileAttributesW((norm + sep + L"MacDock.exe").c_str()) != INVALID_FILE_ATTRIBUTES ||
           GetFileAttributesW((norm + sep + L"MacDock-Uninstall.exe").c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool IsDirectoryNonEmptyWithoutMacDock(const std::wstring& dir) {
    const std::wstring norm = NormalizeDirPathForCompare(dir);
    if (norm.empty()) return false;
    std::error_code ec;
    const std::filesystem::path p(norm);
    if (!std::filesystem::exists(p, ec) || !std::filesystem::is_directory(p, ec)) return false;
    if (HasMacDockInstallMarker(norm)) return false;
    auto it = std::filesystem::directory_iterator(p, ec);
    return !ec && it != std::filesystem::directory_iterator();
}

std::wstring EnsureSafeInstallSubdir(const std::wstring& dir) {
    std::wstring norm = NormalizeDirPathForCompare(dir);
    if (norm.empty() || IsForbiddenSystemInstallDir(norm)) return {};
    if (IsUnsafeCleanRootDir(norm) || IsDirectoryNonEmptyWithoutMacDock(norm)) {
        const std::wstring sep = (norm.back() == L'\\') ? L"" : L"\\";
        norm += sep + L"MacDock";
    }
    if (IsForbiddenSystemInstallDir(norm)) return {};
    return norm;
}

std::wstring ReadRegStr(HKEY root, const wchar_t* subKey, const wchar_t* valName) {
    HKEY k = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ, &k) != ERROR_SUCCESS) return {};
    wchar_t buf[1024]{};
    DWORD cb = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    std::wstring res;
    if (RegQueryValueExW(k, valName, nullptr, &type, reinterpret_cast<BYTE*>(buf), &cb) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        const size_t maxChars = ARRAYSIZE(buf) - 1;
        const size_t writtenChars = std::min<size_t>(cb / sizeof(wchar_t), maxChars);
        buf[writtenChars] = L'\0';
        buf[maxChars] = L'\0';
        res = buf;
    }
    RegCloseKey(k);
    return res;
}

void WriteRegString(HKEY root, const wchar_t* subKey, const wchar_t* name, const std::wstring& val) {
    HKEY k = nullptr;
    if (RegCreateKeyExW(root, subKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(k, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(val.c_str()),
                       static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(k);
    }
}

void WriteRegDword(HKEY root, const wchar_t* subKey, const wchar_t* name, DWORD val) {
    HKEY k = nullptr;
    if (RegCreateKeyExW(root, subKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(k, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
        RegCloseKey(k);
    }
}

std::wstring QueryExeFileVersion(const std::wstring& path) {
    DWORD dummy = 0;
    const DWORD sz = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (sz == 0) return {};
    std::vector<BYTE> data(sz);
    if (!GetFileVersionInfoW(path.c_str(), 0, sz, data.data())) return {};
    VS_FIXEDFILEINFO* ffi = nullptr;
    UINT len = 0;
    if (VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&ffi), &len) && ffi) {
        wchar_t ver[64]{};
        swprintf_s(ver, L"%u.%u.%u", HIWORD(ffi->dwFileVersionMS), LOWORD(ffi->dwFileVersionMS),
                   HIWORD(ffi->dwFileVersionLS));
        return ver;
    }
    return {};
}

std::wstring DetectExistingInstallDir() {
    std::wstring loc = TrimPathQuotes(ReadRegStr(HKEY_CURRENT_USER, kUninstallKey, L"InstallLocation"));
    if (!loc.empty()) return loc;
    loc = TrimPathQuotes(ReadRegStr(HKEY_LOCAL_MACHINE, kUninstallKey, L"InstallLocation"));
    if (!loc.empty()) return loc;
    loc = TrimPathQuotes(ReadRegStr(HKEY_CURRENT_USER, kLegacyInnoKey, L"InstallLocation"));
    if (!loc.empty()) return loc;
    // 卸载后再重装时，读取持久保留的历史安装目录，确保用户自定义盘符路径与关联配置 100% 延续！
    loc = TrimPathQuotes(ReadRegStr(HKEY_CURRENT_USER, kAppSettingsKey, L"LastInstallLocation"));
    if (!loc.empty()) return loc;
    return KnownFolder(FOLDERID_LocalAppData) + L"\\Programs\\MacDock";
}

std::wstring DetectInstalledVersion() {
    std::wstring v = ReadRegStr(HKEY_CURRENT_USER, kUninstallKey, L"DisplayVersion");
    if (!v.empty()) return v;
    v = ReadRegStr(HKEY_CURRENT_USER, kLegacyInnoKey, L"DisplayVersion");
    if (!v.empty()) return v;
    v = ReadRegStr(HKEY_LOCAL_MACHINE, kLegacyInnoKey, L"DisplayVersion");
    if (!v.empty()) return v;

    const std::wstring existingExe = DetectExistingInstallDir() + L"\\MacDock.exe";
    if (GetFileAttributesW(existingExe.c_str()) != INVALID_FILE_ATTRIBUTES) {
        v = QueryExeFileVersion(existingExe);
        return v.empty() ? L"旧版" : v;
    }
    const std::wstring progExe = KnownFolder(FOLDERID_ProgramFiles) + L"\\MacDock\\MacDock.exe";
    if (GetFileAttributesW(progExe.c_str()) != INVALID_FILE_ATTRIBUTES) {
        v = QueryExeFileVersion(progExe);
        return v.empty() ? L"旧版" : v;
    }
    return {};
}

// 使用微软官方安装包标准 Restart Manager 优雅释放目标目录中的文件占用（替代易触发杀软误报的 Toolhelp32 + TerminateProcess）
void ReleaseLockedFilesViaRestartManager(const std::vector<std::wstring>& filePaths) {
    std::vector<LPCWSTR> existing;
    for (const auto& p : filePaths) {
        if (!p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) {
            existing.push_back(p.c_str());
        }
    }
    if (existing.empty()) return;

    DWORD session = 0;
    wchar_t sessionKey[CCH_RM_SESSION_KEY + 1]{};
    if (RmStartSession(&session, 0, sessionKey) != ERROR_SUCCESS) return;

    if (RmRegisterResources(session, static_cast<UINT>(existing.size()), existing.data(), 0, nullptr, 0,
                            nullptr) == ERROR_SUCCESS) {
        DWORD reason = RmRebootReasonNone;
        UINT needed = 0;
        UINT count = 0;
        const DWORD rc = RmGetList(session, &needed, &count, nullptr, &reason);
        if ((rc == ERROR_MORE_DATA || rc == ERROR_SUCCESS) && needed > 0) {
            RmShutdown(session, RmForceShutdown, nullptr);
        }
    }
    RmEndSession(session);
}

void AppendUniquePath(std::vector<std::wstring>& list, const std::wstring& path) {
    if (path.empty()) return;
    for (const auto& existing : list) {
        if (_wcsicmp(existing.c_str(), path.c_str()) == 0) return;
    }
    list.push_back(path);
}

void WaitSingleInstanceMutexFree(DWORD maxWaitMs) {
    const ULONGLONG start = GetTickCount64();
    while (GetTickCount64() - start < maxWaitMs) {
        HANDLE hMtx = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\MacDockSingleInstanceMutex");
        if (!hMtx) {
            // BUG-P1-36：仅当明确不存在（ERROR_FILE_NOT_FOUND）才判定已释放；
            // 跨权限遇到 ERROR_ACCESS_DENIED 说明高权限旧实例仍持有锁，必须继续等待。
            if (GetLastError() == ERROR_FILE_NOT_FOUND) break;
            Sleep(80);
            continue;
        }
        CloseHandle(hMtx);
        Sleep(80);
    }
}

bool RemoveOrStageFileForOverwrite(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return true;
    if ((attrs & FILE_ATTRIBUTE_READONLY) != 0) {
        SetFileAttributesW(path.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
    }
    for (int i = 0; i < 6; ++i) {
        if (DeleteFileW(path.c_str())) return true;
        if (GetLastError() == ERROR_FILE_NOT_FOUND) return true;
        Sleep(70);
    }
    // Windows NTFS 原生无锁覆盖兜底：即使旧 EXE 句柄仍被杀软扫描器短时占用，
    // 原子重命名为 .old 即可立即释放原文件名供新版 100% 写入，并登记重启后自动清理 .old！
    const std::wstring oldPath =
        path + L".old." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
    if (MoveFileExW(path.c_str(), oldPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        MoveFileExW(oldPath.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        return true;
    }
    return false;
}

void StopRunningMacDock(const std::wstring& customInstallDir, DWORD parentPid,
                        std::vector<std::wstring>& outDiscoveredDirs) {
    std::vector<DWORD> pids;
    auto recordPid = [&](DWORD pid) {
        if (pid == 0 || pid == GetCurrentProcessId()) return;
        for (DWORD p : pids) {
            if (p == pid) return;
        }
        pids.push_back(pid);
    };

    if (parentPid != 0) recordPid(parentPid);

    // 1. 向正在运行的独立灵动岛发送优雅退出事件，并向所有 MacDock / 灵动岛窗口发送标准 WM_CLOSE
    if (HANDLE hStopEvt = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\MacDockStandaloneIslandStopEvent")) {
        SetEvent(hStopEvt);
        CloseHandle(hStopEvt);
    }

    const wchar_t* kWinClasses[] = {L"MacDockRenderWindow", L"MacDockStandaloneIslandWindow"};
    for (const wchar_t* cls : kWinClasses) {
        HWND cur = nullptr;
        while ((cur = FindWindowExW(nullptr, cur, cls, nullptr)) != nullptr) {
            DWORD pid = 0;
            GetWindowThreadProcessId(cur, &pid);
            recordPid(pid);
            if (pid != 0) {
                wchar_t evName[128]{};
                _snwprintf_s(evName, ARRAYSIZE(evName), _TRUNCATE, L"Local\\MacDockGracefulExit_%lu",
                             static_cast<unsigned long>(pid));
                if (HANDLE hGrace = OpenEventW(EVENT_MODIFY_STATE, FALSE, evName)) {
                    SetEvent(hGrace);
                    CloseHandle(hGrace);
                }
            }
            PostMessageW(cur, WM_CLOSE, 0, 0);
        }
    }

    // 2. 通过标准 Win32 OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION) 查询旧进程真实所在目录
    //    并真正等待内核进程句柄退出（彻底修复旧版只等窗口消失、进程尚未退完导致覆盖静默跳过的根因！）
    std::vector<HANDLE> procHandles;
    std::vector<std::wstring> discoveredExePaths;
    for (DWORD pid : pids) {
        HANDLE hProc = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!hProc) continue;
        wchar_t exeBuf[MAX_PATH * 2]{};
        DWORD exeLen = ARRAYSIZE(exeBuf);
        if (QueryFullProcessImageNameW(hProc, 0, exeBuf, &exeLen) && exeLen > 0) {
            const std::wstring exePath(exeBuf, exeLen);
            AppendUniquePath(discoveredExePaths, exePath);
            std::filesystem::path ep(exePath);
            std::wstring dir = ep.parent_path().wstring();
            // 若是 tools\DynamicIsland\MacDockIsland.exe，则追溯两级到 MacDock 根目录
            if (_wcsicmp(ep.filename().c_str(), L"MacDockIsland.exe") == 0) {
                dir = ep.parent_path().parent_path().parent_path().wstring();
            }
            AppendUniquePath(outDiscoveredDirs, dir);
        }
        procHandles.push_back(hProc);
    }

    if (!procHandles.empty()) {
        const DWORD waitCount = static_cast<DWORD>(std::min<size_t>(procHandles.size(), MAXIMUM_WAIT_OBJECTS));
        WaitForMultipleObjects(waitCount, procHandles.data(), TRUE, 4500);
        for (HANDLE h : procHandles) CloseHandle(h);
    }

    // 3. 通过 Windows Restart Manager 标准接口释放所有已知及实时探测目录中的文件占用（含独立灵动岛与镜像工具）
    std::vector<std::wstring> candidateDirs;
    AppendUniquePath(candidateDirs, DetectExistingInstallDir());
    AppendUniquePath(candidateDirs, KnownFolder(FOLDERID_LocalAppData) + L"\\Programs\\MacDock");
    AppendUniquePath(candidateDirs, customInstallDir);
    for (const auto& d : outDiscoveredDirs) AppendUniquePath(candidateDirs, d);

    std::vector<std::wstring> targets = discoveredExePaths;
    for (const auto& d : candidateDirs) {
        AppendUniquePath(targets, d + L"\\MacDock.exe");
        AppendUniquePath(targets, d + L"\\tools\\DynamicIsland\\MacDockIsland.exe");
        AppendUniquePath(targets, d + L"\\tools\\MirrorDock\\mirror_dock.exe");
        AppendUniquePath(targets, d + L"\\tools\\AndroidMirror\\scrcpy.exe");
        AppendUniquePath(targets, d + L"\\tools\\AndroidMirror\\adb.exe");
    }
    ReleaseLockedFilesViaRestartManager(targets);

    // 4. 等待单实例互斥锁彻底释放，确保新版本启动不会被旧实例残留锁拦截退出
    WaitSingleInstanceMutexFree(2500);
}

void CleanupLegacyInstallArtifacts(const std::wstring& dir) {
    if (dir.empty()) return;
    wchar_t selfPath[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, selfPath, ARRAYSIZE(selfPath));

    std::error_code ec;
    const std::filesystem::path dirPath(dir);
    if (!std::filesystem::exists(dirPath, ec)) return;

    const wchar_t* kLegacyPatterns[] = {
        L"MacDock-Setup-*.exe",
        L"MacDock-v*-portable.zip",
        L"MacDock-Setup-*.manifest",
        L"*.old",
    };
    for (const wchar_t* pat : kLegacyPatterns) {
        WIN32_FIND_DATAW fd{};
        HANDLE hFind = FindFirstFileW((dir + L"\\" + pat).c_str(), &fd);
        if (hFind == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            const std::wstring full = dir + L"\\" + fd.cFileName;
            if (_wcsicmp(full.c_str(), selfPath) == 0) continue;
            DeleteFileW(full.c_str());
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }
}

void CleanInstallDirectoryFiles(const std::wstring& dir, bool* outSelfMatchedOldUninst = nullptr) {
    const std::wstring normDir = NormalizeDirPathForCompare(dir);
    if (normDir.empty()) return;

    wchar_t selfPathRaw[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, selfPathRaw, ARRAYSIZE(selfPathRaw));
    const std::wstring selfPathNorm = NormalizeDirPathForCompare(selfPathRaw);

    const std::filesystem::path dirPath(normDir);
    std::error_code ec;
    if (!std::filesystem::exists(dirPath, ec)) return;

    // 必须在移除 MacDock.exe / MacDock-Uninstall.exe 之前判定目录安全属性与归属标记（BUG-P0-16）
    const bool unsafeRoot = IsUnsafeCleanRootDir(normDir);
    const bool hasMacDockMarker = HasMacDockInstallMarker(normDir);

    // 仅精确移除明确属于 MacDock 的核心程序与专属子目录，严禁无差别 remove_all(dir / "tools")
    RemoveOrStageFileForOverwrite((dirPath / L"MacDock.exe").wstring());
    RemoveOrStageFileForOverwrite((dirPath / L"tools" / L"DynamicIsland" / L"MacDockIsland.exe").wstring());
    std::filesystem::remove_all(dirPath / L"tools" / L"DynamicIsland", ec);
    ec.clear();
    std::filesystem::remove_all(dirPath / L"tools" / L"MirrorDock", ec);
    ec.clear();
    std::filesystem::remove_all(dirPath / L"tools" / L"AndroidMirror", ec);
    ec.clear();
    std::filesystem::remove(dirPath / L"tools", ec);  // 仅当 tools 目录完全为空时才删除
    ec.clear();

    const std::wstring oldUninst = (dirPath / L"MacDock-Uninstall.exe").wstring();
    const std::wstring oldUninstNorm = NormalizeDirPathForCompare(oldUninst);
    if (_wcsicmp(selfPathNorm.c_str(), oldUninstNorm.c_str()) != 0) {
        RemoveOrStageFileForOverwrite(oldUninst);
    } else if (outSelfMatchedOldUninst) {
        *outSelfMatchedOldUninst = true;
    }

    // 若为盘符根/桌面/下载/文档/用户目录/Program Files/Windows/AppData/Temp 等危险目录，
    // 严禁执行 remove_all("wallpapers"/"changelogs") 与 remove("README.md") 或删目录！
    if (unsafeRoot) return;

    // 仅在安全专属目录且检测到 MacDock 归属标记时，才清理自带资源与历史安装包残留
    if (hasMacDockMarker) {
        std::filesystem::remove(dirPath / L"README.md", ec);
        ec.clear();
        std::filesystem::remove(dirPath / L"CHANGELOG.md", ec);
        ec.clear();
        std::filesystem::remove(dirPath / L"LICENSE", ec);
        ec.clear();
        std::filesystem::remove(dirPath / L"THIRD_PARTY_NOTICES.md", ec);
        ec.clear();
        std::filesystem::remove_all(dirPath / L"wallpapers", ec);
        ec.clear();
        std::filesystem::remove_all(dirPath / L"changelogs", ec);
        ec.clear();
        CleanupLegacyInstallArtifacts(normDir);
    }

    std::filesystem::remove(dirPath, ec);  // 仅当目录完全为空时才移除空目录，绝不误删用户其他文件！
}

void AutoUninstallPreviousVersions(const std::wstring& customTargetDir = {}, DWORD parentPid = 0,
                                   bool* outSelfMatchedOldUninst = nullptr) {
    std::vector<std::wstring> discoveredDirs;
    StopRunningMacDock(customTargetDir, parentPid, discoveredDirs);

    const HKEY roots[2] = {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE};
    for (HKEY r : roots) {
        const std::wstring innoLoc = TrimPathQuotes(ReadRegStr(r, kLegacyInnoKey, L"InstallLocation"));
        if (!innoLoc.empty()) {
            const std::wstring unins = innoLoc + L"\\unins000.exe";
            if (GetFileAttributesW(unins.c_str()) != INVALID_FILE_ATTRIBUTES) {
                SHELLEXECUTEINFOW sei{};
                sei.cbSize = sizeof(sei);
                sei.fMask = SEE_MASK_NOCLOSEPROCESS;
                sei.lpFile = unins.c_str();
                sei.lpParameters = L"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART";
                sei.nShow = SW_HIDE;
                if (ShellExecuteExW(&sei) && sei.hProcess) {
                    WaitForSingleObject(sei.hProcess, 8000);
                    CloseHandle(sei.hProcess);
                }
            }
        }
        RegDeleteTreeW(r, kLegacyInnoKey);
    }

    std::vector<std::wstring> dirsToClean;
    AppendUniquePath(dirsToClean, DetectExistingInstallDir());
    AppendUniquePath(dirsToClean, KnownFolder(FOLDERID_LocalAppData) + L"\\Programs\\MacDock");
    AppendUniquePath(dirsToClean, customTargetDir);
    for (const auto& d : discoveredDirs) AppendUniquePath(dirsToClean, d);
    for (const auto& d : dirsToClean) {
        CleanInstallDirectoryFiles(d, outSelfMatchedOldUninst);
    }

    DeleteFileW((KnownFolder(FOLDERID_Desktop) + L"\\MacDock.lnk").c_str());
    DeleteFileW((KnownFolder(FOLDERID_Programs) + L"\\MacDock.lnk").c_str());
    DeleteFileW((KnownFolder(FOLDERID_Programs) + L"\\MacDock 偏好设置.lnk").c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallKey);
}

bool ConfigureScheduledAutoStart(const std::wstring& rawExePath, bool enable) {
    // 路径规范化（BUG-24）：消除 D:\\MacDock\MacDock.exe 双反斜杠
    const std::wstring exePath =
        rawExePath.empty() ? std::wstring{} : std::filesystem::path(rawExePath).lexically_normal().wstring();
    // 先清理旧版 HKCU\...\Run 注册表项，避免重复双启
    HKEY kRun = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &kRun, nullptr) ==
        ERROR_SUCCESS) {
        RegDeleteValueW(kRun, L"MacDock");
        RegCloseKey(kRun);
    }

    ITaskService* svc = nullptr;
    if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_ITaskService,
                                reinterpret_cast<void**>(&svc))) ||
        !svc) {
        if (enable &&
            RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &kRun,
                            nullptr) == ERROR_SUCCESS) {
            const std::wstring cmd = L"\"" + exePath + L"\"";
            RegSetValueExW(kRun, L"MacDock", 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                           static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
            RegCloseKey(kRun);
        }
        return false;
    }

    VARIANT empty{};
    VariantInit(&empty);
    bool ok = false;
    if (SUCCEEDED(svc->Connect(empty, empty, empty, empty))) {
        ITaskFolder* root = nullptr;
        BstrGuard rootPath(L"\\");
        if (SUCCEEDED(svc->GetFolder(rootPath.p, &root)) && root) {
            BstrGuard taskName(kTaskName);
            root->DeleteTask(taskName.p, 0);

            if (enable && !exePath.empty()) {
                ITaskDefinition* task = nullptr;
                if (SUCCEEDED(svc->NewTask(0, &task)) && task) {
                    IRegistrationInfo* regInfo = nullptr;
                    if (SUCCEEDED(task->get_RegistrationInfo(&regInfo)) && regInfo) {
                        BstrGuard author(kPublisher);
                        BstrGuard desc(L"MacDock 桌面组件，登录时启动");
                        regInfo->put_Author(author.p);
                        regInfo->put_Description(desc.p);
                        regInfo->Release();
                    }

                    ITaskSettings* settings = nullptr;
                    if (SUCCEEDED(task->get_Settings(&settings)) && settings) {
                        settings->put_StartWhenAvailable(VARIANT_TRUE);
                        settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE);
                        settings->put_StopIfGoingOnBatteries(VARIANT_FALSE);
                        settings->put_AllowDemandStart(VARIANT_TRUE);
                        settings->put_MultipleInstances(TASK_INSTANCES_IGNORE_NEW);
                        settings->put_Priority(4);
                        BstrGuard zeroLimit(L"PT0S");
                        settings->put_ExecutionTimeLimit(zeroLimit.p);
                        settings->Release();
                    }

                    ITriggerCollection* triggers = nullptr;
                    if (SUCCEEDED(task->get_Triggers(&triggers)) && triggers) {
                        ITrigger* trig = nullptr;
                        if (SUCCEEDED(triggers->Create(TASK_TRIGGER_LOGON, &trig)) && trig) {
                            ILogonTrigger* logon = nullptr;
                            if (SUCCEEDED(trig->QueryInterface(IID_ILogonTrigger,
                                                               reinterpret_cast<void**>(&logon))) &&
                                logon) {
                                BstrGuard zeroDelay(L"PT0S");
                                logon->put_Delay(zeroDelay.p);
                                wchar_t userBuf[256]{};
                                DWORD uLen = ARRAYSIZE(userBuf);
                                if (GetUserNameW(userBuf, &uLen) && uLen > 1) {
                                    BstrGuard userId(userBuf);
                                    logon->put_UserId(userId.p);
                                }
                                logon->Release();
                            }
                            trig->Release();
                        }
                        triggers->Release();
                    }

                    IActionCollection* actions = nullptr;
                    if (SUCCEEDED(task->get_Actions(&actions)) && actions) {
                        IAction* act = nullptr;
                        if (SUCCEEDED(actions->Create(TASK_ACTION_EXEC, &act)) && act) {
                            IExecAction* exec = nullptr;
                            if (SUCCEEDED(act->QueryInterface(IID_IExecAction,
                                                              reinterpret_cast<void**>(&exec))) &&
                                exec) {
                                BstrGuard pathB(exePath.c_str());
                                const std::wstring workDir =
                                    std::filesystem::path(exePath).parent_path().wstring();
                                BstrGuard dirB(workDir.c_str());
                                exec->put_Path(pathB.p);
                                exec->put_WorkingDirectory(dirB.p);
                                exec->Release();
                            }
                            act->Release();
                        }
                        actions->Release();
                    }

                    auto registerWithLevel = [&](TASK_RUNLEVEL_TYPE rl) -> bool {
                        IPrincipal* principal = nullptr;
                        if (SUCCEEDED(task->get_Principal(&principal)) && principal) {
                            principal->put_LogonType(TASK_LOGON_INTERACTIVE_TOKEN);
                            principal->put_RunLevel(rl);
                            principal->Release();
                        }
                        IRegisteredTask* regTask = nullptr;
                        const HRESULT hr = root->RegisterTaskDefinition(
                            taskName.p, task, TASK_CREATE_OR_UPDATE, empty, empty,
                            TASK_LOGON_INTERACTIVE_TOKEN, empty, &regTask);
                        if (regTask) regTask->Release();
                        return SUCCEEDED(hr);
                    };

                    // 默认以用户级桌面同权 (TASK_RUNLEVEL_LUA) 注册零延迟登录任务：
                    // 免 UAC 弹窗且保持与 explorer.exe 同完整性级别，使 OLE IDropTarget 弹簧拖拽固定 100% 畅通！
                    ok = registerWithLevel(TASK_RUNLEVEL_LUA);
                    if (!ok) ok = registerWithLevel(TASK_RUNLEVEL_HIGHEST);
                    task->Release();
                }

                if (!ok &&
                    RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr,
                                    &kRun, nullptr) == ERROR_SUCCESS) {
                    const std::wstring cmd = L"\"" + exePath + L"\"";
                    RegSetValueExW(kRun, L"MacDock", 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                                   static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
                    RegCloseKey(kRun);
                }
            } else {
                ok = true;
            }
            root->Release();
        }
    }
    svc->Release();
    return ok;
}

bool CreateShortcut(const std::wstring& lnkPath, const std::wstring& targetExe, const std::wstring& desc) {
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW,
                                reinterpret_cast<void**>(&link))) ||
        !link) {
        return false;
    }
    link->SetPath(targetExe.c_str());
    const std::wstring dir = std::filesystem::path(targetExe).parent_path().wstring();
    link->SetWorkingDirectory(dir.c_str());
    link->SetDescription(desc.c_str());
    link->SetIconLocation(targetExe.c_str(), 0);

    IPersistFile* pf = nullptr;
    bool ok = false;
    if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&pf))) && pf) {
        ok = SUCCEEDED(pf->Save(lnkPath.c_str(), TRUE));
        pf->Release();
    }
    link->Release();
    return ok;
}

bool RunProcessHiddenWait(std::wstring cmdLine, DWORD timeoutMs) {
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmdLine.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                        &si, &pi)) {
        return false;
    }
    WaitForSingleObject(pi.hProcess, timeoutMs);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return exitCode == 0;
}

bool IsStagedFileReadableAndMinSize(const std::wstring& path, ULONGLONG minBytes) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return false;
    const ULONGLONG curSize =
        (static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) | static_cast<ULONGLONG>(fad.nFileSizeLow);
    if (curSize < minBytes) return false;
    HANDLE hProbe = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hProbe == INVALID_HANDLE_VALUE) return false;
    CloseHandle(hProbe);
    return true;
}

bool WaitForStagedTreeReady(const std::wstring& stagingDir, DWORD timeoutMs = 25000) {
    const std::wstring mainExe = stagingDir + L"\\MacDock.exe";
    const std::wstring islandExe = stagingDir + L"\\tools\\DynamicIsland\\MacDockIsland.exe";

    const ULONGLONG start = GetTickCount64();
    size_t lastFileCount = 0;
    ULONGLONG lastTotalBytes = 0;
    ULONGLONG stableSince = 0;

    while (GetTickCount64() - start < timeoutMs) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        const bool coreReady = IsStagedFileReadableAndMinSize(mainExe, 512 * 1024) &&
                               IsStagedFileReadableAndMinSize(islandExe, 64 * 1024);

        size_t fileCount = 0;
        ULONGLONG totalBytes = 0;
        std::error_code iterEc;
        const std::filesystem::recursive_directory_iterator end;
        for (auto it = std::filesystem::recursive_directory_iterator(stagingDir, iterEc);
             !iterEc && it != end; it.increment(iterEc)) {
            std::error_code opEc;
            if (it->is_regular_file(opEc) && !opEc) {
                ++fileCount;
                const auto sz = it->file_size(opEc);
                if (!opEc) totalBytes += static_cast<ULONGLONG>(sz);
            }
        }

        const ULONGLONG now = GetTickCount64();
        if (coreReady && !iterEc && fileCount > 0 && totalBytes > 0) {
            if (fileCount == lastFileCount && totalBytes == lastTotalBytes) {
                if (stableSince == 0) {
                    stableSince = now;
                } else if (now - stableSince >= 800) {
                    return true;
                }
            } else {
                lastFileCount = fileCount;
                lastTotalBytes = totalBytes;
                stableSince = now;
            }
        } else {
            lastFileCount = fileCount;
            lastTotalBytes = totalBytes;
            stableSince = 0;
        }
        Sleep(200);
    }
    return false;
}

bool ExtractZipViaShellCom(const std::wstring& zipPath, const std::wstring& destDir) {
    IShellDispatch* shell = nullptr;
    if (FAILED(CoCreateInstance(CLSID_Shell, nullptr, CLSCTX_INPROC_SERVER, IID_IShellDispatch,
                                reinterpret_cast<void**>(&shell))) ||
        !shell) {
        return false;
    }

    bool copyStarted = false;
    VARIANT vZip{}, vDest{}, vOpts{};
    VariantInit(&vZip);
    VariantInit(&vDest);
    VariantInit(&vOpts);
    vZip.vt = VT_BSTR;
    vZip.bstrVal = SysAllocString(zipPath.c_str());
    vDest.vt = VT_BSTR;
    vDest.bstrVal = SysAllocString(destDir.c_str());
    // 4=NoProgressBox, 16=YesToAll, 512=NoConfirmMkDir, 1024=NoErrorUI
    vOpts.vt = VT_I4;
    vOpts.lVal = 4 | 16 | 512 | 1024;

    Folder* zipFolder = nullptr;
    Folder* dstFolder = nullptr;
    if (SUCCEEDED(shell->NameSpace(vZip, &zipFolder)) && zipFolder &&
        SUCCEEDED(shell->NameSpace(vDest, &dstFolder)) && dstFolder) {
        FolderItems* items = nullptr;
        if (SUCCEEDED(zipFolder->Items(&items)) && items) {
            VARIANT vItems{};
            VariantInit(&vItems);
            vItems.vt = VT_DISPATCH;
            vItems.pdispVal = items;
            copyStarted = SUCCEEDED(dstFolder->CopyHere(vItems, vOpts));
            items->Release();
        }
    }
    if (dstFolder) dstFolder->Release();
    if (zipFolder) zipFolder->Release();
    VariantClear(&vZip);
    VariantClear(&vDest);
    shell->Release();

    if (!copyStarted) return false;
    // BUG-P1-36：Shell CopyHere 为异步执行，必须轮询等待全部核心组件落盘且暂存树总文件数与字节数稳定 800ms
    return WaitForStagedTreeReady(destDir, 25000);
}

bool IsCriticalRuntimeFile(const std::filesystem::path& p) {
    const std::wstring ext = p.extension().wstring();
    return _wcsicmp(ext.c_str(), L".exe") == 0 ||
           _wcsicmp(ext.c_str(), L".dll") == 0 ||
           _wcsicmp(ext.c_str(), L".jar") == 0;
}

bool MoveStagingTreeToInstallDir(const std::filesystem::path& stagingDir, const std::filesystem::path& installDir,
                                 std::wstring& outError,
                                 const flagship_ui::ProgressCallback& onProgress = {}) {
    // 预统计待部署文件总数，用于精确推进安装进度条（64% -> 84%）
    size_t totalFiles = 0;
    {
        std::error_code cntEc;
        const std::filesystem::recursive_directory_iterator end;
        for (auto it = std::filesystem::recursive_directory_iterator(stagingDir, cntEc);
             !cntEc && it != end; it.increment(cntEc)) {
            std::error_code opEc;
            if (it->is_regular_file(opEc) && !opEc) ++totalFiles;
        }
    }
    size_t movedFiles = 0;

    // BUG-P1-36：迭代器错误码 iterEc 与循环体文件操作 opEc 彻底隔离，防止误中断遍历
    std::error_code iterEc;
    const std::filesystem::recursive_directory_iterator end;
    for (auto it = std::filesystem::recursive_directory_iterator(stagingDir, iterEc);
         !iterEc && it != end; it.increment(iterEc)) {
        std::error_code opEc;
        const auto& entry = *it;
        const auto rel = std::filesystem::relative(entry.path(), stagingDir, opEc);
        if (opEc || rel.empty()) continue;
        const auto dst = installDir / rel;
        if (entry.is_directory(opEc)) {
            if (!opEc) std::filesystem::create_directories(dst, opEc);
            continue;
        }
        std::filesystem::create_directories(dst.parent_path(), opEc);
        const std::wstring dstStr = dst.wstring();
        const std::wstring srcStr = entry.path().wstring();
        const bool isCritical = IsCriticalRuntimeFile(entry.path());

        if (!RemoveOrStageFileForOverwrite(dstStr)) {
            if (isCritical) {
                outError = L"目标核心文件被系统或其他程序锁定无法替换：" + dstStr;
                return false;
            }
            continue;
        }
        if (!MoveFileExW(srcStr.c_str(), dstStr.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            if (!CopyFileW(srcStr.c_str(), dstStr.c_str(), FALSE)) {
                const DWORD err = GetLastError();
                if (isCritical) {
                    outError = L"写入核心运行时文件失败（错误码 " + std::to_wstring(err) + L"）：" + dstStr;
                    return false;
                }
            }
        }
        ++movedFiles;
        if (onProgress && totalFiles > 0) {
            const int pct = 64 + static_cast<int>((movedFiles * 20) / totalFiles);
            if (movedFiles == 1 || movedFiles == totalFiles || (movedFiles % 4) == 0) {
                onProgress(std::min(84, pct), L"正在部署组件：" + rel.filename().wstring());
            }
        }
    }
    if (iterEc) {
        outError = L"遍历暂存安装文件失败";
        return false;
    }
    return true;
}

bool ExtractPayloadArchive(HINSTANCE hInst, const std::wstring& installDir, std::wstring& outError,
                           const flagship_ui::ProgressCallback& onProgress = {}) {
    auto report = [&](int pct, const std::wstring& stage) {
        if (onProgress) onProgress(pct, stage);
    };
    report(28, L"正在读取安装包加密资源与校验完整性…");
    HRSRC res = FindResourceW(hInst, MAKEINTRESOURCEW(kResPayload), RT_RCDATA);
    if (!res) {
        outError = L"安装包内部资源缺失";
        return false;
    }
    HGLOBAL loaded = LoadResource(hInst, res);
    if (!loaded) {
        outError = L"无法载入安装包资源";
        return false;
    }
    const void* data = LockResource(loaded);
    const DWORD size = SizeofResource(hInst, res);
    if (!data || size == 0) {
        outError = L"安装包内置数据为空";
        return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(installDir), ec);

    wchar_t tmpDir[MAX_PATH]{};
    GetTempPathW(ARRAYSIZE(tmpDir), tmpDir);
    const DWORD selfPid = GetCurrentProcessId();
    const std::wstring tmpZip =
        std::wstring(tmpDir) + L"macdock_payload_" + std::to_wstring(selfPid) + L".zip";

    report(34, L"正在写入临时安装归档…");
    {
        std::ofstream ofs(std::filesystem::path(tmpZip), std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            outError = L"无法写入临时解压包";
            return false;
        }
        ofs.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        if (!ofs.good()) {
            ofs.close();
            DeleteFileW(tmpZip.c_str());
            outError = L"写入临时解压包失败，请检查磁盘空间";
            return false;
        }
    }

    // 1. 先解压到同盘干净暂存子目录，彻底避免目标目录残余旧 EXE 导致假成功！
    const std::wstring stagingDir = installDir + L"\\_staging_" + std::to_wstring(selfPid);
    std::filesystem::remove_all(std::filesystem::path(stagingDir), ec);
    std::filesystem::create_directories(std::filesystem::path(stagingDir), ec);

    report(44, L"正在释放核心渲染引擎、4K 壁纸与双生态镜像组件…");
    wchar_t sysDir[MAX_PATH]{};
    GetSystemDirectoryW(sysDir, ARRAYSIZE(sysDir));
    const std::wstring tarExe = std::wstring(sysDir) + L"\\tar.exe";

    bool extractedOk = false;
    if (GetFileAttributesW(tarExe.c_str()) != INVALID_FILE_ATTRIBUTES) {
        const std::wstring cmd =
            L"\"" + tarExe + L"\" -xf \"" + tmpZip + L"\" -C \"" + stagingDir + L"\"";
        extractedOk = RunProcessHiddenWait(cmd, 45000);
    }
    if (!extractedOk || GetFileAttributesW((stagingDir + L"\\MacDock.exe").c_str()) == INVALID_FILE_ATTRIBUTES) {
        report(54, L"正在使用系统组件解压安装归档…");
        extractedOk = ExtractZipViaShellCom(tmpZip, stagingDir);
    }

    DeleteFileW(tmpZip.c_str());

    const std::wstring stagedExe = stagingDir + L"\\MacDock.exe";
    if (!extractedOk || GetFileAttributesW(stagedExe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::filesystem::remove_all(std::filesystem::path(stagingDir), ec);
        outError = L"解压安装包到暂存目录失败，请确认磁盘空间充足或无安全软件拦截";
        return false;
    }

    // 2. 将暂存目录全部文件原子覆盖部署至正式安装目录（带 .old 无锁替换兜底）
    report(64, L"正在原子部署程序文件至目标安装目录…");
    const bool movedOk = MoveStagingTreeToInstallDir(stagingDir, installDir, outError, onProgress);
    std::filesystem::remove_all(std::filesystem::path(stagingDir), ec);
    if (!movedOk) {
        return false;
    }

    // 3. 终极硬核验收：必须读取最终落盘的 MacDock.exe 真实 FileVersion 且与本次 kVersion 100% 一致！
    report(86, L"正在执行安装文件版本号与完整性强校验…");
    const std::wstring finalExe = installDir + L"\\MacDock.exe";
    if (GetFileAttributesW(finalExe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        outError = L"目标目录缺少 MacDock.exe";
        return false;
    }
    const std::wstring actualVer = QueryExeFileVersion(finalExe);
    if (actualVer != kVersion) {
        outError = L"版本覆写验收失败：目标 MacDock.exe 仍为 v" +
                   (actualVer.empty() ? L"未知" : actualVer) + L"（预期 v" + kVersion +
                   L"），旧程序可能仍被锁定。请先完全退出 MacDock 后重新运行安装程序。";
        return false;
    }
    return true;
}

// 卸载后强制恢复主副屏 Windows 原生任务栏与桌面图标显示（BUG-P1-37）
void RestoreWindowsTaskbarAndDesktopIcons() {
    if (HWND hPrimary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        ShowWindow(hPrimary, SW_SHOW);
        InvalidateRect(hPrimary, nullptr, TRUE);
    }
    HWND hSec = nullptr;
    while ((hSec = FindWindowExW(nullptr, hSec, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) {
        ShowWindow(hSec, SW_SHOW);
        InvalidateRect(hSec, nullptr, TRUE);
    }

    HWND progman = FindWindowW(L"Progman", nullptr);
    HWND defView = progman ? FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr) : nullptr;
    if (!defView) {
        HWND worker = nullptr;
        while ((worker = FindWindowExW(nullptr, worker, L"WorkerW", nullptr)) != nullptr) {
            defView = FindWindowExW(worker, nullptr, L"SHELLDLL_DefView", nullptr);
            if (defView) break;
        }
    }
    if (defView) {
        if (!IsWindowVisible(defView)) {
            ShowWindow(defView, SW_SHOW);
        }
        HWND listView = FindWindowExW(defView, nullptr, L"SysListView32", nullptr);
        if (listView && !IsWindowVisible(listView)) {
            SendMessageW(defView, WM_COMMAND, 0x7402, 0);
            if (!IsWindowVisible(listView)) {
                ShowWindow(listView, SW_SHOW);
            }
        }
    }
}

void ScheduleSelfDeleteAfterUninstall(const std::wstring& selfPath) {
    if (selfPath.empty()) return;
    const std::wstring normSelf = NormalizeDirPathForCompare(selfPath);
    const std::wstring selfDir = NormalizeDirPathForCompare(std::filesystem::path(normSelf).parent_path().wstring());

    // 1. 登记重启后清理兜底
    MoveFileExW(normSelf.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);

    // 2. 拉起无窗口延迟自删命令（仅当所在目录为安全目录且完全为空时执行 rd）
    wchar_t sysDir[MAX_PATH]{};
    GetSystemDirectoryW(sysDir, ARRAYSIZE(sysDir));
    const std::wstring cmdExe = std::wstring(sysDir) + L"\\cmd.exe";
    std::wstring cmdLine = L"\"" + cmdExe + L"\" /c ping -n 2 127.0.0.1 >nul & del /f /q \"" + normSelf + L"\"";
    if (!selfDir.empty() && !IsUnsafeCleanRootDir(selfDir)) {
        cmdLine += L" & rd \"" + selfDir + L"\"";
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmdLine.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                       sysDir[0] ? sysDir : nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

// 降权启动 MacDock.exe，防止安装程序高权限拉起导致 UIPI 拦截普通进程拖放（BUG-P2-29）
bool LaunchUnelevatedOrFallback(const std::wstring& exe, const wchar_t* args, const std::wstring& workDir) {
    bool launched = false;
    IShellWindows* shellWindows = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER,
                                   IID_PPV_ARGS(&shellWindows))) &&
        shellWindows) {
        VARIANT vEmpty{};
        VariantInit(&vEmpty);
        long hwnd = 0;
        IDispatch* disp = nullptr;
        if (SUCCEEDED(shellWindows->FindWindowSW(&vEmpty, &vEmpty, SWC_DESKTOP, &hwnd, SWFO_NEEDDISPATCH, &disp)) &&
            disp) {
            IServiceProvider* sp = nullptr;
            if (SUCCEEDED(disp->QueryInterface(IID_PPV_ARGS(&sp))) && sp) {
                IShellBrowser* browser = nullptr;
                if (SUCCEEDED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser))) && browser) {
                    IShellView* view = nullptr;
                    if (SUCCEEDED(browser->QueryActiveShellView(&view)) && view) {
                        IDispatch* bgDisp = nullptr;
                        if (SUCCEEDED(view->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(&bgDisp))) && bgDisp) {
                            IShellFolderViewDual* sfv = nullptr;
                            if (SUCCEEDED(bgDisp->QueryInterface(IID_PPV_ARGS(&sfv))) && sfv) {
                                IDispatch* appDisp = nullptr;
                                if (SUCCEEDED(sfv->get_Application(&appDisp)) && appDisp) {
                                    IShellDispatch2* shellDisp2 = nullptr;
                                    if (SUCCEEDED(appDisp->QueryInterface(IID_PPV_ARGS(&shellDisp2))) && shellDisp2) {
                                        BstrGuard fileB(exe.c_str());
                                        VARIANT vArgs{}, vDir{}, vOp{}, vShow{};
                                        VariantInit(&vArgs);
                                        VariantInit(&vDir);
                                        VariantInit(&vOp);
                                        VariantInit(&vShow);
                                        if (args && *args) {
                                            vArgs.vt = VT_BSTR;
                                            vArgs.bstrVal = SysAllocString(args);
                                        }
                                        if (!workDir.empty()) {
                                            vDir.vt = VT_BSTR;
                                            vDir.bstrVal = SysAllocString(workDir.c_str());
                                        }
                                        vOp.vt = VT_BSTR;
                                        vOp.bstrVal = SysAllocString(L"open");
                                        vShow.vt = VT_I4;
                                        vShow.lVal = SW_SHOWNORMAL;

                                        launched = SUCCEEDED(shellDisp2->ShellExecute(fileB.p, vArgs, vDir, vOp, vShow));

                                        VariantClear(&vArgs);
                                        VariantClear(&vDir);
                                        VariantClear(&vOp);
                                        VariantClear(&vShow);
                                        shellDisp2->Release();
                                    }
                                    appDisp->Release();
                                }
                                sfv->Release();
                            }
                            bgDisp->Release();
                        }
                        view->Release();
                    }
                    browser->Release();
                }
                sp->Release();
            }
            disp->Release();
        }
        shellWindows->Release();
    }

    if (launched) return true;
    const HINSTANCE rc = ShellExecuteW(nullptr, L"open", exe.c_str(), (args && *args) ? args : nullptr,
                                       workDir.empty() ? nullptr : workDir.c_str(), SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(rc) > 32;
}

struct ComThreadGuard {
    HRESULT hr = E_FAIL;
    ComThreadGuard() : hr(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
    ~ComThreadGuard() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
    ComThreadGuard(const ComThreadGuard&) = delete;
    ComThreadGuard& operator=(const ComThreadGuard&) = delete;
};

int RunUninstall(HINSTANCE hInst, bool silent) {
    auto doActualUninstall = []() {
        ComThreadGuard comGuard;
        ConfigureScheduledAutoStart(L"", false);
        bool selfMatchedOldUninst = false;
        AutoUninstallPreviousVersions({}, 0, &selfMatchedOldUninst);

        // 无论卸载前 MacDock 是否正在运行，均显式恢复原生主副屏任务栏与桌面图标显示（BUG-P1-37）
        RestoreWindowsTaskbarAndDesktopIcons();

        if (selfMatchedOldUninst) {
            wchar_t selfPath[MAX_PATH * 2]{};
            if (GetModuleFileNameW(nullptr, selfPath, ARRAYSIZE(selfPath)) > 0) {
                ScheduleSelfDeleteAfterUninstall(selfPath);
            }
        }
    };

    if (silent) {
        doActualUninstall();
        return 0;
    }

    flagship_ui::FlagshipUninstallerWindow win(hInst, kResAppIcon, kResIconPng, kVersion, doActualUninstall);
    return win.Run();
}

std::wstring FormatFreeSpaceLabel(const std::wstring& dirPath, bool& outInvalid) {
    outInvalid = false;
    std::wstring probe = TrimPathQuotes(dirPath);
    if (!probe.empty() && !IsValidLocalInstallPathFormat(probe)) {
        outInvalid = true;
        return L"⚠ 仅支持本地磁盘绝对路径（例如 D:\\MacDock），不支持相对路径或网络 UNC 路径";
    }
    if (!probe.empty() && IsForbiddenSystemInstallDir(NormalizeDirPathForCompare(probe))) {
        outInvalid = true;
        return L"⚠ 出于系统安全保护，禁止安装到 Windows / System32 系统目录";
    }
    if (probe.size() >= 2 && probe[1] == L':') {
        const std::wstring root = probe.substr(0, 2) + L"\\";
        ULARGE_INTEGER avail{}, total{};
        if (GetDiskFreeSpaceExW(root.c_str(), &avail, &total, nullptr)) {
            const double freeGb = static_cast<double>(avail.QuadPart) / (1024.0 * 1024.0 * 1024.0);
            if (freeGb < 0.08) outInvalid = true;
            wchar_t buf[160]{};
            swprintf_s(buf, L"目标磁盘 (%s) 可用空间 %.1f GB · 完整旗舰套件预计占用 ~20 MB",
                       probe.substr(0, 2).c_str(), freeGb);
            return buf;
        }
    }
    return L"支持安装至任意本地磁盘目录 · 完整旗舰套件预计占用 ~20 MB";
}

bool ValidateAndNormalizeInstallDir(const std::wstring& rawDir, std::wstring& outNormalized, std::wstring& outReason) {
    outNormalized.clear();
    outReason.clear();
    if (!IsValidLocalInstallPathFormat(rawDir)) {
        outReason = L"请输入有效的本地磁盘安装路径（例如 D:\\MacDock），不支持相对路径或网络 UNC 路径。";
        return false;
    }
    std::wstring chosen = NormalizeDirPathForCompare(rawDir);
    if (IsForbiddenSystemInstallDir(chosen)) {
        outReason = L"出于系统安全保护，禁止将 MacDock 安装到 Windows / System32 / SysWOW64 系统目录中。";
        return false;
    }
    chosen = EnsureSafeInstallSubdir(chosen);
    if (chosen.empty() || !IsValidLocalInstallPathFormat(chosen) || IsForbiddenSystemInstallDir(chosen)) {
        outReason = L"所选安装路径不受支持，请改选其他本地目录（例如 D:\\MacDock）。";
        return false;
    }
    outNormalized = std::move(chosen);
    return true;
}

bool PickInstallFolderDialog(HWND owner, std::wstring& ioPath, std::wstring& outWarn) {
    outWarn.clear();
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog,
                                reinterpret_cast<void**>(&dlg))) ||
        !dlg) {
        return false;
    }
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    const std::wstring dlgTitle = std::wstring(L"选择 MacDock v") + kVersion + L" 安装目录";
    dlg->SetTitle(dlgTitle.c_str());

    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR raw = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) && raw) {
                std::wstring chosen = TrimPathQuotes(raw);
                CoTaskMemFree(raw);
                if (!chosen.empty()) {
                    const std::wstring norm = NormalizeDirPathForCompare(chosen);
                    if (!IsValidLocalInstallPathFormat(chosen)) {
                        outWarn = L"仅支持安装至本地磁盘路径（例如 D:\\MacDock），不支持网络 UNC 或相对路径。";
                    } else if (IsForbiddenSystemInstallDir(norm)) {
                        outWarn = L"出于系统安全保护，禁止安装到 Windows / System32 系统目录，请改选其他目录。";
                    } else {
                        const std::wstring leaf = std::filesystem::path(norm).filename().wstring();
                        if (IsUnsafeCleanRootDir(norm) || IsDirectoryNonEmptyWithoutMacDock(norm) ||
                            (_wcsicmp(leaf.c_str(), L"MacDock") != 0 && !HasMacDockInstallMarker(norm))) {
                            const std::wstring sep = (!norm.empty() && norm.back() == L'\\') ? L"" : L"\\";
                            ioPath = norm + sep + L"MacDock";
                        } else {
                            ioPath = norm;
                        }
                        ok = true;
                    }
                }
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

// 检测当前 asInvoker 进程在目标目录安装或替换旧版高权限残留时是否需要按需申请一次 UAC 提权
bool NeedsAdminElevationForInstall(const std::wstring& normInstallDir) {
    if (IsUserAnAdmin()) return false;

    // 1) 检测是否存在旧版以管理员高权限运行的 MacDock.exe（低权限无法终止或发送 WM_CLOSE）
    HWND hRunning = FindWindowW(L"MacDockRenderWindow", nullptr);
    if (hRunning) {
        DWORD pid = 0;
        GetWindowThreadProcessId(hRunning, &pid);
        if (pid != 0 && pid != GetCurrentProcessId()) {
            HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
            if (!hProc) {
                if (GetLastError() == ERROR_ACCESS_DENIED) return true;
            } else {
                CloseHandle(hProc);
            }
        }
    }

    // 2) 检测目标安装目录（或其最近已存在的父目录）是否无写权限（如 C:\Program Files\MacDock）
    std::filesystem::path probeDir(normInstallDir);
    std::error_code ec;
    while (!probeDir.empty() && !std::filesystem::exists(probeDir, ec)) {
        const auto parent = probeDir.parent_path();
        if (parent == probeDir) break;
        probeDir = parent;
    }
    if (!probeDir.empty()) {
        wchar_t testFile[MAX_PATH * 2]{};
        _snwprintf_s(testFile, ARRAYSIZE(testFile), _TRUNCATE, L"%s\\.macdock_write_probe_%lu.tmp",
                     probeDir.wstring().c_str(), static_cast<unsigned long>(GetCurrentProcessId()));
        HANDLE hProbe = CreateFileW(testFile, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (hProbe == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_ACCESS_DENIED) return true;
        } else {
            CloseHandle(hProbe);
        }
    }

    // 3) 检测是否存在旧版管理员级计划任务且当前普通令牌无权覆盖
    ITaskService* svc = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_ITaskService,
                                   reinterpret_cast<void**>(&svc))) &&
        svc) {
        VARIANT empty{};
        VariantInit(&empty);
        if (SUCCEEDED(svc->Connect(empty, empty, empty, empty))) {
            ITaskFolder* root = nullptr;
            BstrGuard rootPath(L"\\");
            if (SUCCEEDED(svc->GetFolder(rootPath.p, &root)) && root) {
                IRegisteredTask* existing = nullptr;
                BstrGuard tName(kTaskName);
                if (SUCCEEDED(root->GetTask(tName.p, &existing)) && existing) {
                    ITaskDefinition* def = nullptr;
                    bool oldWasHighest = false;
                    if (SUCCEEDED(existing->get_Definition(&def)) && def) {
                        IPrincipal* prin = nullptr;
                        if (SUCCEEDED(def->get_Principal(&prin)) && prin) {
                            TASK_RUNLEVEL_TYPE rl = TASK_RUNLEVEL_LUA;
                            if (SUCCEEDED(prin->get_RunLevel(&rl)) && rl == TASK_RUNLEVEL_HIGHEST) {
                                oldWasHighest = true;
                            }
                            prin->Release();
                        }
                        def->Release();
                    }
                    existing->Release();
                    if (oldWasHighest) {
                        root->Release();
                        svc->Release();
                        return true;
                    }
                }
                root->Release();
            }
        }
        svc->Release();
    }
    return false;
}

bool RunElevatedInstallHelper(const flagship_ui::InstallRequest& req, const std::wstring& normInstallDir,
                              DWORD parentPid, std::wstring& outErr) {
    wchar_t selfPath[MAX_PATH * 2]{};
    if (GetModuleFileNameW(nullptr, selfPath, ARRAYSIZE(selfPath)) == 0) {
        outErr = L"无法定位安装程序自身路径以请求管理员授权。";
        return false;
    }

    std::wstring params = L"/S /elevated-helper /nolaunch";
    if (!req.autoStart) params += L" /noautostart";
    if (!req.createShortcuts) params += L" /noshortcuts";
    if (parentPid != 0) params += L" /parent-pid=" + std::to_wstring(parentPid);
    params += L" /D=\"" + normInstallDir + L"\"";

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = selfPath;
    sei.lpParameters = params.c_str();
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei) || !sei.hProcess) {
        const DWORD err = GetLastError();
        outErr = (err == ERROR_CANCELLED)
                     ? L"该目录或旧版高权组件需要管理员授权才能写入，您取消了 UAC 授权提示（也可改选默认用户目录免授权安装）。"
                     : L"无法启动管理员授权安装子进程。";
        return false;
    }
    WaitForSingleObject(sei.hProcess, 120000);
    DWORD exitCode = 1;
    GetExitCodeProcess(sei.hProcess, &exitCode);
    CloseHandle(sei.hProcess);
    if (exitCode != 0) {
        outErr = L"管理员提权安装子进程未能完成文件部署（错误码 " + std::to_wstring(exitCode) + L"）。";
        return false;
    }
    return true;
}

flagship_ui::InstallOutcome ExecuteFullInstall(HINSTANCE hInst, const flagship_ui::InstallRequest& req,
                                               DWORD parentPid,
                                               bool allowOnDemandElevation = true,
                                               const flagship_ui::ProgressCallback& onProgress = {}) {
    ComThreadGuard comGuard;
    flagship_ui::InstallOutcome out;
    auto report = [&](int pct, const std::wstring& stage) {
        if (onProgress) onProgress(pct, stage);
    };

    std::wstring installDir;
    std::wstring pathErr;
    if (!ValidateAndNormalizeInstallDir(req.installDir, installDir, pathErr)) {
        out.errorMessage = pathErr;
        return out;
    }

    const std::wstring targetExe = (std::filesystem::path(installDir) / L"MacDock.exe").lexically_normal().wstring();
    const std::wstring uninstallerExe =
        (std::filesystem::path(installDir) / L"MacDock-Uninstall.exe").lexically_normal().wstring();

    if (allowOnDemandElevation && NeedsAdminElevationForInstall(installDir)) {
        report(20, L"正在请求管理员权限以写入受保护目录或迁移旧版组件…");
        std::wstring elevErr;
        if (!RunElevatedInstallHelper(req, installDir, parentPid, elevErr)) {
            out.errorMessage = elevErr;
            return out;
        }
        report(100, L"安装与版本校验已全部完成！");
        out.ok = true;
        out.finalInstallDir = installDir;
        out.targetExe = targetExe;
        return out;
    }

    report(12, L"正在安全停止旧版 MacDock 与独立灵动岛进程…");
    AutoUninstallPreviousVersions(installDir, parentPid);

    std::wstring extractErr;
    if (!ExtractPayloadArchive(hInst, installDir, extractErr, onProgress)) {
        out.errorMessage = extractErr.empty()
                               ? L"无法完成覆盖安装，请确认磁盘空间充足或检查安全软件拦截后重试。"
                               : extractErr;
        return out;
    }

    report(89, L"正在写入安全卸载组件…");
    wchar_t selfPath[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, selfPath, ARRAYSIZE(selfPath));
    if (_wcsicmp(selfPath, uninstallerExe.c_str()) != 0) {
        RemoveOrStageFileForOverwrite(uninstallerExe);
        CopyFileW(selfPath, uninstallerExe.c_str(), FALSE);
    }

    if (req.createShortcuts) {
        report(92, L"正在创建桌面与开始菜单快捷方式…");
        const std::wstring desktopDir = KnownFolder(FOLDERID_Desktop);
        if (!desktopDir.empty() && _wcsicmp(desktopDir.c_str(), installDir.c_str()) != 0) {
            const std::wstring strayDesktopExe = desktopDir + L"\\MacDock.exe";
            DeleteFileW(strayDesktopExe.c_str());
        }
        const std::wstring lnkDesc = std::wstring(L"MacDock v") + kVersion + L" - iOS 液态玻璃原生 macOS 桌面套件";
        CreateShortcut(desktopDir + L"\\MacDock.lnk", targetExe, lnkDesc.c_str());
        CreateShortcut(KnownFolder(FOLDERID_Programs) + L"\\MacDock.lnk", targetExe, lnkDesc.c_str());
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    }

    report(95, L"正在配置开机零延迟计划任务与系统注册表…");
    ConfigureScheduledAutoStart(targetExe, req.autoStart);

    // 持久记住用户选择的安装目录（卸载时不清理此项，确保卸载后重新安装仍默认回到原目录并无缝衔接原配置）
    WriteRegString(HKEY_CURRENT_USER, kAppSettingsKey, L"LastInstallLocation", installDir);

    WriteRegString(HKEY_CURRENT_USER, kUninstallKey, L"DisplayName", L"MacDock");
    WriteRegString(HKEY_CURRENT_USER, kUninstallKey, L"DisplayVersion", kVersion);
    WriteRegString(HKEY_CURRENT_USER, kUninstallKey, L"Publisher", kPublisher);
    WriteRegString(HKEY_CURRENT_USER, kUninstallKey, L"InstallLocation", installDir);
    WriteRegString(HKEY_CURRENT_USER, kUninstallKey, L"DisplayIcon", targetExe + L",0");
    WriteRegString(HKEY_CURRENT_USER, kUninstallKey, L"UninstallString",
                   L"\"" + uninstallerExe + L"\" /uninstall");
    WriteRegDword(HKEY_CURRENT_USER, kUninstallKey, L"EstimatedSize", 20480);
    WriteRegDword(HKEY_CURRENT_USER, kUninstallKey, L"NoModify", 1);
    WriteRegDword(HKEY_CURRENT_USER, kUninstallKey, L"NoRepair", 1);

    report(100, L"安装与版本校验已全部完成！");
    out.ok = true;
    out.finalInstallDir = installDir;
    out.targetExe = targetExe;
    return out;
}

struct CliOptions {
    bool silent = false;
    bool uninstall = false;
    bool notifyUpgrade = false;
    bool noLaunch = false;
    bool noAutoStart = false;
    bool noShortcuts = false;
    bool elevatedHelper = false;
    bool preview = false;
    std::wstring customDir;
    DWORD parentPid = 0;
};

// 按完整 token 精确解析命令行参数，避免裸子串匹配误伤自定义路径（BUG-P1-36）
CliOptions ParseCliOptions() {
    CliOptions opt;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return opt;

    for (int i = 1; i < argc; ++i) {
        const std::wstring tok = argv[i] ? std::wstring(argv[i]) : std::wstring{};
        if (tok.empty()) continue;

        if (_wcsicmp(tok.c_str(), L"/S") == 0) {
            opt.silent = true;
        } else if (_wcsicmp(tok.c_str(), L"/uninstall") == 0) {
            opt.uninstall = true;
        } else if (_wcsicmp(tok.c_str(), L"/upgrade-notify") == 0) {
            opt.notifyUpgrade = true;
        } else if (_wcsicmp(tok.c_str(), L"/nolaunch") == 0) {
            opt.noLaunch = true;
        } else if (_wcsicmp(tok.c_str(), L"/noautostart") == 0) {
            opt.noAutoStart = true;
        } else if (_wcsicmp(tok.c_str(), L"/noshortcuts") == 0) {
            opt.noShortcuts = true;
        } else if (_wcsicmp(tok.c_str(), L"/elevated-helper") == 0) {
            opt.elevatedHelper = true;
        } else if (_wcsicmp(tok.c_str(), L"/preview") == 0) {
            opt.preview = true;
        } else if (_wcsnicmp(tok.c_str(), L"/D=", 3) == 0) {
            std::wstring val = tok.substr(3);
            while (i + 1 < argc && argv[i + 1] && argv[i + 1][0] != L'/' && argv[i + 1][0] != L'-') {
                val += L' ';
                val += argv[++i];
            }
            opt.customDir = TrimPathQuotes(val);
        } else if (_wcsnicmp(tok.c_str(), L"/parent-pid=", 12) == 0) {
            opt.parentPid = static_cast<DWORD>(wcstoul(tok.c_str() + 12, nullptr, 10));
        }
    }

    LocalFree(argv);
    return opt;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    const CliOptions cli = ParseCliOptions();
    const bool silent = cli.silent;
    const bool notifyUpgrade = cli.notifyUpgrade;
    const bool noLaunch = cli.noLaunch;
    const DWORD parentPid = cli.parentPid;

    if (cli.uninstall) {
        const int rc = RunUninstall(hInst, silent);
        CoUninitialize();
        return rc;
    }

    std::wstring installDir = cli.customDir;
    if (installDir.empty()) {
        installDir = DetectExistingInstallDir();
    }
    const std::wstring previousVersion = DetectInstalledVersion();

    // 1. 静默热升级分支（完全兼容旧版客户端 UpdateChecker 一键在线升级协议 /S /upgrade-notify /D=...）
    if (silent) {
        flagship_ui::InstallRequest req;
        req.installDir = installDir;
        req.autoStart = !cli.noAutoStart;
        req.createShortcuts = !cli.noShortcuts;
        req.launchAfter = !noLaunch;

        std::wstring normCheck, reasonCheck;
        if (!ValidateAndNormalizeInstallDir(req.installDir, normCheck, reasonCheck)) {
            CoUninitialize();
            return 2;
        }

        const flagship_ui::InstallOutcome out = ExecuteFullInstall(hInst, req, parentPid, !cli.elevatedHelper);
        if (!out.ok) {
            if (notifyUpgrade) {
                const std::wstring errText =
                    L"无法完成 MacDock v" + std::wstring(kVersion) + L" 覆盖安装：\n" + out.errorMessage;
                MessageBoxW(nullptr, errText.c_str(), L"MacDock 安装失败", MB_OK | MB_ICONERROR | MB_TOPMOST);
            }
            CoUninitialize();
            return 1;
        }

        if (req.launchAfter) {
            WaitSingleInstanceMutexFree(1500);
            const wchar_t* launchArgs = (!previousVersion.empty() || notifyUpgrade) ? L"--upgrade-notify" : nullptr;
            LaunchUnelevatedOrFallback(out.targetExe, launchArgs, out.finalInstallDir);
        }

        if (!previousVersion.empty() && notifyUpgrade) {
            const std::wstring msg =
                L"✅ 已自动为您清理旧版本 MacDock (v" + previousVersion + L")！\n"
                L"✨ 当前已成功升级" + (req.launchAfter ? L"并启动" : L"") + L"最新版本 MacDock v" + kVersion +
                L"\n📂 安装路径：" + out.finalInstallDir + L"\n（您的个人配置与图标排序已自动无损保留）。";
            const std::wstring upgCap = std::wstring(L"MacDock v") + kVersion + L" 自动升级完成";
            ShowAutoClosePrompt(msg, upgCap, 3500);
        }

        CoUninitialize();
        return 0;
    }

    // 2. Apple 旗舰发布 × 腾讯软件风液态玻璃图形化安装程序
    flagship_ui::InstallerUiConfig uiCfg;
    uiCfg.hInst = hInst;
    uiCfg.iconResourceId = kResAppIcon;
    uiCfg.pngIconResourceId = kResIconPng;
    uiCfg.bgImageResourceId = kResGlassBg;
    uiCfg.version = kVersion;
    uiCfg.publisher = kPublisher;
    uiCfg.previousVersion = previousVersion;
    uiCfg.defaultInstallDir = installDir;
    uiCfg.defaultAutoStart = true;
    uiCfg.defaultCreateShortcuts = true;
    uiCfg.defaultLaunchAfter = !noLaunch;
    uiCfg.previewMode = cli.preview;

    uiCfg.onPickFolder = [](HWND owner, std::wstring& ioPath, std::wstring& outWarn) {
        return PickInstallFolderDialog(owner, ioPath, outWarn);
    };
    uiCfg.onValidatePath = [](const std::wstring& raw, std::wstring& outNorm, std::wstring& outReason) {
        return ValidateAndNormalizeInstallDir(raw, outNorm, outReason);
    };
    uiCfg.onFormatSpace = [](const std::wstring& dir, bool& outInvalid) {
        return FormatFreeSpaceLabel(dir, outInvalid);
    };
    uiCfg.onExecuteInstall = [hInst, parentPid](const flagship_ui::InstallRequest& req,
                                                const flagship_ui::ProgressCallback& cb) {
        return ExecuteFullInstall(hInst, req, parentPid, true, cb);
    };
    uiCfg.onLaunchApp = [previousVersion, notifyUpgrade](const std::wstring& targetExe,
                                                         const std::wstring& finalDir) {
        WaitSingleInstanceMutexFree(1500);
        const wchar_t* launchArgs = (!previousVersion.empty() || notifyUpgrade) ? L"--upgrade-notify" : nullptr;
        LaunchUnelevatedOrFallback(targetExe, launchArgs, finalDir);
    };

    flagship_ui::FlagshipInstallerWindow win(std::move(uiCfg));
    const int rc = win.Run();
    CoUninitialize();
    return rc;
}
