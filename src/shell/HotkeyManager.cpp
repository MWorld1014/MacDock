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

}  // namespace

HotkeyManager::~HotkeyManager() {
    UninstallAltTabHook();
    UnregisterAll();
    if (s_instance == this) s_instance = nullptr;
}

void HotkeyManager::Initialize(HWND targetHwnd, ActionCallback onAction) {
    m_hwnd = targetHwnd;
    m_onAction = std::move(onAction);
    s_instance = this;
}

void HotkeyManager::RebindStandardHotkeys() {
    if (!m_hwnd) return;
    UnregisterAll();
    if (!m_hotkeysEnabled) return;

    // 1. 用户自选的启动台快捷键
    if (m_launchpadShortcut == L"ctrl+alt+l") {
        RegisterHotKey(m_hwnd, kIdLaunchpadPrimary, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'L');
    } else if (m_launchpadShortcut == L"alt+a") {
        RegisterHotKey(m_hwnd, kIdLaunchpadPrimary, MOD_ALT | MOD_NOREPEAT, 'A');
    } else if (m_launchpadShortcut == L"ctrl+shift+space") {
        RegisterHotKey(m_hwnd, kIdLaunchpadPrimary, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_SPACE);
    } else if (m_launchpadShortcut == L"f4") {
        RegisterHotKey(m_hwnd, kIdLaunchpadPrimary, MOD_NOREPEAT, VK_F4);
    } else {
        RegisterHotKey(m_hwnd, kIdLaunchpadPrimary, MOD_ALT | MOD_NOREPEAT, VK_SPACE);
    }
    // 始终保留 Ctrl+Alt+L 作为辅助备用启动台热键（若主热键不是它）
    if (m_launchpadShortcut != L"ctrl+alt+l") {
        RegisterHotKey(m_hwnd, kIdLaunchpadBackup, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'L');
    }

    // 2. Spotlight 聚焦搜索快捷键
    if (m_spotlightShortcut == L"ctrl+alt+f") {
        RegisterHotKey(m_hwnd, kIdSpotlight, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'F');
    } else if (m_spotlightShortcut == L"alt+s") {
        RegisterHotKey(m_hwnd, kIdSpotlight, MOD_ALT | MOD_NOREPEAT, 'S');
    } else if (!(m_stageSwitchEnabled && m_stageShortcut == L"alt+q")) {
        RegisterHotKey(m_hwnd, kIdSpotlight, MOD_ALT | MOD_NOREPEAT, 'Q');
    }

    // 3. 其他 macOS 系统快捷键
    RegisterHotKey(m_hwnd, kIdCtrlAltUp, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_UP);
    RegisterHotKey(m_hwnd, kIdCtrlAltS, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'S');
    RegisterHotKey(m_hwnd, kIdCtrlAltC, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'C');
    RegisterHotKey(m_hwnd, kIdCtrlAltN, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'N');
    RegisterHotKey(m_hwnd, kIdCtrlAltT, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'T');

    if (m_stageSwitchEnabled && m_stageShortcut != L"alt+tab") {
        ConfigureStageSwitcher(true, m_stageShortcut);
    }
}

void HotkeyManager::SetHotkeysEnabled(bool enabled) {
    if (m_hotkeysEnabled == enabled) return;
    m_hotkeysEnabled = enabled;
    RebindStandardHotkeys();
}

void HotkeyManager::ConfigureLaunchpadHotkey(const std::wstring& shortcut) {
    const std::wstring next = shortcut.empty() ? L"alt+space" : shortcut;
    if (next == m_launchpadShortcut) return;
    m_launchpadShortcut = next;
    if (m_hotkeysEnabled) RebindStandardHotkeys();
}

void HotkeyManager::ConfigureSpotlightHotkey(const std::wstring& shortcut) {
    const std::wstring next = shortcut.empty() ? L"alt+q" : shortcut;
    if (next == m_spotlightShortcut) return;
    m_spotlightShortcut = next;
    if (m_hotkeysEnabled) RebindStandardHotkeys();
}

void HotkeyManager::SetHotCornersEnabled(bool enabled) {
    m_hotCornersEnabled = enabled;
    m_cornerCandidate = 0;
    m_cornerDwellSec = 0.0f;
}

void HotkeyManager::ConfigureStageSwitcher(bool enabled, const std::wstring& shortcut) {
    UninstallAltTabHook();
    if (m_hwnd) UnregisterHotKey(m_hwnd, kIdStageCustom);

    m_stageSwitchEnabled = enabled;
    m_stageShortcut = shortcut.empty() ? L"alt+tab" : shortcut;
    m_altTabSessionActive.store(false);

    if (!enabled || !m_hwnd) return;

    if (m_stageShortcut == L"alt+tab") {
        InstallAltTabHook();
    } else if (m_stageShortcut == L"ctrl+alt+tab") {
        RegisterHotKey(m_hwnd, kIdStageCustom, MOD_CONTROL | MOD_ALT, VK_TAB);
    } else if (m_stageShortcut == L"alt+q") {
        UnregisterHotKey(m_hwnd, kIdSpotlight);
        RegisterHotKey(m_hwnd, kIdStageCustom, MOD_ALT, 'Q');
    } else if (m_stageShortcut == L"ctrl+alt+s") {
        RegisterHotKey(m_hwnd, kIdStageCustom, MOD_CONTROL | MOD_ALT, 'S');
    }
}

void HotkeyManager::InstallAltTabHook() {
    if (m_kbHook) return;
    m_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, &HotkeyManager::LowLevelKeyboardProc,
                                 GetModuleHandleW(nullptr), 0);
}

void HotkeyManager::UninstallAltTabHook() {
    if (m_kbHook) {
        UnhookWindowsHookEx(m_kbHook);
        m_kbHook = nullptr;
    }
    m_altTabSessionActive.store(false);
}

LRESULT CALLBACK HotkeyManager::LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && s_instance && s_instance->m_stageSwitchEnabled &&
        s_instance->m_stageShortcut == L"alt+tab") {
        const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        const bool keyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
        const bool keyUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
        const bool altDown = (kb->flags & LLKHF_ALTDOWN) != 0;
        const bool ctrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool winDown =
            ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0) || ((GetAsyncKeyState(VK_RWIN) & 0x8000) != 0);

        if (keyDown && kb->vkCode == VK_TAB && altDown && !ctrlDown && !winDown) {
            const bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            s_instance->m_altTabSessionActive.store(true);
            PostMessageW(s_instance->m_hwnd, StageSwitchMessage(), shiftDown ? 1u : 0u, 0);
            return 1;
        }

        if (keyUp && (kb->vkCode == VK_LMENU || kb->vkCode == VK_RMENU || kb->vkCode == VK_MENU)) {
            if (s_instance->m_altTabSessionActive.exchange(false)) {
                PostMessageW(s_instance->m_hwnd, StageSwitchMessage(), 2u, 0);
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

void HotkeyManager::UnregisterAll() {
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
    }
    return true;
}

void HotkeyManager::PollHotCorners(HMONITOR monitor, float dtSec) {
    if (!m_hotCornersEnabled || !m_onAction) return;
    if (m_cornerCooldownSec > 0.0f) {
        m_cornerCooldownSec = std::max(0.0f, m_cornerCooldownSec - dtSec);
    }

    POINT pt{};
    if (!GetCursorPos(&pt)) return;
    if (!monitor) monitor = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(monitor, &mi)) return;

    int corner = 0;
    if (pt.x <= mi.rcMonitor.left + 4 && pt.y <= mi.rcMonitor.top + 4) {
        corner = 1;
    } else if (pt.x >= mi.rcMonitor.right - 5 && pt.y <= mi.rcMonitor.top + 4) {
        corner = 2;
    }

    if (corner == 0) {
        m_cornerCandidate = 0;
        m_cornerDwellSec = 0.0f;
        return;
    }
    if (m_cornerCooldownSec > 0.0f) return;

    if (corner != m_cornerCandidate) {
        m_cornerCandidate = corner;
        m_cornerDwellSec = 0.0f;
    } else {
        m_cornerDwellSec += dtSec;
        if (m_cornerDwellSec >= 0.18f) {
            m_cornerCooldownSec = 1.2f;
            m_cornerDwellSec = 0.0f;
            m_onAction(corner == 1 ? HotkeyAction::MissionControl : HotkeyAction::Launchpad);
        }
    }
}
