#pragma once

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "app/Config.h"
#include "app/Theme.h"
#include "render/GlassSurfaceWindow.h"
#include "shell/DropTarget.h"
#include "shell/IconExtractor.h"
#include "ui/DesktopBoxLogic.h"
#include "ui/TextEditLogic.h"
#include "ui/WallpaperLuma.h"

class CompositionHost;
class ContextMenuWindow;
class GraphicsDevice;

// macOS Sonoma / Sequoia 风格可自由缩放桌面文件夹收纳框（#11 Desktop Folder Organizer Boxes）：
// • 真实桌面子文件夹模式（%USERPROFILE%\Desktop\<收纳框名称>\）：拖入或归类文件即安全移入对应真实目录，
//   即使退出或卸载 MacDock 也 100% 零丢文件，并支持右键「解散此框并将文件无损放回桌面」！
// • 8 方向边缘与四角自由拖拽调整大小（如同可伸缩桌面小组件），列数随框体宽度 2~8 列智能自适应，支持滚轮翻阅。
// • 液态毛玻璃材质自动同步 Dock 主题，支持双击标题条卷起/展开、五款柔和强调色、OLE 拖放文件归档与桌面散落文件一键整理。
class DesktopBoxesWindow {
public:
    struct Callbacks {
        std::function<void(const std::vector<DesktopBoxConfig>& boxes)> onBoxesChanged;
        std::function<void()> onOpenBoxSettings;
        std::function<void()> onAllBoxesDeleted;
    };

    DesktopBoxesWindow() = default;
    DesktopBoxesWindow(const DesktopBoxesWindow&) = delete;
    DesktopBoxesWindow& operator=(const DesktopBoxesWindow&) = delete;
    ~DesktopBoxesWindow();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                    ContextMenuWindow& contextMenu, Callbacks callbacks);
    void Configure(bool enabled, DockConfig& config, HMONITOR monitor, float dpiScale,
                   const Theme& sysTheme);
    void ApplyTheme(const DockConfig& config, const Theme& sysTheme);
    // 壁纸亮度网格（64×36）：每个收纳框按自身所在屏幕矩形取背景亮度，自适应文字与描边明暗。
    void SetWallpaperLuma(std::shared_ptr<const wallpaper_luma::Grid> grid);
    void CreateNewBox(DockConfig& config);
    void DissolveAllBoxesToDesktop();
    size_t AutoOrganizeDesktopFiles(DockConfig& config);
    size_t ActiveBoxCount() const { return m_boxes.size(); }
    void EnsureAboveDesktopLayer();
    void ReleaseSurfaces();

    static std::wstring DesktopRootDir();
    static std::wstring BoxesStorageRootDir();
    static std::vector<DesktopBoxConfig> DefaultBoxes(float monWidthDip);

private:
    struct FileItem {
        std::wstring name;
        std::wstring extLower;
        std::wstring fullPath;
        bool isDirectory = false;
        uint64_t writeTimeKey = 0;
        IconBitmap icon;
        winrt::com_ptr<ID2D1Bitmap1> gpuBmp;
    };

    struct BoxInstance {
        DesktopBoxesWindow* owner = nullptr;
        DesktopBoxConfig cfg;
        std::wstring folderPath;
        HWND hwnd = nullptr;
        GlassSurfaceWindow glass;
        DockDropTarget* dropTarget = nullptr;

        winrt::com_ptr<IDWriteTextFormat> titleFmt;
        winrt::com_ptr<IDWriteTextFormat> titleEditFmt;
        winrt::com_ptr<IDWriteTextFormat> badgeFmt;
        winrt::com_ptr<IDWriteTextFormat> itemFmt;
        winrt::com_ptr<IDWriteTextFormat> hintFmt;

        std::vector<FileItem> items;
        uint64_t dirSignature = 0;
        float scrollDip = 0.0f;
        float maxScrollDip = 0.0f;
        int sortMode = 0;        // 0: 按名称, 1: 按修改时间, 2: 按文件类型
        int hoverItemIdx = -1;
        int selectedItemIdx = -1;
        int hoverHeaderBtn = 0;  // 常态: 1=⋯更多菜单, 3=▴/▾卷起展开; 重命名态: 7=✓确认, 8=×取消
        bool hoverCollapsed = false;
        bool dropHighlight = false;
        bool magnetSnapped = false;
        bool effectiveDark = true;
        bool hasBgSample = false;
        bool renaming = false;
        bool enteringRename = false;
        bool selectingRename = false;
        bool renameCaretOn = true;
        text_edit::TextEditState renameEdit;
        text_edit::DrawEditResult renameCaretRes{};
        std::wstring renameDraft;
        std::wstring renameImeComp;

        int pressedItemIdx = -1;
        bool draggingItem = false;
        bool draggingMove = false;
        bool movedDuringDrag = false;
        bool resizing = false;
        desktop_box_logic::BoxResizeEdge resizeEdge = desktop_box_logic::BoxResizeEdge::None;
        POINT dragStartScreen{};
        desktop_box_logic::BoxRectDip resizeStartDip{};
        POINT moveWindowOffset{};
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, BoxInstance& box, UINT msg, WPARAM wParam, LPARAM lParam);

    void SyncDockGlassStyle(const DockConfig& config, const Theme& sysTheme);
    bool RefreshBoxAdaptiveContrast(BoxInstance& box, bool allowRedraw);
    void SortBoxItems(BoxInstance& box);
    void DestroyAllBoxes();
    void CreateBoxInstance(const DesktopBoxConfig& cfg);
    void RefreshBoxDirectory(BoxInstance& box, bool forceReloadIcons = false);
    void RedrawBox(BoxInstance& box);
    void ApplyBoxWindowGeometry(BoxInstance& box, bool redraw = true);
    void UpdateBoxAnchorFromPosition(BoxInstance& box);
    void PersistAllBoxes();
    int HitTestFileItem(const BoxInstance& box, float localX, float localY) const;
    int HitTestHeaderButton(const BoxInstance& box, float localX, float localY) const;
    void ShowBoxContextMenu(BoxInstance& box, int itemIdx, int screenX, int screenY);
    size_t MoveFilesIntoBox(BoxInstance& box, const std::vector<std::wstring>& paths);
    void MoveItemBackToDesktop(BoxInstance& box, size_t itemIdx);
    void MoveItemBackToDesktopByPath(BoxInstance& box, const std::wstring& srcPath);
    void DissolveBoxToDesktop(const std::wstring& boxId);
    void ToggleBoxCollapsed(BoxInstance& box);
    void BeginBoxRename(BoxInstance& box);
    void CommitBoxRename(BoxInstance& box, bool apply);
    void RebuildBoxFonts(BoxInstance& box);
    BoxInstance* FindBoxById(const std::wstring& boxId);
    std::wstring AllocateUniqueBoxFolderName(const std::wstring& rawTitle,
                                             const std::wstring& excludeBoxId) const;
    static std::wstring ResolveAndMigrateBoxStorageFolder(const std::wstring& title);
    float EffectiveWidthDip(const DesktopBoxConfig& cfg) const {
        return std::clamp(cfg.width, 196.0f, 1120.0f);
    }
    float EffectiveHeightDip(const DesktopBoxConfig& cfg) const {
        return cfg.collapsed ? desktop_box_logic::kRolledUpBarHDip
                             : std::clamp(cfg.height, 132.0f, 920.0f);
    }

    HINSTANCE m_hInst = nullptr;
    CompositionHost* m_host = nullptr;
    GraphicsDevice* m_gfx = nullptr;
    ContextMenuWindow* m_contextMenu = nullptr;
    Callbacks m_callbacks;

    bool m_enabled = false;
    bool m_useAppleFont = true;
    bool m_sysThemeDark = true;
    std::shared_ptr<const wallpaper_luma::Grid> m_wallpaperLuma;
    HMONITOR m_monitor = nullptr;
    float m_dpiScale = 1.0f;
    int m_monLeftPx = 0;
    int m_monTopPx = 0;
    float m_monWidthDip = 1920.0f;
    float m_monHeightDip = 1080.0f;
    Theme m_resolvedTheme{};
    bool m_glassEnabled = true;
    bool m_auroraStyle = false;
    bool m_pureLiquidStyle = false;
    float m_cornerRadiusDip = 22.0f;
    float m_blurSigmaDip = 28.0f;
    float m_tintAlpha = 0.24f;

    std::vector<std::unique_ptr<BoxInstance>> m_boxes;
};
