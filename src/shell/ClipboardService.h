#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "shell/ClipboardLogic.h"
#include "shell/IconExtractor.h"

// MacDock 原生剪贴板实时监听与分类持久化服务：
// • 独立 HWND_MESSAGE 窗口挂载 AddClipboardFormatListener（与小组件开关/重建解耦，零漏采）
// • 自动识别并分类：文字 / 链接 / 图片（支持截图位图落盘 PNG + 图片文件）/ 文件 / 视频
// • 点击一键按原始格式回写剪贴板（CF_UNICODETEXT / CF_DIB / CF_HDROP），并防自写死循环
class ClipboardService {
public:
    using ChangeCallback = std::function<void()>;

    ClipboardService() = default;
    ~ClipboardService();

    ClipboardService(const ClipboardService&) = delete;
    ClipboardService& operator=(const ClipboardService&) = delete;

    void Initialize(HINSTANCE hInst, ChangeCallback onChanged);
    void Shutdown();

    std::vector<clipboard_logic::ClipboardItem> Items(
        clipboard_logic::ClipboardCategory cat = clipboard_logic::ClipboardCategory::All) const;
    size_t TotalCount() const;
    uint64_t Revision() const { return m_revision; }

    // 将历史项按原始格式回写到系统剪贴板（文字/链接/图片位图/多文件或视频）
    bool CopyItemToClipboard(const std::wstring& itemId);

    // 直接打开链接、图片、视频或文件所在目录
    bool OpenItem(const std::wstring& itemId);

    // 支持拖放文件/图片/视频直接收纳进粘贴板小组件
    void AddDroppedFiles(const std::vector<std::wstring>& paths);

    void TogglePin(const std::wstring& itemId);
    void RemoveItem(const std::wstring& itemId);
    void ClearCategory(clipboard_logic::ClipboardCategory cat);

    // 获取图片条目缩略图（懒加载 WIC 解码缓存，最大边 128px）
    IconBitmap GetThumbnailForItem(const clipboard_logic::ClipboardItem& item);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void CaptureCurrentClipboard();
    bool SaveBitmapAsPngFile(HBITMAP hbm, std::wstring& outPath, int& outW, int& outH);
    bool WriteImageFileToClipboardDib(const std::wstring& imagePath);
    bool WriteFilesToClipboardDrop(const std::vector<std::wstring>& paths);
    bool WriteTextToClipboard(const std::wstring& text);

    void LoadFromDisk();
    void SaveToDisk() const;
    void NotifyChanged();

    HWND m_hwnd = nullptr;
    ChangeCallback m_onChanged;
    mutable std::mutex m_mutex;
    std::vector<clipboard_logic::ClipboardItem> m_items;
    std::unordered_map<std::wstring, IconBitmap> m_thumbCache;
    DWORD m_ignoreNextSeq = 0;
    uint64_t m_revision = 1;
};
