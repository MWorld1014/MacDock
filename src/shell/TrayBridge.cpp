#include "pch.h"

#include "core/MathUtil.h"
#include "core/StringUtil.h"
#include "shell/AppResolver.h"
#include "shell/Launcher.h"
#include "shell/TrayBridge.h"

namespace {

struct CachedBgIcon {
    IconBitmap color;
    IconBitmap monoWhite;
    IconBitmap monoDark;
};

std::mutex g_iconCacheMutex;
std::unordered_map<std::wstring, CachedBgIcon> g_bgIconCache;

bool IsUsefulTrayButton(const std::wstring& name) {
    if (name.empty()) return false;
    if (name == L"通知 V 形" || name == L"Notification Chevron" || name == L"Show Hidden Icons") {
        return false;
    }
    return true;
}

bool IsSystemNoiseProcess(const std::wstring& exeNameLower) {
    static const wchar_t* kSkip[] = {
        L"explorer.exe",
        L"macdock.exe",
        L"shellexperiencehost.exe",
        L"startmenuexperiencehost.exe",
        L"searchhost.exe",
        L"searchapp.exe",
        L"textinputhost.exe",
        L"applicationframehost.exe",
        L"monotificationux.exe",
        L"securityhealthsystray.exe",
        L"backgroundtaskhost.exe",
        L"runtimebroker.exe",
        L"dllhost.exe",
        L"svchost.exe",
        L"conhost.exe",
        L"ctfmon.exe",
        L"sihost.exe",
        L"taskhostw.exe",
        L"widgets.exe",
        L"widgetservice.exe",
        L"msedgewebview2.exe",
        L"nvcontainer.exe",
        L"igfxem.exe",
        L"rtkauduservice64.exe",
    };
    for (const wchar_t* s : kSkip) {
        if (exeNameLower == s) return true;
    }
    return false;
}

// 解析 NotifyIconSettings 里可能包含的 KnownFolder GUID 前缀路径（如 {F38BF404-...}\explorer.exe）
std::wstring NormalizeNotifyExecutablePath(const std::wstring& raw) {
    if (raw.empty()) return {};
    std::wstring s = Str::ExpandEnv(raw);
    if (!s.empty() && s.front() == L'{') {
        const size_t close = s.find(L'}');
        if (close != std::wstring::npos) {
            const std::wstring guidStr = s.substr(0, close + 1);
            const std::wstring rest = s.substr(close + 1);
            GUID kfid{};
            if (SUCCEEDED(CLSIDFromString(guidStr.c_str(), &kfid))) {
                const std::wstring base = Str::KnownFolder(kfid);
                if (!base.empty()) s = base + rest;
            }
        }
    }
    return s;
}

std::wstring ComputeTrayPinKey(const std::wstring& exePath) {
    const std::filesystem::path p(exePath);
    std::wstring stem = p.stem().wstring();
    const size_t dash = stem.find(L'-');
    if (dash != std::wstring::npos && dash >= 3 && dash + 1 < stem.size() &&
        stem[dash + 1] >= L'0' && stem[dash + 1] <= L'9') {
        stem = stem.substr(0, dash);
    }
    return AppResolver::NormalizeLower(stem);
}

std::wstring CleanTrayFriendlyName(const std::wstring& exePath, const std::wstring& tooltip) {
    const std::filesystem::path p(exePath);
    std::wstring stem = p.stem().wstring();
    // 清理常见版本号后缀（如 KeyBuddy-3.8.10 -> KeyBuddy）
    const size_t dash = stem.find(L'-');
    if (dash != std::wstring::npos && dash >= 3 && dash + 1 < stem.size() &&
        stem[dash + 1] >= L'0' && stem[dash + 1] <= L'9') {
        stem = stem.substr(0, dash);
    }
    const std::wstring lower = AppResolver::NormalizeLower(stem);
    if (lower == L"weixin" || lower == L"wechat") return L"微信";
    if (lower == L"cloudmusic") return L"网易云音乐";
    if (lower == L"qqmusic") return L"QQ音乐";
    if (lower == L"clash-verge" || lower == L"clash") return L"Clash Verge";
    if (lower == L"gameviewer") return L"UU远程";
    if (lower == L"douyin_tray" || lower == L"douyin") return L"抖音";
    if (lower == L"chrome") return L"Chrome";
    if (lower == L"antigravity") return L"Antigravity";
    if (lower == L"workbuddy") return L"WorkBuddy";
    if (lower == L"geminiapplauncher") return L"Gemini";
    if (lower == L"intelgraphicssoftware") return L"Intel 显卡";
    if (lower == L"onedrive") return L"OneDrive";
    if (lower == L"everything") return L"Everything";
    if (lower == L"listary") return L"Listary";

    if (!tooltip.empty() && tooltip.size() <= 22 && tooltip.find(L'\n') == std::wstring::npos &&
        tooltip.find(L':') == std::wstring::npos) {
        return tooltip;
    }
    return stem.empty() ? L"后台应用" : stem;
}

void CollectFromHwnd(IUIAutomation* uia, HWND rootHwnd, bool fromOverflow,
                     std::vector<TrayIconEntry>& out) {
    if (!uia || !rootHwnd || !IsWindow(rootHwnd)) return;

    winrt::com_ptr<IUIAutomationElement> rootEl;
    if (FAILED(uia->ElementFromHandle(rootHwnd, rootEl.put())) || !rootEl) return;

    VARIANT varBtn{};
    varBtn.vt = VT_I4;
    varBtn.lVal = UIA_ButtonControlTypeId;
    winrt::com_ptr<IUIAutomationCondition> cond;
    if (FAILED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, varBtn, cond.put())) || !cond) return;

    winrt::com_ptr<IUIAutomationElementArray> found;
    if (FAILED(rootEl->FindAll(TreeScope_Descendants, cond.get(), found.put())) || !found) return;

    int count = 0;
    found->get_Length(&count);
    for (int i = 0; i < count && out.size() < 24; ++i) {
        winrt::com_ptr<IUIAutomationElement> el;
        if (FAILED(found->GetElement(i, el.put())) || !el) continue;

        BSTR bName = nullptr;
        el->get_CurrentName(&bName);
        std::wstring name = bName ? std::wstring(bName) : L"";
        if (bName) SysFreeString(bName);
        if (!IsUsefulTrayButton(name)) continue;

        BSTR bAid = nullptr;
        el->get_CurrentAutomationId(&bAid);
        std::wstring aid = bAid ? std::wstring(bAid) : L"";
        if (bAid) SysFreeString(bAid);

        if (!fromOverflow && aid.find(L"Appid:") == 0) continue;
        if (aid == L"StartButton" || aid == L"SearchButton" || aid == L"TaskViewButton" ||
            aid == L"WidgetsButton") {
            continue;
        }

        bool dup = false;
        for (const auto& existing : out) {
            if (existing.name == name) {
                dup = true;
                break;
            }
        }
        if (dup) continue;

        TrayIconEntry entry;
        entry.name = std::move(name);
        entry.automationId = std::move(aid);
        el->get_CurrentBoundingRectangle(&entry.bounds);
        entry.fromOverflow = fromOverflow;
        out.push_back(std::move(entry));
    }
}

bool TryInvokeInHwnd(IUIAutomation* uia, HWND rootHwnd, const std::wstring& targetName) {
    if (!uia || !rootHwnd || !IsWindow(rootHwnd)) return false;

    winrt::com_ptr<IUIAutomationElement> rootEl;
    if (FAILED(uia->ElementFromHandle(rootHwnd, rootEl.put())) || !rootEl) return false;

    VARIANT varName{};
    varName.vt = VT_BSTR;
    varName.bstrVal = SysAllocString(targetName.c_str());
    winrt::com_ptr<IUIAutomationCondition> cond;
    const HRESULT hr = uia->CreatePropertyCondition(UIA_NamePropertyId, varName, cond.put());
    SysFreeString(varName.bstrVal);
    if (FAILED(hr) || !cond) return false;

    winrt::com_ptr<IUIAutomationElement> el;
    if (FAILED(rootEl->FindFirst(TreeScope_Descendants, cond.get(), el.put())) || !el) return false;

    winrt::com_ptr<IUIAutomationInvokePattern> inv;
    if (SUCCEEDED(el->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(inv.put()))) && inv) {
        return SUCCEEDED(inv->Invoke());
    }
    return false;
}

}  // namespace

IconBitmap TrayBridge::MakeMonochromeMenuIcon(const IconBitmap& src, bool pureWhite) {
    if (src.Empty() || src.width <= 0 || src.height <= 0) return {};

    const int w = src.width;
    const int h = src.height;
    const size_t total = static_cast<size_t>(w) * h;

    // 统计非透明像素占比，区分「透明底图形图标」与「实心圆角方块底图标（如微信/WorkBuddy）」
    size_t opaqueCount = 0;
    double borderR = 0.0, borderG = 0.0, borderB = 0.0;
    size_t borderSamples = 0;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4;
            const uint8_t a = src.bgra[idx + 3];
            if (a > 40) {
                ++opaqueCount;
                const float nx = std::fabs((x + 0.5f) / w - 0.5f) * 2.0f;
                const float ny = std::fabs((y + 0.5f) / h - 0.5f) * 2.0f;
                const float edgeDist = std::max(nx, ny);
                if (edgeDist >= 0.62f && edgeDist <= 0.84f && a > 180) {
                    const float invA = 255.0f / static_cast<float>(a);
                    borderB += src.bgra[idx + 0] * invA;
                    borderG += src.bgra[idx + 1] * invA;
                    borderR += src.bgra[idx + 2] * invA;
                    ++borderSamples;
                }
            }
        }
    }

    const float coverage = static_cast<float>(opaqueCount) / static_cast<float>(total);
    const bool solidPlateIcon = (coverage > 0.64f && borderSamples > 8);
    const float bgR = solidPlateIcon ? static_cast<float>(borderR / borderSamples) : 0.0f;
    const float bgG = solidPlateIcon ? static_cast<float>(borderG / borderSamples) : 0.0f;
    const float bgB = solidPlateIcon ? static_cast<float>(borderB / borderSamples) : 0.0f;

    const uint8_t fgR = pureWhite ? 250 : 24;
    const uint8_t fgG = pureWhite ? 251 : 25;
    const uint8_t fgB = pureWhite ? 255 : 30;

    IconBitmap out;
    out.width = w;
    out.height = h;
    out.bgra.resize(total * 4, 0);

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4;
            const uint8_t a = src.bgra[idx + 3];
            if (a < 12) continue;

            float maskAlpha = 0.0f;
            if (!solidPlateIcon) {
                // 透明底图形图标：直接保留抗锯齿边缘轮廓，映射为纯白/深炭单色图标
                maskAlpha = (static_cast<float>(a) / 255.0f) * 0.96f;
            } else {
                // 实心色块底图标：提取前景图形色差 + 精致圆角线框，呈现原生 macOS 镂空剪影质感
                const float invA = 255.0f / static_cast<float>(std::max<uint8_t>(a, 1));
                const float r = src.bgra[idx + 2] * invA;
                const float g = src.bgra[idx + 1] * invA;
                const float b = src.bgra[idx + 0] * invA;
                const float colorDist =
                    std::sqrt((r - bgR) * (r - bgR) + (g - bgG) * (g - bgG) + (b - bgB) * (b - bgB)) /
                    255.0f;

                // 检测是否是外边缘轮廓（保留 1.5px 纤细超椭圆外框）
                bool isRim = false;
                if (x > 1 && x + 2 < w && y > 1 && y + 2 < h && a > 140) {
                    const uint8_t aL = src.bgra[(static_cast<size_t>(y) * w + (x - 2)) * 4 + 3];
                    const uint8_t aR = src.bgra[(static_cast<size_t>(y) * w + (x + 2)) * 4 + 3];
                    const uint8_t aU = src.bgra[(static_cast<size_t>(y - 2) * w + x) * 4 + 3];
                    const uint8_t aD = src.bgra[(static_cast<size_t>(y + 2) * w + x) * 4 + 3];
                    if (aL < 60 || aR < 60 || aU < 60 || aD < 60) isRim = true;
                }

                const float glyphAlpha = mathx::Clamp((colorDist - 0.14f) * 2.6f, 0.0f, 1.0f);
                maskAlpha = isRim ? std::max(glyphAlpha, 0.78f * (a / 255.0f))
                                  : (glyphAlpha * (a / 255.0f));
            }

            const uint8_t outA = static_cast<uint8_t>(std::lround(mathx::Clamp(maskAlpha, 0.0f, 1.0f) * 255.0f));
            if (outA == 0) continue;
            // 预乘 Alpha (PBGRA)
            out.bgra[idx + 0] = static_cast<uint8_t>((static_cast<int>(fgB) * outA) / 255);
            out.bgra[idx + 1] = static_cast<uint8_t>((static_cast<int>(fgG) * outA) / 255);
            out.bgra[idx + 2] = static_cast<uint8_t>((static_cast<int>(fgR) * outA) / 255);
            out.bgra[idx + 3] = outA;
        }
    }
    return out;
}

std::vector<BackgroundTrayApp> TrayBridge::EnumerateBackgroundApps(size_t maxCount) {
    // 1. 采集当前系统全部存活进程快照（pathLower -> (pid, realExePath)）
    struct ProcInfo {
        DWORD pid = 0;
        std::wstring exePath;
    };
    std::unordered_map<std::wstring, ProcInfo> runningByPath;
    std::unordered_map<std::wstring, ProcInfo> runningByName;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID <= 4) continue;
                const std::wstring nameLower = AppResolver::NormalizeLower(pe.szExeFile);
                if (IsSystemNoiseProcess(nameLower)) continue;

                std::wstring fullPath;
                if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID)) {
                    wchar_t buf[MAX_PATH * 2]{};
                    DWORD sz = ARRAYSIZE(buf);
                    if (QueryFullProcessImageNameW(hp, 0, buf, &sz)) fullPath = buf;
                    CloseHandle(hp);
                }
                if (!fullPath.empty()) {
                    const std::wstring pathLower = AppResolver::NormalizeLower(fullPath);
                    if (pathLower.find(L"\\windows\\system32\\") != std::wstring::npos ||
                        pathLower.find(L"\\windows\\systemapps\\") != std::wstring::npos ||
                        pathLower.find(L"\\windows\\immersivecontrolpanel\\") != std::wstring::npos) {
                        continue;
                    }
                    runningByPath.emplace(pathLower, ProcInfo{pe.th32ProcessID, fullPath});
                    runningByName.emplace(nameLower, ProcInfo{pe.th32ProcessID, fullPath});
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

    // 2. 采集每个 PID 对应的顶层窗口（可见或隐藏主窗口），用于点击时瞬间唤起
    std::unordered_map<DWORD, HWND> pidToMainHwnd;
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* map = reinterpret_cast<std::unordered_map<DWORD, HWND>*>(lp);
            if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;
            const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if ((ex & WS_EX_TOOLWINDOW) != 0) return TRUE;
            wchar_t title[128]{};
            InternalGetWindowText(hwnd, title, ARRAYSIZE(title));
            if (!title[0]) return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid == 0) return TRUE;
            auto it = map->find(pid);
            if (it == map->end() || (!IsWindowVisible(it->second) && IsWindowVisible(hwnd))) {
                (*map)[pid] = hwnd;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&pidToMainHwnd));

    // 3. 交叉比对 HKCU\Control Panel\NotifyIconSettings 注册表，锁定所有真实注册了系统托盘的后台运行应用
    std::vector<BackgroundTrayApp> result;
    std::unordered_set<std::wstring> seenPaths;

    HKEY hNotify = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ, &hNotify) ==
        ERROR_SUCCESS) {
        wchar_t subName[128]{};
        for (DWORD idx = 0;; ++idx) {
            DWORD subLen = ARRAYSIZE(subName);
            if (RegEnumKeyExW(hNotify, idx, subName, &subLen, nullptr, nullptr, nullptr, nullptr) !=
                ERROR_SUCCESS) {
                break;
            }
            HKEY sub = nullptr;
            if (RegOpenKeyExW(hNotify, subName, 0, KEY_READ, &sub) != ERROR_SUCCESS) continue;

            wchar_t exeBuf[MAX_PATH * 2]{};
            DWORD cbExe = sizeof(exeBuf);
            wchar_t tipBuf[256]{};
            DWORD cbTip = sizeof(tipBuf);
            RegQueryValueExW(sub, L"ExecutablePath", nullptr, nullptr, reinterpret_cast<BYTE*>(exeBuf),
                             &cbExe);
            RegQueryValueExW(sub, L"InitialTooltip", nullptr, nullptr, reinterpret_cast<BYTE*>(tipBuf),
                             &cbTip);
            RegCloseKey(sub);

            if (!exeBuf[0]) continue;
            const std::wstring normExe = NormalizeNotifyExecutablePath(exeBuf);
            const std::wstring normLower = AppResolver::NormalizeLower(normExe);
            const std::wstring fileNameLower =
                AppResolver::NormalizeLower(std::filesystem::path(normExe).filename().wstring());
            if (IsSystemNoiseProcess(fileNameLower)) continue;

            const ProcInfo* piPtr = nullptr;
            if (auto itPath = runningByPath.find(normLower); itPath != runningByPath.end()) {
                piPtr = &itPath->second;
            } else if (auto itName = runningByName.find(fileNameLower); itName != runningByName.end()) {
                piPtr = &itName->second;
            }
            if (!piPtr) continue;

            const ProcInfo& pi = *piPtr;
            const std::wstring key = AppResolver::NormalizeLower(pi.exePath);
            if (!seenPaths.insert(key).second) continue;

            BackgroundTrayApp app;
            app.exePath = pi.exePath;
            app.pid = pi.pid;
            app.tooltip = tipBuf;
            app.pinKey = ComputeTrayPinKey(pi.exePath);
            app.name = CleanTrayFriendlyName(pi.exePath, tipBuf);
            if (auto hwIt = pidToMainHwnd.find(pi.pid); hwIt != pidToMainHwnd.end()) {
                app.mainHwnd = hwIt->second;
            }

            {
                std::lock_guard<std::mutex> lock(g_iconCacheMutex);
                auto cIt = g_bgIconCache.find(key);
                if (cIt == g_bgIconCache.end()) {
                    CachedBgIcon ci;
                    ci.color = IconExtractor::Extract(pi.exePath, 64);
                    ci.monoWhite = MakeMonochromeMenuIcon(ci.color, true);
                    ci.monoDark = MakeMonochromeMenuIcon(ci.color, false);
                    cIt = g_bgIconCache.emplace(key, std::move(ci)).first;
                }
                app.colorIcon = cIt->second.color;
                app.monoWhiteIcon = cIt->second.monoWhite;
                app.monoDarkIcon = cIt->second.monoDark;
            }

            result.push_back(std::move(app));
            if (result.size() >= maxCount) break;
        }
        RegCloseKey(hNotify);
    }

    std::sort(result.begin(), result.end(),
              [](const BackgroundTrayApp& a, const BackgroundTrayApp& b) { return a.name < b.name; });
    return result;
}

bool TrayBridge::ActivateOrLaunchBackgroundApp(const BackgroundTrayApp& app) {
    // 1. 若已有可见或最小化主窗口，直接置顶恢复
    if (app.mainHwnd && IsWindow(app.mainHwnd)) {
        if (IsWindowVisible(app.mainHwnd) || IsIconic(app.mainHwnd)) {
            return Launcher::ActivateWindow(app.mainHwnd);
        }
    }

    // 2. 尝试通过 UIA 触发系统托盘按钮（当原生托盘未被隐藏或支持后台 Invoke 时）
    if (!app.tooltip.empty() && InvokeTrayIcon(app.tooltip)) {
        return true;
    }
    if (!app.name.empty() && InvokeTrayIcon(app.name)) {
        return true;
    }

    // 3. 若该 PID 拥有隐藏的有标题主窗口（典型托盘最小化到后台模式），唤醒显示并置顶
    if (app.mainHwnd && IsWindow(app.mainHwnd)) {
        ShowWindowAsync(app.mainHwnd, SW_RESTORE);
        ShowWindowAsync(app.mainHwnd, SW_SHOW);
        return Launcher::ActivateWindow(app.mainHwnd);
    }

    // 4. 重新拉起单实例可执行文件（如 WorkBuddy / KeyBuddy / 微信 / Clash Verge 会自动唤醒主界面）
    if (!app.exePath.empty()) {
        return Launcher::Launch(app.exePath);
    }
    return false;
}

std::vector<TrayIconEntry> TrayBridge::EnumerateTrayIcons() {
    std::vector<TrayIconEntry> out;
    winrt::com_ptr<IUIAutomation> uia;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(uia.put()))) ||
        !uia) {
        return out;
    }

    if (HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        if (HWND notify = FindWindowExW(tray, nullptr, L"TrayNotifyWnd", nullptr)) {
            CollectFromHwnd(uia.get(), notify, false, out);
        } else {
            CollectFromHwnd(uia.get(), tray, false, out);
        }
    }
    if (HWND overflow = FindWindowW(L"NotifyIconOverflowWindow", nullptr)) {
        CollectFromHwnd(uia.get(), overflow, true, out);
    }
    if (HWND topOverflow = FindWindowW(L"TopLevelWindowForOverflowXamlIsland", nullptr)) {
        CollectFromHwnd(uia.get(), topOverflow, true, out);
    }
    return out;
}

bool TrayBridge::InvokeTrayIcon(const std::wstring& name) {
    if (name.empty()) return false;
    winrt::com_ptr<IUIAutomation> uia;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(uia.put()))) ||
        !uia) {
        return false;
    }

    if (HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        if (HWND notify = FindWindowExW(tray, nullptr, L"TrayNotifyWnd", nullptr)) {
            if (TryInvokeInHwnd(uia.get(), notify, name)) return true;
        }
        if (TryInvokeInHwnd(uia.get(), tray, name)) return true;
    }
    if (HWND overflow = FindWindowW(L"NotifyIconOverflowWindow", nullptr)) {
        if (TryInvokeInHwnd(uia.get(), overflow, name)) return true;
    }
    if (HWND topOverflow = FindWindowW(L"TopLevelWindowForOverflowXamlIsland", nullptr)) {
        if (TryInvokeInHwnd(uia.get(), topOverflow, name)) return true;
    }
    return false;
}
