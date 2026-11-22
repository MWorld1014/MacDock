#pragma once

#include <functional>
#include <string>
#include <vector>

#include "app/Theme.h"
#include "core/Spring.h"
#include "render/GlassSurfaceWindow.h"
#include "shell/NotificationFeed.h"
#include "shell/SystemAudio.h"

class CompositionHost;
class GraphicsDevice;

// 100% MacDock 自有 UI 通知中心 + 顶部实时毛玻璃通知横幅：
// • 绝不唤起 Windows 原生通知界面（Win+N）
// • 支持实时系统通知列表（滚轮滚动）、点击展开查看完整正文、单条清除与一键全部清除
// • 支持「通知」/「小组件」双视图切换（含月历、CPU/内存仪表与快捷便签）
class NotificationCenterWindow {
public:
    using NoteChangedCallback = std::function<void(const std::wstring&)>;
    using BannerClickCallback = std::function<void()>;

    NotificationCenterWindow() = default;
    NotificationCenterWindow(const NotificationCenterWindow&) = delete;
    NotificationCenterWindow& operator=(const NotificationCenterWindow&) = delete;
    ~NotificationCenterWindow();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx, NotificationFeed& feed,
                    NoteChangedCallback onNoteChanged, BannerClickCallback onBannerClicked);
    void Toggle(const std::wstring& quickNote, HMONITOR monitor, float dpiScale, const Theme& theme);
    void Show(const std::wstring& quickNote, HMONITOR monitor, float dpiScale, const Theme& theme);
    void SyncQuickNote(const std::wstring& quickNote);
    void Hide();
    bool IsVisible() const { return m_visible; }

    // 弹出 MacDock 自有右上角毛玻璃实时通知横幅（4.8 秒后自动淡出，点击可直达通知中心）。
    void ShowBanner(const SystemNotificationItem& item, HMONITOR monitor, float dpiScale, const Theme& theme);
    void HideBanner();

private:
    struct RectF {
        float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
        bool Contains(float px, float py) const {
            return px >= x && px <= x + w && py >= y && py <= y + h;
        }
    };

    struct RenderedNotifCard {
        uint64_t id = 0;
        size_t itemIndex = 0;
        RectF cardRect{};
        RectF closeRect{};
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK BannerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleBannerMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void RefreshNotifications();
    void StepBannerAnim();
    void Redraw();
    void RedrawBanner();

    HWND m_hwnd = nullptr;
    HWND m_bannerHwnd = nullptr;
    NotificationFeed* m_feed = nullptr;
    GlassSurfaceWindow m_glass;
    GlassSurfaceWindow m_bannerGlass;
    NoteChangedCallback m_onNoteChanged;
    BannerClickCallback m_onBannerClicked;

    SystemAudio m_metricsSampler;
    SystemMetrics m_metrics{};

    winrt::com_ptr<IDWriteTextFormat> m_bigClockFmt;
    winrt::com_ptr<IDWriteTextFormat> m_titleFmt;
    winrt::com_ptr<IDWriteTextFormat> m_bodyFmt;
    winrt::com_ptr<IDWriteTextFormat> m_centerFmt;
    winrt::com_ptr<IDWriteTextFormat> m_smallFmt;
    winrt::com_ptr<IDWriteTextFormat> m_smallLeadFmt;
    winrt::com_ptr<IDWriteTextFormat> m_bannerTitleFmt;
    winrt::com_ptr<IDWriteTextFormat> m_bannerBodyFmt;

    Theme m_theme{};
    float m_dpiScale = 1.0f;
    bool m_visible = false;
    bool m_bannerVisible = false;
    int m_activeTab = 0;  // 0=系统通知列表, 1=小组件与便签
    bool m_editingNote = false;
    int m_calYear = 2026;
    int m_calMonth = 1;
    std::wstring m_note;

    std::vector<SystemNotificationItem> m_items;
    std::vector<RenderedNotifCard> m_cardRects;
    float m_scrollDip = 0.0f;
    int m_hoverCard = -1;
    bool m_hoverClose = false;
    bool m_hasDetail = false;
    SystemNotificationItem m_detailItem{};

    SystemNotificationItem m_bannerItem{};
    bool m_bannerHoverClose = false;
    bool m_bannerPointerOver = false;
    int m_bannerTargetLeftPx = 0;
    int m_bannerTargetTopPx = 0;
    Spring m_bannerSlide{0.0f, 0.0f, 1.0f};
};
