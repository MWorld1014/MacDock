#pragma once

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "app/Config.h"
#include "app/Theme.h"
#include "render/GlassSurfaceWindow.h"
#include "shell/ClipboardService.h"
#include "shell/IslandHubService.h"
#include "shell/MediaSession.h"
#include "shell/SystemAudio.h"
#include "shell/WeatherService.h"
#include "ui/TextEditLogic.h"
#include "ui/WallpaperLuma.h"

class CompositionHost;
class ContextMenuWindow;
class GraphicsDevice;

// macOS 桌面级多小组件与智能堆叠管理器（v3.4 扩充至 9 款可交互组件 + 原生组件堆叠 Smart Stack）：
// 1. clock    - 指针表盘 + 数字时间双显时钟
// 2. weather  - 实时城市天气与温湿度
// 3. calendar - 可翻月当月日历
// 4. sysmon   - CPU / 内存实时进度监控
// 5. note     - 桌面快捷便签（支持直接点击进入中英文/IME/粘贴实时打字编辑）
// 6. battery  - 电池电量圆环、电源状态与预计充满所需时间
// 7. music    - 黑胶唱片封面、同步歌词与切歌播放控制
// 8. pomodoro - macOS 专注番茄钟（25:00 环形倒计时，点击开始/暂停/重置）
// 9. ai       - 桌面 AI 用量监控（单组件同时展示 3 个 AI 服务额度，支持翻页浏览全部 7 大服务）
// 10. docs     - macOS 文档目录映射小组件（实时映射任意文件夹、真实图标列表、滚轮浏览、拖拽归档与一键打开）
// 11. clipboard - 全能分类粘贴板小组件
// 12. aviation  - 航空仪表盘实时硬件遥测小组件（三半圆弧表盘 + 10 分钟折线趋势 + 四项使用率进度条 + 频率/功耗/温度）
class DesktopWidgetsWindow {
public:
    struct Callbacks {
        std::function<void(const std::wstring& id, float xDip, float yDip, int anchorX, int anchorY,
                           float marginX, float marginY)> onWidgetMoved;
        std::function<void(const std::wstring& srcId, const std::wstring& dstId)> onWidgetsStacked;
        std::function<void(const std::wstring& id)> onUnstackWidget;
        std::function<void(const std::wstring& stackId)> onDissolveStack;
        std::function<void(const std::wstring& id)> onRemoveWidget;
        std::function<void()> onOpenWidgetManager;
        std::function<void()> onOpenAiSettings;
        std::function<void(const std::wstring& note)> onNoteChanged;
        std::function<void()> onOpenMusicPlayer;
        std::function<void(const std::wstring& newFolder)> onDocFolderChanged;
        std::function<void()> onAutoArrangeWidgets;
        std::function<void()> onBatteryPowerSaverToggled;
        std::function<void(const std::wstring& newCity)> onWeatherCityChanged;
        std::function<void(const std::wstring& id, bool toggleGlobal)> onToggleTransparent;
        // 批次3：桌面右键切换单个小组件尺寸档位（small/medium/large）后回调，供上层同步持久化 widgets[].size
        std::function<void(const std::wstring& id, const std::wstring& size)> onWidgetSizeChanged;
        // 面板内组件拖拽排序后回调：按面板显示顺序给出 widgets[].id，供上层同步持久化面板顺序
        std::function<void(const std::vector<std::wstring>& orderedPanelIds)> onPanelWidgetOrderChanged;
    };

    DesktopWidgetsWindow() = default;
    DesktopWidgetsWindow(const DesktopWidgetsWindow&) = delete;
    DesktopWidgetsWindow& operator=(const DesktopWidgetsWindow&) = delete;
    ~DesktopWidgetsWindow();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx, WeatherService& weather,
                    MediaSession& media, ContextMenuWindow& contextMenu, Callbacks callbacks,
                    ClipboardService* clipboard = nullptr);
    void Configure(bool enabled, const std::vector<WidgetConfig>& widgets, const std::wstring& weatherCity,
                   const std::wstring& quickNote, HMONITOR monitor, float dpiScale, const Theme& theme,
                   const std::wstring& docFolderPath = L"", bool globalTransparent = false,
                   float widgetOpacity = 0.36f, bool pureLiquidStyle = false);
    void ApplyTheme(const Theme& theme, bool globalTransparent = false, float widgetOpacity = 0.36f,
                    bool pureLiquidStyle = false);
    // 壁纸亮度网格（64×36）：透明的桌面小组件按自身所在屏幕矩形取背景亮度，决定文字用白字还是深色字。
    void SetWallpaperLuma(std::shared_ptr<const wallpaper_luma::Grid> grid);
    void SyncQuickNote(const std::wstring& quickNote);
    void SetDocFolderPath(const std::wstring& docFolderPath);
    void ChooseDocsMappedFolder(HWND ownerHwnd);
    void UpdateAiSnapshot(const IslandHubSnapshot& snap);
    void RefreshClipboardWidgets();
    void RefreshBatteryWidgets();
    void EnsureAboveDesktopLayer();
    void ReleaseSurfaces();
    size_t ActiveWidgetCount() const;

    // 面板内小组件库（离屏渲染，无 HWND）：按 widgets[].place=panel 的单选集合配置，
    // 供通知中心面板在通知列表下方以 2 列网格绘制。数据与桌面组件同源（m_metrics/m_battery/m_mediaSnap 等）。
    void ConfigurePanelWidgets(const std::vector<WidgetConfig>& widgets, const Theme& theme, float dpiScale,
                               const std::wstring& weatherCity, const std::wstring& quickNote,
                               const std::wstring& docFolderPath, bool globalTransparent = false,
                               float widgetOpacity = 0.36f, bool pureLiquidStyle = false,
                               bool enabled = true);
    void RefreshPanelWidgetData();
    float PanelWidgetsHeightDip(float availWDip) const;
    void DrawPanelWidgets(ID2D1DeviceContext* ctx, float originXDip, float originYDip, float availWDip,
                          float scrollDip);
    bool HasPanelWidgets() const { return !m_shelf.empty(); }
    // 面板内小组件点击命中处理：xDipInRegion/yDipInRegion 为相对组件区左上角的 DIP 坐标，availWDip 为可用
    // 宽度（与 DrawPanelWidgets 一致），scrollDip 为当前滚动偏移。命中并处理返回 true，调用方负责整体重绘。
    bool HandlePanelWidgetClick(float xDipInRegion, float yDipInRegion, float availWDip, float scrollDip,
                                HWND dialogOwner);
    // 面板内拖拽排序：命中返回卡片下标（-1 表示未命中）；moveDrag 就地移动卡片；commit 触发顺序持久化回调。
    int PanelWidgetHitIndex(float xDipInRegion, float yDipInRegion, float availWDip, float scrollDip) const;
    bool PanelWidgetMoveDrag(int fromIndex, int toIndex);
    void PanelWidgetCommitOrder();
    // 面板内组件右键菜单：命中卡片则弹出原生菜单并分派快捷动作，返回是否已处理。
    bool HandlePanelWidgetContextMenu(float xDipInRegion, float yDipInRegion, float availWDip, float scrollDip,
                                      HWND owner);
    // 面板内组件文本输入（便签 / 天气城市）：0=无，1=便签，2=天气城市。
    // BeginTextEditAt 由 HandlePanelWidgetClick 内部触发；以下方法由通知中心转发键盘/IME 事件。
    int PanelWidgetTextEditKind() const { return m_panelTextEditKind; }
    void PanelWidgetTextChar(wchar_t ch);
    void PanelWidgetTextKey(int vk, bool ctrl, bool shift);
    void PanelWidgetTextImeResult(const std::wstring& text);
    void PanelWidgetTextCommit(bool commit);

private:
    struct PomodoroState {
        bool running = false;
        bool breakMode = false;
        int remainSec = 25 * 60;
        ULONGLONG endTickMs = 0;
    };

    struct DocMappedEntry {
        std::wstring name;
        std::wstring fullPath;
        std::wstring metaText;
        bool isDirectory = false;
        uint64_t writeTimeKey = 0;
        IconBitmap icon;
        winrt::com_ptr<ID2D1Bitmap1> gpuBmp;
    };

    struct WidgetInstance {
        DesktopWidgetsWindow* owner = nullptr;
        WidgetConfig cfg;
        std::vector<WidgetConfig> members;
        int activeMember = 0;

        HWND hwnd = nullptr;
        GlassSurfaceWindow glass;
        winrt::com_ptr<IDWriteTextFormat> bigFmt;
        winrt::com_ptr<IDWriteTextFormat> titleFmt;
        winrt::com_ptr<IDWriteTextFormat> bodyFmt;
        winrt::com_ptr<IDWriteTextFormat> smallFmt;
        winrt::com_ptr<IDWriteTextFormat> tinyFmt;
        winrt::com_ptr<IDWriteTextFormat> centerFmt;
        winrt::com_ptr<IDWriteTextFormat> calDayFmt;
        winrt::com_ptr<IDWriteTextFormat> lunarFmt;
        winrt::com_ptr<IDWriteTextFormat> calSubFmt;
        winrt::com_ptr<IDWriteTextFormat> avTitleFmt;
        winrt::com_ptr<IDWriteTextFormat> avValFmt;
        winrt::com_ptr<IDWriteTextFormat> avBotValFmt;
        winrt::com_ptr<IDWriteTextFormat> avRightSmallFmt;
        winrt::com_ptr<IDWriteTextFormat> avRightTinyFmt;
        winrt::com_ptr<IDWriteTextFormat> avCenterTinyFmt;
        float widthDip = 280.0f;
        float heightDip = 148.0f;
        bool mouseDown = false;
        bool dragging = false;
        POINT pressScreenPt{};
        POINT dragOffset{};
        int calYear = 2026;
        int calMonth = 1;
        int calSelYear = -1;  // 月历选中日期（-1 表示未选；默认选中今天）
        int calSelMonth = -1;
        int calSelDay = -1;
        int aiPage = 0;
        int aviationPage = 0;  // 0: 内存, 1: 处理器, 2: 独显, 3: 集显

        // 便签组件直接编辑状态
        bool editingNote = false;
        bool enteringEditNote = false;
        bool caretVisible = true;
        bool selectingNote = false;
        float noteScrollDip = 0.0f;
        text_edit::TextEditState noteEdit;
        text_edit::DrawEditResult noteCaretRes{};
        winrt::com_ptr<IDWriteTextFormat> noteEditFmt;

        // 天气小组件内联城市搜索状态
        bool editingWeatherCity = false;
        bool enteringWeatherEdit = false;
        std::wstring weatherCityDraft;
        text_edit::TextEditState weatherEdit;
        text_edit::DrawEditResult weatherCaretRes{};
        winrt::com_ptr<IDWriteTextFormat> weatherEditFmt;

        // 专注番茄钟状态（时间戳驱动，切页与 Configure 期间无损保留）
        bool pomoRunning = false;
        bool pomoBreakMode = false;
        int pomoRemainSec = 25 * 60;
        ULONGLONG pomoEndTickMs = 0;

        // macOS 文档映射小组件状态
        std::vector<DocMappedEntry> docEntries;
        uint64_t docDirSig = 0;
        std::wstring lastWeatherSig;
        float docScrollDip = 0.0f;
        float docMaxScrollDip = 0.0f;
        int docHoverIdx = -1;
        int docHoverBtn = 0;  // 1: 更改目录, 2: 打开文件夹

        // 全能分类粘贴板小组件状态（文字 / 链接 / 图片 / 文件 / 视频）
        clipboard_logic::ClipboardCategory clipCategory = clipboard_logic::ClipboardCategory::All;
        float clipScrollDip = 0.0f;
        float clipMaxScrollDip = 0.0f;
        int clipHoverIdx = -1;
        int clipHoverAction = 0;  // 0: row, 1: pin, 2: open, 3: delete
        int clipHoverTab = -1;
        std::wstring clipJustCopiedId;
        ULONGLONG clipJustCopiedUntilMs = 0;
        std::unordered_map<std::wstring, winrt::com_ptr<ID2D1Bitmap1>> clipThumbGpu;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, WidgetInstance& w, UINT msg, WPARAM wParam, LPARAM lParam);

    void SwitchStackMember(WidgetInstance& w, int nextIdx);
    void BeginEditNote(WidgetInstance& w);
    void EndEditNote(WidgetInstance& w);
    void BeginEditWeatherCity(WidgetInstance& w);
    void EndEditWeatherCity(WidgetInstance& w, bool commit);
    void RefreshDocsWidgetEntries(WidgetInstance& w, bool forceReload = false);
    std::wstring EffectiveDocFolderPath() const;
    WidgetInstance* FindInstanceByWidgetId(const std::wstring& widgetId);
    std::vector<AiQuotaStatusItem> BuildEffectiveAiList() const;
    void SyncPomodoroFromClock(WidgetInstance& w);
    void SavePomodoroState(const WidgetInstance& w);
    void LoadPomodoroState(WidgetInstance& w);
    void CheckBackgroundPomodoroAlarms();
    void SampleAndPushAviation();
    void PruneClipboardThumbCache(WidgetInstance& w);
    void DestroyAllInstances();
    // 为实例补齐文本格式（桌面临时实例与面板离屏实例共用）。仅需 glass 已附加 gfx/dpi。
    void EnsureInstanceFormats(WidgetInstance& inst);
    void CreateInstance(const std::vector<WidgetConfig>& groupMembers);
    void UpdateAnchorFromPosition(WidgetInstance& w, float xDip, float yDip);
    void RedrawWidget(WidgetInstance& w);
    // 组件绘制体：可复用的前台绘制（面板内的组件库也走这一入口），调用方需已设好目标变换
    void DrawWidgetForeground(ID2D1DeviceContext* ctx, WidgetInstance& w);
    // 批次3：原地切换单个小组件尺寸档位（以窗口左上角为锚，仅调整尺寸并重绘，不重建、不改变位置）
    void ApplyWidgetSize(WidgetInstance& w, const std::wstring& size);
    bool IsInstanceTransparent(const WidgetInstance& w) const;
    void ComputeCardBlurAndAlpha(const WidgetInstance& w, float& outBlurDip, float& outCardAlpha) const;

    HINSTANCE m_hInst = nullptr;
    CompositionHost* m_host = nullptr;
    GraphicsDevice* m_gfx = nullptr;
    WeatherService* m_weather = nullptr;
    MediaSession* m_media = nullptr;
    ClipboardService* m_clipboard = nullptr;
    ContextMenuWindow* m_contextMenu = nullptr;
    Callbacks m_callbacks;

    SystemAudio m_sampler;
    SystemMetrics m_metrics{};
    BatteryInfo m_battery{};
    AviationTelemetrySnapshot m_aviation{};
    std::vector<float> m_avHistRam;
    std::vector<float> m_avHistCpu;
    std::vector<float> m_avHistDgpu;
    std::vector<float> m_avHistIgpu;
    MediaSnapshot m_mediaSnap{};
    IslandHubSnapshot m_aiSnap{};
    bool m_enabled = false;
    bool m_globalTransparent = false;
    bool m_pureLiquidStyle = false;
    float m_widgetOpacity = 0.36f;
    Theme m_theme{};
    float m_dpiScale = 1.0f;
    HMONITOR m_monitor = nullptr;
    int m_monLeftPx = 0;
    int m_monTopPx = 0;
    int m_workLeftPx = 0;
    int m_workTopPx = 0;
    int m_workRightPx = 1920;
    int m_workBottomPx = 1080;
    std::wstring m_weatherCity;
    std::wstring m_quickNote;
    std::wstring m_docFolderPath;
    std::unordered_map<std::wstring, PomodoroState> m_pomoStates;

    std::shared_ptr<const wallpaper_luma::Grid> m_wallpaperLuma;
    std::vector<std::unique_ptr<WidgetInstance>> m_instances;
    // 面板内小组件库（离屏，无 HWND）：与桌面实例分开持有，仅用于向通知中心面板绘制。
    std::vector<std::unique_ptr<WidgetInstance>> m_shelf;
    float m_shelfDpi = 1.0f;
    int m_panelTextEditKind = 0;          // 0 无 / 1 便签 / 2 天气城市
    WidgetInstance* m_panelTextInst = nullptr;
};
