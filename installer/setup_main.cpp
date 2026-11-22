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
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <objbase.h>
#include <tlhelp32.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#pragma comment(lib, "version.lib")
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='amd64' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

constexpr int kResAppIcon = 101;
constexpr int kResPayload = 201;
constexpr wchar_t kVersion[] = L"3.2.0";
constexpr wchar_t kPublisher[] = L"爱运动的Cc";
constexpr wchar_t kUninstallKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\MacDock";
constexpr wchar_t kLegacyInnoKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\MacDock_is1";
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

using PFN_TaskDialogIndirect = HRESULT(WINAPI*)(const TASKDIALOGCONFIG*, int*, int*, BOOL*);
using PFN_MessageBoxTimeoutW = int(WINAPI*)(HWND, LPCWSTR, LPCWSTR, UINT, WORD, DWORD);

void ShowAutoClosePrompt(const std::wstring& text, const std::wstring& title, DWORD timeoutMs = 4500) {
    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
    if (hUser32) {
        auto fn = reinterpret_cast<PFN_MessageBoxTimeoutW>(GetProcAddress(hUser32, "MessageBoxTimeoutW"));
        if (fn) {
            fn(nullptr, text.c_str(), title.c_str(), MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND | MB_TOPMOST,
               0, timeoutMs);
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

std::wstring ReadRegStr(HKEY root, const wchar_t* subKey, const wchar_t* valName) {
    HKEY k = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ, &k) != ERROR_SUCCESS) return {};
    wchar_t buf[1024]{};
    DWORD cb = sizeof(buf);
    DWORD type = 0;
    std::wstring res;
    if (RegQueryValueExW(k, valName, nullptr, &type, reinterpret_cast<BYTE*>(buf), &cb) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        res = buf;
    }
    RegCloseKey(k);
    return res;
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

// 检测本机是否已安装任何旧版或已有版 MacDock，返回版本号（未安装返回空字符串）。
std::wstring DetectInstalledVersion() {
    std::wstring v = ReadRegStr(HKEY_CURRENT_USER, kUninstallKey, L"DisplayVersion");
    if (!v.empty()) return v;

    v = ReadRegStr(HKEY_CURRENT_USER, kLegacyInnoKey, L"DisplayVersion");
    if (!v.empty()) return v;

    v = ReadRegStr(HKEY_LOCAL_MACHINE, kLegacyInnoKey, L"DisplayVersion");
    if (!v.empty()) return v;

    const std::wstring localExe = KnownFolder(FOLDERID_LocalAppData) + L"\\Programs\\MacDock\\MacDock.exe";
    if (GetFileAttributesW(localExe.c_str()) != INVALID_FILE_ATTRIBUTES) {
        v = QueryExeFileVersion(localExe);
        return v.empty() ? L"旧版" : v;
    }

    const std::wstring progExe = KnownFolder(FOLDERID_ProgramFiles) + L"\\MacDock\\MacDock.exe";
    if (GetFileAttributesW(progExe.c_str()) != INVALID_FILE_ATTRIBUTES) {
        v = QueryExeFileVersion(progExe);
        return v.empty() ? L"旧版" : v;
    }
    return {};
}

void StopRunningMacDock() {
    HWND cur = nullptr;
    while ((cur = FindWindowExW(nullptr, cur, L"MacDockRenderWindow", nullptr)) != nullptr) {
        PostMessageW(cur, WM_CLOSE, 0, 0);
    }
    const DWORD selfPid = GetCurrentProcessId();
    for (int waitIdx = 0; waitIdx < 20; ++waitIdx) {
        bool anyAlive = false;
        HANDLE s0 = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (s0 != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe{sizeof(pe)};
            if (Process32FirstW(s0, &pe)) {
                do {
                    if (pe.th32ProcessID != selfPid && _wcsicmp(pe.szExeFile, L"MacDock.exe") == 0) {
                        anyAlive = true;
                        break;
                    }
                } while (Process32NextW(s0, &pe));
            }
            CloseHandle(s0);
        }
        if (!anyAlive) return;
        Sleep(100);
    }
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{sizeof(pe)};
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID != selfPid && _wcsicmp(pe.szExeFile, L"MacDock.exe") == 0) {
                    if (HANDLE hp = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID)) {
                        TerminateProcess(hp, 0);
                        WaitForSingleObject(hp, 2000);
                        CloseHandle(hp);
                    }
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
}

// 自动卸载并清理本机所有旧版程序文件、旧版 Inno Setup 残留与旧注册表项（无损保留 %APPDATA%\MacDock\config.json）。
void AutoUninstallPreviousVersions() {
    StopRunningMacDock();

    // 1. 若存在历史 Inno Setup 版本卸载器，静默执行清理
    const HKEY roots[2] = {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE};
    for (HKEY r : roots) {
        const std::wstring innoLoc = ReadRegStr(r, kLegacyInnoKey, L"InstallLocation");
        if (!innoLoc.empty()) {
            std::wstring unins = innoLoc;
            if (!unins.empty() && unins.back() != L'\\') unins += L'\\';
            unins += L"unins000.exe";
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

    // 2. 清理当前用户标准安装目录下的旧版可执行文件与快捷方式、注册表项
    const std::wstring installDir = KnownFolder(FOLDERID_LocalAppData) + L"\\Programs\\MacDock";
    const std::wstring desktopLnk = KnownFolder(FOLDERID_Desktop) + L"\\MacDock.lnk";
    const std::wstring startLnk = KnownFolder(FOLDERID_Programs) + L"\\MacDock.lnk";

    DeleteFileW(desktopLnk.c_str());
    DeleteFileW(startLnk.c_str());
    DeleteFileW((installDir + L"\\MacDock.exe").c_str());

    wchar_t selfPath[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, selfPath, ARRAYSIZE(selfPath));
    const std::wstring oldUninst = installDir + L"\\MacDock-Uninstall.exe";
    if (_wcsicmp(selfPath, oldUninst.c_str()) != 0) {
        DeleteFileW(oldUninst.c_str());
    }
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallKey);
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

bool ExtractEmbeddedExe(HINSTANCE hInst, const std::wstring& destPath) {
    HRSRC res = FindResourceW(hInst, MAKEINTRESOURCEW(kResPayload), RT_RCDATA);
    if (!res) return false;
    HGLOBAL loaded = LoadResource(hInst, res);
    if (!loaded) return false;
    const void* data = LockResource(loaded);
    const DWORD size = SizeofResource(hInst, res);
    if (!data || size == 0) return false;

    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(destPath).parent_path(), ec);
    for (int attempt = 0; attempt < 15; ++attempt) {
        std::ofstream ofs(std::filesystem::path(destPath), std::ios::binary | std::ios::trunc);
        if (ofs.is_open()) {
            ofs.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
            if (ofs.good()) return true;
        }
        Sleep(120);
    }
    return false;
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

void SetAutoStart(const std::wstring& exePath, bool enable) {
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) !=
        ERROR_SUCCESS) {
        return;
    }
    if (enable) {
        const std::wstring cmd = L"\"" + exePath + L"\"";
        RegSetValueExW(k, L"MacDock", 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                       static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, L"MacDock");
    }
    RegCloseKey(k);
}

int RunUninstall(bool silent) {
    if (!silent) {
        const int r = MessageBoxW(nullptr, L"确定要卸载 MacDock 吗？（将自动恢复 Windows 原生任务栏与窗口样式）",
                                  L"卸载 MacDock", MB_YESNO | MB_ICONQUESTION);
        if (r != IDYES) return 0;
    }

    SetAutoStart(L"", false);
    AutoUninstallPreviousVersions();

    if (!silent) {
        MessageBoxW(nullptr, L"MacDock 已安全卸载完成。", L"卸载 MacDock", MB_OK | MB_ICONINFORMATION);
    }
    return 0;
}

// 动态调用 TaskDialogIndirect（彻底消除 PE 导入表对 comctl32 序数 345 的硬依赖，任何系统均绝不报找不到序数 345）。
bool ShowInstallerWizardDialog(HINSTANCE hInst, const std::wstring& installDir, const std::wstring& oldVersion,
                               bool& ioAutoStart, bool& outLaunchAfter) {
    std::wstring oldNotice;
    if (!oldVersion.empty()) {
        oldNotice = L"🔔 检测到本机已安装版本：MacDock v" + oldVersion +
                    L"\n继续安装将【自动先卸载清理旧版本】，随后升级部署至 v" + kVersion +
                    L"（您的自定义图标与配置将自动无损保留）！\n\n";
    }

    const std::wstring content =
        oldNotice +
        L"原生 C++20 / DirectComposition 打造的 Windows macOS 桌面体验套件（开发者：爱运动的Cc）：\n"
        L"• 1:1 毛玻璃程序坞（5 款美化主题 + macOS 原生系统图标替换 + 自由拖拽增删）与无卡顿启动台\n"
        L"• 灵动岛双形态回归（灵动胶囊 / 刘海屏 + 系统通知独占接管）+ 网易云双引擎实时同步歌词\n"
        L"• 液态玻璃控制中心 + 无边框 3D 台前调度 + Genie 神奇最小化 + 全局窗口左上角红黄绿 + 8 款桌面组件\n\n"
        L"安装目录：" +
        installDir;

    HMODULE hComCtl = LoadLibraryW(L"comctl32.dll");
    PFN_TaskDialogIndirect pfnTaskDialog =
        hComCtl ? reinterpret_cast<PFN_TaskDialogIndirect>(GetProcAddress(hComCtl, "TaskDialogIndirect"))
                : nullptr;

    if (pfnTaskDialog) {
        TASKDIALOGCONFIG td{};
        td.cbSize = sizeof(td);
        td.hInstance = hInst;
        td.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_USE_COMMAND_LINKS |
                     (ioAutoStart ? TDF_VERIFICATION_FLAG_CHECKED : 0);
        const std::wstring winTitle = std::wstring(L"安装 MacDock v") + kVersion + L" — 爱运动的Cc";
        const std::wstring mainInst =
            oldVersion.empty()
                ? (std::wstring(L"欢迎安装 MacDock v") + kVersion)
                : (L"自动卸载旧版 v" + oldVersion + L" 并升级至 MacDock v" + kVersion);
        td.pszWindowTitle = winTitle.c_str();
        td.pszMainIcon = MAKEINTRESOURCEW(kResAppIcon);
        td.pszMainInstruction = mainInst.c_str();
        td.pszContent = content.c_str();
        td.pszVerificationText = L"随 Windows 开机自动启动 MacDock";

        const std::wstring btn1Label =
            oldVersion.empty()
                ? L"立即安装并启动 MacDock\n安装到当前用户目录，创建桌面与开始菜单快捷方式"
                : (L"自动卸载旧版 (v" + oldVersion + L") 并升级启动 v" + kVersion +
                   L"\n安全清理旧版残留，保留个人配置并立即启动新版");
        const TASKDIALOG_BUTTON buttons[] = {
            {1001, btn1Label.c_str()},
            {1002, L"仅安装（不立即启动）\n完成旧版卸载与新版部署后关闭向导"},
        };
        td.pButtons = buttons;
        td.cButtons = ARRAYSIZE(buttons);
        td.dwCommonButtons = TDCBF_CANCEL_BUTTON;

        int clicked = 0;
        BOOL verified = ioAutoStart ? TRUE : FALSE;
        const HRESULT hr = pfnTaskDialog(&td, &clicked, nullptr, &verified);
        if (hComCtl) FreeLibrary(hComCtl);
        if (SUCCEEDED(hr)) {
            if (clicked != 1001 && clicked != 1002) return false;
            ioAutoStart = (verified != FALSE);
            outLaunchAfter = (clicked == 1001);
            return true;
        }
    } else if (hComCtl) {
        FreeLibrary(hComCtl);
    }

    // 兜底兼容模式（即使极端精简系统无 Common Controls v6 也绝不报错，使用原生 MessageBox 顺畅安装）
    const std::wstring fallbackMsg = content + L"\n\n点击「是」立即自动清理旧版并安装启动 MacDock v" + kVersion + L"！";
    const int mb = MessageBoxW(nullptr, fallbackMsg.c_str(), L"安装 MacDock v3.1.0 — 爱运动的Cc",
                               MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND);
    if (mb != IDYES) return false;
    outLaunchAfter = true;
    return true;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR cmdLine, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    const std::wstring args = cmdLine ? cmdLine : L"";
    const bool silent = (args.find(L"/S") != std::wstring::npos || args.find(L"/s") != std::wstring::npos);
    const bool notifyUpgrade = (args.find(L"/upgrade-notify") != std::wstring::npos);
    const bool noLaunch = (args.find(L"/nolaunch") != std::wstring::npos);

    if (args.find(L"/uninstall") != std::wstring::npos) {
        const int rc = RunUninstall(silent);
        CoUninitialize();
        return rc;
    }

    const std::wstring installDir = KnownFolder(FOLDERID_LocalAppData) + L"\\Programs\\MacDock";
    const std::wstring targetExe = installDir + L"\\MacDock.exe";
    const std::wstring uninstallerExe = installDir + L"\\MacDock-Uninstall.exe";
    const std::wstring previousVersion = DetectInstalledVersion();

    bool autoStart = false;
    {
        HKEY kRun = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_READ, &kRun) == ERROR_SUCCESS) {
            DWORD cb = 0;
            if (RegQueryValueExW(kRun, L"MacDock", nullptr, nullptr, nullptr, &cb) == ERROR_SUCCESS && cb > 0) {
                autoStart = true;
            }
            RegCloseKey(kRun);
        }
    }
    bool launchAfter = !noLaunch;

    if (!silent) {
        if (!ShowInstallerWizardDialog(hInst, installDir, previousVersion, autoStart, launchAfter)) {
            CoUninitialize();
            return 0;
        }
    }

    // 无论静默升级还是手动安装，若存在旧版本均自动先执行完整卸载清理
    AutoUninstallPreviousVersions();

    if (!ExtractEmbeddedExe(hInst, targetExe)) {
        if (!silent) {
            MessageBoxW(nullptr, L"无法写入 MacDock.exe，请先关闭正在运行的 MacDock 后重试。",
                        L"MacDock 安装失败", MB_OK | MB_ICONERROR);
        }
        CoUninitialize();
        return 1;
    }

    wchar_t selfPath[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, selfPath, ARRAYSIZE(selfPath));
    if (_wcsicmp(selfPath, uninstallerExe.c_str()) != 0) {
        CopyFileW(selfPath, uninstallerExe.c_str(), FALSE);
    }

    CreateShortcut(KnownFolder(FOLDERID_Desktop) + L"\\MacDock.lnk", targetExe,
                   L"MacDock - 原生 macOS 风格桌面套件");
    CreateShortcut(KnownFolder(FOLDERID_Programs) + L"\\MacDock.lnk", targetExe,
                   L"MacDock - 原生 macOS 风格桌面套件");

    SetAutoStart(targetExe, autoStart);

    WriteRegString(HKEY_CURRENT_USER, kUninstallKey, L"DisplayName", L"MacDock");
    WriteRegString(HKEY_CURRENT_USER, kUninstallKey, L"DisplayVersion", kVersion);
    WriteRegString(HKEY_CURRENT_USER, kUninstallKey, L"Publisher", kPublisher);
    WriteRegString(HKEY_CURRENT_USER, kUninstallKey, L"InstallLocation", installDir);
    WriteRegString(HKEY_CURRENT_USER, kUninstallKey, L"DisplayIcon", targetExe + L",0");
    WriteRegString(HKEY_CURRENT_USER, kUninstallKey, L"UninstallString", L"\"" + uninstallerExe + L"\" /uninstall");
    WriteRegDword(HKEY_CURRENT_USER, kUninstallKey, L"EstimatedSize", 1560);
    WriteRegDword(HKEY_CURRENT_USER, kUninstallKey, L"NoModify", 1);
    WriteRegDword(HKEY_CURRENT_USER, kUninstallKey, L"NoRepair", 1);

    if (launchAfter) {
        ShellExecuteW(nullptr, L"open", targetExe.c_str(), nullptr, installDir.c_str(), SW_SHOWNORMAL);
    }

    // 明确提示用户已自动卸载老版本并完成新版本部署
    if (!previousVersion.empty() && (!silent || notifyUpgrade)) {
        const std::wstring msg =
            L"✅ 已自动为您卸载旧版本 MacDock (v" + previousVersion + L")！\n"
            L"✨ 当前已成功安装" + (launchAfter ? L"并启动" : L"") + L"最新版本 MacDock v" + kVersion +
            L"（个人设置与图标排序已自动保留）。";
        ShowAutoClosePrompt(msg, L"MacDock 自动卸载旧版与升级提示", silent ? 4200 : 12000);
    } else if (!silent && !launchAfter) {
        MessageBoxW(nullptr, L"MacDock v3.1.0（爱运动的Cc）已成功安装！可从桌面或开始菜单启动。", L"安装完成",
                    MB_OK | MB_ICONINFORMATION);
    }

    CoUninitialize();
    return 0;
}
