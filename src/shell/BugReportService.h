#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "shell/IconExtractor.h"

struct BugImageAttachment {
    std::wstring name;
    std::string mime = "image/jpeg";
    std::string dataBase64;
    IconBitmap preview;
};

struct BugReportEntry {
    std::wstring id;
    int64_t seq = 0;
    std::wstring reporterTag;  // 反馈人匿名唯一标识（如 U-8F3A），确保反馈人与回复结果一一对应
    std::wstring category;
    std::wstring title;
    std::wstring description;
    std::wstring contact;
    std::wstring version;
    std::wstring osInfo;
    std::wstring status;       // "open" | "resolved"
    std::wstring adminReply;   // 开发者回复内容（如 "BUG已修复"）
    std::wstring repliedAt;    // 开发者回复时间
    std::wstring fixedVersion; // 修复版本号（如 "3.5.1"）
    std::wstring createdAt;
    std::vector<std::wstring> images;  // 已上传截图 ID 列表（管理员可实时点击预览）
};

struct BugServiceSnapshot {
    bool isAdmin = false;
    bool busy = false;
    int64_t latestSeq = 0;
    int openCount = 0;
    int totalCount = 0;
    std::wstring reporterTag;
    std::wstring statusMessage;
    std::vector<BugReportEntry> items;    // 管理员视角：全量用户反馈
    std::vector<BugReportEntry> myItems;  // 当前设备反馈人视角：本人提交的反馈与开发者回复进度
};

// 单一客户端双角色架构（零双包维护成本）：
// • 普通用户：本机自动生成持久匿名反馈人 ID (reporterId / U-XXXX)，提交反馈与查询「我的反馈修复回复」一一对应，严格隔离他人数据；
// • 管理员（开发者持专属密钥验证通过后，以 Windows DPAPI 当前用户加密保存在本机）：
//   自动开启后台增量轮询推送、一键回复「BUG已修复」并解锁完整管理清单！
class BugReportService {
public:
    using NotifyCallback = std::function<void()>;
    using NewBugPushCallback = std::function<void(const BugReportEntry& item)>;
    using MyBugReplyPushCallback = std::function<void(const BugReportEntry& item)>;

    BugReportService();
    ~BugReportService();

    BugReportService(const BugReportService&) = delete;
    BugReportService& operator=(const BugReportService&) = delete;

    void Start(NotifyCallback onStateChanged, NewBugPushCallback onNewBugPush,
               MyBugReplyPushCallback onMyBugReplyPush = {});
    void Shutdown();

    BugServiceSnapshot Snapshot() const;
    bool IsAdminUnlocked() const;
    std::wstring ReporterId() const;
    std::wstring ReporterTag() const;

    // 任意用户提交 Bug / 建议反馈（支持最多 3 张压缩截图附件，自动携带本机唯一 reporterId）
    void SubmitBugAsync(const std::wstring& category, const std::wstring& title,
                        const std::wstring& description, const std::wstring& contact,
                        std::function<void(bool ok, const std::wstring& message)> onDone = {},
                        std::vector<BugImageAttachment> attachments = {});

    // 立即拉取当前设备反馈人自己提交的工单及其「BUG已修复」回复进度
    void RefreshMyBugsAsync();

    // 管理员输入密钥向云端验证并持久化解锁本机管理员模式
    void VerifyAndUnlockAdminAsync(const std::wstring& secretKey,
                                   std::function<void(bool ok, const std::wstring& message)> onDone = {});
    void LogoutAdmin();

    // 管理员专属清单刷新、处理操作（含 reply_fixed 回复「BUG已修复」）与截图下载预览
    void RefreshAdminListAsync();
    void PerformAdminActionAsync(const std::wstring& action, const std::wstring& bugId,
                                 const std::wstring& replyText = L"",
                                 const std::wstring& fixedVersion = L"",
                                 std::function<void(bool ok, const std::wstring& msg)> onDone = {});
    void OpenAdminImageAsync(const std::wstring& imageId,
                             std::function<void(bool ok, const std::wstring& msg)> onDone = {});

    // WIC 截图读取、压缩为 JPEG Base64 与预览图生成（支持文件选择 & Ctrl+V 剪贴板截图）
    static bool LoadImageAttachmentFromFile(const std::wstring& filePath, BugImageAttachment& out);
    static bool LoadImageAttachmentFromClipboard(BugImageAttachment& out);

    static bool SaveAdminKeyDpapi(const std::wstring& secretKey);
    static std::wstring LoadAdminKeyDpapi();
    static void ClearAdminKeyDpapi();

private:
    struct SharedState {
        mutable std::mutex mutex;
        BugServiceSnapshot snap;
        std::wstring adminKey;
        std::wstring reporterId;
        std::wstring reporterTag;
        int64_t lastNotifiedSeq = -1;
        NotifyCallback onChanged;
        NewBugPushCallback onNewBug;
        MyBugReplyPushCallback onMyReply;

        std::atomic<bool> alive{true};
        std::atomic<bool> stop{false};
        std::atomic<bool> wakeFlag{false};
        std::atomic<bool> wakeMyFlag{false};
    };

    std::shared_ptr<SharedState> GetState() const;
    static void LogoutAdminState(const std::shared_ptr<SharedState>& state);
    static void PollWorkerLoop(std::shared_ptr<SharedState> state);
    static bool FetchAdminBugsSync(const std::wstring& adminKey, int64_t sinceSeq,
                                   std::vector<BugReportEntry>& outItems, int64_t& outLatestSeq,
                                   int& outOpenCount, int& outTotalCount, std::wstring& outErr);
    static bool FetchMyBugsSync(const std::wstring& reporterId, std::vector<BugReportEntry>& outMyItems,
                                std::wstring& outErr);

    mutable std::mutex m_statePtrMutex;
    std::shared_ptr<SharedState> m_state;
    std::thread m_pollThread;
};
