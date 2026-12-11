#pragma once

#include <functional>
#include <string>
#include <vector>

#include "app/Theme.h"

class CompositionHost;
class GraphicsDevice;

struct ContextMenuItem {
    int id = 0;
    std::wstring label;
    bool enabled = true;
    bool checked = false;
    bool destructive = false;  // 如「强制退出」，悬停高亮采用 macOS 警示红
    bool separator = false;
    std::vector<ContextMenuItem> children;  // 原生托盘多级子菜单（如 Clash 节点选择 / 出站模式 / 订阅）

    static ContextMenuItem Separator() {
        ContextMenuItem it;
        it.separator = true;
        it.enabled = false;
        return it;
    }
};

enum class ContextMenuSource {
    None = 0,
    Dock,
    MenuBar,
    Launchpad,
    DesktopWidget,
    PanelWidget,
    NotificationCard,
    DesktopBox,
    TrayPopup,
    StageManager,
};

// 仿 macOS 风格毛玻璃右键弹出菜单（原生 Composition 模糊 + D2D 自绘圆角胶囊高亮 + 多级子菜单钻取与滚轮滚动）。
class ContextMenuWindow {
public:
    using SelectCallback = std::function<void(int id)>;
    using VisibilityCallback = std::function<void(bool visible, HWND menuHwnd, ContextMenuSource source)>;

    ContextMenuWindow() = default;
    ContextMenuWindow(const ContextMenuWindow&) = delete;
    ContextMenuWindow& operator=(const ContextMenuWindow&) = delete;
    ~ContextMenuWindow();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx);
    void SetVisibilityCallback(VisibilityCallback onVisibilityChanged) {
        m_onVisibilityChanged = std::move(onVisibilityChanged);
    }
    void Show(int anchorScreenX, int anchorScreenY, const std::vector<ContextMenuItem>& items,
              const Theme& theme, float dpiScale, SelectCallback onSelect,
              ContextMenuSource source = ContextMenuSource::Dock);
    void Hide();
    void ReleaseSurfaces();
    bool IsVisible() const { return m_visible; }
    bool IsVisibleFor(ContextMenuSource source) const { return m_visible && m_source == source; }
    ContextMenuSource ActiveSource() const { return m_visible ? m_source : ContextMenuSource::None; }
    HWND Hwnd() const { return m_hwnd; }

private:
    struct ItemRect {
        float topDip = 0.0f;
        float bottomDip = 0.0f;
    };

    struct NavHistoryEntry {
        std::wstring title;
        std::vector<ContextMenuItem> items;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void RebuildLayoutAndPosition(bool resetAnchor);
    void RebuildBackdropBrush();
    void RedrawShadow();
    void RedrawContent();
    int HitTestItem(float dipX, float dipY) const;
    void ActivateItem(int index);

    HINSTANCE m_hInst = nullptr;
    CompositionHost* m_host = nullptr;
    GraphicsDevice* m_gfx = nullptr;

    HWND m_hwnd = nullptr;
    wuc::Desktop::DesktopWindowTarget m_target{nullptr};
    wuc::ContainerVisual m_root{nullptr};
    wuc::SpriteVisual m_shadow{nullptr};
    wuc::ContainerVisual m_plate{nullptr};
    wuc::CompositionRoundedRectangleGeometry m_clipGeometry{nullptr};
    wuc::SpriteVisual m_backdrop{nullptr};
    wuc::SpriteVisual m_tint{nullptr};
    wuc::CompositionColorBrush m_tintBrush{nullptr};
    wuc::SpriteVisual m_content{nullptr};

    wuc::CompositionBackdropBrush m_hostBackdrop{nullptr};
    wuc::CompositionDrawingSurface m_shadowSurface{nullptr};
    wuc::CompositionDrawingSurface m_contentSurface{nullptr};
    winrt::com_ptr<IDWriteTextFormat> m_textFormat;

    bool m_backdropSupported = false;
    bool m_visible = false;
    bool m_outsideGuardPrevDown = false;
    ContextMenuSource m_source = ContextMenuSource::None;
    Theme m_theme{};
    float m_dpiScale = 1.0f;
    int m_anchorScreenX = 0;
    int m_anchorScreenY = 0;
    float m_menuWidthDip = 180.0f;
    float m_menuHeightDip = 100.0f;
    float m_contentTotalHeightDip = 100.0f;
    float m_scrollYDip = 0.0f;
    float m_maxScrollYDip = 0.0f;
    float m_shadowPadDip = 12.0f;

    std::vector<ContextMenuItem> m_items;
    std::vector<NavHistoryEntry> m_navStack;
    std::vector<ItemRect> m_itemRects;
    int m_hoverIndex = -1;
    SelectCallback m_onSelect;
    VisibilityCallback m_onVisibilityChanged;
};
