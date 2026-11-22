#pragma once

#include <functional>
#include <string>
#include <vector>

#include "app/Theme.h"
#include "render/GlassSurfaceWindow.h"
#include "shell/WindowTracker.h"

class CompositionHost;
class GraphicsDevice;

// 悬停运行中应用时浮现的实时 DWM 窗口缩略图预览卡片（支持多窗口切换与关闭按钮）。
class DockPreviewWindow {
public:
    struct Callbacks {
        std::function<void(HWND)> onActivateWindow;
        std::function<void(HWND)> onCloseWindow;
        std::function<void()> onPointerLeave;
    };

    DockPreviewWindow() = default;
    DockPreviewWindow(const DockPreviewWindow&) = delete;
    DockPreviewWindow& operator=(const DockPreviewWindow&) = delete;
    ~DockPreviewWindow();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx, Callbacks callbacks);

    // 在锚点上方展示该应用的所有窗口实时缩略图。
    void Show(const std::wstring& appName, const std::vector<TrackedWindow>& windows, int anchorScreenX,
              int anchorScreenY, const Theme& theme, float dpiScale);
    void Hide();
    bool IsVisible() const { return m_visible; }
    bool IsPointerOver() const { return m_pointerOver; }
    HWND Hwnd() const { return m_hwnd; }

private:
    struct CardSlot {
        TrackedWindow win;
        HTHUMBNAIL thumb = nullptr;
        float xDip = 0.0f;
        float yDip = 0.0f;
        float wDip = 200.0f;
        float hDip = 148.0f;
        float closeCxDip = 0.0f;
        float closeCyDip = 0.0f;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void UnregisterThumbnails();
    void Redraw();
    int HitTestCard(float localDipX, float localDipY, bool& outHitClose) const;

    HWND m_hwnd = nullptr;
    GlassSurfaceWindow m_glass;
    Callbacks m_callbacks;
    Theme m_theme{};
    float m_dpiScale = 1.0f;
    bool m_visible = false;
    bool m_pointerOver = false;
    int m_hoverCard = -1;
    bool m_hoverClose = false;
    std::wstring m_appName;
    std::vector<CardSlot> m_cards;
    winrt::com_ptr<IDWriteTextFormat> m_titleFmt;
};
