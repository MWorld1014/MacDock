#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "shell/IconExtractor.h"

struct WallpaperEntry {
    std::wstring id;            // 云端标识，如 "01_tahoe_lake"
    std::wstring path;          // 本地真 4K 原画路径（未下载前指向预期缓存路径）
    std::wstring thumbPath;     // 本地轻量预览缩略图路径（384x216）
    std::wstring cloudUrl;      // 云服务器真 4K 下载地址
    std::wstring thumbUrl;      // 云服务器预览缩略图地址
    std::wstring displayName;
    bool builtIn = false;
    bool isCloud = false;
    bool isDynamic = false;
    bool isDownloaded = false;
    bool isDownloading = false;
    int downloadProgress = 0;   // 0..100
    IconBitmap thumb;           // 176x100 内存缓存缩略图
};

class WallpaperManager {
public:
    WallpaperManager();
    ~WallpaperManager();

    // 绑定主窗口异步通知句柄（用于云端 4K 壁纸下载进度实时刷新设置面板与配置回写）
    void SetNotifyTarget(HWND notifyHwnd, UINT notifyMsg);

    // 构建 44 款云端真 4K 官方/动态壁纸目录 + 扫描用户本地导入目录（%APPDATA%\MacDock\wallpapers 与自定义目录）
    void RefreshCatalog(const std::wstring& customDir = L"");

    std::vector<WallpaperEntry> Entries();
    // 轻量元数据快照（不拷贝已解码缩略图像素，不重复磁盘 stat），供设置面板 120-240Hz 零卡顿渲染
    std::vector<WallpaperEntry> EntriesMeta();
    size_t Count() const;
    std::wstring StatusText() const;

    // 按需确保指定索引缩略图已解码（优先本地轻量缩略图，缺失时自动从云端拉取 18KB 预览图）
    IconBitmap GetThumbnail(size_t index);
    // 设置面板隐藏后释放全部内存态缩略图像素缓存（下次打开按需毫秒级重解），压降后台常驻内存
    void TrimDecodedThumbnails();

    // 应用配置（mode: "off" | "fixed" | "rotate"）
    void Configure(const std::wstring& mode, int selectedIndex, const std::wstring& fixedPath,
                   int rotateMinutes, const std::wstring& customDir);

    // 配置「仅轮播用户已勾选的壁纸」过滤规则
    void SetRotationSelection(bool customOnly, const std::vector<std::wstring>& selectedIds);

    // 立即应用指定索引壁纸：若为云端壁纸且尚未缓存到本地，则后台从云服务器拉取真 4K 原画并自动设为桌面壁纸
    bool ApplyByIndex(int index);

    // 立即切换到下一张壁纸（返回切换后的新索引）
    int NextWallpaper();

    // 由主界面低频定时器调用，内部根据 rotateMinutes 到点自动轮换壁纸
    bool TickRotation(int& outNewIndex);

    // 动态壁纸实时流光帧推进（原生桌面 WorkerW D2D 30fps 硬件动态渲染层 + 全屏游戏自动休眠 + 自愈检查）
    void TickDynamicLiveFrame();
    // 显示器分辨率/DPI/GPU 设备重置后立即通知动态壁纸引擎重建设备并重挂 Z-order
    void OnDisplayOrDeviceChanged();
    // 用户手动一键强制重载动态壁纸引擎（重置纹理、重挂桌面层、缓存丢失时自动重新下载）
    void ReloadDynamicWallpaper();
    // 查询当前生效壁纸的完整磁盘路径（供 DockWindow 写回 config.fixedWallpaperPath）
    std::wstring CurrentWallpaperPath() const;
    static bool IsDynamicWallpaperPath(const std::filesystem::path& p);

    // 支持一键导入 wallpapers.zip 压缩包或单张/多张壁纸图片到 %APPDATA%\MacDock\wallpapers
    static bool ImportArchiveOrImage(const std::wstring& filePath, int& outImportedCount);

    // 壁纸亮度网格采样入口：把壁纸降采样为 64×36 预乘 BGRA，供 ui/WallpaperLuma 构建线性光域网格。
    // 解码失败（文件缺失/非图片）返回空位图，调用方应回退到系统主题明暗。
    static IconBitmap DecodeWallpaperSample(const std::wstring& imagePath, int dstW = 64, int dstH = 36);
    static std::wstring UserWallpaperDir();
    static std::wstring CloudCacheDir();
    static std::wstring BuiltInThumbsDir();
    static std::wstring BuiltInWallpaperDir();

private:
    struct SharedState {
        mutable std::mutex mutex;
        std::atomic<bool> alive{true};
        std::vector<WallpaperEntry> entries;
        std::wstring mode = L"off";
        int currentIndex = 0;
        int rotateMinutes = 30;
        bool rotateCustomOnly = false;
        std::unordered_set<std::wstring> rotateSelectedIds;
        std::wstring customDir;
        std::wstring lastAppliedPath;
        std::wstring requestedApplyId;
        std::wstring statusText;
        HWND notifyHwnd = nullptr;
        UINT notifyMsg = 0;
        ULONGLONG lastRotateTickMs = 0;
        ULONGLONG lastDynamicTickMs = 0;
        ULONGLONG lastAutoRedownloadMs = 0;
        std::unordered_map<std::wstring, ULONGLONG> thumbFailUntilMs;
        float dynamicPhase = 0.0f;

        void NotifyUiChanged() const;
    };

    int PickNextRotationIndexLocked(int fromIndex) const;
    static void SyncLiveDynamicOverlayState(bool active, const std::wstring& imagePath, const std::wstring& entryId,
                                            bool forceReload = false);
    void EnsureEntryAvailableAndApply(size_t index, bool forceReloadDynamic = false);
    void StartCloudDownloadAsync(const std::wstring& entryId, const std::wstring& cloudUrl,
                                 const std::wstring& dstPath, const std::wstring& displayName,
                                 bool isDynamic);
    void NotifyUiChanged() const;

    static bool IsValidCached4KFile(const std::wstring& filePath);
    static bool IsValidImageFile(const std::wstring& filePath, uint64_t minBytes = 64);
    // 默认壁纸缺失时从安装目录 wallpapers\ 自动补回（卸载/换机后仍能恢复默认 Catalina 静态壁纸）
    // 返回 true 表示本次确有补回，调用方须重扫目录让新文件立即进入壁纸条目
    static bool EnsureDefaultWallpaper(const std::wstring& fixedPath);
    static bool DownloadUrlToFileWinHttp(const std::wstring& url, const std::wstring& dstPath,
                                         uint64_t minExpectedBytes,
                                         const std::function<void(int)>& onProgress);
    static void ApplyDesktopWallpaperAsync(const std::wstring& imagePath, bool notifyLiveReattach = false);
    static void RenderAndApplyDynamicFrameAsync(const std::wstring& baseImagePath, float phaseRad);
    static IconBitmap DecodeThumbWic(const std::wstring& imagePath, int dstW, int dstH);
    static std::wstring FriendlyWallpaperTitle(const std::filesystem::path& p, bool builtIn);

    std::shared_ptr<SharedState> m_state = std::make_shared<SharedState>();
};
