#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "shell/FileSearchLogic.h"

struct DetectedContextResult {
    file_search_logic::QuickSearchMode mode = file_search_logic::QuickSearchMode::Files;
    HWND foregroundHwnd = nullptr;
    std::wstring reasonLabel;  // 如 L"输入框 · 剪贴板" / L"桌面 · 全盘文件"
};

// 零底层钩子「双击 Ctrl」监听器 + 零卡顿智能焦点场景识别器：
// • 使用 Windows Raw Input (RIDEV_INPUTSINK) 被动接收按键，完全不安装 WH_KEYBOARD_LL / WH_MOUSE_LL
// • 关闭或进入游戏模式时自动 RIDEV_REMOVE 卸载监听，0 CPU / 0 延迟
// • 独立 MTA 轻量线程带 40ms 硬超时探测 UIA 焦点控件，精准区分「浏览器输入框 / 聊天框 / 编辑器」与「桌面 / 文件夹 / 浏览网页」
class DoubleCtrlMonitor {
public:
    using TriggerCallback = std::function<void()>;

    DoubleCtrlMonitor() = default;
    DoubleCtrlMonitor(const DoubleCtrlMonitor&) = delete;
    DoubleCtrlMonitor& operator=(const DoubleCtrlMonitor&) = delete;
    ~DoubleCtrlMonitor();

    void Initialize(HINSTANCE hInst, TriggerCallback onTriggered);
    void Shutdown();

    void SetEnabled(bool enabled);
    void SetGameModeSuspended(bool suspended);
    void ResetState();

    bool IsActive() const { return m_registered; }

    // 检测指定前台窗口当前处于「文件搜索场景」还是「剪贴板粘贴场景」（带 40ms 硬超时保护，永不卡死）
    DetectedContextResult DetectForegroundContext(HWND fgHwnd);

private:
    struct UiaProbeOutcome {
        bool completed = false;
        bool editable = false;
        bool knownNonEditable = false;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void SyncRawInputRegistration();

    void UiaWorkerMain();
    UiaProbeOutcome ProbeUiaFocusWithTimeout(DWORD timeoutMs);

    HWND m_hwnd = nullptr;
    TriggerCallback m_onTriggered;
    file_search_logic::DoubleCtrlDetector m_detector;
    bool m_enabled = false;
    bool m_gameModeSuspended = false;
    bool m_registered = false;

    // 独立 MTA UIA 探测线程（防止慢速/卡死第三方窗口拖住主线程）
    std::mutex m_uiaMutex;
    std::condition_variable m_uiaCv;
    std::condition_variable m_uiaDoneCv;
    bool m_uiaStop = false;
    uint64_t m_uiaReqId = 0;
    uint64_t m_uiaDoneId = 0;
    UiaProbeOutcome m_uiaResult{};
    std::thread m_uiaThread;
};
