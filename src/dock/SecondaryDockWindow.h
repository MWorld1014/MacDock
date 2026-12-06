#pragma once

#include <functional>
#include <string>
#include <vector>

#include "app/Config.h"
#include "app/Theme.h"
#include "core/Spring.h"
#include "dock/DockEffects.h"
#include "dock/DockHideAndMonitorLogic.h"
#include "dock/DockLayout.h"
#include "dock/DockTooltip.h"
#include "render/CompositionHost.h"
#include "render/GlassPlate.h"
#include "shell/DropTarget.h"

struct SecondaryDockSlotView {
    DockSlotKind kind = DockSlotKind::Pinned;
    std::wstring name;
    bool running = false;
    bool needsAttention = false;
    int unreadCount = 0;
    float badgeWidthDip = 0.0f;
    float badgeHeightDip = 0.0f;
    float customWidthDip = 0.0f;
    wuc::CompositionDrawingSurface iconSurface{nullptr};
    wuc::CompositionDrawingSurface badgeSurface{nullptr};
};

// 副屏独立常驻程序坞（用于「主副屏都显示」模式）：
// 零重提图标、零重复显存（直接共享主 Dock 的 DirectComposition GPU 绘制表面），
// 各自固定在所属副显示器，支持同款液态毛玻璃、高斯鱼眼弹簧放大、运行圆点、红点角标与防秒收触边滑出。
class SecondaryDockWindow {
public:
    struct Callbacks {
        std::function<void(size_t slotIndex, int centerScreenX, int anchorScreenY, HMONITOR mon)> onLeftClick;
        std::function<void(size_t slotIndex, HMONITOR mon)> onMiddleClick;
        std::function<void(size_t slotIndex, int screenX, int screenY)> onRightClick;
        std::function<void(int screenX, int screenY)> onGlobalRightClick;
        std::function<void(POINT screenPt, const std::vector<std::wstring>& paths, int hitSlotIdx, HMONITOR mon)>
            onFilesDropped;
        std::function<void()> onWake;
    };

    SecondaryDockWindow() = default;
    SecondaryDockWindow(const SecondaryDockWindow&) = delete;
    SecondaryDockWindow& operator=(const SecondaryDockWindow&) = delete;
    ~SecondaryDockWindow();

    void Initialize(HINSTANCE hInst, CompositionHost& comp, GraphicsDevice& gfx, HMONITOR monitor,
                    const DockConfig& config, const Theme& theme, Callbacks callbacks,
                    int topMenuReservePx = 0);
    void Shutdown();

    HMONITOR Monitor() const { return m_monitor; }
    void UpdateConfigAndTheme(const DockConfig& config, const Theme& theme, int topMenuReservePx);
    void SyncSlots(const std::vector<SecondaryDockSlotView>& slots);
    void CheckOcclusion(bool globalGameMode);
    bool Step(float dt, bool anyPopupVisible);

private:
    struct MirrorSlotVisual {
        DockSlotKind kind = DockSlotKind::Pinned;
        std::wstring name;
        bool running = false;
        bool needsAttention = false;
        int unreadCount = 0;
        float badgeWidthDip = 0.0f;
        float badgeHeightDip = 0.0f;
        float customWidthDip = 0.0f;

        wuc::CompositionDrawingSurface srcSurface{nullptr};
        wuc::CompositionSurfaceBrush brush{nullptr};
        wuc::SpriteVisual visual{nullptr};
        wuc::SpriteVisual reflectionVisual{nullptr};
        wuc::SpriteVisual indicatorVisual{nullptr};
        wuc::SpriteVisual badgeVisual{nullptr};
        wuc::CompositionDrawingSurface srcBadgeSurface{nullptr};
        wuc::CompositionSurfaceBrush badgeBrush{nullptr};
        wuc::CompositionColorBrush separatorBrush{nullptr};

        Spring scale{1.0f, 0.0f, 1.0f};
        Spring pressDim{1.0f, 0.0f, 1.0f};
        Spring indicatorOpacity{0.0f, 0.0f, 0.0f};
        Spring badgeOpacity{0.0f, 0.0f, 0.0f};
    };

    static LRESULT CALLBACK RenderWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK InputWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleInputMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void UpdateMonitorGeometry();
    void RebuildPlate();
    void ApplyLayout(const DockLayoutResult& layout);
    void SyncInputBounds(const DockLayoutResult& layout);
    void RegisterSecondaryAppBar();
    void UnregisterSecondaryAppBar();

    HINSTANCE m_hInst = nullptr;
    CompositionHost* m_comp = nullptr;
    GraphicsDevice* m_gfx = nullptr;
    HMONITOR m_monitor = nullptr;
    DockConfig m_config;
    Theme m_theme;
    Callbacks m_callbacks;
    int m_topMenuReservePx = 0;

    HWND m_renderHwnd = nullptr;
    HWND m_inputHwnd = nullptr;
    wuc::Desktop::DesktopWindowTarget m_target{nullptr};
    wuc::ContainerVisual m_root{nullptr};
    wuc::ContainerVisual m_dockStage{nullptr};
    wuc::ContainerVisual m_reflectionsLayer{nullptr};
    wuc::CompositionRoundedRectangleGeometry m_reflectionClipGeo{nullptr};
    wuc::ContainerVisual m_itemsLayer{nullptr};

    GlassPlate m_plate;
    DockEffects m_effects;
    DockTooltip m_tooltip;

    std::vector<MirrorSlotVisual> m_slots;
    std::vector<DockSlotKind> m_stepKinds;
    std::vector<float> m_stepCustomWidths;
    std::vector<float> m_stepCenters;
    std::vector<DockSlotInput> m_stepInputs;
    DockLayoutResult m_layout{};

    float m_dpiScale = 1.0f;
    int m_monLeftPx = 0;
    int m_monTopPx = 0;
    int m_monRightPx = 1920;
    int m_monBottomPx = 1080;
    int m_winLeftPx = 0;
    int m_winTopPx = 860;
    int m_winWidthPx = 1920;
    int m_winHeightPx = 220;
    float m_containerDipW = 1920.0f;
    float m_containerDipH = 220.0f;

    bool m_pointerInside = false;
    bool m_trackingLeave = false;
    float m_pointerDipX = 0.0f;
    float m_pointerDipY = 0.0f;
    int m_pressedIndex = -1;
    float m_pressStaleSec = 0.0f;
    bool m_wasInsideIcons = false;
    bool m_forceLayoutPass = true;
    RECT m_lastInputRectPx{};

    bool m_appBarRegistered = false;
    bool m_appBarFullscreenPaused = false;
    bool m_inAppBarUpdate = false;
    ULONGLONG m_lastAppBarCallbackMs = 0;
    RECT m_lastAppBarRect{};

    bool m_occludedHide = false;
    bool m_fullscreenActive = false;
    bool m_extDropActive = false;
    float m_extDropStaleSec = 0.0f;
    DockDropTarget* m_dropTarget = nullptr;
    dock_hide_logic::DockRevealState m_revealState{};
    Spring m_hideProgress{0.0f, 0.0f, 0.0f};
};
