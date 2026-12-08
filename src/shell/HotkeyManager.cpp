#include "pch.h"

#include "shell/HotkeyManager.h"

HotkeyManager* HotkeyManager::s_instance = nullptr;

namespace {

constexpr int kIdLaunchpadPrimary = 9101;
constexpr int kIdCtrlAltUp = 9102;
constexpr int kIdCtrlAltS = 9103;
constexpr int kIdLaunchpadBackup = 9104;
constexpr int kIdCtrlAltC = 9105;
constexpr int kIdCtrlAltN = 9106;
constexpr int kIdCtrlAltT = 9107;
constexpr int kIdSpotlight = 9108;
constexpr int kIdStageCustom = 9109;
constexpr int kIdSnapLeft = 9110;
constexpr int kIdSnapRight = 9111;
constexpr int kIdSnapCenter = 9112;
constexpr int kIdSnapMaximize = 9113;
constexpr int kIdQuickSearch = 9114;

void SendHarmlessMaskKey() {
    INPUT inp[2]{};
    inp[0].type = INPUT_KEYBOARD;
    inp[0].ki.wVk = VK_F24;
    inp[1].type = INPUT_KEYBOARD;
    inp[1].ki.wVk = VK_F24;
    inp[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, inp, sizeof(INPUT));
}

}  // namespace

HotkeyManager::~HotkeyManager() {
    UninstallAllHooks();
    UnregisterAll();
    if (s_instance == this) s_instance = nullptr;
}

void HotkeyManager::Initialize(HWND targetHwnd, ActionCallback onAction) {
    m_hwnd = targetHwnd;
    m_onAction = std::move(onAction);
    s_instance = this;
    UpdateLowLevelHooks();
}

void HotkeyManager::RebindStandardHotkeys() {
    if (!m_hwnd) return;
    UnregisterAll();

    // 需求 10：全局索引自定义快捷键独立于 enableGlobalHotkeys 总开关，
    // 当用户主动改为非 double_ctrl 组合键（如 Alt+Space）时通过零钩子 RegisterHotKey 立即生效；
    // 默认 "double_ctrl" 时不注册任何系统热键（继续保持默认 RegisteredHotkeyCount() == 0）！
    if (m_quickSearchHotkeyEnabled && !m_gameModeSuspended.load(std::memory_order_acquire) &&
        m_quickSearchShortcut != L"double_ctrl" && !hotkey_logic::IsShortcutDisabled(m_quickSearchShortcut)) {
        UINT qMods = 0;
        UINT qVk = 0;
        if (hotkey_logic::ParseShortcutString(m_quickSearchShortcut, qMods, qVk)) {
            if (RegisterHotKey(m_hwnd, kIdQuickSearch, qMods | MOD_NOREPEAT, qVk)) {
                ++m_registeredHotkeyCount;
            }
        }
    }

    if (!m_hotkeysEnabled) return;

    const bool stageActive = m_stageSwitchEnabled.load(std::memory_order_acquire);
    const std::wstring stageNorm =
        stageActive ? hotkey_logic::NormalizeShortcutString(m_stageShortcut, L"off") : L"off";

    auto registerIfValid = [&](int id, const std::wstring& shortcutStr) {
        if (hotkey_logic::IsShortcutDisabled(shortcutStr)) return;
        const std::wstring norm = hotkey_logic::NormalizeShortcutString(shortcutStr, L"off");
        if (norm == L"off") return;
        if (stageActive && norm == stageNorm) return;
        UINT mods = 0;
        UINT vk = 0;
        if (hotkey_logic::ParseShortcutString(norm, mods, vk)) {
            if (RegisterHotKey(m_hwnd, id, mods | MOD_NOREPEAT, vk)) {
                ++m_registeredHotkeyCount;
            }
        }
    };

    registerIfValid(kIdLaunchpadPrimary, m_launchpadShortcut);
    registerIfValid(kIdSpotlight, m_spotlightShortcut);
    registerIfValid(kIdCtrlAltUp, m_missionControlShortcut);
    registerIfValid(kIdCtrlAltS, m_stageManagerShortcut);
    registerIfValid(kIdCtrlAltC, m_controlCenterShortcut);
    registerIfValid(kIdCtrlAltN, m_notificationCenterShortcut);
    registerIfValid(kIdCtrlAltT, m_toggleTaskbarShortcut);

    if (m_snapHotkeysEnabled) {
        if (RegisterHotKey(m_hwnd, kIdSnapLeft, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_LEFT)) {
            ++m_registeredHotkeyCount;
        }
        if (RegisterHotKey(m_hwnd, kIdSnapRight, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_RIGHT)) {
            ++m_registeredHotkeyCount;
        }
        if (RegisterHotKey(m_hwnd, kIdSnapCenter, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_DOWN)) {
            ++m_registeredHotkeyCount;
        }
        if (RegisterHotKey(m_hwnd, kIdSnapMaximize, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_RETURN)) {
            ++m_registeredHotkeyCount;
        }
    }

    if (stageActive && stageNorm != L"alt+tab" && stageNorm != L"off") {
        UINT sMods = 0;
        UINT sVk = 0;
        if (hotkey_logic::ParseShortcutString(stageNorm, sMods, sVk)) {
            if (RegisterHotKey(m_hwnd, kIdStageCustom, sMods, sVk)) {
                ++m_registeredHotkeyCount;
            }
        }
    }
}

void HotkeyManager::SetHotkeysEnabled(bool enabled) {
    if (m_hotkeysEnabled == enabled) return;
    m_hotkeysEnabled = enabled;
    RebindStandardHotkeys();
    UpdateLowLevelHooks();
}

void HotkeyManager::SetSnapHotkeysEnabled(bool enabled) {
    if (m_snapHotkeysEnabled == enabled) return;
    m_snapHotkeysEnabled = enabled;
    if (m_hotkeysEnabled) RebindStandardHotkeys();
}

void HotkeyManager::SetWinDigitSwitchEnabled(bool enabled) {
    if (m_winDigitSwitchEnabled.exchange(enabled, std::memory_order_acq_rel) == enabled) return;
    UpdateLowLevelHooks();
}

void HotkeyManager::SetMouseSideButtonSnapEnabled(bool enabled) {
    if (m_mouseSideSnapEnabled.exchange(enabled, std::memory_order_acq_rel) == enabled) return;
    UpdateLowLevelHooks();
}

void HotkeyManager::SetGameModeSuspended(bool suspended) {
    if (m_gameModeSuspended.exchange(suspended, std::memory_order_acq_rel) == suspended) return;
    ResetModifierStates();
    RebindStandardHotkeys();
    UpdateLowLevelHooks();
}

void HotkeyManager::ResetModifierStates() {
    m_altTabSessionActive.store(false, std::memory_order_release);
    m_lwinDown.store(false, std::memory_order_release);
    m_rwinDown.store(false, std::memory_order_release);
    m_consumedWinDigitMask.store(0, std::memory_order_release);
    m_winMaskSentForChord.store(false, std::memory_order_release);
    m_requireFreshWinDown.store(true, std::memory_order_release);
    m_consumedXBtn1.store(false, std::memory_order_release);
    m_consumedXBtn2.store(false, std::memory_order_release);
    m_cornerCandidate = 0;
    m_cornerEnterMs = 0;
    m_cornerLatched = false;
    m_seenOutsideCorner = false;
}

void HotkeyManager::DisableAll() {
    m_hotkeysEnabled = false;
    m_snapHotkeysEnabled = false;
    m_hotCornersEnabled = false;
    m_quickSearchHotkeyEnabled = false;
    m_winDigitSwitchEnabled.store(false, std::memory_order_release);
    m_mouseSideSnapEnabled.store(false, std::memory_order_release);
    m_stageSwitchEnabled.store(false, std::memory_order_release);
    m_altTabSessionActive.store(false, std::memory_order_release);
    UninstallAllHooks();
    UnregisterAll();
}

void HotkeyManager::ConfigureActionHotkey(HotkeyAction action, const std::wstring& shortcut) {
    const std::wstring next = hotkey_logic::NormalizeShortcutString(shortcut, L"off");
    std::wstring* slot = nullptr;
    switch (action) {
        case HotkeyAction::Launchpad: slot = &m_launchpadShortcut; break;
        case HotkeyAction::Spotlight: slot = &m_spotlightShortcut; break;
        case HotkeyAction::MissionControl: slot = &m_missionControlShortcut; break;
        case HotkeyAction::ToggleStageManager: slot = &m_stageManagerShortcut; break;
        case HotkeyAction::ControlCenter: slot = &m_controlCenterShortcut; break;
        case HotkeyAction::NotificationCenter: slot = &m_notificationCenterShortcut; break;
        case HotkeyAction::ToggleTaskbar: slot = &m_toggleTaskbarShortcut; break;
        default: return;
    }
    if (*slot == next) return;
    *slot = next;
    if (m_hotkeysEnabled) RebindStandardHotkeys();
}

void HotkeyManager::ConfigureLaunchpadHotkey(const std::wstring& shortcut) {
    ConfigureActionHotkey(HotkeyAction::Launchpad, shortcut);
}

void HotkeyManager::ConfigureSpotlightHotkey(const std::wstring& shortcut) {
    ConfigureActionHotkey(HotkeyAction::Spotlight, shortcut);
}

void HotkeyManager::SetHotCornersEnabled(bool enabled) {
    m_hotCornersEnabled = enabled;
    m_cornerCandidate = 0;
    m_cornerEnterMs = 0;
    m_cornerLatched = false;
    m_seenOutsideCorner = false;
}

void HotkeyManager::ConfigureHotCornerActions(int topLeft, int topRight, int bottomLeft, int bottomRight) {
    m_cornerTL = topLeft;
    m_cornerTR = topRight;
    m_cornerBL = bottomLeft;
    m_cornerBR = bottomRight;
}

void HotkeyManager::ConfigureStageSwitcher(bool enabled, const std::wstring& shortcut) {
    if (m_hwnd) UnregisterHotKey(m_hwnd, kIdStageCustom);

    const std::wstring norm = hotkey_logic::NormalizeShortcutString(shortcut, L"alt+tab");
    const bool effectiveEnabled = enabled && (norm != L"off");
    m_stageShortcut = norm;
    m_stageUseAltTab.store(effectiveEnabled && norm == L"alt+tab", std::memory_order_release);
    m_stageSwitchEnabled.store(effectiveEnabled, std::memory_order_release);
    m_altTabSessionActive.store(false);

    if (m_hotkeysEnabled) {
        RebindStandardHotkeys();
    } else if (effectiveEnabled && m_hwnd && norm != L"alt+tab") {
        UINT mods = 0;
        UINT vk = 0;
        if (hotkey_logic::ParseShortcutString(norm, mods, vk)) {
            if (RegisterHotKey(m_hwnd, kIdStageCustom, mods, vk)) {
                ++m_registeredHotkeyCount;
            }
        }
    }
    UpdateLowLevelHooks();
}

void HotkeyManager::UpdateLowLevelHooks() {
    const bool active = (m_hwnd != nullptr) && !m_gameModeSuspended.load(std::memory_order_acquire);
    const bool needKbHook =
        active && ((m_stageSwitchEnabled.load(std::memory_order_acquire) &&
                    m_stageUseAltTab.load(std::memory_order_acquire)) ||
                   m_winDigitSwitchEnabled.load(std::memory_order_acquire));
    const bool needMouseHook = active && m_mouseSideSnapEnabled.load(std::memory_order_acquire);

    m_wantKbHook.store(needKbHook);
    m_wantMouseHook.store(needMouseHook);

    if (!needKbHook && !needMouseHook) {
        UninstallAllHooks();
        return;
    }

    // 关键性能优化（v3.5.5）：将 WH_KEYBOARD_LL / WH_MOUSE_LL 彻底迁移到独立超高优先级专用钩子线程！
    // 主 UI 线程的 VSync 阻塞（DCompositionWaitForCompositorClock）与窗口同步再也不会阻塞系统 1000Hz 鼠标移动与输入管线！
    if (!m_hookThread.joinable()) {
        m_hookThreadStop.store(false, std::memory_order_release);
        m_hookThreadId.store(0, std::memory_order_release);
        auto readyPromise = std::make_shared<std::promise<DWORD>>();
        auto readyFuture = readyPromise->get_future();
        m_hookThread = std::thread([this, readyPromise = std::move(readyPromise)]() mutable {
            HookThreadMain(std::move(readyPromise));
        });
        // 可靠同步等待钩子线程完成 PeekMessageW 队列创建并写入 m_hookThreadId，彻底杜绝 80ms 竞态死锁
        readyFuture.get();
    }
    const DWORD tid = m_hookThreadId.load(std::memory_order_acquire);
    if (tid != 0) {
        PostThreadMessageW(tid, WM_APP + 1, 0, 0);
    }
}

void HotkeyManager::HookThreadMain(std::shared_ptr<std::promise<DWORD>> readyPromise) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    MSG msg{};
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    const DWORD tid = GetCurrentThreadId();
    m_hookThreadId.store(tid, std::memory_order_release);
    if (readyPromise) {
        readyPromise->set_value(tid);
    }

    auto syncHooks = [this]() {
        const bool wantKb = !m_hookThreadStop.load(std::memory_order_acquire) && m_wantKbHook.load();
        const bool wantMouse = !m_hookThreadStop.load(std::memory_order_acquire) && m_wantMouseHook.load();
        if (wantKb && !m_kbHook) {
            m_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, &HotkeyManager::LowLevelKeyboardProc,
                                         GetModuleHandleW(nullptr), 0);
        } else if (!wantKb && m_kbHook) {
            UnhookWindowsHookEx(m_kbHook);
            m_kbHook = nullptr;
            m_altTabSessionActive.store(false);
        }
        if (wantMouse && !m_mouseHook) {
            m_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, &HotkeyManager::LowLevelMouseProc,
                                            GetModuleHandleW(nullptr), 0);
        } else if (!wantMouse && m_mouseHook) {
            UnhookWindowsHookEx(m_mouseHook);
            m_mouseHook = nullptr;
        }
    };

    if (!m_hookThreadStop.load(std::memory_order_acquire)) {
        syncHooks();
        while (!m_hookThreadStop.load(std::memory_order_acquire) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_APP + 1) {
                syncHooks();
            } else if (msg.message == WM_APP + 2) {
                break;
            }
        }
    }

    if (m_kbHook) {
        UnhookWindowsHookEx(m_kbHook);
        m_kbHook = nullptr;
    }
    if (m_mouseHook) {
        UnhookWindowsHookEx(m_mouseHook);
        m_mouseHook = nullptr;
    }
    m_hookThreadId.store(0, std::memory_order_release);
}

void HotkeyManager::UninstallAllHooks() {
    m_wantKbHook.store(false);
    m_wantMouseHook.store(false);
    m_hookThreadStop.store(true, std::memory_order_release);
    const DWORD tid = m_hookThreadId.load(std::memory_order_acquire);
    if (tid != 0) {
        PostThreadMessageW(tid, WM_APP + 2, 0, 0);
    }
    if (m_hookThread.joinable()) {
        if (std::this_thread::get_id() == m_hookThread.get_id()) {
            m_hookThread.detach();
        } else {
            m_hookThread.join();
        }
    }
    m_altTabSessionActive.store(false);
    m_lwinDown.store(false);
    m_rwinDown.store(false);
    m_consumedWinDigitMask.store(0);
    m_winMaskSentForChord.store(false);
    m_consumedXBtn1.store(false);
    m_consumedXBtn2.store(false);
}

LRESULT CALLBACK HotkeyManager::LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && s_instance && !s_instance->m_gameModeSuspended.load(std::memory_order_acquire)) {
        const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        if ((kb->flags & LLKHF_INJECTED) != 0) {
            return CallNextHookEx(nullptr, nCode, wParam, lParam);
        }

        const bool keyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
        const bool keyUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
        if (kb->vkCode == VK_PROCESSKEY) {
            return CallNextHookEx(nullptr, nCode, wParam, lParam);
        }
        const bool altDown = (kb->flags & LLKHF_ALTDOWN) != 0;
        const bool ctrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool asyncLWin = (GetAsyncKeyState(VK_LWIN) & 0x8000) != 0;
        const bool asyncRWin = (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0;

        bool cachedL = s_instance->m_lwinDown.load(std::memory_order_acquire);
        bool cachedR = s_instance->m_rwinDown.load(std::memory_order_acquire);
        bool maskSent = s_instance->m_winMaskSentForChord.load(std::memory_order_acquire);
        bool reqFreshWin = s_instance->m_requireFreshWinDown.load(std::memory_order_acquire);
        const bool winDown = hotkey_logic::ReconcileWinKeyState(
            cachedL, cachedR, asyncLWin, asyncRWin, kb->vkCode, keyDown, keyUp, maskSent, reqFreshWin);
        s_instance->m_lwinDown.store(cachedL, std::memory_order_release);
        s_instance->m_rwinDown.store(cachedR, std::memory_order_release);
        s_instance->m_winMaskSentForChord.store(maskSent, std::memory_order_release);
        s_instance->m_requireFreshWinDown.store(reqFreshWin, std::memory_order_release);

        // 1. Item 9：适配 Win+1..9 快捷切换 Dock 应用槽位（发无害 VK_F24 掩码防弹开始菜单且绝不卡 Win 键）
        if (s_instance->m_winDigitSwitchEnabled.load(std::memory_order_acquire) &&
            kb->vkCode >= '1' && kb->vkCode <= '9') {
            const uint32_t digit = kb->vkCode - '0';
            const uint32_t bit = 1u << digit;
            if (keyDown && winDown && !altDown && !ctrlDown) {
                if (!s_instance->m_winMaskSentForChord.exchange(true)) {
                    SendHarmlessMaskKey();
                }
                s_instance->m_consumedWinDigitMask.fetch_or(bit);
                const bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
                PostMessageW(s_instance->m_hwnd, WinDigitSwitchMessage(), digit, shiftDown ? 1u : 0u);
                return 1;
            }
            if (keyUp && (s_instance->m_consumedWinDigitMask.fetch_and(~bit) & bit) != 0) {
                return 1;
            }
        }

        // 2. Item 6：台前调度 Alt+Tab 切换器（同步吞掉 Tab keyUp + 支持 Esc 取消 + 抑制孤立 Alt 触发微信菜单抢焦点）
        if (s_instance->m_stageSwitchEnabled.load(std::memory_order_acquire) &&
            s_instance->m_stageUseAltTab.load(std::memory_order_acquire)) {
            if (kb->vkCode == VK_TAB) {
                if (keyDown && altDown && !ctrlDown && !winDown) {
                    const bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
                    s_instance->m_altTabSessionActive.store(true);
                    PostMessageW(s_instance->m_hwnd, StageSwitchMessage(), shiftDown ? 1u : 0u, 0);
                    return 1;
                }
                if (keyUp && s_instance->m_altTabSessionActive.load()) {
                    return 1;
                }
            }
            if (keyDown && kb->vkCode == VK_ESCAPE && s_instance->m_altTabSessionActive.exchange(false)) {
                SendHarmlessMaskKey();
                PostMessageW(s_instance->m_hwnd, StageSwitchMessage(), 3u, 0);
                return 1;
            }
            if (keyUp && (kb->vkCode == VK_LMENU || kb->vkCode == VK_RMENU || kb->vkCode == VK_MENU)) {
                if (s_instance->m_altTabSessionActive.exchange(false)) {
                    SendHarmlessMaskKey();
                    PostMessageW(s_instance->m_hwnd, StageSwitchMessage(), 2u, 0);
                }
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

LRESULT CALLBACK HotkeyManager::LowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    // 极速短路：所有 WM_MOUSEMOVE / 普通左右键 0 开销瞬间透传（< 1 微秒）
    if (nCode != HC_ACTION || (wParam != WM_XBUTTONDOWN && wParam != WM_XBUTTONUP)) {
        return CallNextHookEx(nullptr, nCode, wParam, lParam);
    }
    if (s_instance && !s_instance->m_gameModeSuspended.load(std::memory_order_acquire) &&
        s_instance->m_mouseSideSnapEnabled.load(std::memory_order_acquire)) {
        const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        if ((ms->flags & LLMHF_INJECTED) != 0) {
            return CallNextHookEx(nullptr, nCode, wParam, lParam);
        }
        if (wParam == WM_XBUTTONDOWN || wParam == WM_XBUTTONUP) {
            const WORD xBtn = HIWORD(ms->mouseData);
            const bool isBtn1 = (xBtn == XBUTTON1);
            const bool isBtn2 = (xBtn == XBUTTON2);
            if (!isBtn1 && !isBtn2) {
                return CallNextHookEx(nullptr, nCode, wParam, lParam);
            }
            if (wParam == WM_XBUTTONUP) {
                if (isBtn1 && s_instance->m_consumedXBtn1.exchange(false)) return 1;
                if (isBtn2 && s_instance->m_consumedXBtn2.exchange(false)) return 1;
                return CallNextHookEx(nullptr, nCode, wParam, lParam);
            }

            // Item 1 零冲突鼠标侧键分屏触发条件：
            // 1) 按住 Alt + 鼠标侧键（任意位置：后退侧键左半屏 / 前进侧键右半屏）；
            // 2) 或光标停在普通应用窗口顶部标题栏带（顶部 42px 内），直接按侧键左/右分屏，普通内容区 100% 透传浏览器前进后退！
            const bool altHeld = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
            bool onWindowTitleBand = false;
            if (!altHeld) {
                if (HWND under = WindowFromPoint(ms->pt)) {
                    HWND top = GetAncestor(under, GA_ROOT);
                    if (top && IsWindowVisible(top) && !IsIconic(top)) {
                        wchar_t cls[64]{};
                        GetClassNameW(top, cls, ARRAYSIZE(cls));
                        if (wcscmp(cls, L"Progman") != 0 && wcscmp(cls, L"WorkerW") != 0 &&
                            wcscmp(cls, L"Shell_TrayWnd") != 0 && wcsncmp(cls, L"MacDock", 7) != 0) {
                            RECT wr{};
                            if (GetWindowRect(top, &wr) && ms->pt.y >= wr.top && ms->pt.y <= wr.top + 42) {
                                onWindowTitleBand = true;
                            }
                        }
                    }
                }
            }
            if (altHeld || onWindowTitleBand) {
                if (isBtn1) s_instance->m_consumedXBtn1.store(true);
                else s_instance->m_consumedXBtn2.store(true);
                PostMessageW(s_instance->m_hwnd, WM_HOTKEY, isBtn1 ? kIdSnapLeft : kIdSnapRight, 0);
                return 1;
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

void HotkeyManager::UnregisterAll() {
    m_registeredHotkeyCount = 0;
    if (!m_hwnd) return;
    UnregisterHotKey(m_hwnd, kIdLaunchpadPrimary);
    UnregisterHotKey(m_hwnd, kIdCtrlAltUp);
    UnregisterHotKey(m_hwnd, kIdCtrlAltS);
    UnregisterHotKey(m_hwnd, kIdLaunchpadBackup);
    UnregisterHotKey(m_hwnd, kIdCtrlAltC);
    UnregisterHotKey(m_hwnd, kIdCtrlAltN);
    UnregisterHotKey(m_hwnd, kIdCtrlAltT);
    UnregisterHotKey(m_hwnd, kIdSpotlight);
    UnregisterHotKey(m_hwnd, kIdStageCustom);
    UnregisterHotKey(m_hwnd, kIdSnapLeft);
    UnregisterHotKey(m_hwnd, kIdSnapRight);
    UnregisterHotKey(m_hwnd, kIdSnapCenter);
    UnregisterHotKey(m_hwnd, kIdSnapMaximize);
    UnregisterHotKey(m_hwnd, kIdQuickSearch);
}

void HotkeyManager::ConfigureQuickSearchHotkey(bool enabled, const std::wstring& shortcut) {
    std::wstring low;
    for (wchar_t ch : shortcut) {
        if (!iswspace(ch)) low.push_back(static_cast<wchar_t>(towlower(ch)));
    }
    const std::wstring norm =
        (low.empty() || low == L"double_ctrl")
            ? L"double_ctrl"
            : (hotkey_logic::IsShortcutDisabled(low) ? L"off"
                                                     : hotkey_logic::NormalizeShortcutString(shortcut, L"double_ctrl"));
    if (m_quickSearchHotkeyEnabled == enabled && m_quickSearchShortcut == norm) return;
    m_quickSearchHotkeyEnabled = enabled;
    m_quickSearchShortcut = norm;
    RebindStandardHotkeys();
}

bool HotkeyManager::HandleHotkeyMessage(WPARAM wParam) {
    if (!m_onAction) return false;
    switch (static_cast<int>(wParam)) {
        case kIdLaunchpadPrimary:
        case kIdLaunchpadBackup:
            m_onAction(HotkeyAction::Launchpad);
            return true;
        case kIdSpotlight:
            m_onAction(HotkeyAction::Spotlight);
            return true;
        case kIdCtrlAltUp:
            m_onAction(HotkeyAction::MissionControl);
            return true;
        case kIdCtrlAltS:
            m_onAction(HotkeyAction::ToggleStageManager);
            return true;
        case kIdCtrlAltC:
            m_onAction(HotkeyAction::ControlCenter);
            return true;
        case kIdCtrlAltN:
            m_onAction(HotkeyAction::NotificationCenter);
            return true;
        case kIdCtrlAltT:
            m_onAction(HotkeyAction::ToggleTaskbar);
            return true;
        case kIdStageCustom:
            m_onAction(HotkeyAction::StageSwitchNext);
            return true;
        case kIdSnapLeft:
            m_onAction(HotkeyAction::SnapLeft);
            return true;
        case kIdSnapRight:
            m_onAction(HotkeyAction::SnapRight);
            return true;
        case kIdSnapCenter:
            m_onAction(HotkeyAction::SnapCenter);
            return true;
        case kIdSnapMaximize:
            m_onAction(HotkeyAction::SnapMaximize);
            return true;
        case kIdQuickSearch:
            m_onAction(HotkeyAction::QuickSearch);
            return true;
        default:
            return false;
    }
}

bool HotkeyManager::HandleStageSwitchMessage(WPARAM wParam, LPARAM) {
    if (!m_onAction) return false;
    if (wParam == 0) {
        m_onAction(HotkeyAction::StageSwitchNext);
    } else if (wParam == 1) {
        m_onAction(HotkeyAction::StageSwitchPrev);
    } else if (wParam == 2) {
        m_onAction(HotkeyAction::StageSwitchCommit);
    } else if (wParam == 3) {
        m_onAction(HotkeyAction::StageSwitchCancel);
    }
    return true;
}

void HotkeyManager::PollHotCorners(HMONITOR /*monitor*/, float dtSec) {
    if (!m_hotCornersEnabled || !m_onAction) return;
    if (m_cornerCooldownSec > 0.0f) {
        m_cornerCooldownSec = std::max(0.0f, m_cornerCooldownSec - dtSec);
    }

    POINT pt{};
    if (!GetCursorPos(&pt)) return;
    // 始终基于光标真实所在显示器判断，杜绝多屏模式下把副屏顶边误判为主屏右上角
    HMONITOR curMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONULL);
    if (!curMon) return;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(curMon, &mi) || !PtInRect(&mi.rcMonitor, pt)) {
        m_cornerCandidate = 0;
        m_cornerEnterMs = 0;
        return;
    }

    // 确认该角是物理外角（紧邻屏幕外 2px 处无其他相连显示器，防止双屏接缝误触）
    const bool leftIsOuter = (MonitorFromPoint(POINT{mi.rcMonitor.left - 2, mi.rcMonitor.top + 8},
                                               MONITOR_DEFAULTTONULL) == nullptr);
    const bool rightIsOuter = (MonitorFromPoint(POINT{mi.rcMonitor.right + 2, mi.rcMonitor.top + 8},
                                                MONITOR_DEFAULTTONULL) == nullptr);
    const bool topIsOuter = (MonitorFromPoint(POINT{pt.x, mi.rcMonitor.top - 2},
                                              MONITOR_DEFAULTTONULL) == nullptr);
    const bool bottomIsOuter = (MonitorFromPoint(POINT{pt.x, mi.rcMonitor.bottom + 2},
                                                 MONITOR_DEFAULTTONULL) == nullptr);

    // 若已锁存（上次已触发），必须先明确离开极角区域 >48px 后才解除锁存，杜绝鼠标停在角落循环自启
    const bool nearTopLeftZone = (pt.x <= mi.rcMonitor.left + 48 && pt.y <= mi.rcMonitor.top + 48);
    const bool nearTopRightZone = (pt.x >= mi.rcMonitor.right - 49 && pt.y <= mi.rcMonitor.top + 48);
    const bool nearBottomLeftZone = (pt.x <= mi.rcMonitor.left + 48 && pt.y >= mi.rcMonitor.bottom - 49);
    const bool nearBottomRightZone = (pt.x >= mi.rcMonitor.right - 49 && pt.y >= mi.rcMonitor.bottom - 49);
    if (!nearTopLeftZone && !nearTopRightZone && !nearBottomLeftZone && !nearBottomRightZone) {
        m_cornerLatched = false;
        m_seenOutsideCorner = true;
    }

    int corner = 0;
    if (topIsOuter && leftIsOuter && pt.x <= mi.rcMonitor.left + 2 && pt.y <= mi.rcMonitor.top + 2) {
        corner = 1;
    } else if (topIsOuter && rightIsOuter && pt.x >= mi.rcMonitor.right - 3 && pt.y <= mi.rcMonitor.top + 2) {
        corner = 2;
    } else if (bottomIsOuter && leftIsOuter && pt.x <= mi.rcMonitor.left + 2 &&
               pt.y >= mi.rcMonitor.bottom - 3) {
        corner = 3;
    } else if (bottomIsOuter && rightIsOuter && pt.x >= mi.rcMonitor.right - 3 &&
               pt.y >= mi.rcMonitor.bottom - 3) {
        corner = 4;
    }

    if (corner == 0) {
        m_cornerCandidate = 0;
        m_cornerEnterMs = 0;
        return;
    }

    // 交互上下文严格防误触：按下任意鼠标键、存在菜单弹窗、未曾移出过角落或仍处锁存/冷却期均不触发
    const bool anyMouseDown = ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) ||
                              ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0) ||
                              ((GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0);
    GUITHREADINFO gti{sizeof(gti)};
    const bool inMenuMode = (GetGUIThreadInfo(0, &gti) && (gti.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE)) != 0) ||
                            (FindWindowW(L"#32768", nullptr) != nullptr);
    if (anyMouseDown || inMenuMode || !m_seenOutsideCorner || m_cornerLatched || m_cornerCooldownSec > 0.0f) {
        m_cornerCandidate = 0;
        m_cornerEnterMs = 0;
        return;
    }

    // 右上角与最大化窗口关闭按钮 × 重叠：当前屏存在最大化前台窗口时禁止右上角触发启动台
    if (corner == 2) {
        if (HWND fg = GetForegroundWindow()) {
            if (IsZoomed(fg) && MonitorFromWindow(fg, MONITOR_DEFAULTTONULL) == curMon) {
                m_cornerCandidate = 0;
                m_cornerEnterMs = 0;
                return;
            }
        }
    }

    const uint64_t nowMs = GetTickCount64();
    if (corner != m_cornerCandidate || m_cornerEnterMs == 0) {
        m_cornerCandidate = corner;
        m_cornerEnterMs = nowMs;
    } else if (nowMs >= m_cornerEnterMs && (nowMs - m_cornerEnterMs) >= 550ULL) {
        m_cornerCooldownSec = 1.6f;
        m_cornerLatched = true;
        m_cornerCandidate = 0;
        m_cornerEnterMs = 0;
        const int cornerCode =
            (corner == 1) ? m_cornerTL
                          : (corner == 2) ? m_cornerTR : (corner == 3) ? m_cornerBL : m_cornerBR;
        if (cornerCode == 1) m_onAction(HotkeyAction::Launchpad);
        else if (cornerCode == 2) m_onAction(HotkeyAction::MissionControl);
        else if (cornerCode == 3) m_onAction(HotkeyAction::ShowDesktop);
    }
}
