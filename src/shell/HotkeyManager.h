#pragma once

#include <atomic>
#include <functional>
#include <string>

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
    Spotlight = 10,
};

// 非侵入式 macOS 全局快捷键 + 可自定义启动台与 Spotlight 快捷键 + 可选台前调度替代原生 Alt+Tab + 屏幕热角。
class HotkeyManager {
public:
    using ActionCallback = std::function<void(HotkeyAction)>;

    HotkeyManager() = default;
    ~HotkeyManager();

    void Initialize(HWND targetHwnd, ActionCallback onAction);
    void SetHotkeysEnabled(bool enabled);
    void SetHotCornersEnabled(bool enabled);

    void ConfigureLaunchpadHotkey(const std::wstring& shortcut);
    void ConfigureSpotlightHotkey(const std::wstring& shortcut);
    void ConfigureStageSwitcher(bool enabled, const std::wstring& shortcut);

    bool HandleHotkeyMessage(WPARAM wParam);
    bool HandleStageSwitchMessage(WPARAM wParam, LPARAM lParam);
    void PollHotCorners(HMONITOR monitor, float dtSec);

    static UINT StageSwitchMessage() { return WM_APP + 41; }

private:
    static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);

    void RebindStandardHotkeys();
    void UnregisterAll();
    void InstallAltTabHook();
    void UninstallAltTabHook();

    static HotkeyManager* s_instance;

    HWND m_hwnd = nullptr;
    ActionCallback m_onAction;
    bool m_hotkeysEnabled = false;
    bool m_hotCornersEnabled = false;
    std::wstring m_launchpadShortcut = L"alt+space";
    std::wstring m_spotlightShortcut = L"alt+q";

    bool m_stageSwitchEnabled = false;
    std::wstring m_stageShortcut = L"alt+tab";
    HHOOK m_kbHook = nullptr;
    std::atomic<bool> m_altTabSessionActive{false};

    int m_cornerCandidate = 0;  // 0=无, 1=左上, 2=右上
    float m_cornerDwellSec = 0.0f;
    float m_cornerCooldownSec = 0.0f;
};
