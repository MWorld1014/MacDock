#pragma once

#include <atomic>
#include <cwctype>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>

enum class HotkeyAction {
    Launchpad = 1,
    MissionControl = 2,
    ToggleStageManager = 3,
    ControlCenter = 4,
    NotificationCenter = 5,
    ToggleTaskbar = 6,
    StageSwitchNext = 7,
    StageSwitchPrev = 8,
    StageSwitchCommit = 9,
    StageSwitchCancel = 10,
    Spotlight = 11,
    SnapLeft = 12,
    SnapRight = 13,
    SnapCenter = 14,
    SnapMaximize = 15,
    QuickSearch = 16,
    ShowDesktop = 17,
};

namespace hotkey_logic {

inline bool IsShortcutDisabled(const std::wstring& raw) {
    std::wstring low;
    low.reserve(raw.size());
    for (wchar_t ch : raw) {
        if (!iswspace(ch)) low.push_back(static_cast<wchar_t>(towlower(ch)));
    }
    return low.empty() || low == L"off" || low == L"none" || low == L"disabled";
}

// 解析规范/自定义快捷键字符串（如 "ctrl+alt+l"、"alt+space"、"ctrl+shift+f2"、"f4"、"off"）：
// 安全约束：非功能键（非 F1-F12）必须至少包含 Ctrl/Alt/Shift/Win 修饰键之一，严禁将裸字母/数字/空格注册为全局热键破坏日常打字！
// 同时拦截 Alt+F4 / Win+L 等系统高危组合。
inline bool ParseShortcutString(const std::wstring& raw, UINT& outMods, UINT& outVk) {
    outMods = 0;
    outVk = 0;
    if (IsShortcutDisabled(raw)) return false;

    std::wstring low;
    low.reserve(raw.size());
    for (wchar_t ch : raw) {
        if (!iswspace(ch)) low.push_back(static_cast<wchar_t>(towlower(ch)));
    }

    UINT mods = 0;
    UINT vk = 0;
    size_t pos = 0;
    while (pos <= low.size()) {
        const size_t plus = low.find(L'+', pos);
        const std::wstring tok =
            (plus == std::wstring::npos) ? low.substr(pos) : low.substr(pos, plus - pos);
        if (!tok.empty()) {
            if (tok == L"ctrl" || tok == L"control") {
                mods |= MOD_CONTROL;
            } else if (tok == L"alt" || tok == L"menu") {
                mods |= MOD_ALT;
            } else if (tok == L"shift") {
                mods |= MOD_SHIFT;
            } else if (tok == L"win" || tok == L"super" || tok == L"meta") {
                mods |= MOD_WIN;
            } else {
                if (vk != 0) return false;  // 仅允许单个主键
                if (tok.size() == 1 && tok[0] >= L'a' && tok[0] <= L'z') {
                    vk = static_cast<UINT>(L'A' + (tok[0] - L'a'));
                } else if (tok.size() == 1 && tok[0] >= L'0' && tok[0] <= L'9') {
                    vk = static_cast<UINT>(tok[0]);
                } else if (tok.size() >= 2 && tok[0] == L'f' && tok.size() <= 3) {
                    int fn = 0;
                    bool okNum = true;
                    for (size_t i = 1; i < tok.size(); ++i) {
                        if (tok[i] < L'0' || tok[i] > L'9') {
                            okNum = false;
                            break;
                        }
                        fn = fn * 10 + (tok[i] - L'0');
                    }
                    if (!okNum || fn < 1 || fn > 12) return false;
                    vk = static_cast<UINT>(VK_F1 + (fn - 1));
                } else if (tok == L"space") {
                    vk = VK_SPACE;
                } else if (tok == L"tab") {
                    vk = VK_TAB;
                } else if (tok == L"up") {
                    vk = VK_UP;
                } else if (tok == L"down") {
                    vk = VK_DOWN;
                } else if (tok == L"left") {
                    vk = VK_LEFT;
                } else if (tok == L"right") {
                    vk = VK_RIGHT;
                } else if (tok == L"enter" || tok == L"return") {
                    vk = VK_RETURN;
                } else if (tok == L"home") {
                    vk = VK_HOME;
                } else if (tok == L"end") {
                    vk = VK_END;
                } else if (tok == L"pgup" || tok == L"pageup") {
                    vk = VK_PRIOR;
                } else if (tok == L"pgdn" || tok == L"pagedown") {
                    vk = VK_NEXT;
                } else if (tok == L"ins" || tok == L"insert") {
                    vk = VK_INSERT;
                } else if (tok == L"del" || tok == L"delete") {
                    vk = VK_DELETE;
                } else if (tok == L"`" || tok == L"grave" || tok == L"tilde") {
                    vk = VK_OEM_3;
                } else if (tok == L"-" || tok == L"minus") {
                    vk = VK_OEM_MINUS;
                } else if (tok == L"=" || tok == L"equal") {
                    vk = VK_OEM_PLUS;
                } else if (tok == L"[") {
                    vk = VK_OEM_4;
                } else if (tok == L"]") {
                    vk = VK_OEM_6;
                } else if (tok == L";") {
                    vk = VK_OEM_1;
                } else if (tok == L"'") {
                    vk = VK_OEM_7;
                } else if (tok == L",") {
                    vk = VK_OEM_COMMA;
                } else if (tok == L".") {
                    vk = VK_OEM_PERIOD;
                } else if (tok == L"/") {
                    vk = VK_OEM_2;
                } else {
                    return false;
                }
            }
        }
        if (plus == std::wstring::npos) break;
        pos = plus + 1;
    }

    if (vk == 0) return false;
    const bool isFunctionKey = (vk >= VK_F1 && vk <= VK_F12);
    if (mods == 0 && !isFunctionKey) return false;
    if (mods == MOD_SHIFT && !isFunctionKey) return false;  // 防止 Shift+字母 阻断大写输入
    // 禁止劫持系统致命热键（Alt+F4 关闭窗口 / Win+L 锁屏 / Ctrl+Alt+Del）
    if (mods == MOD_ALT && vk == VK_F4) return false;
    if (mods == MOD_WIN && vk == 'L') return false;
    if ((mods == (MOD_CONTROL | MOD_ALT)) && vk == VK_DELETE) return false;

    outMods = mods;
    outVk = vk;
    return true;
}

inline std::wstring VkToCanonicalToken(UINT vk) {
    if (vk >= 'A' && vk <= 'Z') {
        return std::wstring(1, static_cast<wchar_t>(L'a' + (vk - 'A')));
    }
    if (vk >= '0' && vk <= '9') {
        return std::wstring(1, static_cast<wchar_t>(vk));
    }
    if (vk >= VK_F1 && vk <= VK_F12) {
        return L"f" + std::to_wstring(static_cast<int>(vk - VK_F1 + 1));
    }
    switch (vk) {
        case VK_SPACE: return L"space";
        case VK_TAB: return L"tab";
        case VK_UP: return L"up";
        case VK_DOWN: return L"down";
        case VK_LEFT: return L"left";
        case VK_RIGHT: return L"right";
        case VK_RETURN: return L"enter";
        case VK_HOME: return L"home";
        case VK_END: return L"end";
        case VK_PRIOR: return L"pgup";
        case VK_NEXT: return L"pgdn";
        case VK_INSERT: return L"ins";
        case VK_DELETE: return L"del";
        case VK_OEM_3: return L"`";
        case VK_OEM_MINUS: return L"-";
        case VK_OEM_PLUS: return L"=";
        case VK_OEM_4: return L"[";
        case VK_OEM_6: return L"]";
        case VK_OEM_1: return L";";
        case VK_OEM_7: return L"'";
        case VK_OEM_COMMA: return L",";
        case VK_OEM_PERIOD: return L".";
        case VK_OEM_2: return L"/";
        default: return {};
    }
}

inline std::wstring FormatShortcutCanonical(UINT mods, UINT vk) {
    const std::wstring keyTok = VkToCanonicalToken(vk);
    if (keyTok.empty()) return L"off";
    const UINT cleanMods = mods & (MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN);
    const bool isFn = (vk >= VK_F1 && vk <= VK_F12);
    if ((cleanMods == 0 || cleanMods == MOD_SHIFT) && !isFn) return L"off";
    if (cleanMods == MOD_ALT && vk == VK_F4) return L"off";
    if (cleanMods == MOD_WIN && vk == 'L') return L"off";
    if (cleanMods == (MOD_CONTROL | MOD_ALT) && vk == VK_DELETE) return L"off";

    std::wstring out;
    auto add = [&](const wchar_t* part) {
        if (!out.empty()) out.push_back(L'+');
        out += part;
    };
    if (cleanMods & MOD_CONTROL) add(L"ctrl");
    if (cleanMods & MOD_ALT) add(L"alt");
    if (cleanMods & MOD_SHIFT) add(L"shift");
    if (cleanMods & MOD_WIN) add(L"win");
    add(keyTok.c_str());
    return out;
}

inline std::wstring NormalizeShortcutString(const std::wstring& raw, const std::wstring& fallback = L"off") {
    if (IsShortcutDisabled(raw)) return L"off";
    UINT mods = 0, vk = 0;
    if (ParseShortcutString(raw, mods, vk)) {
        return FormatShortcutCanonical(mods, vk);
    }
    return fallback;
}

inline std::wstring FormatShortcutDisplay(const std::wstring& raw) {
    UINT mods = 0, vk = 0;
    if (!ParseShortcutString(raw, mods, vk)) {
        return L"未设置（不占用）";
    }
    std::wstring out;
    auto add = [&](const std::wstring& part) {
        if (!out.empty()) out += L" + ";
        out += part;
    };
    if (mods & MOD_CONTROL) add(L"Ctrl");
    if (mods & MOD_ALT) add(L"Alt");
    if (mods & MOD_SHIFT) add(L"Shift");
    if (mods & MOD_WIN) add(L"Win");

    if (vk >= 'A' && vk <= 'Z') {
        add(std::wstring(1, static_cast<wchar_t>(vk)));
    } else if (vk >= '0' && vk <= '9') {
        add(std::wstring(1, static_cast<wchar_t>(vk)));
    } else if (vk >= VK_F1 && vk <= VK_F12) {
        add(L"F" + std::to_wstring(static_cast<int>(vk - VK_F1 + 1)));
    } else {
        switch (vk) {
            case VK_SPACE: add(L"Space"); break;
            case VK_TAB: add(L"Tab"); break;
            case VK_UP: add(L"↑"); break;
            case VK_DOWN: add(L"↓"); break;
            case VK_LEFT: add(L"←"); break;
            case VK_RIGHT: add(L"→"); break;
            case VK_RETURN: add(L"Enter"); break;
            case VK_HOME: add(L"Home"); break;
            case VK_END: add(L"End"); break;
            case VK_PRIOR: add(L"PgUp"); break;
            case VK_NEXT: add(L"PgDn"); break;
            case VK_INSERT: add(L"Ins"); break;
            case VK_DELETE: add(L"Del"); break;
            default: add(VkToCanonicalToken(vk)); break;
        }
    }
    return out;
}

// 彻底根治 Win+L 锁屏 / UAC 安全桌面切换丢失 VK_LWIN KEYUP（甚至 Windows 内核 GetAsyncKeyState 残留卡死）导致解锁后按 1-9 与输入法选词按 1 狂启 Dock 应用的缺陷：
// - 处理 Win 键本身时按 keyDown 更新缓存并解除锁屏门闩；
// - 处理 Win+L（即将锁屏）或 WTS 锁屏/解锁时立即置位 requireFreshWinDown = true；
// - 在收到解锁后的第一次全新物理 Win 按下之前，即使系统内核 GetAsyncKeyState(VK_LWIN) 错误卡在按下态，按 1-9 也一律返回 false；
// - 常规按键以内核物理按键态 asyncLWinDown / asyncRWinDown 核销过期缓存，绝不误触 Dock！
inline bool ReconcileWinKeyState(bool& cachedLWin, bool& cachedRWin, bool asyncLWinDown,
                                 bool asyncRWinDown, DWORD vkCode, bool keyDown, bool keyUp,
                                 bool& winMaskSentForChord, bool& requireFreshWinDown) {
    if (vkCode == VK_LWIN) {
        cachedLWin = keyDown;
        requireFreshWinDown = false;
        if (keyUp) winMaskSentForChord = false;
        return cachedLWin || cachedRWin || asyncLWinDown || asyncRWinDown;
    }
    if (vkCode == VK_RWIN) {
        cachedRWin = keyDown;
        requireFreshWinDown = false;
        if (keyUp) winMaskSentForChord = false;
        return cachedLWin || cachedRWin || asyncLWinDown || asyncRWinDown;
    }

    if (!asyncLWinDown) cachedLWin = false;
    if (!asyncRWinDown) cachedRWin = false;
    const bool physicalWinDown = asyncLWinDown || asyncRWinDown;
    if (!physicalWinDown) {
        winMaskSentForChord = false;
        requireFreshWinDown = false;
        return false;
    }
    // 锁屏/解锁门闩生效期内，尚未观察到解锁后的全新物理 Win 按下：拒绝把 1-9 / 输入法选词误判为 Win+1..9！
    if (requireFreshWinDown) {
        cachedLWin = false;
        cachedRWin = false;
        winMaskSentForChord = false;
        return false;
    }
    // 用户按 Win+L 即将切走安全锁屏桌面，提前清零缓存并挂起锁屏门闩
    if (keyDown && vkCode == 'L') {
        cachedLWin = false;
        cachedRWin = false;
        winMaskSentForChord = false;
        requireFreshWinDown = true;
    }
    return true;
}

}  // namespace hotkey_logic

// 非侵入式 macOS 全局快捷键 + Win+1..9 槽位切换 + 快捷分屏（键盘+鼠标侧键）+ 可选台前调度替代原生 Alt+Tab + 屏幕热角。
class HotkeyManager {
public:
    using ActionCallback = std::function<void(HotkeyAction)>;

    HotkeyManager() = default;
    ~HotkeyManager();

    void Initialize(HWND targetHwnd, ActionCallback onAction);
    void SetHotkeysEnabled(bool enabled);
    void SetSnapHotkeysEnabled(bool enabled);
    void SetHotCornersEnabled(bool enabled);
    void SetWinDigitSwitchEnabled(bool enabled);
    void SetMouseSideButtonSnapEnabled(bool enabled);
    void SetGameModeSuspended(bool suspended);
    void ResetModifierStates();
    void DisableAll();

    void ConfigureLaunchpadHotkey(const std::wstring& shortcut);
    void ConfigureSpotlightHotkey(const std::wstring& shortcut);
    void ConfigureActionHotkey(HotkeyAction action, const std::wstring& shortcut);
    void ConfigureHotCornerActions(int topLeft, int topRight, int bottomLeft, int bottomRight);
    void ConfigureStageSwitcher(bool enabled, const std::wstring& shortcut);
    void ConfigureQuickSearchHotkey(bool enabled, const std::wstring& shortcut);

    int RegisteredHotkeyCount() const { return m_registeredHotkeyCount; }
    bool HasActiveLowLevelHooks() const {
        return m_wantKbHook.load(std::memory_order_acquire) || m_wantMouseHook.load(std::memory_order_acquire);
    }

    bool HandleHotkeyMessage(WPARAM wParam);
    bool HandleStageSwitchMessage(WPARAM wParam, LPARAM lParam);
    void PollHotCorners(HMONITOR monitor, float dtSec);

    static UINT StageSwitchMessage() { return WM_APP + 41; }
    static UINT WinDigitSwitchMessage() { return WM_APP + 42; }

private:
    static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK LowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam);

    void RebindStandardHotkeys();
    void UnregisterAll();
    void UpdateLowLevelHooks();
    void UninstallAllHooks();
    void HookThreadMain(std::shared_ptr<std::promise<DWORD>> readyPromise);

    static HotkeyManager* s_instance;

    HWND m_hwnd = nullptr;
    ActionCallback m_onAction;
    bool m_hotkeysEnabled = false;
    bool m_snapHotkeysEnabled = false;
    bool m_hotCornersEnabled = false;
    int m_registeredHotkeyCount = 0;
    // 默认彻底关闭底层键盘与鼠标钩子：绝不擅自拦截 Win+1..9 或鼠标侧键，仅在用户显式勾选后开启！
    std::atomic<bool> m_winDigitSwitchEnabled{false};
    std::atomic<bool> m_mouseSideSnapEnabled{false};
    std::atomic<bool> m_gameModeSuspended{false};
    std::wstring m_launchpadShortcut = L"ctrl+alt+l";
    std::wstring m_spotlightShortcut = L"ctrl+alt+f";
    std::wstring m_missionControlShortcut = L"ctrl+alt+up";
    std::wstring m_stageManagerShortcut = L"ctrl+alt+s";
    std::wstring m_controlCenterShortcut = L"ctrl+alt+c";
    std::wstring m_notificationCenterShortcut = L"ctrl+alt+n";
    std::wstring m_toggleTaskbarShortcut = L"ctrl+alt+t";
    bool m_quickSearchHotkeyEnabled = false;
    std::wstring m_quickSearchShortcut = L"double_ctrl";

    std::atomic<bool> m_stageSwitchEnabled{false};
    std::atomic<bool> m_stageUseAltTab{true};
    std::wstring m_stageShortcut = L"alt+tab";
    HHOOK m_kbHook = nullptr;
    HHOOK m_mouseHook = nullptr;
    std::thread m_hookThread;
    std::atomic<DWORD> m_hookThreadId{0};
    std::atomic<bool> m_hookThreadStop{false};
    std::atomic<bool> m_wantKbHook{false};
    std::atomic<bool> m_wantMouseHook{false};
    std::atomic<bool> m_altTabSessionActive{false};
    std::atomic<bool> m_lwinDown{false};
    std::atomic<bool> m_rwinDown{false};
    std::atomic<bool> m_requireFreshWinDown{false};
    std::atomic<uint32_t> m_consumedWinDigitMask{0};
    std::atomic<bool> m_winMaskSentForChord{false};
    std::atomic<bool> m_consumedXBtn1{false};
    std::atomic<bool> m_consumedXBtn2{false};

    int m_cornerCandidate = 0;       // 0=无, 1=左上, 2=右上, 3=左下, 4=右下
    int m_cornerTL = 2;              // 触发角动作：0=无 1=启动台 2=调度中心 3=显示桌面
    int m_cornerTR = 1;
    int m_cornerBL = 0;
    int m_cornerBR = 3;
    uint64_t m_cornerEnterMs = 0;    // 真实进入极角的时间戳（毫秒），杜绝单次 tick 过线
    bool m_cornerLatched = false;    // 触发后必须离开角落 >48px 才能复位，杜绝原地循环自启
    bool m_seenOutsideCorner = false; // 启动/解锁时若鼠标本来就在角落，须先移出再滑入才有效
    float m_cornerCooldownSec = 0.0f;
};
