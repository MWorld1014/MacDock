#pragma once

#include <cwchar>
#include <string>

namespace tray_wake {

enum class TrayWakeProtocol {
    None,
    WeChat4NotifyV4,
    QtTrayNotifyV4,
    WeChat3Restore,
    ElectronChromiumTray,
    ListaryNotifyV4,
    TauriTray,
    GeminiTray,
    MochiTray,
    DouyinTray,
    GameViewerTray,
    HNotifyIconTray,
    WpfTaskbarIconTray,
    WinFormsTray,
};

struct TrayWakeSpec {
    TrayWakeProtocol protocol = TrayWakeProtocol::None;
    unsigned int callbackMsg = 0;
    bool useNotifyV4NinSelect = false;
    bool allowPhase2Fallback = false;
};

// 按托盘回调窗口类名与标题分类精确唤醒协议（纯函数，单测锁定防回归）：
// - 微信 4.x (WxTrayIconMessageWindow / *WxTrayIconMessageWindowClass*) 必须使用 0x8385 + NOTIFYICON_VERSION_4 NIN_SELECT (0x0400)！
// - 未知协议（如网易云 orpheus_trayicon_window）一律返回 None，严禁盲发 WM_USER/WM_APP 引发闪退！
inline TrayWakeSpec ClassifyTrayCallbackWindow(const wchar_t* cls, const wchar_t* title, bool isVisible) {
    const wchar_t* c = cls ? cls : L"";
    const wchar_t* t = title ? title : L"";

    if (wcscmp(t, L"WxTrayIconMessageWindow") == 0 || wcsstr(c, L"WxTrayIconMessageWindowClass") != nullptr) {
        // 真机防线（BUG 5）：微信 4.x 托盘点击为 Toggle 行为，单次 NIN_SELECT 即可精准唤醒，
        // 严禁 allowPhase2Fallback 补发第二次 WM_LBUTTONUP 将刚弹出的微信窗口当场收回隐藏！
        return {TrayWakeProtocol::WeChat4NotifyV4, 0x8385u, true, false};
    }
    if (wcscmp(t, L"QTrayIconMessageWindow") == 0 || wcsstr(t, L"TrayIconMessageWindow") != nullptr ||
        wcsstr(c, L"TrayIconMessageWindowClass") != nullptr || wcsstr(c, L"QSystemTrayIconSys") != nullptr) {
        return {TrayWakeProtocol::QtTrayNotifyV4, 0x8065u /*WM_APP + 101*/, true, false};
    }
    if (wcscmp(c, L"WeChatMainWndForPC") == 0) {
        return {TrayWakeProtocol::WeChat3Restore, 0u, false, false};
    }
    if (wcscmp(c, L"Chrome_StatusTrayWindow") == 0 || wcsstr(c, L"NotifyIconHostWindow") != nullptr) {
        return {TrayWakeProtocol::ElectronChromiumTray, 0x8001u /*WM_APP + 1*/, false, true};
    }
    if (wcscmp(c, L"ListaryRustTrayHost") == 0) {
        return {TrayWakeProtocol::ListaryNotifyV4, 0x8055u, false, false};
    }
    if (wcscmp(c, L"tray_icon_app") == 0) {
        return {TrayWakeProtocol::TauriTray, 0x1772u, false, false};
    }
    if (wcscmp(c, L"Gemini.AppLauncher.MessageWindow") == 0) {
        return {TrayWakeProtocol::GeminiTray, 0x8000u /*WM_APP*/, false, false};
    }
    if (wcsncmp(c, L"HwndWrapper[Mochi.Desktop", 25) == 0) {
        return {TrayWakeProtocol::MochiTray, 0x042Au /*WM_USER + 42*/, false, false};
    }
    if (wcscmp(c, L"TRAY_CLASS") == 0) {
        return {TrayWakeProtocol::DouyinTray, 0x041Bu, false, false};
    }
    if (_wcsicmp(t, L"CA4BDE8A-7139-44FE-96B2-9CF79E381B20") == 0) {
        return {TrayWakeProtocol::GameViewerTray, 0x07E9u, false, true};
    }
    if (wcsncmp(c, L"H.NotifyIcon_", 13) == 0) {
        return {TrayWakeProtocol::HNotifyIconTray, 0x0401u /*WM_USER + 1*/, false, false};
    }
    if (wcscmp(c, L"WindowMessageSink") == 0 || wcsncmp(c, L"WPFTaskbarIcon", 14) == 0) {
        return {TrayWakeProtocol::WpfTaskbarIconTray, 0x0400u /*WM_USER*/, false, false};
    }
    if (wcsncmp(c, L"WindowsForms10.Window.", 22) == 0 && !isVisible) {
        return {TrayWakeProtocol::WinFormsTray, 0x0800u /*WM_USER + 1024*/, false, false};
    }
    return {};
}

inline std::wstring ToLowerSafe(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t ch : s) {
        if (ch >= L'A' && ch <= L'Z') out.push_back(static_cast<wchar_t>(ch - L'A' + L'a'));
        else out.push_back(ch);
    }
    return out;
}

// 判断目标 exe 路径是否属于受保护的 WindowsApps / MSIX 容器程序（如 ChatGPT Desktop），
// 此类程序严禁通过裸 CreateProcessW 重启或强行 ShowWindow 隐藏壳窗，必须走 IApplicationActivationManager 激活！
inline bool IsMsixProtectedExePath(const std::wstring& exePath) {
    const std::wstring low = ToLowerSafe(exePath);
    return low.find(L"\\windowsapps\\") != std::wstring::npos ||
           low.find(L"/windowsapps/") != std::wstring::npos;
}

// 飞书（Feishu/Lark）基于 Electron 单实例锁（app.requestSingleInstanceLock），
// 后台关闭至托盘后直接跨进程 ShowWindow(SW_SHOW) 隐藏 Chrome_WidgetWin_1 会绕过 Electron 渲染器与输入路由恢复，
// 导致窗口弹出却完全无法点击操作；必须优先通过原生单实例重拉起（second-instance 事件）干净恢复主窗与交互！
inline bool IsElectronSingleInstanceRelaunchPreferred(const std::wstring& exeName,
                                                      const std::wstring& pinKey) {
    const std::wstring exeLow = ToLowerSafe(exeName);
    std::wstring basePin = ToLowerSafe(pinKey);
    if (const size_t hashPos = basePin.find(L'#'); hashPos != std::wstring::npos) {
        basePin.resize(hashPos);
    }
    return exeLow == L"feishu.exe" || exeLow == L"lark.exe" ||
           basePin == L"feishu" || basePin == L"lark";
}

// v2rayN（Avalonia）关闭到托盘后，跨进程 ShowWindow(SW_SHOW/SW_RESTORE) 会绕过其窗口状态机：
// 应用仍认为窗口已关闭（关闭按钮随后失效），再次最小化/恢复时 ANGLE 渲染表面失效，客户区变透明。
// 真机实证 v2rayN 7.25.6：再次运行 v2rayN.exe 由单实例入口恢复窗口，PID 不变、无新进程、画面正常。
// 因此这类应用统一走「原生再启动唤醒」，禁止外部强显。
inline bool PrefersAppNativeRelaunchWake(const std::wstring& exeName, const std::wstring& pinKey) {
    const std::wstring exeLow = ToLowerSafe(exeName);
    std::wstring basePin = ToLowerSafe(pinKey);
    if (const size_t hashPos = basePin.find(L'#'); hashPos != std::wstring::npos) {
        basePin.resize(hashPos);
    }
    // 豆包（Doubao.exe）同为 Chromium/Electron 架构（窗口类 Chrome_WidgetWin_1）：
    // 跨进程强行显示隐藏主窗口会把网页渲染成可以显示但完全无法点击/最大化的死页面，同样只走原生单实例唤醒。
    return exeLow == L"v2rayn.exe" || basePin == L"v2rayn" ||
           exeLow == L"doubao.exe" || basePin == L"doubao";
}

// 判定是否应跳过 Stage B2（DirectMainWake 跨进程强显隐藏主窗），防止破坏 Electron / MSIX / Chromium 渲染状态机
inline bool ShouldSkipDirectHiddenWindowShow(const std::wstring& exeName,
                                             const std::wstring& pinKey,
                                             const std::wstring& exePath) {
    if (IsElectronSingleInstanceRelaunchPreferred(exeName, pinKey)) return true;
    if (PrefersAppNativeRelaunchWake(exeName, pinKey)) return true;
    if (IsMsixProtectedExePath(exePath)) return true;
    const std::wstring exeLow = ToLowerSafe(exeName);
    std::wstring basePin = ToLowerSafe(pinKey);
    if (const size_t hashPos = basePin.find(L'#'); hashPos != std::wstring::npos) {
        basePin.resize(hashPos);
    }
    // QQ NT (QQ.exe) 为 Electron Chrome_WidgetWin_1 架构：跨进程强显隐藏壳窗 + RedrawWindow 会破坏渲染器导致最小化后彻底卡死！
    if (exeLow == L"chatgpt.exe" || exeLow == L"code.exe" ||
        exeLow == L"qq.exe" || basePin == L"qq") {
        return true;
    }
    return false;
}

// 规范化 Steam 子进程路径：...\bin\cef\cef.win7x64\steamwebhelper.exe -> ...\steam.exe
inline std::wstring NormalizeSteamExePath(const std::wstring& exePath) {
    const std::wstring low = ToLowerSafe(exePath);
    if (low.find(L"steamwebhelper.exe") == std::wstring::npos) return exePath;
    const size_t binPos = low.find(L"\\bin\\cef");
    if (binPos != std::wstring::npos && binPos > 2) {
        return exePath.substr(0, binPos) + L"\\steam.exe";
    }
    const size_t slash = exePath.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        return exePath.substr(0, slash) + L"\\steam.exe";
    }
    return exePath;
}

// 规范化 Windhawk UI 路径：...\UI\windhawk.exe -> ...\windhawk.exe
inline std::wstring NormalizeWindhawkExePath(const std::wstring& exePath) {
    const std::wstring low = ToLowerSafe(exePath);
    const std::wstring suffix = L"\\ui\\windhawk.exe";
    if (low.size() >= suffix.size() &&
        low.compare(low.size() - suffix.size(), suffix.size(), suffix) == 0) {
        return exePath.substr(0, exePath.size() - suffix.size()) + L"\\windhawk.exe";
    }
    return exePath;
}

// 360 托盘守护进程映射到可拉起主界面的可执行文件名
inline std::wstring Resolve360MainExeName(const std::wstring& exeNameLower) {
    if (exeNameLower == L"360tray.exe") return L"360Safe.exe";
    if (exeNameLower == L"360sdtray.exe") return L"360sd.exe";
    return {};
}

inline bool IsPddMerchantExeName(const std::wstring& exeNameLower) {
    return exeNameLower == L"pddworkbench.exe" || exeNameLower == L"pddim.exe" ||
           exeNameLower == L"pddmerchant.exe" || exeNameLower == L"pinduoduo.exe" ||
           exeNameLower == L"pddclient.exe";
}

// 强防线：当目标进程族仍有存活进程时，判断能否通过“再次运行 exe（Stage C ReLaunch）”来尝试唤醒。
// 微信 3.x/4.x、QQ/TIM、千牛/旺旺、企微/钉钉/TG/Discord 及常见代理客户端在进程已存活时再次运行 exe
// 极易弹出全新的登录窗口或破坏多开/代理实例，必须严格禁止！
// 注：飞书（feishu.exe / lark.exe）为标准 Electron 单实例架构，允许通过单实例 IPC 干净恢复主窗交互。
inline bool CanRelaunchExeWhenProcessAlive(const std::wstring& exeNameLower,
                                           const std::wstring& pinKeyLower,
                                           bool isSpecificMultiAccountSlot) {
    if (isSpecificMultiAccountSlot) return false;
    // v2rayN 单实例再启动已被真机验证安全（同 PID、无新进程、无登录窗），用于替代会破坏 Avalonia 状态机的强显唤醒。
    if (PrefersAppNativeRelaunchWake(exeNameLower, pinKeyLower)) return true;

    std::wstring basePin = pinKeyLower;
    if (const size_t hashPos = basePin.find(L'#'); hashPos != std::wstring::npos) {
        basePin.resize(hashPos);
    }

    if (exeNameLower == L"weixin.exe" || exeNameLower == L"wechat.exe" ||
        basePin == L"weixin" || basePin == L"wechat") {
        return false;
    }
    if (exeNameLower == L"qq.exe" || exeNameLower == L"tim.exe" ||
        exeNameLower == L"qqsclauncher.exe" || exeNameLower == L"qqlauncher.exe" ||
        exeNameLower == L"timsclauncher.exe" || basePin == L"qq" || basePin == L"tim") {
        return false;
    }
    if (exeNameLower == L"aliworkbench.exe" || exeNameLower == L"qianniu.exe" ||
        exeNameLower == L"aliim.exe" || exeNameLower == L"wangwang.exe" ||
        basePin == L"aliworkbench" || basePin == L"qianniu" || basePin == L"aliim") {
        return false;
    }
    if (exeNameLower == L"wxwork.exe" || exeNameLower == L"dingtalk.exe" ||
        exeNameLower == L"telegram.exe" || exeNameLower == L"discord.exe" ||
        basePin == L"wxwork" || basePin == L"dingtalk" ||
        basePin == L"telegram" || basePin == L"discord") {
        return false;
    }
    if (exeNameLower == L"clash-verge.exe" || exeNameLower == L"clash.exe" ||
        exeNameLower == L"flclash.exe" || exeNameLower == L"mihomo-party.exe" ||
        exeNameLower == L"clash-nyanpasu.exe" ||
        exeNameLower == L"karing.exe" || exeNameLower == L"nekoray.exe" ||
        exeNameLower == L"nekobox.exe" || exeNameLower == L"hiddify.exe" ||
        basePin == L"clash-verge" || basePin == L"clash" ||
        basePin == L"karing" || basePin == L"flclash" || basePin == L"mihomo-party") {
        return false;
    }
    if (exeNameLower == L"league of legends.exe" || exeNameLower == L"leagueclient.exe" ||
        exeNameLower == L"leagueclientux.exe" || basePin == L"leagueoflegends_game" ||
        basePin == L"leagueoflegends_client" || basePin == L"leagueclientux" ||
        basePin == L"leagueclient") {
        return false;
    }
    return true;
}

// 过滤微信 4.x 内部隐藏小辅助窗（真机实证：cls='Qt51514QWindowIcon' title='Weixin' vis=0 norm=175x197），
// 防止 Stage B2 或 EnumerateBackgroundApps 将该内部小窗误当成微信主窗口激活！
inline bool IsWeChatSmallAuxiliaryWindow(const std::wstring& exeNameLower,
                                         const wchar_t* cls,
                                         const wchar_t* title,
                                         bool visible,
                                         int normW,
                                         int normH) {
    if (exeNameLower != L"weixin.exe" && exeNameLower != L"wechat.exe") return false;
    const wchar_t* c = cls ? cls : L"";
    const wchar_t* t = title ? title : L"";
    if (wcscmp(c, L"WeChatMainWndForPC") == 0 || wcscmp(c, L"mmui::MainWindow") == 0) {
        return false;
    }
    if (!visible && (normW < 360 || normH < 280)) {
        return true;
    }
    if (wcscmp(t, L"Weixin") == 0 && (normW < 360 || normH < 280)) {
        return true;
    }
    return false;
}

// 判断某窗口是否为微信真实主窗口（过滤 175x197 隐藏辅助窗与独立联系人子聊天窗）
inline bool IsWeChatTrueMainWindowCandidate(const wchar_t* cls, const wchar_t* title, int normW, int normH) {
    const wchar_t* c = cls ? cls : L"";
    const wchar_t* t = title ? title : L"";
    if (wcscmp(c, L"WeChatMainWndForPC") == 0 || wcscmp(c, L"mmui::MainWindow") == 0) {
        return true;
    }
    if (normW < 360 || normH < 280) {
        return false;
    }
    return wcscmp(t, L"微信") == 0 || wcscmp(t, L"WeChat") == 0 ||
           wcscmp(t, L"微信测试版") == 0 || wcscmp(t, L"Weixin") == 0;
}

struct TrayPinholeClipRect {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;
    bool valid = false;
};

// 将目标托盘按钮屏幕中心 (btnScreenX, btnScreenY) 映射为容器窗口坐标系内极小针孔裁剪区（默认 3×3 物理像素），
// 让 DWM 把整个 Windows 任务栏 / Win11 XAML 溢出框 99.9999% 彻底裁剪隐形，仅开放鼠标指针尖端下极小针孔供原生右键命中。
inline TrayPinholeClipRect ComputeTrayPinholeClipRect(int winLeft, int winTop, int winRight, int winBottom,
                                                      int btnScreenX, int btnScreenY, int halfRadiusPx = 1) {
    const int w = winRight - winLeft;
    const int h = winBottom - winTop;
    if (w <= 0 || h <= 0) return {};
    const int lx = btnScreenX - winLeft;
    const int ly = btnScreenY - winTop;
    if (lx < 0 || lx >= w || ly < 0 || ly >= h) return {};
    const int r = (halfRadiusPx < 0) ? 0 : halfRadiusPx;
    const int cl = (lx - r > 0) ? (lx - r) : 0;
    const int ct = (ly - r > 0) ? (ly - r) : 0;
    int cr = lx + r + 1;
    if (cr > w) cr = w;
    if (cr <= cl) cr = (cl + 1 <= w) ? (cl + 1) : w;
    int cb = ly + r + 1;
    if (cb > h) cb = h;
    if (cb <= ct) cb = (ct + 1 <= h) ? (ct + 1) : h;
    return {cl, ct, cr, cb, (cr > cl && cb > ct)};
}

// 判断某目录是否为独立软件安装子目录（用于归并同目录多进程套件，如 IntelGraphicsSoftware + Overlay），
// 严格排除系统目录与桌面/下载等公共根目录，避免误把无关进程并入 familyPids！
inline bool IsDedicatedAppInstallDir(const std::wstring& dirLower) {
    if (dirLower.size() < 8) return false;
    std::wstring d = dirLower;
    while (!d.empty() && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
    if (d.size() < 8) return false;

    const auto endsWithSeg = [&](const wchar_t* seg) {
        const size_t slen = wcslen(seg);
        if (d.size() < slen) return false;
        if (d.compare(d.size() - slen, slen, seg) != 0) return false;
        return d.size() == slen || d[d.size() - slen - 1] == L'\\' || d[d.size() - slen - 1] == L'/';
    };

    if (d.find(L"\\windows\\") != std::wstring::npos || endsWithSeg(L"windows") ||
        endsWithSeg(L"system32") || endsWithSeg(L"syswow64") ||
        endsWithSeg(L"desktop") || endsWithSeg(L"downloads") || endsWithSeg(L"documents") ||
        endsWithSeg(L"temp") || endsWithSeg(L"program files") || endsWithSeg(L"program files (x86)") ||
        endsWithSeg(L"programs") || endsWithSeg(L"appdata") || endsWithSeg(L"local") ||
        endsWithSeg(L"roaming")) {
        return false;
    }

    int sepCount = 0;
    for (wchar_t ch : d) {
        if (ch == L'\\' || ch == L'/') ++sepCount;
    }
    return sepCount >= 2;
}

}  // namespace tray_wake
