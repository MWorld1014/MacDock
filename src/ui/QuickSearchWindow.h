#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "app/Theme.h"
#include "core/MathEvalLogic.h"
#include "render/GlassSurfaceWindow.h"
#include "shell/ClipboardLogic.h"
#include "shell/FileIndexEngine.h"
#include "shell/FileSearchLogic.h"
#include "shell/IconExtractor.h"
#include "ui/ContextMenuWindow.h"
#include "ui/TextEditLogic.h"

class ClipboardService;
class CompositionHost;
class GraphicsDevice;

// 极速全盘搜索 + 智能剪贴板悬浮液态玻璃面板（双击 Ctrl 智能场景唤出）：
// • 1:1 复刻 macOS 液态玻璃 Everything 级搜索交互：实时全盘索引计数绿点、7 大文件类型胶囊、高级搜索语法提示、毫秒结果列表与底栏快捷提示
// • 与 MacDock 剪贴板服务深度融合：输入框场景自动进入「剪贴板」并支持回车直接自动粘贴回原窗口，随时支持 Shift+Tab / 点击无缝互切
class QuickSearchWindow {
public:
    struct Callbacks {
        std::function<void()> onBeforeSyntheticPaste;  // 发送模拟 Ctrl+V 前重置双击 Ctrl 状态机防自触发
    };

    QuickSearchWindow() = default;
    QuickSearchWindow(const QuickSearchWindow&) = delete;
    QuickSearchWindow& operator=(const QuickSearchWindow&) = delete;
    ~QuickSearchWindow();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                    FileIndexEngine* fileIndex, ClipboardService* clipboard, Callbacks callbacks = {});

    void ShowOrToggle(file_search_logic::QuickSearchMode initialMode, HWND previousForegroundHwnd,
                      const std::wstring& contextReasonLabel, HMONITOR monitor, float dpiScale,
                      const Theme& theme);
    void Hide();
    bool IsVisible() const { return m_visible; }
    void NotifyIndexStatusChanged();
    void NotifyClipboardChanged();

private:
    struct PillRect {
        float x = 0.0f;
        float y = 0.0f;
        float w = 0.0f;
        float h = 0.0f;
        int id = 0;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void ConfigureSurface();
    void SwitchMode(file_search_logic::QuickSearchMode mode);
    void TriggerSearchNow();
    void RebuildClipboardResults();
    void UpdateCalcResult();
    bool HasCalcRow() const { return m_calcResult.valid; }
    int TotalRowCount() const;
    void ExecuteCalcResult(bool copyFullExpr, bool allowAutoPaste);
    void EnsureSelectionVisible();
    void Redraw();
    void SyncImePos();
    void SetToast(const std::wstring& msg);

    void ExecuteSelectedFile(int index, bool revealInExplorer);
    void CopySelectedFilePath(int index);
    void CopySelectedFileObject(int index);
    void ExecuteSelectedClipboard(int index, bool autoPaste);
    void ShowFileContextMenu(int index, POINT screenPt);
    void PerformDeferredAutoPaste();

    const IconBitmap* GetOrLoadFileIcon(const FileSearchHit& hit);
    const IconBitmap* GetOrLoadClipboardThumb(const clipboard_logic::ClipboardItem& item);

    HWND m_hwnd = nullptr;
    CompositionHost* m_host = nullptr;
    GraphicsDevice* m_gfx = nullptr;
    FileIndexEngine* m_fileIndex = nullptr;
    ClipboardService* m_clipboard = nullptr;
    Callbacks m_callbacks;

    GlassSurfaceWindow m_glass;
    ContextMenuWindow m_ctxMenu;

    winrt::com_ptr<IDWriteTextFormat> m_inputFmt;
    winrt::com_ptr<IDWriteTextFormat> m_inputEditFmt;
    winrt::com_ptr<IDWriteTextFormat> m_statusFmt;
    winrt::com_ptr<IDWriteTextFormat> m_pillFmt;
    winrt::com_ptr<IDWriteTextFormat> m_helpTitleFmt;
    winrt::com_ptr<IDWriteTextFormat> m_helpCodeFmt;
    winrt::com_ptr<IDWriteTextFormat> m_helpDescFmt;
    winrt::com_ptr<IDWriteTextFormat> m_rowTitleFmt;
    winrt::com_ptr<IDWriteTextFormat> m_rowSubFmt;
    winrt::com_ptr<IDWriteTextFormat> m_rowMetaTopFmt;
    winrt::com_ptr<IDWriteTextFormat> m_rowMetaSubFmt;
    winrt::com_ptr<IDWriteTextFormat> m_footerKeyFmt;
    winrt::com_ptr<IDWriteTextFormat> m_footerLblFmt;
    winrt::com_ptr<IDWriteTextFormat> m_badgeFmt;

    HMONITOR m_monitor = nullptr;
    float m_dpiScale = 1.0f;
    Theme m_theme{};
    bool m_visible = false;
    bool m_suppressDeactivate = false;
    bool m_caretBlinkOn = true;
    bool m_selectingQuery = false;
    bool m_draggingWindow = false;
    POINT m_dragStartScreen{};
    POINT m_dragWinOrigin{};

    HWND m_previousForegroundHwnd = nullptr;
    HWND m_pendingPasteTarget = nullptr;
    std::wstring m_contextReasonLabel;
    std::wstring m_toastMessage;
    ULONGLONG m_toastExpireMs = 0;

    file_search_logic::QuickSearchMode m_mode = file_search_logic::QuickSearchMode::Files;
    file_search_logic::FileCategory m_fileCategory = file_search_logic::FileCategory::All;
    clipboard_logic::ClipboardCategory m_clipCategory = clipboard_logic::ClipboardCategory::All;

    std::wstring m_query;
    text_edit::TextEditState m_editState;
    text_edit::DrawEditResult m_caretRes{};

    int m_selectedIndex = 0;
    int m_hoverIndex = -1;
    int m_scrollOffset = 0;
    int m_hoverPillId = -1;
    int m_hoverModeBtn = -1;
    int m_hoverHelpIdx = -1;

    std::vector<PillRect> m_categoryPills;
    PillRect m_modeFilePill{};
    PillRect m_modeClipPill{};
    std::vector<PillRect> m_helpExamplePills;

    // 异步文件搜索结果交接
    uint64_t m_activeQueryGen = 0;
    std::mutex m_pendingResultMutex;
    uint64_t m_pendingResultGen = 0;
    std::vector<FileSearchHit> m_pendingFileHits;
    bool m_hasPendingFileHits = false;
    bool m_searchingFiles = false;

    std::vector<FileSearchHit> m_fileHits;
    std::vector<clipboard_logic::ClipboardItem> m_clipHits;
    math_eval::CalcResult m_calcResult;

    // 轻量图标/缩略图缓存（按扩展名或路径键缓存，上限 256 避免显存/内存膨胀）
    std::unordered_map<std::wstring, IconBitmap> m_iconCache;
    std::unordered_map<std::wstring, IconBitmap> m_clipThumbCache;
};
