#include "pch.h"

#include <propkey.h>

#include "core/Log.h"
#include "core/StringUtil.h"
#include "shell/AppResolver.h"
#include "shell/GameWindowLogic.h"
#include "shell/Launcher.h"
#include "shell/TrayBridge.h"
#include "shell/TrayWakeLogic.h"
#include "shell/WorkAreaLogic.h"

namespace {

bool TryShellExecute(const std::wstring& file, const std::wstring& args, const std::wstring& workDir,
                     const wchar_t* verb) {
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = verb;
    sei.lpFile = file.c_str();
    sei.lpParameters = args.empty() ? nullptr : args.c_str();
    sei.lpDirectory = workDir.empty() ? nullptr : workDir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

bool TryActivateUwpAumid(const std::wstring& aumid) {
    if (aumid.empty()) return false;
    winrt::com_ptr<IApplicationActivationManager> aam;
    if (FAILED(CoCreateInstance(CLSID_ApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER,
                                IID_PPV_ARGS(aam.put()))) ||
        !aam) {
        return false;
    }
    DWORD pid = 0;
    return SUCCEEDED(aam->ActivateApplication(aumid.c_str(), nullptr, AO_NONE, &pid));
}

void SplitCommandLine(const std::wstring& cmd, std::wstring& outExe, std::wstring& outArgs) {
    outExe.clear();
    outArgs.clear();
    std::wstring s = cmd;
    while (!s.empty() && s.front() == L' ') s.erase(s.begin());
    if (s.empty()) return;

    if (s.front() == L'"') {
        const size_t close = s.find(L'"', 1);
        if (close != std::wstring::npos) {
            outExe = s.substr(1, close - 1);
            if (close + 1 < s.size()) outArgs = s.substr(close + 1);
        } else {
            outExe = s.substr(1);
        }
    } else {
        const size_t exePos = AppResolver::NormalizeLower(s).find(L".exe");
        if (exePos != std::wstring::npos) {
            outExe = s.substr(0, exePos + 4);
            if (exePos + 4 < s.size()) outArgs = s.substr(exePos + 4);
        } else {
            auto isExistingFile = [](const std::wstring& p) -> bool {
                if (p.empty()) return false;
                const std::wstring exp = Str::ExpandEnv(p);
                const DWORD attr = GetFileAttributesW(exp.c_str());
                return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
            };
            if (isExistingFile(s)) {
                outExe = s;
            } else {
                bool matched = false;
                for (size_t pos = s.rfind(L' '); pos != std::wstring::npos;
                     pos = (pos == 0) ? std::wstring::npos : s.rfind(L' ', pos - 1)) {
                    const std::wstring prefix = s.substr(0, pos);
                    if (!prefix.empty() && prefix.back() != L' ' && isExistingFile(prefix)) {
                        outExe = prefix;
                        outArgs = s.substr(pos + 1);
                        matched = true;
                        break;
                    }
                }
                if (!matched) {
                    const size_t sp = s.find(L' ');
                    if (sp == std::wstring::npos) {
                        outExe = s;
                    } else {
                        outExe = s.substr(0, sp);
                        outArgs = s.substr(sp + 1);
                    }
                }
            }
        }
    }
    while (!outArgs.empty() && outArgs.front() == L' ') outArgs.erase(outArgs.begin());
}

std::wstring SearchUninstallRegistry(const std::wstring& appName, const std::wstring& resolvedExePath) {
    const std::wstring wantName = AppResolver::NormalizeLower(appName);
    const std::wstring exeLower = AppResolver::NormalizeLower(resolvedExePath);
    const std::wstring exeDirLower =
        exeLower.empty() ? L"" : AppResolver::NormalizeLower(Str::ParentDirectory(resolvedExePath));
    const std::wstring exeStemLower =
        exeLower.empty() ? L"" : AppResolver::NormalizeLower(std::filesystem::path(resolvedExePath).stem().wstring());

    struct RegHive {
        HKEY root;
        const wchar_t* path;
    };
    static const RegHive kHives[] = {
        {HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
        {HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
        {HKEY_LOCAL_MACHINE, L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
    };

    std::wstring fuzzyMatchCmd;

    for (const auto& hv : kHives) {
        HKEY hRoot = nullptr;
        if (RegOpenKeyExW(hv.root, hv.path, 0, KEY_READ, &hRoot) != ERROR_SUCCESS) continue;

        wchar_t subName[256]{};
        for (DWORD idx = 0;; ++idx) {
            DWORD subLen = ARRAYSIZE(subName);
            const LONG enumRes = RegEnumKeyExW(hRoot, idx, subName, &subLen, nullptr, nullptr, nullptr, nullptr);
            if (enumRes == ERROR_NO_MORE_ITEMS) break;
            if (enumRes != ERROR_SUCCESS) continue;
            HKEY sub = nullptr;
            if (RegOpenKeyExW(hRoot, subName, 0, KEY_READ, &sub) != ERROR_SUCCESS) continue;

            auto readStr = [&](const wchar_t* valName) -> std::wstring {
                wchar_t buf[1024]{};
                DWORD type = 0;
                DWORD cb = sizeof(buf) - sizeof(wchar_t);
                if (RegQueryValueExW(sub, valName, nullptr, &type, reinterpret_cast<BYTE*>(buf), &cb) ==
                        ERROR_SUCCESS &&
                    (type == REG_SZ || type == REG_EXPAND_SZ)) {
                    const size_t chars = std::min<size_t>(cb / sizeof(wchar_t), ARRAYSIZE(buf) - 1);
                    buf[chars] = L'\0';
                    return buf;
                }
                return {};
            };

            const std::wstring dispName = readStr(L"DisplayName");
            const std::wstring uninst = readStr(L"UninstallString");
            const std::wstring instLoc = readStr(L"InstallLocation");
            const std::wstring dispIcon = readStr(L"DisplayIcon");
            RegCloseKey(sub);

            if (uninst.empty()) continue;

            const std::wstring dispLower = AppResolver::NormalizeLower(dispName);
            const std::wstring locLower = AppResolver::NormalizeLower(instLoc);
            const std::wstring iconLower = AppResolver::NormalizeLower(dispIcon);

            // 精确匹配可执行文件目录或图标路径
            if (!exeDirLower.empty() && exeDirLower.size() > 6) {
                if ((!locLower.empty() && exeDirLower.find(locLower) != std::wstring::npos) ||
                    (!iconLower.empty() && !exeLower.empty() && iconLower.find(exeLower) != std::wstring::npos)) {
                    RegCloseKey(hRoot);
                    return uninst;
                }
            }
            if (!wantName.empty() && dispLower == wantName) {
                RegCloseKey(hRoot);
                return uninst;
            }
            if (fuzzyMatchCmd.empty()) {
                if ((!wantName.empty() && wantName.size() >= 2 &&
                     (dispLower.find(wantName) != std::wstring::npos ||
                      wantName.find(dispLower) != std::wstring::npos) &&
                     !dispLower.empty()) ||
                    (!exeStemLower.empty() && exeStemLower.size() >= 3 &&
                     dispLower.find(exeStemLower) != std::wstring::npos)) {
                    fuzzyMatchCmd = uninst;
                }
            }
        }
        RegCloseKey(hRoot);
    }
    return fuzzyMatchCmd;
}

bool IsRegularDataFile(const std::wstring& expanded) {
    const DWORD attr = GetFileAttributesW(expanded.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return false;
    }
    const std::wstring ext = AppResolver::NormalizeLower(std::filesystem::path(expanded).extension().wstring());
    if (ext.empty()) return false;
    return ext != L".exe" && ext != L".lnk" && ext != L".url" && ext != L".bat" &&
           ext != L".cmd" && ext != L".com" && ext != L".msc" && ext != L".cpl" && ext != L".appref-ms";
}

bool IsProtocolOrShellFolderTarget(const std::wstring& expanded) {
    if (_wcsnicmp(expanded.c_str(), L"shell:AppsFolder\\", 17) == 0) return false;
    if (_wcsnicmp(expanded.c_str(), L"shell:", 6) == 0 ||
        _wcsnicmp(expanded.c_str(), L"ms-", 3) == 0 ||
        _wcsnicmp(expanded.c_str(), L"http://", 7) == 0 ||
        _wcsnicmp(expanded.c_str(), L"https://", 8) == 0) {
        return true;
    }
    const DWORD attr = GetFileAttributesW(expanded.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return true;
    }
    return false;
}

bool IsExplorerShellAuxClass(const wchar_t* cls) {
    return wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
           wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
           wcscmp(cls, L"ApplicationManager_DesktopShellWindow") == 0 ||
           wcscmp(cls, L"MultitaskingViewFrame") == 0 ||
           wcscmp(cls, L"ForegroundStaging") == 0 ||
           wcscmp(cls, L"Xaml_WindowedPopupClass") == 0 ||
           wcscmp(cls, L"DummyDWMListenerWindow") == 0 ||
           wcscmp(cls, L"NotifyIconOverflowWindow") == 0 ||
           wcscmp(cls, L"TopLevelWindowForOverflowXamlIsland") == 0 ||
           wcscmp(cls, L"EdgeUiInputTopWndClass") == 0 ||
           wcscmp(cls, L"NativeHWNDHost") == 0;
}

std::unordered_set<HWND> SnapshotVisibleTopWindows() {
    std::unordered_set<HWND> out;
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            if (IsWindowVisible(hwnd)) {
                reinterpret_cast<std::unordered_set<HWND>*>(lp)->insert(hwnd);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&out));
    return out;
}

void GrantCallerForegroundUnlock() {
    HWND curFg = GetForegroundWindow();
    const DWORD fgTid = curFg ? GetWindowThreadProcessId(curFg, nullptr) : 0;
    const DWORD selfTid = GetCurrentThreadId();
    const bool attached =
        (fgTid != 0 && fgTid != selfTid) && (AttachThreadInput(selfTid, fgTid, TRUE) != FALSE);
    AllowSetForegroundWindow(ASFW_ANY);
    if (attached) {
        AttachThreadInput(selfTid, fgTid, FALSE);
    }
}

bool TryLaunchAppsFolderItemNatively(const std::wstring& rawAumid, const std::wstring& args) {
    if (rawAumid.empty()) return false;

    // 1) 若包含 '!' 规范包内 AppUserModelID（如计算器 / Codex / 商店 MSIX），优先走 IApplicationActivationManager
    if (rawAumid.find(L'!') != std::wstring::npos) {
        if (TryActivateUwpAumid(rawAumid)) return true;
    }

    // 2) Windows 11 开始菜单原生 PIDL 执行通道（100% 兼容 Win32 AppID 如 WorkBuddy.WorkBuddy / BiliBiliPC / QQ /
    //    Microsoft.AutoGenerated.{...} / {KnownFolderGUID}\... 以及 UWP 磁贴，彻底替代错误的 explorer.exe 参数拼接！）
    winrt::com_ptr<IShellItem> shellItem;
    if (SUCCEEDED(SHCreateItemInKnownFolder(FOLDERID_AppsFolder, 0, rawAumid.c_str(),
                                            IID_PPV_ARGS(shellItem.put()))) &&
        shellItem) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHGetIDListFromObject(shellItem.get(), &pidl)) && pidl) {
            SHELLEXECUTEINFOW sei{};
            sei.cbSize = sizeof(sei);
            sei.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_FLAG_NO_UI;
            sei.lpIDList = pidl;
            sei.lpParameters = args.empty() ? nullptr : args.c_str();
            sei.nShow = SW_SHOWNORMAL;
            const BOOL ok = ShellExecuteExW(&sei);
            CoTaskMemFree(pidl);
            if (ok) return true;
        }
    }

    // 3) 兜底尝试 UWP 激活与直接 Shell 命名空间打开
    if (rawAumid.find(L'!') == std::wstring::npos && TryActivateUwpAumid(rawAumid)) {
        return true;
    }
    const std::wstring shellUri = L"shell:AppsFolder\\" + rawAumid;
    return TryShellExecute(shellUri, args, L"", nullptr) || TryShellExecute(shellUri, args, L"", L"open");
}

void RelocateNewWindowToMonitorAsync(const ResolvedAppIdentity& ident,
                                     std::unordered_set<HWND> preExisting,
                                     HMONITOR targetMonitor,
                                     bool isExplorerFolder = false) {
    const ResolvedAppIdentity identCopy = ident;
    std::thread([identCopy, preExisting = std::move(preExisting), targetMonitor, isExplorerFolder]() {
        const DWORD selfPid = GetCurrentProcessId();
        for (int attempt = 0; attempt < 52; ++attempt) {
            Sleep(65);
            struct FindNewCtx {
                const ResolvedAppIdentity* ident = nullptr;
                const std::unordered_set<HWND>* pre = nullptr;
                DWORD selfPid = 0;
                bool isExplorer = false;
                HWND found = nullptr;
            } ctx{&identCopy, &preExisting, selfPid, isExplorerFolder, nullptr};

            EnumWindows(
                [](HWND hwnd, LPARAM lp) -> BOOL {
                    auto* c = reinterpret_cast<FindNewCtx*>(lp);
                    if (!IsWindowVisible(hwnd) || IsHungAppWindow(hwnd)) return TRUE;
                    if (c->pre->find(hwnd) != c->pre->end()) return TRUE;

                    DWORD pid = 0;
                    GetWindowThreadProcessId(hwnd, &pid);
                    if (pid == 0 || pid == c->selfPid) return TRUE;

                    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
                    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                    if ((style & WS_CHILD) != 0) return TRUE;
                    if ((ex & WS_EX_TOOLWINDOW) != 0 && (ex & WS_EX_APPWINDOW) == 0) return TRUE;
                    if (GetWindow(hwnd, GW_OWNER) != nullptr && (ex & WS_EX_APPWINDOW) == 0) return TRUE;

                    wchar_t cls[128]{};
                    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
                    if (wcsncmp(cls, L"MacDock", 7) == 0 || IsExplorerShellAuxClass(cls)) return TRUE;
                    if (c->isExplorer && wcscmp(cls, L"CabinetWClass") != 0) return TRUE;

                    RECT rc{};
                    if (!GetWindowRect(hwnd, &rc) || (rc.right - rc.left) < 180 || (rc.bottom - rc.top) < 120) {
                        return TRUE;
                    }

                    if (!c->isExplorer && (!c->ident->exePathLower.empty() || !c->ident->exeNameLower.empty() ||
                                           !c->ident->aumidLower.empty() || !c->ident->canonicalKey.empty())) {
                        DWORD queryPid = pid;
                        if (wcscmp(cls, L"ApplicationFrameWindow") == 0) {
                            struct UwpUnpack { DWORD framePid; DWORD childPid; } up{pid, 0};
                            EnumChildWindows(
                                hwnd,
                                [](HWND ch, LPARAM lp) -> BOOL {
                                    auto* u = reinterpret_cast<UwpUnpack*>(lp);
                                    DWORD cp = 0;
                                    GetWindowThreadProcessId(ch, &cp);
                                    if (cp != 0 && cp != u->framePid) {
                                        u->childPid = cp;
                                        return FALSE;
                                    }
                                    return TRUE;
                                },
                                reinterpret_cast<LPARAM>(&up));
                            if (up.childPid != 0) queryPid = up.childPid;
                        }
                        std::wstring exeLower, aumidLower;
                        if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, queryPid)) {
                            wchar_t buf[MAX_PATH * 2]{};
                            DWORD len = ARRAYSIZE(buf);
                            if (QueryFullProcessImageNameW(hp, 0, buf, &len) && len > 0) {
                                exeLower = AppResolver::NormalizeLower(std::wstring(buf, len));
                            }
                            UINT32 aLen = 0;
                            if (GetApplicationUserModelId(hp, &aLen, nullptr) == ERROR_INSUFFICIENT_BUFFER && aLen > 1) {
                                std::wstring rawAumid(aLen, L'\0');
                                if (GetApplicationUserModelId(hp, &aLen, rawAumid.data()) == ERROR_SUCCESS) {
                                    while (!rawAumid.empty() && rawAumid.back() == L'\0') rawAumid.pop_back();
                                    aumidLower = AppResolver::NormalizeLower(rawAumid);
                                }
                            }
                            CloseHandle(hp);
                        }
                        if (exeLower.empty()) {
                            const std::wstring safePath = workarea_logic::QueryProcessImagePathSafe(queryPid);
                            if (!safePath.empty()) exeLower = AppResolver::NormalizeLower(safePath);
                        }
                        if (aumidLower.empty()) {
                            winrt::com_ptr<IPropertyStore> store;
                            if (SUCCEEDED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(store.put()))) && store) {
                                PROPVARIANT pv;
                                PropVariantInit(&pv);
                                if (SUCCEEDED(store->GetValue(PKEY_AppUserModel_ID, &pv))) {
                                    if (pv.vt == VT_LPWSTR && pv.pwszVal && pv.pwszVal[0]) {
                                        aumidLower = AppResolver::NormalizeLower(pv.pwszVal);
                                    }
                                    PropVariantClear(&pv);
                                }
                            }
                        }
                        wchar_t wTitle[160]{};
                        InternalGetWindowText(hwnd, wTitle, ARRAYSIZE(wTitle));
                        if (!AppResolver::Matches(*c->ident, exeLower, aumidLower, wTitle)) return TRUE;
                    }

                    c->found = hwnd;
                    return FALSE;
                },
                reinterpret_cast<LPARAM>(&ctx));

            if (ctx.found && IsWindow(ctx.found)) {
                Sleep(120);
                if (IsWindow(ctx.found) && IsWindowVisible(ctx.found)) {
                    const bool needMoveMon =
                        targetMonitor &&
                        (MonitorFromWindow(ctx.found, MONITOR_DEFAULTTONEAREST) != targetMonitor);
                    if (needMoveMon) {
                        Launcher::MoveWindowToMonitorWorkArea(ctx.found, targetMonitor);
                    }
                    // 仅当新拉起窗口确实未处于前台时才轻柔置前，避免在 Electron/Qt/WPS 启动 120ms 脆弱期
                    // 跨线程强插 AttachThreadInput + TOPMOST/NOTOPMOST 诱发黑屏或渲染器闪退！
                    if (GetForegroundWindow() != ctx.found) {
                        Launcher::ActivateWindow(ctx.found, needMoveMon ? targetMonitor : nullptr);
                    }
                }
                return;
            }
        }
    }).detach();
}

HWND FindExistingVisibleAppWindowForIdentity(const ResolvedAppIdentity& ident) {
    if (ident.exePathLower.empty() && ident.exeNameLower.empty() && ident.aumidLower.empty() &&
        ident.canonicalKey.empty()) {
        return nullptr;
    }

    struct SearchCtx {
        const ResolvedAppIdentity* ident = nullptr;
        DWORD selfPid = 0;
        HWND bestHwnd = nullptr;
        int bestScore = -1;
    } ctx{&ident, GetCurrentProcessId(), nullptr, -1};

    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<SearchCtx*>(lp);
            if (!IsWindowVisible(hwnd) || IsHungAppWindow(hwnd)) return TRUE;

            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid == 0 || pid == c->selfPid) return TRUE;

            const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
            const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if ((style & WS_CHILD) != 0) return TRUE;
            if ((ex & WS_EX_TOOLWINDOW) != 0 && (ex & WS_EX_APPWINDOW) == 0) return TRUE;
            if ((ex & (WS_EX_NOACTIVATE | WS_EX_TRANSPARENT)) != 0 && (ex & WS_EX_APPWINDOW) == 0) return TRUE;
            if (GetWindow(hwnd, GW_OWNER) != nullptr && (ex & WS_EX_APPWINDOW) == 0) return TRUE;

            wchar_t cls[128]{};
            GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
            if (wcsncmp(cls, L"MacDock", 7) == 0 || wcsncmp(cls, L"GDI+", 4) == 0 ||
                IsExplorerShellAuxClass(cls) ||
                wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0 || wcscmp(cls, L"IME") == 0 ||
                wcscmp(cls, L"MSCTFIME UI") == 0 || wcscmp(cls, L"Tao Thread Event Target") == 0 ||
                wcscmp(cls, L"Winit Thread Event Target") == 0) {
                return TRUE;
            }

            const bool isUwpFrame = (wcscmp(cls, L"ApplicationFrameWindow") == 0);
            const bool isRdpWin = (_wcsicmp(cls, L"TscShellContainerClass") == 0 ||
                                   _wcsicmp(cls, L"TscShellAxHostClassName") == 0);

            DWORD cloaked = 0;
            if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
                // Item 10：放行当前虚拟桌面上最小化后被 Shell Cloak 的 UWP 窗口（如计算器）
                if (!(isUwpFrame && IsIconic(hwnd))) {
                    return TRUE;
                }
                winrt::com_ptr<IVirtualDesktopManager> vdm;
                if (SUCCEEDED(CoCreateInstance(CLSID_VirtualDesktopManager, nullptr, CLSCTX_INPROC_SERVER,
                                               IID_PPV_ARGS(vdm.put()))) &&
                    vdm) {
                    BOOL onCur = TRUE;
                    if (SUCCEEDED(vdm->IsWindowOnCurrentVirtualDesktop(hwnd, &onCur)) && !onCur) {
                        return TRUE;
                    }
                }
            }

            // 访达 (explorer.exe) 严格仅匹配真实文件资源管理器窗口 CabinetWClass，严禁误中系统隐藏壳窗导致点击访达无反应！
            if (c->ident->exeNameLower == L"explorer.exe" && wcscmp(cls, L"CabinetWClass") != 0) {
                return TRUE;
            }

            if (!IsIconic(hwnd)) {
                RECT rc{};
                if (!GetWindowRect(hwnd, &rc) || (rc.right - rc.left) < 120 || (rc.bottom - rc.top) < 80) {
                    return TRUE;
                }
            } else if (!isUwpFrame && !isRdpWin && !game_logic::IsKnownGameWindowClass(cls)) {
                // Item 10：放行无 WS_MINIMIZEBOX 的无边框/远程桌面/全屏游戏最小化窗口，改为按还原尺寸判定
                WINDOWPLACEMENT wp{sizeof(wp)};
                int nw = 0, nh = 0;
                if (GetWindowPlacement(hwnd, &wp)) {
                    nw = wp.rcNormalPosition.right - wp.rcNormalPosition.left;
                    nh = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top;
                }
                if ((style & WS_MINIMIZEBOX) == 0 && (ex & WS_EX_APPWINDOW) == 0 && (nw < 160 || nh < 100)) {
                    return TRUE;
                }
            }

            DWORD queryPid = pid;
            if (isUwpFrame) {
                struct UwpUnpack { DWORD framePid; DWORD childPid; } up{pid, 0};
                EnumChildWindows(
                    hwnd,
                    [](HWND ch, LPARAM lp) -> BOOL {
                        auto* u = reinterpret_cast<UwpUnpack*>(lp);
                        DWORD cp = 0;
                        GetWindowThreadProcessId(ch, &cp);
                        if (cp != 0 && cp != u->framePid) {
                            u->childPid = cp;
                            return FALSE;
                        }
                        return TRUE;
                    },
                    reinterpret_cast<LPARAM>(&up));
                if (up.childPid != 0) queryPid = up.childPid;
            }

            std::wstring exeLower;
            std::wstring aumidLower;
            if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, queryPid)) {
                wchar_t buf[MAX_PATH * 2]{};
                DWORD len = ARRAYSIZE(buf);
                if (QueryFullProcessImageNameW(hp, 0, buf, &len) && len > 0) {
                    exeLower = AppResolver::NormalizeLower(std::wstring(buf, len));
                }
                UINT32 aLen = 0;
                if (GetApplicationUserModelId(hp, &aLen, nullptr) == ERROR_INSUFFICIENT_BUFFER && aLen > 1) {
                    std::wstring rawAumid(aLen, L'\0');
                    if (GetApplicationUserModelId(hp, &aLen, rawAumid.data()) == ERROR_SUCCESS) {
                        while (!rawAumid.empty() && rawAumid.back() == L'\0') rawAumid.pop_back();
                        aumidLower = AppResolver::NormalizeLower(rawAumid);
                    }
                }
                CloseHandle(hp);
            }
            if (exeLower.empty()) {
                const std::wstring safePath = workarea_logic::QueryProcessImagePathSafe(queryPid);
                if (!safePath.empty()) exeLower = AppResolver::NormalizeLower(safePath);
            }
            // 读取窗口级 PKEY_AppUserModel_ID（兼容已挂起 detach 的最小化 UWP 窗口如计算器）
            if (aumidLower.empty()) {
                winrt::com_ptr<IPropertyStore> store;
                if (SUCCEEDED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(store.put()))) && store) {
                    PROPVARIANT pv;
                    PropVariantInit(&pv);
                    if (SUCCEEDED(store->GetValue(PKEY_AppUserModel_ID, &pv))) {
                        if (pv.vt == VT_LPWSTR && pv.pwszVal && pv.pwszVal[0]) {
                            aumidLower = AppResolver::NormalizeLower(pv.pwszVal);
                        }
                        PropVariantClear(&pv);
                    }
                }
            }

            wchar_t title[160]{};
            InternalGetWindowText(hwnd, title, ARRAYSIZE(title));
            if (!AppResolver::Matches(*c->ident, exeLower, aumidLower, title)) return TRUE;

            int score = IsIconic(hwnd) ? 80 : 100;
            if (title[0]) score += 15;
            if (c->ident->canonicalKey == L"wechat" || c->ident->exeNameLower == L"weixin.exe" ||
                c->ident->exeNameLower == L"wechat.exe") {
                WINDOWPLACEMENT wxWp{sizeof(wxWp)};
                RECT wxRc{};
                if (GetWindowPlacement(hwnd, &wxWp)) wxRc = wxWp.rcNormalPosition;
                else GetWindowRect(hwnd, &wxRc);
                const int wxW = wxRc.right - wxRc.left;
                const int wxH = wxRc.bottom - wxRc.top;
                if (tray_wake::IsWeChatSmallAuxiliaryWindow(L"weixin.exe", cls, title, true, wxW, wxH)) {
                    return TRUE;
                }
                if (tray_wake::IsWeChatTrueMainWindowCandidate(cls, title, wxW, wxH)) {
                    score += 120;
                } else {
                    // 微信主窗口若被关闭藏入托盘，仅有独立子聊天窗可见时不要跳过托盘主窗唤醒
                    return TRUE;
                }
            }
            if (score > c->bestScore) {
                c->bestScore = score;
                c->bestHwnd = hwnd;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    return ctx.bestHwnd;
}

}  // namespace

bool Launcher::MoveWindowToMonitorWorkArea(HWND hwnd, HMONITOR targetMonitor) {
    if (!hwnd || !IsWindow(hwnd) || !targetMonitor || IsHungAppWindow(hwnd)) return false;
    HMONITOR curMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (curMon == targetMonitor) return false;

    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(targetMonitor, &mi)) return false;
    const RECT& work = mi.rcWork;
    const int workW = std::max(320, static_cast<int>(work.right - work.left));
    const int workH = std::max(240, static_cast<int>(work.bottom - work.top));

    WINDOWPLACEMENT wp{sizeof(wp)};
    const bool hasWp = (GetWindowPlacement(hwnd, &wp) != FALSE);
    const bool wasIconic = (IsIconic(hwnd) != FALSE);
    // Item 13：跨屏恢复时同步尊重最小化前的 WPF_RESTORETOMAXIMIZED 标志，不丢失最大化态
    const bool wasZoomed =
        (IsZoomed(hwnd) != FALSE) || (wasIconic && hasWp && ((wp.flags & WPF_RESTORETOMAXIMIZED) != 0));

    RECT curRc{};
    int w = std::min(1180, static_cast<int>(workW * 0.78f));
    int h = std::min(760, static_cast<int>(workH * 0.80f));
    if (!wasZoomed && !wasIconic && GetWindowRect(hwnd, &curRc)) {
        w = std::clamp(static_cast<int>(curRc.right - curRc.left), 320, workW);
        h = std::clamp(static_cast<int>(curRc.bottom - curRc.top), 240, workH);
    } else if (hasWp) {
        const RECT& nr = wp.rcNormalPosition;
        if ((nr.right - nr.left) >= 240 && (nr.bottom - nr.top) >= 180) {
            w = std::clamp(static_cast<int>(nr.right - nr.left), 320, workW);
            h = std::clamp(static_cast<int>(nr.bottom - nr.top), 240, workH);
        }
    }

    const int nx = work.left + std::max(0, (workW - w) / 2);
    const int ny = work.top + std::max(0, (workH - h) / 2);

    AllowSetForegroundWindow(ASFW_ANY);
    if (wasZoomed || wasIconic) {
        ShowWindow(hwnd, SW_RESTORE);
    }
    SetWindowPos(hwnd, HWND_TOP, nx, ny, w, h, SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
    if (wasZoomed) {
        ShowWindowAsync(hwnd, SW_SHOWMAXIMIZED);
    }
    SetForegroundWindow(hwnd);
    return true;
}

bool Launcher::Launch(const std::wstring& target, const std::wstring& args, HMONITOR targetMonitor,
                      const std::wstring& appNameHint) {
    if (target.empty()) return false;
    const std::wstring expanded = Str::ExpandEnv(target);
    GrantCallerForegroundUnlock();

    // 1. 文件夹、系统协议 (ms-settings: 等)、特殊 Shell 目录或普通文档/图片文件：
    //    直接按系统关联程序打开（绝不拿文件名误匹配到微信/QQ/设置等已运行软件！），并支持副屏自动迁屏。
    const bool isProtocolOrDir = IsProtocolOrShellFolderTarget(expanded);
    const bool isDataFile = !isProtocolOrDir && IsRegularDataFile(expanded);
    if (isProtocolOrDir || isDataFile) {
        const bool isFolder =
            (_wcsnicmp(expanded.c_str(), L"shell:", 6) == 0) ||
            ((GetFileAttributesW(expanded.c_str()) != INVALID_FILE_ATTRIBUTES) &&
             ((GetFileAttributesW(expanded.c_str()) & FILE_ATTRIBUTE_DIRECTORY) != 0));
        auto preSnap = SnapshotVisibleTopWindows();
        const std::wstring workDir = isDataFile ? Str::ParentDirectory(expanded) : L"";
        const std::wstring argsCopy = args;
        std::thread([expanded, argsCopy, workDir]() {
            const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            AllowSetForegroundWindow(ASFW_ANY);
            if (!TryShellExecute(expanded, argsCopy, workDir, nullptr)) {
                TryShellExecute(expanded, argsCopy, workDir, L"open");
            }
            if (SUCCEEDED(hrCo)) CoUninitialize();
        }).detach();
        if (targetMonitor || isFolder) {
            ResolvedAppIdentity emptyIdent;
            RelocateNewWindowToMonitorAsync(emptyIdent, std::move(preSnap), targetMonitor, isFolder);
        }
        return true;
    }

    const ResolvedAppIdentity ident = AppResolver::ResolveConfigTarget(expanded, appNameHint);
    // Steam 子进程 steamwebhelper.exe 与 Windhawk 子目录 UI\windhawk.exe 自动归一到可直启主程序
    {
        const std::wstring steamFixed = tray_wake::NormalizeSteamExePath(expanded);
        if (steamFixed != expanded && GetFileAttributesW(steamFixed.c_str()) != INVALID_FILE_ATTRIBUTES) {
            LOG(L"Launcher::Launch normalized steam helper -> %s", steamFixed.c_str());
            return Launch(steamFixed, args, targetMonitor, appNameHint.empty() ? L"Steam" : appNameHint);
        }
        const std::wstring whFixed = tray_wake::NormalizeWindhawkExePath(expanded);
        if (whFixed != expanded && GetFileAttributesW(whFixed.c_str()) != INVALID_FILE_ATTRIBUTES) {
            LOG(L"Launcher::Launch normalized windhawk -> %s", whFixed.c_str());
            return Launch(whFixed, args, targetMonitor, appNameHint.empty() ? L"Windhawk" : appNameHint);
        }
    }
    LOG(L"Launcher::Launch target=%s hint=%s key=%s exe=%s", expanded.c_str(), appNameHint.c_str(),
        ident.canonicalKey.c_str(), ident.exeNameLower.c_str());

    // 1.5 访达 (explorer.exe) 专属快路径：若有真实文件资源管理器 CabinetWClass 则前置（跨屏时迁移至点击屏），
    //     若无则直接打开「此电脑 / 指定路径」，彻底杜绝命中 explorer 隐藏壳窗导致点击无反应！
    if (ident.exeNameLower == L"explorer.exe") {
        if (args.empty()) {
            if (HWND existingExplorer = FindExistingVisibleAppWindowForIdentity(ident)) {
                LOG(L"Launcher::Launch [Explorer CabinetWClass]: hwnd=0x%p", existingExplorer);
                return ActivateWindow(existingExplorer, targetMonitor);
            }
        }
        auto preSnap = SnapshotVisibleTopWindows();
        const std::wstring explorerArg = args.empty() ? L"shell:MyComputerFolder" : args;
        std::thread([explorerArg]() {
            const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            AllowSetForegroundWindow(ASFW_ANY);
            if (!TryShellExecute(L"explorer.exe", explorerArg, L"", nullptr)) {
                TryShellExecute(L"explorer.exe", explorerArg, L"", L"open");
            }
            if (SUCCEEDED(hrCo)) CoUninitialize();
        }).detach();
        RelocateNewWindowToMonitorAsync(ident, std::move(preSnap), targetMonitor, true);
        return true;
    }

    // 检查 .lnk 快捷方式是否自带自定义命令行参数，及是否为通用解释器宿主（避免劫持带参个人程序导致打开空白！）
    bool lnkHasCustomArgs = false;
    if (expanded.size() > 4 && _wcsicmp(expanded.c_str() + expanded.size() - 4, L".lnk") == 0 &&
        GetFileAttributesW(expanded.c_str()) != INVALID_FILE_ATTRIBUTES) {
        winrt::com_ptr<IShellLinkW> slChk;
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(slChk.put()))) &&
            slChk) {
            winrt::com_ptr<IPersistFile> pfChk;
            if (SUCCEEDED(slChk->QueryInterface(IID_PPV_ARGS(pfChk.put()))) && pfChk &&
                SUCCEEDED(pfChk->Load(expanded.c_str(), STGM_READ))) {
                wchar_t argBuf[256]{};
                if (SUCCEEDED(slChk->GetArguments(argBuf, ARRAYSIZE(argBuf))) && argBuf[0] != L'\0') {
                    lnkHasCustomArgs = true;
                }
            }
        }
    }
    const bool isGenericRuntimeHost =
        (ident.exeNameLower == L"python.exe" || ident.exeNameLower == L"pythonw.exe" ||
         ident.exeNameLower == L"node.exe" || ident.exeNameLower == L"java.exe" ||
         ident.exeNameLower == L"javaw.exe" || ident.exeNameLower == L"dotnet.exe" ||
         ident.exeNameLower == L"electron.exe" || ident.exeNameLower == L"cmd.exe" ||
         ident.exeNameLower == L"powershell.exe" || ident.exeNameLower == L"pwsh.exe" ||
         ident.exeNameLower == L"wscript.exe" || ident.exeNameLower == L"cscript.exe");

    // 2. 无特殊命令行参数且非通用解释器宿主/带参快捷方式时，检测目标软件是否已经在桌面打开/最小化，或已在系统托盘后台驻留运行
    if (args.empty() && !lnkHasCustomArgs && !isGenericRuntimeHost) {
        // 2A. 若该软件已有可见或最小化在任务栏的主窗口（如 Antigravity / 微信 / 抖音 / Chrome / WPS 已打开），直接前置恢复！
        if (HWND existingHwnd = FindExistingVisibleAppWindowForIdentity(ident)) {
            LOG(L"Launcher::Launch [ExistingVisibleWindow]: %s hwnd=0x%p", expanded.c_str(), existingHwnd);
            return ActivateWindow(existingHwnd, targetMonitor);
        }

        // 2B. 若该软件正隐藏在系统托盘后台运行，统一走严格匹配 MatchesTrayApp 唤醒，绝不因短 pinKey("qq") 误唤醒 QQ！
        //     防线（需求 2/4）：MSIX 封装应用（如 ChatGPT）、WPS 及 Electron 单实例（飞书/VS Code）
        //     禁止被后台托盘缓存劫持绕过原生单实例/AppsFolder 激活，防止裸启 WindowsApps 或强显隐藏壳窗导致无法操作/黑屏闪退！
        const bool isProtectedAppsFolderOrMsix =
            (_wcsnicmp(expanded.c_str(), L"shell:AppsFolder\\", 17) == 0) ||
            tray_wake::IsMsixProtectedExePath(ident.exePathLower) ||
            ident.exeNameLower == L"chatgpt.exe";
        const bool preferNativeSingleInstanceLaunch =
            isProtectedAppsFolderOrMsix ||
            ident.canonicalKey == L"wps" ||
            ident.canonicalKey == L"windhawk" ||
            ident.exeNameLower == L"windhawk.exe" ||
            ident.exeNameLower == L"wps.exe" || ident.exeNameLower == L"ksolaunch.exe" ||
            ident.exeNameLower == L"wpsoffice.exe" || ident.exeNameLower == L"et.exe" ||
            ident.exeNameLower == L"wpp.exe" || ident.exeNameLower == L"code.exe" ||
            tray_wake::IsElectronSingleInstanceRelaunchPreferred(ident.exeNameLower, ident.canonicalKey);

        if (!preferNativeSingleInstanceLaunch) {
            const auto bgApps = TrayBridge::GetCachedBackgroundApps();
            for (const auto& bg : bgApps) {
                if (AppResolver::MatchesTrayApp(ident, bg.exePath, bg.name, bg.pinKey)) {
                    LOG(L"Launcher::Launch [WakeBackgroundTray]: %s -> %s", expanded.c_str(), bg.name.c_str());
                    auto preSnap = SnapshotVisibleTopWindows();
                    const bool ok = TrayBridge::ActivateOrLaunchBackgroundApp(bg);
                    if (ok) {
                        RelocateNewWindowToMonitorAsync(ident, std::move(preSnap), targetMonitor, false);
                    }
                    return ok;
                }
            }
        }

        // 2C. 实时兜底保护（覆盖 QQ / 微信 / 千牛 / QQ音乐 / 网易云 / 酷狗 / 钉钉 / 企业微信 / 百度网盘 / 迅雷 / 抖音 / WorkBuddy）：
        //     收集同家族全部存活 PID（绝不因 break 在首个渲染子进程 PID 上而漏掉真正的主窗进程！），唤醒隐藏主窗！
        //     注：WPS、飞书（Electron 单实例）与 MSIX（ChatGPT）已由上方放行原生单实例/AppsFolder 激活，不再强拐进 TrayBridge！
        const std::wstring& exLow = ident.exeNameLower;
        const bool isLiveTrayCandidate =
            !preferNativeSingleInstanceLaunch &&
            (ident.canonicalKey == L"qq" || ident.canonicalKey == L"tim" ||
             ident.canonicalKey == L"wechat" || ident.canonicalKey == L"aliworkbench" ||
             ident.canonicalKey == L"cloudmusic" ||
             ident.canonicalKey == L"qqmusic" || ident.canonicalKey == L"douyin" ||
             ident.canonicalKey == L"workbuddy" || ident.canonicalKey == L"telegram" ||
             ident.canonicalKey == L"dingtalk" ||
             exLow == L"weixin.exe" || exLow == L"wechat.exe" || exLow == L"qq.exe" ||
             exLow == L"tim.exe" || exLow == L"aliworkbench.exe" || exLow == L"qianniu.exe" ||
             exLow == L"aliim.exe" || exLow == L"discord.exe" ||
             exLow == L"clash-verge.exe" || exLow == L"clash.exe" || exLow == L"flclash.exe" ||
             exLow == L"mihomo-party.exe" || exLow == L"v2rayn.exe" || exLow == L"karing.exe" ||
             exLow == L"qqmusic.exe" || exLow == L"cloudmusic.exe" || exLow == L"kugou.exe" ||
             exLow == L"kugou7.exe" || exLow == L"kwmusic.exe" || exLow == L"kuwomusic.exe" ||
             exLow == L"sodamusic.exe" || exLow == L"qishui.exe" || exLow == L"soda.exe" ||
             exLow == L"spotify.exe" || exLow == L"lx-music-desktop.exe" || exLow == L"yesplaymusic.exe" ||
             exLow == L"foobar2000.exe" || exLow == L"musicbee.exe" || exLow == L"aimp.exe" ||
             exLow == L"dingtalk.exe" ||
             exLow == L"wxwork.exe" || exLow == L"telegram.exe" ||
             exLow == L"baidunetdisk.exe" || exLow == L"thunder.exe" ||
             exLow == L"doubao.exe" || exLow == L"wegame.exe" ||
             exLow == L"steam.exe" || exLow == L"steamwebhelper.exe" ||
             ident.canonicalKey == L"pddworkbench" || tray_wake::IsPddMerchantExeName(exLow) ||
             ident.canonicalKey == L"360safe" || ident.canonicalKey == L"360sd" ||
             ident.canonicalKey == L"leagueoflegends_client" ||
             exLow == L"leagueclient.exe" || exLow == L"leagueclientux.exe");
        if (isLiveTrayCandidate) {
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
            if (snap != INVALID_HANDLE_VALUE) {
                PROCESSENTRY32W pe{sizeof(pe)};
                std::vector<DWORD> foundPids;
                std::wstring foundExePath;
                if (Process32FirstW(snap, &pe)) {
                    do {
                        if (pe.th32ProcessID <= 4) continue;
                        const std::wstring nmLow = AppResolver::NormalizeLower(pe.szExeFile);
                        const bool match =
                            (ident.canonicalKey == L"qq" && nmLow == L"qq.exe") ||
                            (ident.canonicalKey == L"tim" && nmLow == L"tim.exe") ||
                            (ident.canonicalKey == L"wechat" && (nmLow == L"weixin.exe" || nmLow == L"wechat.exe")) ||
                            (ident.canonicalKey == L"cloudmusic" && nmLow == L"cloudmusic.exe") ||
                            (ident.canonicalKey == L"qqmusic" && nmLow == L"qqmusic.exe") ||
                            (ident.canonicalKey == L"douyin" && (nmLow == L"douyin.exe" || nmLow == L"douyin_tray.exe")) ||
                            (ident.canonicalKey == L"workbuddy" && nmLow == L"workbuddy.exe") ||
                            (ident.canonicalKey == L"telegram" && nmLow == L"telegram.exe") ||
                            (ident.canonicalKey == L"feishu" && (nmLow == L"feishu.exe" || nmLow == L"lark.exe")) ||
                            (ident.canonicalKey == L"dingtalk" && nmLow == L"dingtalk.exe") ||
                            (ident.canonicalKey == L"pddworkbench" && tray_wake::IsPddMerchantExeName(nmLow)) ||
                            (ident.canonicalKey == L"steam" && (nmLow == L"steam.exe" || nmLow == L"steamwebhelper.exe")) ||
                            (ident.canonicalKey == L"360safe" && (nmLow == L"360safe.exe" || nmLow == L"360tray.exe")) ||
                            (ident.canonicalKey == L"360sd" && (nmLow == L"360sd.exe" || nmLow == L"360sdtray.exe")) ||
                            (ident.canonicalKey == L"aliworkbench" &&
                             (nmLow == L"aliworkbench.exe" || nmLow == L"qianniu.exe" || nmLow == L"aliim.exe")) ||
                            (ident.canonicalKey == L"wps" &&
                             (nmLow == L"wps.exe" || nmLow == L"wpsoffice.exe" || nmLow == L"et.exe" ||
                              nmLow == L"wpp.exe")) ||
                            (ident.canonicalKey == L"leagueoflegends_client" &&
                             (nmLow == L"leagueclientux.exe" || nmLow == L"leagueclient.exe")) ||
                            (!exLow.empty() && nmLow == exLow);
                        if (match) {
                            foundPids.push_back(pe.th32ProcessID);
                            if (foundExePath.empty()) {
                                foundExePath = workarea_logic::QueryProcessImagePathSafe(pe.th32ProcessID);
                            }
                        }
                    } while (Process32NextW(snap, &pe));
                }
                CloseHandle(snap);
                if (!foundPids.empty()) {
                    BackgroundTrayApp liveBg;
                    liveBg.pid = foundPids.front();
                    liveBg.pids = std::move(foundPids);
                    liveBg.exePath = !foundExePath.empty() ? foundExePath : expanded;
                    liveBg.name = !ident.displayName.empty() ? ident.displayName : AppResolver::FriendlyNameForPath(liveBg.exePath);
                    liveBg.pinKey = (ident.canonicalKey == L"wechat") ? L"weixin"
                                    : (!ident.canonicalKey.empty() ? ident.canonicalKey : exLow);
                    LOG(L"Launcher::Launch [LiveProcessWake]: %s -> pid=%lu count=%zu exe=%s",
                        expanded.c_str(), liveBg.pid, liveBg.pids.size(), liveBg.exePath.c_str());
                    auto preSnap = SnapshotVisibleTopWindows();
                    const bool ok = TrayBridge::ActivateOrLaunchBackgroundApp(liveBg);
                    if (ok) {
                        RelocateNewWindowToMonitorAsync(ident, std::move(preSnap), targetMonitor, false);
                    }
                    return ok;
                }
            }
        }
    }

    auto preLaunchSnap = SnapshotVisibleTopWindows();

    // 3. 目标软件尚未运行（冷启动）：
    if (_wcsnicmp(expanded.c_str(), L"shell:AppsFolder\\", 17) == 0) {
        const std::wstring rawAumid = expanded.substr(17);
        std::wstring resolvedExe;
        std::wstring appsArgs;
        AppResolver::ResolveAppsFolderLaunchInfo(rawAumid, resolvedExe, appsArgs);
        const std::wstring argsCopy = args;
        std::wstring cleanUserArgs = argsCopy;
        if (!cleanUserArgs.empty() && AppResolver::IsBrowserPwaCommandLine(cleanUserArgs)) {
            std::wstring cmdExe, cmdArgs;
            if (AppResolver::SplitCommandLineExeAndArgs(cleanUserArgs, cmdExe, cmdArgs) &&
                AppResolver::IsBrowserProxyExe(cmdExe)) {
                if (resolvedExe.empty() && GetFileAttributesW(cmdExe.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    resolvedExe = cmdExe;
                }
                cleanUserArgs = cmdArgs;
            }
        }
        const std::wstring resolvedLow = AppResolver::NormalizeLower(resolvedExe);
        const bool isProtectedMsixExe = (resolvedLow.find(L"\\windowsapps\\") != std::wstring::npos);
        const bool isBrowserPwa =
            AppResolver::IsBrowserPwaAumid(rawAumid, resolvedExe) || AppResolver::IsBrowserProxyExe(resolvedExe);
        const std::wstring effectiveArgs = !appsArgs.empty() ? appsArgs : cleanUserArgs;

        // 严禁对 Edge/Chrome PWA（msedge_proxy.exe / chrome_proxy.exe）无参数裸启（否则会直接打开浏览器首页！）：
        // 若解析出了目标 .exe 与完整参数（--profile-directory=... --app-id=...），直接带完整参数启动；
        // 若为 PWA 但未解析出参数，则必须走 FOLDERID_AppsFolder 原生 PIDL 激活（由 Shell 保留快捷方式完整参数）！
        const bool allowDirectExe =
            !resolvedExe.empty() && !isProtectedMsixExe &&
            GetFileAttributesW(resolvedExe.c_str()) != INVALID_FILE_ATTRIBUTES &&
            (!isBrowserPwa || !effectiveArgs.empty());

        if (allowDirectExe) {
            const std::wstring exeWorkDir = Str::ParentDirectory(resolvedExe);
            std::thread([resolvedExe, rawAumid, effectiveArgs, argsCopy, exeWorkDir, isBrowserPwa]() {
                const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                AllowSetForegroundWindow(ASFW_ANY);
                if (!TryShellExecute(resolvedExe, effectiveArgs, exeWorkDir, nullptr) &&
                    !TryShellExecute(resolvedExe, effectiveArgs, exeWorkDir, L"open")) {
                    TryLaunchAppsFolderItemNatively(rawAumid, isBrowserPwa ? L"" : argsCopy);
                }
                if (SUCCEEDED(hrCo)) CoUninitialize();
            }).detach();
            RelocateNewWindowToMonitorAsync(ident, std::move(preLaunchSnap), targetMonitor, false);
            return true;
        }

        // 关键修复：必须在 STA (COINIT_APARTMENTTHREADED) 线程中执行 FOLDERID_AppsFolder PIDL / UWP 激活，
        // 彻底根治 Win32 AppID（如 WorkBuddy.WorkBuddy / BiliBiliPC / QQ / AutoGenerated）与 Edge/Chrome PWA 单击无反应或错开首页问题！
        std::thread([rawAumid, argsCopy, isBrowserPwa]() {
            const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            AllowSetForegroundWindow(ASFW_ANY);
            if (!TryLaunchAppsFolderItemNatively(rawAumid, isBrowserPwa ? L"" : argsCopy) && isBrowserPwa &&
                !argsCopy.empty()) {
                // 兜底：若该 PWA 未注册开始菜单项，但配置 args 保存了完整 RelaunchCommand，直接按指令拉起
                std::wstring fallbackExe, fallbackArgs;
                if (AppResolver::SplitCommandLineExeAndArgs(argsCopy, fallbackExe, fallbackArgs) &&
                    GetFileAttributesW(fallbackExe.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    const std::wstring wd = Str::ParentDirectory(fallbackExe);
                    if (!TryShellExecute(fallbackExe, fallbackArgs, wd, nullptr)) {
                        TryShellExecute(fallbackExe, fallbackArgs, wd, L"open");
                    }
                }
            }
            if (SUCCEEDED(hrCo)) CoUninitialize();
        }).detach();
        RelocateNewWindowToMonitorAsync(ident, std::move(preLaunchSnap), targetMonitor, false);
        return true;
    }

    // 4. .lnk 快捷方式或普通 .exe 可执行文件：
    const bool isLnk = (expanded.size() > 4 && _wcsicmp(expanded.c_str() + expanded.size() - 4, L".lnk") == 0);
    const std::wstring workDir = isLnk ? L"" : Str::ParentDirectory(expanded);
    const std::wstring argsCopy = args;

    if (GetFileAttributesW(expanded.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::thread([expanded, argsCopy, workDir]() {
            const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            AllowSetForegroundWindow(ASFW_ANY);
            if (!TryShellExecute(expanded, argsCopy, workDir, nullptr)) {
                TryShellExecute(expanded, argsCopy, workDir, L"open");
            }
            if (SUCCEEDED(hrCo)) CoUninitialize();
        }).detach();
        RelocateNewWindowToMonitorAsync(ident, std::move(preLaunchSnap), targetMonitor, false);
        return true;
    }

    if (TryShellExecute(expanded, args, workDir, nullptr) || TryShellExecute(expanded, args, workDir, L"open")) {
        RelocateNewWindowToMonitorAsync(ident, std::move(preLaunchSnap), targetMonitor, false);
        return true;
    }

    LOG(L"Launcher: failed to launch (%lu) %s", GetLastError(), expanded.c_str());
    return false;
}

bool Launcher::OpenFilesWithApp(const std::wstring& appTarget, const std::vector<std::wstring>& files,
                                HMONITOR targetMonitor) {
    if (appTarget.empty() || files.empty()) return false;
    const std::wstring expanded = Str::ExpandEnv(appTarget);

    // 拼接安全带引号的文件路径参数，兼容空格、内部引号与末尾反斜杠（防 "D:\" 转义闭引号吞掉后续参数）
    auto buildQuotedArgs = [](const std::vector<std::wstring>& list) -> std::wstring {
        std::wstring out;
        for (const auto& f : list) {
            if (f.empty()) continue;
            if (!out.empty()) out.push_back(L' ');
            out.push_back(L'"');
            size_t pendingSlashes = 0;
            for (wchar_t ch : f) {
                if (ch == L'\\') {
                    ++pendingSlashes;
                } else if (ch == L'"') {
                    out.append(pendingSlashes * 2 + 1, L'\\');
                    out.push_back(L'"');
                    pendingSlashes = 0;
                } else {
                    if (pendingSlashes > 0) {
                        out.append(pendingSlashes, L'\\');
                        pendingSlashes = 0;
                    }
                    out.push_back(ch);
                }
            }
            if (pendingSlashes > 0) {
                out.append(pendingSlashes * 2, L'\\');
            }
            out.push_back(L'"');
        }
        return out;
    };
    const std::wstring fileArgs = buildQuotedArgs(files);
    if (fileArgs.empty()) return false;

    const ResolvedAppIdentity ident = AppResolver::ResolveConfigTarget(expanded);
    auto preSnap = targetMonitor ? SnapshotVisibleTopWindows() : std::unordered_set<HWND>{};
    LOG(L"Launcher::OpenFilesWithApp target=%s count=%zu", expanded.c_str(), files.size());

    // 0. 访达 (explorer.exe / shell:AppsFolder\Microsoft.Windows.Explorer) 专属快路径：
    //    拖入文件夹直接打开，拖入文件则资源管理器定位选中！
    const std::wstring expLow = AppResolver::NormalizeLower(expanded);
    if (ident.exeNameLower == L"explorer.exe" ||
        expLow == L"shell:appsfolder\\microsoft.windows.explorer") {
        const std::wstring first = files.front();
        const DWORD attr = GetFileAttributesW(first.c_str());
        const bool isDir = (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
        const std::wstring arg = isDir ? (L"\"" + first + L"\"") : (L"/select,\"" + first + L"\"");
        std::thread([arg]() {
            const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            AllowSetForegroundWindow(ASFW_ANY);
            TryShellExecute(L"explorer.exe", arg, L"", nullptr);
            if (SUCCEEDED(hrCo)) CoUninitialize();
        }).detach();
        if (targetMonitor) {
            RelocateNewWindowToMonitorAsync(ident, std::move(preSnap), targetMonitor, true);
        }
        return true;
    }

    // 1. shell:AppsFolder\<AUMID>：
    //    关键修复：非受保护 MSIX 的普通 Win32 桌面应用（微信/QQ/Telegram/WorkBuddy/哔哩哔哩/抖音/WPS/百度网盘等）
    //    若先调 ActivateForFile 会静默吞掉文件路径参数！必须优先用解析出的真实 resolvedExe + fileArgs 直接启动，
    //    仅对真正受保护的 UWP/MSIX 应用（WindowsApps 目录或无 exe）走 IApplicationActivationManager::ActivateForFile！
    if (_wcsnicmp(expanded.c_str(), L"shell:AppsFolder\\", 17) == 0) {
        const std::wstring rawAumid = expanded.substr(17);
        const std::wstring resolvedExe = AppResolver::ResolveAppsFolderExePath(rawAumid);
        const std::wstring resolvedLow = AppResolver::NormalizeLower(resolvedExe);
        const bool isProtectedMsix = (resolvedLow.find(L"\\windowsapps\\") != std::wstring::npos);

        if (!resolvedExe.empty() && !isProtectedMsix &&
            GetFileAttributesW(resolvedExe.c_str()) != INVALID_FILE_ATTRIBUTES) {
            const std::wstring workDir = Str::ParentDirectory(resolvedExe);
            LOG(L"Launcher::OpenFilesWithApp [AppsFolder->Win32Exe] aumid=%s exe=%s",
                rawAumid.c_str(), resolvedExe.c_str());
            std::thread([resolvedExe, fileArgs, workDir]() {
                const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                AllowSetForegroundWindow(ASFW_ANY);
                if (!TryShellExecute(resolvedExe, fileArgs, workDir, nullptr)) {
                    TryShellExecute(resolvedExe, fileArgs, workDir, L"open");
                }
                if (SUCCEEDED(hrCo)) CoUninitialize();
            }).detach();
            if (targetMonitor) {
                RelocateNewWindowToMonitorAsync(ident, std::move(preSnap), targetMonitor, false);
            }
            return true;
        }

        std::thread([rawAumid, resolvedExe, isProtectedMsix, files, fileArgs]() {
            AllowSetForegroundWindow(ASFW_ANY);
            const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            bool ok = false;
            winrt::com_ptr<IApplicationActivationManager> aam;
            if (SUCCEEDED(CoCreateInstance(CLSID_ApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER,
                                           IID_PPV_ARGS(aam.put()))) &&
                aam) {
                std::vector<PCIDLIST_ABSOLUTE> pidls;
                pidls.reserve(files.size());
                for (const auto& f : files) {
                    PIDLIST_ABSOLUTE pidl = nullptr;
                    if (SUCCEEDED(SHParseDisplayName(f.c_str(), nullptr, &pidl, 0, nullptr)) && pidl) {
                        pidls.push_back(pidl);
                    }
                }
                if (!pidls.empty()) {
                    winrt::com_ptr<IShellItemArray> sia;
                    if (SUCCEEDED(SHCreateShellItemArrayFromIDLists(
                            static_cast<UINT>(pidls.size()), pidls.data(), sia.put())) &&
                        sia) {
                        DWORD pid = 0;
                        const HRESULT hrAct = aam->ActivateForFile(rawAumid.c_str(), sia.get(), L"open", &pid);
                        ok = SUCCEEDED(hrAct);
                        LOG(L"Launcher::OpenFilesWithApp [ActivateForFile] aumid=%s hr=0x%08X pid=%lu",
                            rawAumid.c_str(), static_cast<unsigned>(hrAct), static_cast<unsigned long>(pid));
                    }
                    for (auto* p : pidls) CoTaskMemFree(const_cast<PIDLIST_ABSOLUTE>(p));
                }
            }
            if (!ok && !resolvedExe.empty() && !isProtectedMsix &&
                GetFileAttributesW(resolvedExe.c_str()) != INVALID_FILE_ATTRIBUTES) {
                const std::wstring workDir = Str::ParentDirectory(resolvedExe);
                if (!TryShellExecute(resolvedExe, fileArgs, workDir, nullptr)) {
                    TryShellExecute(resolvedExe, fileArgs, workDir, L"open");
                }
            }
            if (SUCCEEDED(hrCo)) CoUninitialize();
        }).detach();
        if (targetMonitor) {
            RelocateNewWindowToMonitorAsync(ident, std::move(preSnap), targetMonitor, false);
        }
        return true;
    }

    // 2. .lnk 快捷方式：必须解析到真实 .exe 并保留原有快捷方式参数，避免 Windows Shell 忽略传给 .lnk 的 lpParameters！
    std::wstring launchExe = expanded;
    std::wstring extraPrefixArgs;
    if (expanded.size() > 4 && _wcsicmp(expanded.c_str() + expanded.size() - 4, L".lnk") == 0) {
        const std::wstring resolved = ResolveShortcutTarget(expanded);
        if (!resolved.empty() && GetFileAttributesW(resolved.c_str()) != INVALID_FILE_ATTRIBUTES) {
            launchExe = resolved;
        }
        winrt::com_ptr<IShellLinkW> sl;
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(sl.put()))) &&
            sl) {
            winrt::com_ptr<IPersistFile> pf;
            if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(pf.put()))) && pf &&
                SUCCEEDED(pf->Load(expanded.c_str(), STGM_READ))) {
                wchar_t argBuf[1024]{};
                if (SUCCEEDED(sl->GetArguments(argBuf, ARRAYSIZE(argBuf))) && argBuf[0]) {
                    extraPrefixArgs = argBuf;
                }
            }
        }
    }

    // 3. 访达 (explorer.exe)：拖入文件夹直接打开文件夹，拖入文件则定位选中
    const std::wstring fnLow =
        AppResolver::NormalizeLower(std::filesystem::path(launchExe).filename().wstring());
    if (fnLow == L"explorer.exe") {
        const std::wstring first = files.front();
        const DWORD attr = GetFileAttributesW(first.c_str());
        const bool isDir = (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
        const std::wstring arg = isDir ? (L"\"" + first + L"\"") : (L"/select,\"" + first + L"\"");
        std::thread([arg]() {
            const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            AllowSetForegroundWindow(ASFW_ANY);
            TryShellExecute(L"explorer.exe", arg, L"", nullptr);
            if (SUCCEEDED(hrCo)) CoUninitialize();
        }).detach();
        if (targetMonitor) {
            RelocateNewWindowToMonitorAsync(ident, std::move(preSnap), targetMonitor, true);
        }
        return true;
    }

    const std::wstring fullArgs = extraPrefixArgs.empty() ? fileArgs : (extraPrefixArgs + L" " + fileArgs);
    const std::wstring workDir = Str::ParentDirectory(launchExe);
    std::thread([launchExe, fullArgs, workDir]() {
        const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        AllowSetForegroundWindow(ASFW_ANY);
        if (!TryShellExecute(launchExe, fullArgs, workDir, nullptr)) {
            TryShellExecute(launchExe, fullArgs, workDir, L"open");
        }
        if (SUCCEEDED(hrCo)) CoUninitialize();
    }).detach();
    if (targetMonitor) {
        RelocateNewWindowToMonitorAsync(ident, std::move(preSnap), targetMonitor, false);
    }
    return true;
}

bool Launcher::ActivateWindow(HWND hwnd, HMONITOR targetMonitor, bool forceMaximize) {
    // 关键铁律：严禁对不可见窗口 (!IsWindowVisible) 执行 SetWindowPos(HWND_TOP) 或 SetForegroundWindow，
    // 防止把焦点交给隐藏后台窗口或破坏 Qt6 / Electron / Chromium 内部窗口可见性状态机！
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsHungAppWindow(hwnd)) return false;

    AllowSetForegroundWindow(ASFW_ANY);

    HWND target = hwnd;
    if (!IsWindowEnabled(hwnd)) {
        HWND popup = GetLastActivePopup(hwnd);
        if (popup && popup != hwnd && IsWindow(popup) && IsWindowVisible(popup) && IsWindowEnabled(popup)) {
            const LONG_PTR pEx = GetWindowLongPtrW(popup, GWL_EXSTYLE);
            if ((pEx & (WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW)) == 0) {
                target = popup;
            }
        }
    }

    wchar_t cls[96]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    const bool isUwpFrame = (wcscmp(cls, L"ApplicationFrameWindow") == 0);
    const bool isKnownGameWin = game_logic::IsKnownGameWindowClass(cls);
    const bool isWeChatOrQtWin = (wcscmp(cls, L"mmui::MainWindow") == 0 ||
                                  wcscmp(cls, L"WeChatMainWndForPC") == 0 ||
                                  wcsncmp(cls, L"Qt", 2) == 0);
    // 需求 4 防线：Electron/Chromium (VS Code / ChatGPT / 飞书)、UWP/MSIX 与 WPS 主窗
    // 均使用硬件加速 DirectComposition/ANGLE/Qt 渲染管线，严禁 TOPMOST/NOTOPMOST 震荡与二次 SwitchToThisWindow 叠发！
    const bool isModernGpuApp = isWeChatOrQtWin || isUwpFrame ||
                                (wcscmp(cls, L"Chrome_WidgetWin_1") == 0) ||
                                (wcsncmp(cls, L"KSO", 3) == 0) ||
                                (wcsstr(cls, L"WPS") != nullptr) ||
                                (wcsstr(cls, L"OpusApp") != nullptr);

    DWORD targetPid = 0;
    const DWORD targetTid = GetWindowThreadProcessId(target, &targetPid);
    if (targetPid != 0) AllowSetForegroundWindow(targetPid);

    // Item 10 + Item 13 + v3.5.5 + v3.6.1 关键修复：
    // 1) 最大化窗口最小化后带有 WPF_RESTORETOMAXIMIZED 标志，无边框游戏窗口 (RiotWindowClass) 禁止强行加 SW_SHOWMAXIMIZED 破坏全屏表面；
    // 2) 微信 4.x (mmui::MainWindow / Qt6) 最小化恢复优先发送标准 WM_SYSCOMMAND(SC_RESTORE) 让 Qt 内部状态机完整同步，
    //    彻底根治「固定在 Dock 的微信最小化后点击弹出即消失」缺陷！
    const bool wasIconic = (IsIconic(hwnd) != FALSE);
    bool restoreToMaximized = forceMaximize && !isKnownGameWin;
    if (wasIconic || (restoreToMaximized && !IsZoomed(hwnd))) {
        if (!restoreToMaximized && !isKnownGameWin) {
            WINDOWPLACEMENT wp{sizeof(wp)};
            if (GetWindowPlacement(hwnd, &wp) && (wp.flags & WPF_RESTORETOMAXIMIZED) != 0) {
                restoreToMaximized = true;
            }
        }
        const int showCmd = restoreToMaximized ? SW_SHOWMAXIMIZED : SW_RESTORE;
        DWORD_PTR probeRes = 0;
        if ((isWeChatOrQtWin || isModernGpuApp) && wasIconic) {
            // 微信 Qt6、QQ NT (Chrome_WidgetWin_1) 与拼多多商家版等现代 Electron/CEF/UWP 窗口最小化恢复时，
            // 必须优先发送非阻塞 WM_SYSCOMMAND(SC_RESTORE/SC_MAXIMIZE) 让框架状态机与渲染管线完整解挂！
            const WPARAM sysCmd = restoreToMaximized ? SC_MAXIMIZE : SC_RESTORE;
            SendMessageTimeoutW(hwnd, WM_SYSCOMMAND, sysCmd, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 80, &probeRes);
            if (IsIconic(hwnd)) {
                ShowWindowAsync(hwnd, showCmd);
            }
        } else if (SendMessageTimeoutW(hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 25, &probeRes) != 0) {
            ShowWindow(hwnd, showCmd);
        } else {
            ShowWindowAsync(hwnd, showCmd);
        }
    }

    if (targetMonitor && target == hwnd && MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) != targetMonitor) {
        MoveWindowToMonitorWorkArea(hwnd, targetMonitor);
        return true;
    }

    HWND curFg = GetForegroundWindow();
    const DWORD fgTid = curFg ? GetWindowThreadProcessId(curFg, nullptr) : 0;
    const DWORD selfTid = GetCurrentThreadId();
    const bool targetHung = (IsHungAppWindow(target) != FALSE);
    const bool fgHung = (curFg && IsHungAppWindow(curFg) != FALSE);
    // 防止对 QQ NT 等现代 Electron 渲染线程跨进程 AttachThreadInput 诱发输入队列锁死
    const bool allowAttachInput = !targetHung && !fgHung && !(isModernGpuApp && !wasIconic);
    bool attachedFg = false;
    bool attachedTarget = false;
    if (allowAttachInput && fgTid != 0 && fgTid != selfTid) {
        attachedFg = (AttachThreadInput(selfTid, fgTid, TRUE) != FALSE);
    }
    if (allowAttachInput && targetTid != 0 && targetTid != selfTid && targetTid != fgTid) {
        attachedTarget = (AttachThreadInput(selfTid, targetTid, TRUE) != FALSE);
    }

    const UINT swpFlags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW |
                          (isModernGpuApp ? SWP_ASYNCWINDOWPOS : 0u);
    SetWindowPos(target, HWND_TOP, 0, 0, 0, 0, swpFlags);
    BringWindowToTop(target);
    BOOL fgOk = SetForegroundWindow(target);

    if (attachedTarget) AttachThreadInput(selfTid, targetTid, FALSE);
    if (attachedFg) AttachThreadInput(selfTid, fgTid, FALSE);

    // Item 6 + v3.5.5 强化：若 Windows 前台锁拦截了 SetForegroundWindow（WS_EX_NOACTIVATE Dock 点击常见），
    // 发送无害合成输入 + Z-order 脉冲刷新前景；微信 Qt6 主窗避免 TOPMOST/NOTOPMOST 震荡引发自收起。
    if (!fgOk || GetForegroundWindow() != target) {
        INPUT dummy{};
        dummy.type = INPUT_KEYBOARD;
        dummy.ki.wVk = VK_F24;
        dummy.ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(1, &dummy, sizeof(dummy));
        AllowSetForegroundWindow(ASFW_ANY);
        if (targetPid != 0) AllowSetForegroundWindow(targetPid);
        const bool wasTopmost = (GetWindowLongPtrW(target, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        if (!wasTopmost && !isModernGpuApp) {
            SetWindowPos(target, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            SetWindowPos(target, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        }
        BringWindowToTop(target);
        fgOk = SetForegroundWindow(target);
    }

    // 仅当目标窗口仍处于最小化态 (IsIconic) 时才调用 SwitchToThisWindow 解最小化，
    // 杜绝已由 SC_RESTORE 解最小化的 Chromium/现代窗口被 SwitchToThisWindow 触发第二次系统缩放恢复动画！
    if ((!fgOk || GetForegroundWindow() != target) && IsIconic(target)) {
        SwitchToThisWindow(target, TRUE);
        if (restoreToMaximized && !IsZoomed(hwnd)) {
            ShowWindowAsync(hwnd, SW_SHOWMAXIMIZED);
        }
    }

    // Item 10 + 需求 4 强化：若最小化的 UWP/MSIX（计算器/ChatGPT 等）处于 PLM 挂起/Shell Cloak 状态导致常规恢复未解挂，
    // 通过 Out-of-Proc COM CLSCTX_LOCAL_SERVER 调用 IApplicationActivationManager 干净唤醒！
    if (wasIconic && isUwpFrame) {
        DWORD cloaked = 0;
        const bool stillCloaked =
            SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
        if (stillCloaked || IsIconic(hwnd)) {
            std::wstring aumid;
            winrt::com_ptr<IPropertyStore> store;
            if (SUCCEEDED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(store.put()))) && store) {
                PROPVARIANT pv;
                PropVariantInit(&pv);
                if (SUCCEEDED(store->GetValue(PKEY_AppUserModel_ID, &pv))) {
                    if (pv.vt == VT_LPWSTR && pv.pwszVal && pv.pwszVal[0]) aumid = pv.pwszVal;
                    PropVariantClear(&pv);
                }
            }
            if (!aumid.empty()) {
                winrt::com_ptr<IApplicationActivationManager> aam;
                if (SUCCEEDED(CoCreateInstance(CLSID_ApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER,
                                               IID_PPV_ARGS(aam.put()))) &&
                    aam) {
                    DWORD activatedPid = 0;
                    aam->ActivateApplication(aumid.c_str(), nullptr, AO_NONE, &activatedPid);
                }
            }
        }
    }
    return true;
}

bool Launcher::IsWindowFullscreenOnMonitor(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    wchar_t cls[96]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
        wcscmp(cls, L"Shell_TrayWnd") == 0 || wcsncmp(cls, L"MacDock", 7) == 0) {
        return false;
    }
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) return false;

    RECT wr{};
    if (!SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
        if (!GetWindowRect(hwnd, &wr)) return false;
    }
    const bool coversMon =
        (wr.left <= mi.rcMonitor.left + 2 && wr.top <= mi.rcMonitor.top + 2 &&
         wr.right >= mi.rcMonitor.right - 2 && wr.bottom >= mi.rcMonitor.bottom - 2);
    if (!coversMon) return false;
    // 需求 4 防线：Electron (VS Code/ChatGPT) 与 WPS 等采用 WM_NCCALCSIZE 自绘标题栏的常规最大化窗口，
    // 隐藏任务栏时客户区贴满全屏，绝不可误判为 F11 全屏而在点击 Dock 时误发 VK_F11！
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const bool hasNormalFrame = ((style & WS_CAPTION) == WS_CAPTION) ||
                                ((style & WS_THICKFRAME) != 0) ||
                                ((style & WS_MAXIMIZEBOX) != 0);
    if (IsZoomed(hwnd) && hasNormalFrame) return false;

    RECT cliRc{};
    if (GetClientRect(hwnd, &cliRc) && cliRc.right > 0 && cliRc.bottom > 0) {
        POINT tl{0, 0}, br{cliRc.right, cliRc.bottom};
        if (ClientToScreen(hwnd, &tl) && ClientToScreen(hwnd, &br)) {
            if (tl.x <= mi.rcMonitor.left + 2 && tl.y <= mi.rcMonitor.top + 2 &&
                br.x >= mi.rcMonitor.right - 2 && br.y >= mi.rcMonitor.bottom - 2) {
                return true;
            }
        }
    }
    return (style & WS_CAPTION) == 0;
}

bool Launcher::ExitWindowFullscreen(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || IsHungAppWindow(hwnd)) return false;
    wchar_t cls[96]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    // 浏览器（Chrome / Edge / Firefox / Electron）F11 全屏：先确保聚焦再发送 F11 优雅退出全屏
    const bool isBrowserF11 =
        (wcscmp(cls, L"Chrome_WidgetWin_1") == 0 || wcscmp(cls, L"MozillaWindowClass") == 0);
    if (isBrowserF11) {
        ActivateWindow(hwnd);
        Sleep(25);
        INPUT keys[2]{};
        keys[0].type = INPUT_KEYBOARD;
        keys[0].ki.wVk = VK_F11;
        keys[1].type = INPUT_KEYBOARD;
        keys[1].ki.wVk = VK_F11;
        keys[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(2, keys, sizeof(INPUT));
        return true;
    }
    // 其余全屏应用（播放器、无边框全屏、远程桌面等）：直接最小化退出全屏遮挡
    return ShowWindowAsync(hwnd, SW_MINIMIZE) != FALSE;
}

bool Launcher::MinimizeWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || IsHungAppWindow(hwnd)) return false;

    // 关键安全防线（修复图1最小化后电源/右键菜单/桌面无法点击 Bug）：
    // 严禁最小化 Windows 桌面宿主 (Progman / WorkerW / Shell_TrayWnd) 或 MacDock 自身的基础交互窗口
    // （仅允许偏好设置窗口 MacDockSettingsWindow 被最小化）！
    wchar_t cls[96]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
        wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
        wcscmp(cls, L"SHELLDLL_DefView") == 0 || wcscmp(cls, L"SysListView32") == 0 ||
        wcscmp(cls, L"#32768") == 0) {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId()) {
        if (wcscmp(cls, L"MacDockSettingsWindow") != 0) {
            return false;
        }
        return ShowWindow(hwnd, SW_MINIMIZE) != FALSE;
    }

    // 禁止同时发送 WM_SYSCOMMAND(SC_MINIMIZE) 与 ShowWindowAsync(SW_MINIMIZE) 造成自绘窗口双重最小化重入：
    // 若窗口带系统菜单/最小化框，走标准异步 SC_MINIMIZE 让 Qt/CEF 自绘阴影同步收起；否则回退 ShowWindowAsync。
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if ((style & (WS_MINIMIZEBOX | WS_SYSMENU)) != 0) {
        return PostMessageW(hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0) != FALSE;
    }
    return ShowWindowAsync(hwnd, SW_MINIMIZE) != FALSE;
}

HWND Launcher::ActivateOrToggleApp(const std::vector<HWND>& hwnds) {
    std::vector<HWND> valid;
    for (HWND h : hwnds) {
        if (h && IsWindow(h) && IsWindowVisible(h)) valid.push_back(h);
    }
    if (valid.empty()) return nullptr;
    if (valid.size() > 1) {
        std::sort(valid.begin(), valid.end(), [](HWND a, HWND b) {
            return reinterpret_cast<uintptr_t>(a) < reinterpret_cast<uintptr_t>(b);
        });
    }

    const HWND fg = GetForegroundWindow();
    size_t fgIndex = valid.size();
    for (size_t i = 0; i < valid.size(); ++i) {
        if (valid[i] == fg) {
            fgIndex = i;
            break;
        }
    }

    if (fgIndex < valid.size()) {
        if (valid.size() == 1) {
            MinimizeWindow(valid[0]);
            return valid[0];
        }
        ActivateWindow(valid[(fgIndex + 1) % valid.size()]);
        return nullptr;
    }

    for (HWND h : valid) {
        if (!IsIconic(h)) {
            ActivateWindow(h);
            return nullptr;
        }
    }
    ActivateWindow(valid[0]);
    return nullptr;
}

namespace {
std::mutex g_snapRestoreMutex;
std::unordered_map<HWND, WINDOWPLACEMENT> g_savedSnapPlacements;

void ComputeDwmFramePadding(HWND hwnd, int& padL, int& padT, int& padR, int& padB) {
    padL = padT = padR = padB = 0;
    RECT wr{}, ext{};
    if (GetWindowRect(hwnd, &wr) &&
        SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &ext, sizeof(ext)))) {
        padL = std::clamp<int>(ext.left - wr.left, 0, 24);
        padT = std::clamp<int>(ext.top - wr.top, 0, 24);
        padR = std::clamp<int>(wr.right - ext.right, 0, 24);
        padB = std::clamp<int>(wr.bottom - ext.bottom, 0, 24);
    }
}

void ApplySnappedRect(HWND hwnd, const RECT& visualTarget) {
    int padL = 0, padT = 0, padR = 0, padB = 0;
    ComputeDwmFramePadding(hwnd, padL, padT, padR, padB);
    const int x = visualTarget.left - padL;
    const int y = visualTarget.top - padT;
    const int w = std::max(240, static_cast<int>(visualTarget.right - visualTarget.left) + padL + padR);
    const int h = std::max(180, static_cast<int>(visualTarget.bottom - visualTarget.top) + padT + padB);
    SetWindowPos(hwnd, HWND_TOP, x, y, w, h, SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
}
}  // namespace

void Launcher::TileWindow(HWND hwnd, int mode) {
    if (!hwnd || !IsWindow(hwnd) || IsHungAppWindow(hwnd)) return;
    wchar_t cls[96]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
        wcscmp(cls, L"Shell_TrayWnd") == 0 || wcsncmp(cls, L"MacDock", 7) == 0) {
        return;
    }

    if (IsIconic(hwnd)) {
        ShowWindow(hwnd, SW_RESTORE);
    }

    // 还原分屏前尺寸（mode == 10）
    if (mode == 10) {
        WINDOWPLACEMENT saved{sizeof(saved)};
        bool found = false;
        {
            std::lock_guard<std::mutex> lk(g_snapRestoreMutex);
            if (auto it = g_savedSnapPlacements.find(hwnd); it != g_savedSnapPlacements.end()) {
                saved = it->second;
                g_savedSnapPlacements.erase(it);
                found = true;
            }
        }
        if (found) {
            if (IsZoomed(hwnd)) ShowWindow(hwnd, SW_RESTORE);
            SetWindowPlacement(hwnd, &saved);
            ActivateWindow(hwnd);
            return;
        }
        mode = 0;
    }

    // 首次分屏前保存原窗口位置快照
    {
        std::lock_guard<std::mutex> lk(g_snapRestoreMutex);
        if (g_savedSnapPlacements.size() > 128) g_savedSnapPlacements.clear();
        if (g_savedSnapPlacements.find(hwnd) == g_savedSnapPlacements.end()) {
            WINDOWPLACEMENT wp{sizeof(wp)};
            if (GetWindowPlacement(hwnd, &wp)) {
                g_savedSnapPlacements[hwnd] = wp;
            }
        }
    }

    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) return;

    const RECT wa = mi.rcWork;
    const int waW = wa.right - wa.left;
    const int waH = wa.bottom - wa.top;

    if (mode == 3) {
        ShowWindowAsync(hwnd, SW_SHOWMAXIMIZED);
        ActivateWindow(hwnd);
        return;
    }

    // 同步退出最大化态，彻底根除异步 SW_RESTORE 与 SetWindowPos 竞态回弹！
    if (IsZoomed(hwnd)) {
        ShowWindow(hwnd, SW_RESTORE);
    }

    RECT target = wa;
    if (mode == 0) {
        RECT rc{};
        GetWindowRect(hwnd, &rc);
        int w = std::min(static_cast<int>(rc.right - rc.left), static_cast<int>(waW * 0.78));
        int h = std::min(static_cast<int>(rc.bottom - rc.top), static_cast<int>(waH * 0.80));
        w = std::max(w, 480);
        h = std::max(h, 340);
        target.left = wa.left + (waW - w) / 2;
        target.top = wa.top + (waH - h) / 2;
        target.right = target.left + w;
        target.bottom = target.top + h;
    } else if (mode == 1) {
        target = {wa.left, wa.top, wa.left + waW / 2, wa.bottom};
    } else if (mode == 2) {
        target = {wa.left + waW / 2, wa.top, wa.right, wa.bottom};
    } else if (mode == 4) {
        target = {wa.left, wa.top, wa.right, wa.top + waH / 2};
    } else if (mode == 5) {
        target = {wa.left, wa.top + waH / 2, wa.right, wa.bottom};
    } else if (mode == 6) {
        target = {wa.left, wa.top, wa.left + waW / 2, wa.top + waH / 2};
    } else if (mode == 7) {
        target = {wa.left + waW / 2, wa.top, wa.right, wa.top + waH / 2};
    } else if (mode == 8) {
        target = {wa.left, wa.top + waH / 2, wa.left + waW / 2, wa.bottom};
    } else if (mode == 9) {
        target = {wa.left + waW / 2, wa.top + waH / 2, wa.right, wa.bottom};
    }
    ApplySnappedRect(hwnd, target);
    ActivateWindow(hwnd);
}

void Launcher::SnapPairSideBySide(HWND leftHwnd, HWND rightHwnd, HMONITOR monitor) {
    HMONITOR mon = monitor;
    if (!mon && leftHwnd && IsWindow(leftHwnd)) mon = MonitorFromWindow(leftHwnd, MONITOR_DEFAULTTONEAREST);
    if (!mon && rightHwnd && IsWindow(rightHwnd)) mon = MonitorFromWindow(rightHwnd, MONITOR_DEFAULTTONEAREST);
    if (!mon) mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);

    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) return;
    const RECT wa = mi.rcWork;
    const int halfW = (wa.right - wa.left) / 2;
    const RECT leftRc{wa.left, wa.top, wa.left + halfW, wa.bottom};
    const RECT rightRc{wa.left + halfW, wa.top, wa.right, wa.bottom};

    auto snapOne = [](HWND h, const RECT& dst) {
        if (!h || !IsWindow(h) || IsHungAppWindow(h)) return;
        if (IsIconic(h) || IsZoomed(h)) {
            ShowWindow(h, SW_RESTORE);
        }
        ApplySnappedRect(h, dst);
    };
    snapOne(leftHwnd, leftRc);
    snapOne(rightHwnd, rightRc);
    if (leftHwnd && IsWindow(leftHwnd)) {
        SetWindowPos(leftHwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    if (rightHwnd && IsWindow(rightHwnd)) {
        ActivateWindow(rightHwnd);
    } else if (leftHwnd && IsWindow(leftHwnd)) {
        ActivateWindow(leftHwnd);
    }
}

void Launcher::SendWinKeyCombo(WORD vk) {
    INPUT inputs[4]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = VK_LWIN;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = vk;
    inputs[2].type = INPUT_KEYBOARD;
    inputs[2].ki.wVk = vk;
    inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;
    inputs[3].type = INPUT_KEYBOARD;
    inputs[3].ki.wVk = VK_LWIN;
    inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, inputs, sizeof(INPUT));
}

void Launcher::OpenQuickSettings() { SendWinKeyCombo('A'); }

void Launcher::OpenWifiFlyout() {
    if (!Launch(L"ms-availablenetworks:")) Launch(L"ms-settings:network-wifi");
}

void Launcher::OpenBluetoothSettings() { Launch(L"ms-settings:bluetooth"); }

void Launcher::FocusSystemTray() { SendWinKeyCombo('B'); }

std::wstring Launcher::ResolveShortcutTarget(const std::wstring& target) {
    std::wstring expanded = Str::ExpandEnv(target);
    if (expanded.size() > 4 &&
        _wcsicmp(expanded.c_str() + expanded.size() - 4, L".lnk") == 0 &&
        GetFileAttributesW(expanded.c_str()) != INVALID_FILE_ATTRIBUTES) {
        winrt::com_ptr<IShellLinkW> sl;
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(sl.put()))) &&
            sl) {
            winrt::com_ptr<IPersistFile> pf;
            if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(pf.put()))) && pf &&
                SUCCEEDED(pf->Load(expanded.c_str(), STGM_READ))) {
                wchar_t realBuf[MAX_PATH * 2]{};
                if (SUCCEEDED(sl->GetPath(realBuf, ARRAYSIZE(realBuf), nullptr, SLGP_RAWPATH)) &&
                    realBuf[0]) {
                    const std::wstring realExp = Str::ExpandEnv(realBuf);
                    if (GetFileAttributesW(realExp.c_str()) != INVALID_FILE_ATTRIBUTES) {
                        return realExp;
                    }
                }
            }
        }
    }
    return expanded;
}

bool Launcher::OpenFileLocation(const std::wstring& target) {
    // 1. 若是 shell:AppsFolder\<ExeOrPath>（Win32 注册在 AppsFolder 中的传统应用），尝试解析其可执行文件
    std::wstring candidate = Str::ExpandEnv(target);
    if (_wcsnicmp(candidate.c_str(), L"shell:AppsFolder\\", 17) == 0) {
        const std::wstring aumid = candidate.substr(17);
        // 部分 Win32 应用在 AppsFolder 的 AUMID 直接就是完整路径或带已知目录 GUID
        if (aumid.size() > 3 && aumid[1] == L':' &&
            GetFileAttributesW(aumid.c_str()) != INVALID_FILE_ATTRIBUTES) {
            candidate = aumid;
        } else if (!aumid.empty() && aumid.front() == L'{') {
            const size_t close = aumid.find(L'}');
            if (close != std::wstring::npos) {
                GUID kfid{};
                if (SUCCEEDED(CLSIDFromString(aumid.substr(0, close + 1).c_str(), &kfid))) {
                    const std::wstring base = Str::KnownFolder(kfid);
                    if (!base.empty()) {
                        const std::wstring joined = base + aumid.substr(close + 1);
                        if (GetFileAttributesW(joined.c_str()) != INVALID_FILE_ATTRIBUTES) {
                            candidate = joined;
                        }
                    }
                }
            }
        }
    }

    std::wstring path = ResolveShortcutTarget(candidate);
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        const auto resolved = AppResolver::ResolveConfigTarget(target);
        path = ResolveShortcutTarget(resolved.targetPath);
    }

    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        // 若是 UWP 商店应用，打开系统应用目录供查看
        if (_wcsnicmp(candidate.c_str(), L"shell:AppsFolder\\", 17) == 0) {
            return Launch(L"explorer.exe", L"shell:AppsFolder");
        }
        return false;
    }

    PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(path.c_str());
    if (pidl) {
        const HRESULT hr = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
        ILFree(pidl);
        if (SUCCEEDED(hr)) return true;
    }
    return Launch(L"explorer.exe", L"/select,\"" + path + L"\"");
}

bool Launcher::UninstallApp(const std::wstring& appName, const std::wstring& target, HWND ownerHwnd) {
    const std::wstring resolvedPath = ResolveShortcutTarget(target);
    const std::wstring uninstCmd = SearchUninstallRegistry(appName, resolvedPath);

    if (!uninstCmd.empty()) {
        const std::wstring prompt =
            L"确定要打开「" + appName + L"」的卸载向导吗？\n\n卸载命令：\n" + uninstCmd;
        if (MessageBoxW(ownerHwnd, prompt.c_str(), L"卸载应用", MB_YESNO | MB_ICONQUESTION) != IDYES) {
            return false;
        }
        std::wstring exe, args;
        SplitCommandLine(uninstCmd, exe, args);
        if (!exe.empty() && Launch(exe, args)) {
            return true;
        }
    }

    // UWP / Microsoft Store 应用或绿色版软件：打开系统「已安装的应用」页直接管理卸载
    const std::wstring msg =
        L"正在为您打开 Windows「已安装的应用」设置页，可在列表中搜索「" + appName + L"」完成卸载。";
    MessageBoxW(ownerHwnd, msg.c_str(), L"卸载应用", MB_OK | MB_ICONINFORMATION);
    if (!Launch(L"ms-settings:appsfeatures")) {
        return Launch(L"appwiz.cpl");
    }
    return true;
}

bool Launcher::CloseWindowGracefully(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;

    // 保护 Windows 桌面宿主与 MacDock 自身非设置基础窗口
    wchar_t cls[96]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
        wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
        wcscmp(cls, L"SHELLDLL_DefView") == 0 || wcscmp(cls, L"SysListView32") == 0) {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId() && wcscmp(cls, L"MacDockSettingsWindow") != 0) {
        return false;
    }

    // Avalonia 应用（如 v2rayN）一个进程有一个真主窗口和数个隐藏辅助窗口
    // （AvaloniaSimpleWindow / AvaloniaMessageWindow）。Dock 记录的句柄经常是辅助窗口，
    // 对它发关闭主窗口毫无反应。这里改向该进程真正可见、带标题的主窗口发关闭。
    if (wcsncmp(cls, L"Avalonia", 8) == 0 && pid != 0 && pid != GetCurrentProcessId()) {
        struct AvaloniaMainCtx {
            DWORD pid;
            HWND found;
        } amc{pid, nullptr};
        EnumWindows(
            [](HWND h, LPARAM lp) -> BOOL {
                auto* c = reinterpret_cast<AvaloniaMainCtx*>(lp);
                DWORD wp = 0;
                GetWindowThreadProcessId(h, &wp);
                if (wp != c->pid || !IsWindowVisible(h)) return TRUE;
                wchar_t wc[96]{};
                GetClassNameW(h, wc, ARRAYSIZE(wc));
                if (wcsncmp(wc, L"Avalonia", 8) != 0) return TRUE;
                // 辅助窗口类：AvaloniaSimpleWindow、AvaloniaMessageWindow，都不是主界面。
                if (wcsncmp(wc, L"AvaloniaSimpleWindow", 20) == 0 ||
                    wcsncmp(wc, L"AvaloniaMessageWindow", 21) == 0) {
                    return TRUE;
                }
                wchar_t title[8]{};
                if (InternalGetWindowText(h, title, ARRAYSIZE(title)) > 0) {
                    c->found = h;
                    return FALSE;
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&amc));
        if (amc.found && IsWindow(amc.found)) {
            hwnd = amc.found;
            GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
        }
    }

    // 若主窗口被模态子对话框禁用（如“是否保存”确认框），先唤醒并关闭该模态弹窗，避免对主窗发关闭被系统静默吞掉
    HWND target = hwnd;
    if (!IsWindowEnabled(hwnd)) {
        HWND popup = GetLastActivePopup(hwnd);
        if (popup && popup != hwnd && IsWindow(popup) && IsWindowVisible(popup)) {
            ActivateWindow(popup);
            target = popup;
        }
    }

    // 对最小化窗口若直接静默发 WM_CLOSE，带未保存提示的应用（WPS/Office/IDE 等）常会把保存弹窗挂起在后台表现为“无反应”
    const bool wasIconic = (IsIconic(target) != FALSE);
    const LONG_PTR style = GetWindowLongPtrW(target, GWL_STYLE);
    const bool hasSysMenu = ((style & WS_SYSMENU) != 0) || (wcscmp(cls, L"ApplicationFrameWindow") == 0);

    bool posted = false;
    if (hasSysMenu) {
        // 标准原生关闭协议（与标题栏 × / 任务栏预览关闭完全一致）
        posted = (PostMessageW(target, WM_SYSCOMMAND, SC_CLOSE, 0) != FALSE);
    }
    if (!posted) {
        posted = (PostMessageW(target, WM_CLOSE, 0, 0) != FALSE);
    }
    if (!posted) {
        const DWORD err = GetLastError();
        LOG(L"Launcher::CloseWindowGracefully failed hwnd=0x%p cls=%s err=%lu", target, cls,
            static_cast<unsigned long>(err));
        return false;
    }
    if (wasIconic && hasSysMenu) {
        // 同步补发标准 WM_CLOSE 保障某些自绘最小化框在 SC_CLOSE 仅唤醒时也能完成关闭
        PostMessageW(target, WM_CLOSE, 0, 0);
    }
    return true;
}

void Launcher::CloseWindowsGracefully(const std::vector<HWND>& hwnds) {
    for (HWND h : hwnds) {
        CloseWindowGracefully(h);
    }
}

void Launcher::ForceQuitProcesses(const std::vector<DWORD>& pids, const std::vector<HWND>& hwnds,
                                  const std::wstring& exePath, bool expandSameExeFamily) {
    const DWORD selfPid = GetCurrentProcessId();
    auto isProtectedSystemHost = [](const std::wstring& exeNameLow) -> bool {
        return exeNameLow == L"explorer.exe" || exeNameLow == L"applicationframehost.exe" ||
               exeNameLow == L"csrss.exe" || exeNameLow == L"dwm.exe" ||
               exeNameLow == L"sihost.exe" || exeNameLow == L"macdock.exe" ||
               exeNameLow == L"winlogon.exe" || exeNameLow == L"services.exe" ||
               exeNameLow == L"lsass.exe" || exeNameLow == L"svchost.exe";
    };
    auto isGenericHost = [](const std::wstring& exeNameLow) -> bool {
        return exeNameLow == L"cmd.exe" || exeNameLow == L"powershell.exe" || exeNameLow == L"pwsh.exe" ||
               exeNameLow == L"python.exe" || exeNameLow == L"pythonw.exe" || exeNameLow == L"node.exe" ||
               exeNameLow == L"java.exe" || exeNameLow == L"javaw.exe" || exeNameLow == L"conhost.exe";
    };

    const std::wstring hintExeLow = AppResolver::NormalizeLower(exePath);
    std::wstring hintBaseLow;
    if (!hintExeLow.empty()) {
        const size_t sl = hintExeLow.find_last_of(L"\\/");
        hintBaseLow = (sl == std::wstring::npos) ? hintExeLow : hintExeLow.substr(sl + 1);
    }

    // 1. 若目标是资源管理器 (explorer.exe)，严禁终止桌面壳进程，仅温和关闭对应的 CabinetWClass 窗口
    if (hintBaseLow == L"explorer.exe") {
        CloseWindowsGracefully(hwnds);
        return;
    }

    // 2. 收集初始 PID（含 UWP ApplicationFrameWindow 解包后的真实子进程 PID）
    std::unordered_set<DWORD> targetPids;
    std::vector<HWND> uwpFramesToClose;
    for (DWORD p : pids) {
        if (p > 4 && p != selfPid) targetPids.insert(p);
    }
    for (HWND h : hwnds) {
        if (!h || !IsWindow(h)) continue;
        wchar_t cls[96]{};
        GetClassNameW(h, cls, ARRAYSIZE(cls));
        DWORD wp = 0;
        GetWindowThreadProcessId(h, &wp);
        if (wcscmp(cls, L"ApplicationFrameWindow") == 0) {
            uwpFramesToClose.push_back(h);
            struct UnpackCtx { DWORD framePid; std::unordered_set<DWORD>* out; } uc{wp, &targetPids};
            EnumChildWindows(
                h,
                [](HWND ch, LPARAM lp) -> BOOL {
                    auto* c = reinterpret_cast<UnpackCtx*>(lp);
                    DWORD cp = 0;
                    GetWindowThreadProcessId(ch, &cp);
                    if (cp > 4 && cp != c->framePid) c->out->insert(cp);
                    return TRUE;
                },
                reinterpret_cast<LPARAM>(&uc));
        } else if (wp > 4 && wp != selfPid) {
            targetPids.insert(wp);
        }
    }

    // 3. 快照展开所有子孙进程树，以及（对非通用宿主）同完整 exePath 的同家族后台/守护进程
    struct ProcRow {
        DWORD pid = 0;
        DWORD ppid = 0;
        std::wstring baseLow;
        std::wstring fullLow;
    };
    std::vector<ProcRow> allProcs;
    std::unordered_set<std::wstring> familyFullPaths;
    if (expandSameExeFamily && !hintExeLow.empty() && !isProtectedSystemHost(hintBaseLow) &&
        !isGenericHost(hintBaseLow)) {
        familyFullPaths.insert(hintExeLow);
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{sizeof(pe)};
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID <= 4 || pe.th32ProcessID == selfPid) continue;
                ProcRow row;
                row.pid = pe.th32ProcessID;
                row.ppid = pe.th32ParentProcessID;
                row.baseLow = AppResolver::NormalizeLower(pe.szExeFile);
                if (targetPids.count(row.pid) > 0 && isProtectedSystemHost(row.baseLow)) {
                    targetPids.erase(row.pid);
                    continue;
                }
                if (expandSameExeFamily) {
                    if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, row.pid)) {
                        wchar_t pbuf[MAX_PATH * 2]{};
                        DWORD plen = ARRAYSIZE(pbuf);
                        if (QueryFullProcessImageNameW(hp, 0, pbuf, &plen) && plen > 0) {
                            row.fullLow = AppResolver::NormalizeLower(std::wstring(pbuf, plen));
                        }
                        CloseHandle(hp);
                    }
                    if (targetPids.count(row.pid) > 0 && !row.fullLow.empty() &&
                        !isProtectedSystemHost(row.baseLow) && !isGenericHost(row.baseLow)) {
                        familyFullPaths.insert(row.fullLow);
                    }
                }
                allProcs.push_back(std::move(row));
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

    if (expandSameExeFamily) {
        for (const auto& r : allProcs) {
            if (!r.fullLow.empty() && familyFullPaths.count(r.fullLow) > 0 && !isProtectedSystemHost(r.baseLow)) {
                targetPids.insert(r.pid);
            }
        }
    }
    bool expanded = true;
    while (expanded) {
        expanded = false;
        for (const auto& r : allProcs) {
            if (targetPids.count(r.pid) == 0 && targetPids.count(r.ppid) > 0 && !isProtectedSystemHost(r.baseLow)) {
                targetPids.insert(r.pid);
                expanded = true;
            }
        }
    }

    // 4. 逐一终止并短等待内核进程销毁，记录因提权 (ERROR_ACCESS_DENIED) 无法直接结束的 PID
    std::vector<DWORD> deniedPids;
    std::vector<HANDLE> waitHandles;
    for (DWORD pid : targetPids) {
        HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
        if (h) {
            if (!TerminateProcess(h, 1)) {
                if (GetLastError() == ERROR_ACCESS_DENIED) deniedPids.push_back(pid);
                CloseHandle(h);
            } else {
                waitHandles.push_back(h);
            }
        } else {
            const DWORD err = GetLastError();
            if (err == ERROR_ACCESS_DENIED) deniedPids.push_back(pid);
        }
    }
    for (HANDLE h : waitHandles) {
        WaitForSingleObject(h, 180);
        CloseHandle(h);
    }
    for (HWND frame : uwpFramesToClose) {
        if (IsWindow(frame)) PostMessageW(frame, WM_CLOSE, 0, 0);
    }

    // 5. 若存在管理员提权进程（如 Clash TUN / Karing / 任务管理器），先温和发 WM_CLOSE，仍存活则请求一次提权 taskkill /F /T
    if (!deniedPids.empty()) {
        CloseWindowsGracefully(hwnds);
        Sleep(160);
        std::wstring args = L"/F /T";
        int aliveDenied = 0;
        for (DWORD pid : deniedPids) {
            if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
                DWORD code = 0;
                const bool stillAlive = GetExitCodeProcess(hp, &code) && code == STILL_ACTIVE;
                CloseHandle(hp);
                if (!stillAlive) continue;
            }
            args += L" /PID " + std::to_wstring(pid);
            ++aliveDenied;
        }
        if (aliveDenied > 0) {
            SHELLEXECUTEINFOW sei{sizeof(sei)};
            sei.fMask = SEE_MASK_NOCLOSEPROCESS;
            sei.lpVerb = L"runas";
            sei.lpFile = L"taskkill.exe";
            sei.lpParameters = args.c_str();
            sei.nShow = SW_HIDE;
            if (ShellExecuteExW(&sei) && sei.hProcess) {
                WaitForSingleObject(sei.hProcess, 2200);
                CloseHandle(sei.hProcess);
            }
        }
    }
}

void Launcher::EmptyRecycleBin(HWND ownerHwnd) {
    SHEmptyRecycleBinW(ownerHwnd, nullptr, 0);
}

bool Launcher::MoveFilesToRecycleBin(const std::vector<std::wstring>& paths, HWND ownerHwnd) {
    if (paths.empty()) return false;

    winrt::com_ptr<IFileOperation> fileOp;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(fileOp.put()))) ||
        !fileOp) {
        return false;
    }

    fileOp->SetOwnerWindow(ownerHwnd);
    fileOp->SetOperationFlags(FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION);

    bool anyAdded = false;
    for (const auto& p : paths) {
        winrt::com_ptr<IShellItem> item;
        if (SUCCEEDED(SHCreateItemFromParsingName(p.c_str(), nullptr, IID_PPV_ARGS(item.put()))) && item) {
            if (SUCCEEDED(fileOp->DeleteItem(item.get(), nullptr))) {
                anyAdded = true;
            }
        }
    }
    if (!anyAdded) return false;
    return SUCCEEDED(fileOp->PerformOperations());
}
