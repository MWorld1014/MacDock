#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "shell/IconExtractor.h"

struct SystemNotificationItem {
    uint64_t id = 0;
    uint32_t winrtId = 0;  // 非 0 表示来自 UserNotificationListener，可直接同步系统移除
    std::wstring appName;
    std::wstring appId;    // 原始 AUMID / Handler PrimaryId，用于精准触发对应 Dock 图标闪烁与弹跳
    std::wstring exePath;  // 可选：来源进程 EXE 路径（用于 0 阻塞提取真实高清应用图标）
    std::wstring iconPath; // 可选：Toast appLogoOverride 或 HandlerAssets 图标本地文件路径
    std::shared_ptr<IconBitmap> preloadedIcon;  // 后台线程预解码的 UWP Logo / 应用图标（仅内存直传）
    std::wstring title;
    std::wstring body;
    std::wstring timeText;
    std::wstring launchUri;  // 从 Toast XML/文本提取的协议 URI 或网页链接，点击直接跳转
    int64_t arrivalFileTime = 0;
    uintptr_t targetHwnd = 0;  // 非 0 时点击横幅/灵动岛/通知卡片可直接精准前置该具体聊天窗口
};

// 双引擎 Windows 系统通知读取器 + 原生 Toast 隐藏 + 第三方右下角消息卡片右上角智能迁移器 + 微信多窗口物理抖动检测器
class NotificationFeed {
public:
    NotificationFeed();
    ~NotificationFeed();

    void RequestRefresh();
    std::vector<SystemNotificationItem> Items() const;
    size_t UnreadCount() const;
    bool PopNewBanner(SystemNotificationItem& outItem);

    void Dismiss(uint64_t id);
    void ClearAll();

    // 按应用静默黑名单（v3.6.1）：命中的应用直接拦截活跃横幅与未读计数，同时保留已见应用名列表供设置页一键勾选
    void SetMutedApps(const std::vector<std::wstring>& mutedApps);
    std::vector<std::wstring> KnownAppNames() const;

    // 灵动岛与通知中心共用：持久化保存已消失的历史弹窗消息（最多 80 条），支持查阅与清空
    void RecordHistoryItem(const SystemNotificationItem& item);
    std::vector<SystemNotificationItem> HistoryItems() const;
    void ClearHistory();

    // 启用原生 Toast 拦截、第三方右下角通知窗迁移与微信多窗口抖动监测
    void ConfigureNativeToastSuppression(bool enabled, HWND notifyHwnd, UINT notifyMsg,
                                         bool relocateThirdParty = true, bool menuBarVisible = true,
                                         UINT attentionMsg = 0, UINT shakeAlertMsg = 0);

    bool SuppressVisibleNativeToasts();

    // 极速检测 wpndatabase.db / -wal / -shm 内存索引帧号变化（<0.02ms），毫秒级感知 WAL 新通知落库！
    bool PollWpnFileChanged();

    static void ParseToastXml(const std::wstring& xml, std::wstring& outTitle, std::wstring& outBody,
                              std::wstring* outLaunchUri = nullptr, std::wstring* outImagePath = nullptr);

    // 等待全部后台通知持久化线程完成（供单元测试清理沙箱前调用，杜绝退出竞态与沙箱残留）
    static void FlushPendingPersistenceForTests(uint32_t timeoutMs = 5000);

private:
    struct SharedState {
        mutable std::mutex mutex;
        HWND notifyHwnd = nullptr;
        UINT notifyMsg = 0;
        std::vector<SystemNotificationItem> items;
        std::deque<SystemNotificationItem> historyItems;
        std::unordered_set<uint64_t> dismissedIds;
        std::unordered_set<uint64_t> dismissedFingerprints;
        int64_t clearedBeforeFileTime = 0;
        std::unordered_set<uint64_t> seenIds;
        std::vector<SystemNotificationItem> pendingBanners;
        std::vector<std::wstring> mutedApps;
        std::vector<std::wstring> seenAppNames;
        bool initializedSeen = false;
        std::atomic<bool> refreshing{false};
        std::atomic<bool> refreshQueued{false};
        std::atomic<bool> shuttingDown{false};
    };

    static void CALLBACK ToastWinEventProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject,
                                           LONG idChild, DWORD idEventThread, DWORD dwmsEventTime);
    static void RefreshWorker(const std::shared_ptr<SharedState>& state);

    std::shared_ptr<SharedState> m_state;
    HWINEVENTHOOK m_toastHook = nullptr;
    HWINEVENTHOOK m_uncloakHook = nullptr;
    bool m_suppressionEnabled = false;
    ULONGLONG m_lastWpnStamp = 0;
};
