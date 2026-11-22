#include "pch.h"

#include "core/MathUtil.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"
#include "ui/ControlCenterWindow.h"
#include "ui/MacIcons.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kControlCenterClass[] = L"MacDockControlCenter";
constexpr float kPanelWidth = 348.0f;
constexpr float kShadowPad = 14.0f;
constexpr UINT_PTR kTimerRefresh = 501;

int SignalToBars(int quality) {
    if (quality >= 70) return 3;
    if (quality >= 38) return 2;
    if (quality > 0) return 1;
    return 0;
}

void DrawLiquidCapsule(ID2D1DeviceContext* ctx, float x, float y, float w, float h, float rad,
                       ID2D1Brush* fillB, ID2D1Brush* specTopB, ID2D1Brush* rimB, float s) {
    const D2D1_RECT_F rc = D2D1::RectF(x, y, x + w, y + h);
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rc, rad, rad);
    ctx->FillRoundedRectangle(rr, fillB);
    // 顶部曲面光学高光梯度（柔和立体玻璃感，告别硬线框！）
    const D2D1_GRADIENT_STOP stops[2] = {
        {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.22f)},
        {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
    };
    winrt::com_ptr<ID2D1GradientStopCollection> col;
    winrt::com_ptr<ID2D1LinearGradientBrush> sheen;
    if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 2, col.put())) &&
        SUCCEEDED(ctx->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(x, y), D2D1::Point2F(x, y + h * 0.55f)),
            col.get(), sheen.put()))) {
        ctx->FillRoundedRectangle(rr, sheen.get());
    }
    (void)specTopB;
    ctx->DrawRoundedRectangle(rr, rimB, std::max(0.85f, 0.9f * s));
}

void DrawMacSwitch(ID2D1DeviceContext* ctx, float x, float y, float w, float h, bool on,
                   ID2D1Brush* onBg, ID2D1Brush* offBg, ID2D1Brush* knobB) {
    const float r = h * 0.5f;
    ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), r, r), on ? onBg : offBg);
    const float pad = h * 0.10f;
    const float kr = (h - pad * 2.0f) * 0.5f;
    const float kx = on ? (x + w - pad - kr) : (x + pad + kr);
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, y + r), kr, kr), knobB);
}

void DrawLiquidSliderTrack(ID2D1DeviceContext* ctx, float x0, float y0, float w, float h, float ratio,
                           ID2D1Brush* trackB, ID2D1Brush* fillB, ID2D1Brush* borderB,
                           ID2D1Brush* glyphBrush, bool isBrightness, bool muted, float s) {
    const float r = h * 0.5f;
    const D2D1_RECT_F fullRc = D2D1::RectF(x0, y0, x0 + w, y0 + h);
    ctx->FillRoundedRectangle(D2D1::RoundedRect(fullRc, r, r), trackB);
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(fullRc, r, r), borderB, std::max(1.0f, 0.9f * s));

    const float clamped = mathx::Clamp(ratio, 0.0f, 1.0f);
    const float fillW = std::max(h, w * clamped);
    const D2D1_RECT_F fillRc = D2D1::RectF(x0, y0, x0 + fillW, y0 + h);
    ctx->FillRoundedRectangle(D2D1::RoundedRect(fillRc, r, r), fillB);

    // 右端通透水晶滑块球
    const float knobCx = std::clamp(x0 + fillW - h * 0.45f, x0 + h * 0.5f, x0 + w - h * 0.5f);
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knobCx, y0 + r), h * 0.48f, h * 0.48f), fillB);

    const float iconCx = x0 + h * 0.54f;
    const float iconCy = y0 + h * 0.5f;
    const float iconSz = h * 0.62f;
    if (isBrightness) {
        MacIcons::DrawSun(ctx, iconCx, iconCy, iconSz, glyphBrush);
    } else {
        MacIcons::DrawSpeaker(ctx, iconCx, iconCy, iconSz, glyphBrush, glyphBrush, clamped, muted);
    }
}

}  // namespace

ControlCenterWindow::~ControlCenterWindow() {
    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerRefresh);
        DestroyWindow(m_hwnd);
    }
}

void ControlCenterWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                     MediaSession& media, Callbacks callbacks) {
    m_media = &media;
    m_callbacks = std::move(callbacks);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &ControlCenterWindow::WndProc;
    wc.lpszClassName = kControlCenterClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                             kControlCenterClass, L"MacDockControlCenter", WS_POPUP, 0, 0, 380, 520,
                             nullptr, nullptr, hInst, this);
    if (!m_hwnd) return;

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(m_hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
    m_glass.Attach(m_hwnd, host, gfx, true);
}

void ControlCenterWindow::RefreshLiveValues() {
    m_wifi = SystemControl::QueryWifiState();
    m_bt = SystemControl::QueryBluetoothState();
    m_display = SystemControl::QueryDisplayState(m_monitor);
    m_battery = SystemAudio::QueryBattery();
    m_desktopIconsVisible = SystemControl::AreDesktopIconsVisible();
    SystemAudio::GetVolume(m_volume, m_muted);
    if (m_media) {
        m_media->RequestRefresh();
        m_mediaSnap = m_media->Snapshot();
    }
}

void ControlCenterWindow::ConfigurePanelSizeAndPosition() {
    m_panelW = kPanelWidth;
    switch (m_mode) {
        case ControlPanelMode::Main:
            m_panelH = m_display.hardwareBrightnessSupported ? 488.0f : 474.0f;
            break;
        case ControlPanelMode::Wifi:
            m_panelH = m_enteringWifiPwd ? 454.0f : 430.0f;
            break;
        case ControlPanelMode::Bluetooth:
            m_panelH = 388.0f;
            break;
        case ControlPanelMode::Display:
            m_panelH = m_display.hardwareBrightnessSupported ? 416.0f : 344.0f;
            break;
        case ControlPanelMode::Sound:
            m_panelH = 248.0f;
            break;
        case ControlPanelMode::Battery:
            m_panelH = 256.0f;
            break;
    }

    // iOS 26 / macOS Tahoe 通透液态玻璃：高饱和光学透射，极低浊度
    const float tintAlpha =
        (m_mode == ControlPanelMode::Main) ? (m_theme.dark ? 0.28f : 0.42f) : (m_theme.dark ? 0.36f : 0.52f);
    m_glass.ConfigureCard(m_panelW, m_panelH, kShadowPad, 26.0f, m_dpiScale, m_theme, 34.0f, tintAlpha);
    m_headerFmt =
        m_glass.CreateTextFormat(13.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_bigPctFmt =
        m_glass.CreateTextFormat(30.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    m_titleFmt =
        m_glass.CreateTextFormat(12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_subFmt =
        m_glass.CreateTextFormat(10.2f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_centerFmt =
        m_glass.CreateTextFormat(10.8f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, true);
    m_rightFmt =
        m_glass.CreateTextFormat(11.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_TRAILING, true);
    m_smallFmt =
        m_glass.CreateTextFormat(10.2f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING, true);

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(m_monitor, &mi);

    const int padPx = static_cast<int>(m_glass.ShadowPadPx());
    const int winW = m_glass.WindowWidthPx();
    const int winH = m_glass.WindowHeightPx();
    int left = mi.rcMonitor.right - winW + padPx - static_cast<int>(10.0f * m_dpiScale);
    if (m_anchorScreenX >= 0) {
        left = m_anchorScreenX - winW / 2;
        left = std::clamp(left, static_cast<int>(mi.rcMonitor.left) + 8 - padPx,
                          static_cast<int>(mi.rcMonitor.right) - winW + padPx - 8);
    }
    const int top = mi.rcMonitor.top + static_cast<int>(34.0f * m_dpiScale) - padPx;
    SetWindowPos(m_hwnd, HWND_TOPMOST, left, top, winW, winH, SWP_SHOWWINDOW);
}

void ControlCenterWindow::ToggleMode(ControlPanelMode mode, HMONITOR monitor, float dpiScale,
                                     const Theme& theme, const State& state, int anchorScreenX) {
    if (m_visible && m_mode == mode && !m_drilledFromMain) {
        Hide();
        return;
    }
    if (!m_hwnd) return;

    m_mode = mode;
    m_drilledFromMain = false;
    m_anchorScreenX = anchorScreenX;
    m_monitor = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    m_dpiScale = std::max(1.0f, dpiScale);
    m_theme = theme;
    m_state = state;
    m_hoverZone = -1;
    m_dragSlider = HitKind::None;
    m_listScrollDip = 0.0f;
    m_statusHint.clear();
    m_enteringWifiPwd = false;
    m_pwdTargetSsid.clear();
    m_pwdInput.clear();

    RefreshLiveValues();
    ConfigurePanelSizeAndPosition();
    RebuildZones();
    Redraw();

    SetForegroundWindow(m_hwnd);
    SetTimer(m_hwnd, kTimerRefresh, 2200, nullptr);
    m_visible = true;
}

void ControlCenterWindow::Hide() {
    if (!m_visible) return;
    m_visible = false;
    m_dragSlider = HitKind::None;
    m_enteringWifiPwd = false;
    if (GetCapture() == m_hwnd) ReleaseCapture();
    KillTimer(m_hwnd, kTimerRefresh);
    ShowWindow(m_hwnd, SW_HIDE);
    m_glass.ReleaseSurfaces();
}

void ControlCenterWindow::RebuildZones() {
    m_zones.clear();
    m_activeBriTrack = {};
    m_activeVolTrack = {};

    if (m_mode == ControlPanelMode::Main) {
        // 1. 左上三枚独立液态胶囊：Wi-Fi / 蓝牙 / 原生任务栏
        m_zones.push_back({HitKind::WifiToggleCircle, 0, {18.0f, 18.0f, 34.0f, 34.0f}});
        m_zones.push_back({HitKind::WifiOpenSub, 0, {54.0f, 14.0f, 118.0f, 44.0f}});

        m_zones.push_back({HitKind::BtToggleCircle, 0, {18.0f, 68.0f, 34.0f, 34.0f}});
        m_zones.push_back({HitKind::BtOpenSub, 0, {54.0f, 64.0f, 118.0f, 44.0f}});

        m_zones.push_back({HitKind::TaskbarRow, 0, {14.0f, 114.0f, 158.0f, 44.0f}});

        // 2. 右上液态玻璃大号音乐方卡（156 x 144）
        m_zones.push_back({HitKind::MediaOpenPlayer, 0, {180.0f, 14.0f, 154.0f, 96.0f}});
        m_zones.push_back({HitKind::MediaPrev, 0, {194.0f, 116.0f, 36.0f, 34.0f}});
        m_zones.push_back({HitKind::MediaPlay, 0, {239.0f, 116.0f, 36.0f, 34.0f}});
        m_zones.push_back({HitKind::MediaNext, 0, {284.0f, 116.0f, 36.0f, 34.0f}});

        // 3. 中上行：台前调度双宽胶囊 + 窗口红黄绿圆球 + 桌面图标圆球（1:1 对应图2中间行！）
        m_zones.push_back({HitKind::StageTile, 0, {14.0f, 168.0f, 158.0f, 52.0f}});
        m_zones.push_back({HitKind::TrafficLightsOrb, 0, {184.0f, 168.0f, 70.0f, 52.0f}});
        m_zones.push_back({HitKind::DesktopIconsOrb, 0, {264.0f, 168.0f, 70.0f, 52.0f}});

        // 4. 中下行：4 枚液态水晶圆钮矩阵（深色模式 / 夜览护眼 / 灵动岛 / 桌面组件）
        const float orbGap = 10.0f;
        const float orbW = (m_panelW - 28.0f - orbGap * 3.0f) / 4.0f;
        m_zones.push_back({HitKind::DarkModeTile, 0, {14.0f, 230.0f, orbW, 64.0f}});
        m_zones.push_back({HitKind::NightShiftTile, 0, {14.0f + (orbW + orbGap), 230.0f, orbW, 64.0f}});
        m_zones.push_back({HitKind::IslandOrb, 0, {14.0f + (orbW + orbGap) * 2.0f, 230.0f, orbW, 64.0f}});
        m_zones.push_back({HitKind::WidgetsOrb, 0, {14.0f + (orbW + orbGap) * 3.0f, 230.0f, orbW, 64.0f}});

        // 5. 声音液态胶囊滑块（图2倒数第二条）
        const float volY = 304.0f;
        m_zones.push_back({HitKind::SoundOpenSub, 0, {14.0f, volY, 320.0f, 26.0f}});
        m_zones.push_back({HitKind::VolumeMute, 0, {26.0f, volY + 28.0f, 26.0f, 22.0f}});
        m_activeVolTrack = {26.0f, volY + 28.0f, 296.0f, 22.0f};
        m_zones.push_back({HitKind::VolumeSlider, 0, {54.0f, volY + 28.0f, 268.0f, 22.0f}});

        // 6. 显示器液态胶囊滑块（图2倒数第一条）
        const float dispY = 374.0f;
        const float dispH = m_display.hardwareBrightnessSupported ? 62.0f : 48.0f;
        if (m_display.hardwareBrightnessSupported) {
            m_zones.push_back({HitKind::DisplayOpenSub, 0, {14.0f, dispY, 320.0f, 26.0f}});
            m_activeBriTrack = {26.0f, dispY + 28.0f, 296.0f, 22.0f};
            m_zones.push_back({HitKind::BrightnessSlider, 0, m_activeBriTrack});
        } else {
            m_zones.push_back({HitKind::DisplayOpenSub, 0, {14.0f, dispY, 320.0f, dispH}});
        }

        // 7. 最底部「编辑控制」胶囊按钮（对应图2「下方的编辑控制」）
        const float editY = dispY + dispH + 10.0f;
        m_zones.push_back({HitKind::EditControlsBtn, 0, {114.0f, editY, 120.0f, 28.0f}});
        return;
    }

    if (m_drilledFromMain) {
        m_zones.push_back({HitKind::BackToMain, 0, {12.0f, 12.0f, 28.0f, 28.0f}});
    }

    if (m_mode == ControlPanelMode::Wifi) {
        m_zones.push_back({HitKind::SubRefresh, 0, {m_panelW - 92.0f, 14.0f, 26.0f, 24.0f}});
        m_zones.push_back({HitKind::SubMasterToggle, 0, {m_panelW - 58.0f, 15.0f, 42.0f, 22.0f}});

        float y = 56.0f;
        if (m_wifi.connected) {
            m_zones.push_back({HitKind::WifiDisconnect, 0, {m_panelW - 84.0f, y + 12.0f, 60.0f, 26.0f}});
            y += 62.0f;
        }
        if (m_enteringWifiPwd) {
            m_zones.push_back({HitKind::WifiPwdCancel, 0, {24.0f, y + 60.0f, 136.0f, 28.0f}});
            m_zones.push_back({HitKind::WifiPwdConnect, 0, {172.0f, y + 60.0f, 138.0f, 28.0f}});
            y += 104.0f;
        }
        y += 22.0f;
        const float listTop = y;
        const float listBot = m_panelH - 32.0f;
        float rowY = listTop - m_listScrollDip;
        for (size_t i = 0; i < m_wifi.networks.size(); ++i) {
            if (m_wifi.networks[i].connected) continue;
            if (rowY + 38.0f >= listTop && rowY <= listBot) {
                m_zones.push_back({HitKind::WifiNetworkRow, static_cast<int>(i),
                                   {14.0f, rowY, m_panelW - 28.0f, 36.0f}});
            }
            rowY += 40.0f;
        }
    } else if (m_mode == ControlPanelMode::Bluetooth) {
        m_zones.push_back({HitKind::SubRefresh, 0, {m_panelW - 92.0f, 14.0f, 26.0f, 24.0f}});
        m_zones.push_back({HitKind::SubMasterToggle, 0, {m_panelW - 58.0f, 15.0f, 42.0f, 22.0f}});
    } else if (m_mode == ControlPanelMode::Display) {
        float y = 56.0f;
        if (m_display.hardwareBrightnessSupported) {
            m_activeBriTrack = {26.0f, y + 32.0f, 296.0f, 24.0f};
            m_zones.push_back({HitKind::BrightnessSlider, 0, m_activeBriTrack});
            y += 74.0f;
        }

        const float modeW = (m_panelW - 44.0f) / 3.0f;
        m_zones.push_back({HitKind::DarkModeTile, 0, {14.0f, y, modeW, 74.0f}});
        m_zones.push_back({HitKind::NightShiftTile, 0, {14.0f + modeW + 8.0f, y, modeW, 74.0f}});
        m_zones.push_back({HitKind::TrueToneTile, 0, {14.0f + (modeW + 8.0f) * 2.0f, y, modeW, 74.0f}});
        y += 86.0f;

        if (!m_display.availableRefreshRates.empty()) {
            const size_t nHz = m_display.availableRefreshRates.size();
            const float gap = 6.0f;
            const float pillW = (m_panelW - 44.0f - gap * static_cast<float>(nHz - 1)) / static_cast<float>(nHz);
            for (size_t i = 0; i < nHz; ++i) {
                m_zones.push_back({HitKind::DisplayHzPill, static_cast<int>(i),
                                   {22.0f + i * (pillW + gap), y + 28.0f, pillW, 28.0f}});
            }
            y += 72.0f;
        }

        for (size_t i = 0; i < m_display.resolutionOptions.size() && i < 3; ++i) {
            m_zones.push_back({HitKind::DisplayResRow, static_cast<int>(i),
                               {18.0f, y + 26.0f + static_cast<float>(i) * 30.0f, m_panelW - 36.0f, 28.0f}});
        }
    } else if (m_mode == ControlPanelMode::Sound) {
        m_zones.push_back({HitKind::VolumeMute, 0, {26.0f, 84.0f, 26.0f, 24.0f}});
        m_activeVolTrack = {26.0f, 84.0f, 296.0f, 24.0f};
        m_zones.push_back({HitKind::VolumeSlider, 0, {54.0f, 84.0f, 268.0f, 24.0f}});
        m_zones.push_back({HitKind::SoundPresetMute, 0, {24.0f, 118.0f, 94.0f, 26.0f}});
        m_zones.push_back({HitKind::SoundPreset50, 0, {127.0f, 118.0f, 94.0f, 26.0f}});
        m_zones.push_back({HitKind::SoundPreset100, 0, {230.0f, 118.0f, 94.0f, 26.0f}});

        m_zones.push_back({HitKind::MediaPrev, 0, {230.0f, 184.0f, 30.0f, 30.0f}});
        m_zones.push_back({HitKind::MediaPlay, 0, {262.0f, 184.0f, 30.0f, 30.0f}});
        m_zones.push_back({HitKind::MediaNext, 0, {294.0f, 184.0f, 30.0f, 30.0f}});
    } else if (m_mode == ControlPanelMode::Battery) {
        m_zones.push_back({HitKind::EditControlsBtn, 0, {14.0f, 206.0f, m_panelW - 28.0f, 34.0f}});
    }
}

void ControlCenterWindow::Redraw() {
    const float s = m_dpiScale;
    const float wPx = m_glass.CardWidthPx();
    const float hPx = m_glass.CardHeightPx();
    const float rPx = std::round(26.0f * s);

    m_glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        LiquidGlass::DrawGlassShell(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, m_theme.dark, s);

        switch (m_mode) {
            case ControlPanelMode::Main: DrawMainView(ctx, s); break;
            case ControlPanelMode::Wifi: DrawWifiView(ctx, s); break;
            case ControlPanelMode::Bluetooth: DrawBluetoothView(ctx, s); break;
            case ControlPanelMode::Display: DrawDisplayView(ctx, s); break;
            case ControlPanelMode::Sound: DrawSoundView(ctx, s); break;
            case ControlPanelMode::Battery: DrawBatteryView(ctx, s); break;
        }
    });
}

void ControlCenterWindow::DrawMainView(ID2D1DeviceContext* ctx, float s) {
    winrt::com_ptr<ID2D1SolidColorBrush> glassFill, glassHover, glassRim, specTop, accentB, amberB, pinkB,
        greenB, textB, subB, whiteB, darkGlyphB, trackB, iconIdleBg;
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.13f) : D2D1::ColorF(1, 1, 1, 0.42f), glassFill.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.22f) : D2D1::ColorF(1, 1, 1, 0.62f), glassHover.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.26f) : D2D1::ColorF(1, 1, 1, 0.70f), glassRim.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, m_theme.dark ? 0.50f : 0.85f), specTop.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f), accentB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 159 / 255.0f, 10 / 255.0f, 0.96f), amberB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.26f, 0.44f, 0.95f), pinkB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(48 / 255.0f, 209 / 255.0f, 88 / 255.0f, 0.96f), greenB.put());
    ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
    D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
    sc.a *= 0.68f;
    ctx->CreateSolidColorBrush(sc, subB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.18f, 0.20f, 0.24f, 0.90f), darkGlyphB.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(0, 0, 0, 0.28f) : D2D1::ColorF(0, 0, 0, 0.12f), trackB.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.16f) : D2D1::ColorF(0, 0, 0, 0.08f), iconIdleBg.put());

    auto isHovered = [&](HitKind k) {
        return m_hoverZone >= 0 && static_cast<size_t>(m_hoverZone) < m_zones.size() &&
               m_zones[m_hoverZone].kind == k;
    };

    // ---- 1. 左上三枚独立液态玻璃药丸胶囊（1:1 复刻图2左上角）----
    auto drawConnPill = [&](float yDip, bool active, const wchar_t* title, const std::wstring& sub,
                            int iconType, bool hov) {
        DrawLiquidCapsule(ctx, 14.0f * s, yDip * s, 158.0f * s, 44.0f * s, 22.0f * s,
                          hov ? glassHover.get() : glassFill.get(), specTop.get(), glassRim.get(), s);
        const float cx = 36.0f * s;
        const float cy = (yDip + 22.0f) * s;
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 15.0f * s, 15.0f * s),
                         active ? whiteB.get() : iconIdleBg.get());
        ID2D1Brush* glyph = active ? accentB.get() : textB.get();
        if (iconType == 0) {
            MacIcons::DrawWifi(ctx, cx, cy, 14.5f * s, glyph, subB.get(),
                               m_wifi.connected ? SignalToBars(m_wifi.connectedSignal) : 3, !m_wifi.radioOn);
        } else if (iconType == 1) {
            MacIcons::DrawBluetooth(ctx, cx, cy, 15.0f * s, glyph, !m_bt.radioOn);
        } else {
            MacIcons::DrawTaskbarGlyph(ctx, cx, cy, 14.5f * s, glyph);
        }
        if (m_titleFmt) {
            ctx->DrawTextW(title, static_cast<UINT32>(wcslen(title)), m_titleFmt.get(),
                           D2D1::RectF(56.0f * s, (yDip + 5.0f) * s, 156.0f * s, (yDip + 23.0f) * s),
                           textB.get());
        }
        if (m_subFmt) {
            ctx->DrawTextW(sub.c_str(), static_cast<UINT32>(sub.size()), m_subFmt.get(),
                           D2D1::RectF(56.0f * s, (yDip + 22.0f) * s, 156.0f * s, (yDip + 39.0f) * s),
                           subB.get());
        }
    };

    drawConnPill(14.0f, m_wifi.radioOn, L"Wi-Fi",
                 m_wifi.connected ? m_wifi.connectedSsid : (m_wifi.radioOn ? L"未连接" : L"已关闭"), 0,
                 isHovered(HitKind::WifiOpenSub));
    drawConnPill(64.0f, m_bt.radioOn, L"蓝牙",
                 m_bt.radioOn ? (!m_bt.primaryConnectedName.empty() ? m_bt.primaryConnectedName : L"打开")
                              : L"已关闭",
                 1, isHovered(HitKind::BtOpenSub));
    drawConnPill(114.0f, m_state.nativeTaskbarHidden, L"原生任务栏",
                 m_state.nativeTaskbarHidden ? L"已隐藏防唤起" : L"正在显示", 2,
                 isHovered(HitKind::TaskbarRow));

    // ---- 2. 右上液态玻璃大号音乐方卡（1:1 复刻图2右上角）----
    DrawLiquidCapsule(ctx, 180.0f * s, 14.0f * s, 154.0f * s, 144.0f * s, 24.0f * s,
                      isHovered(HitKind::MediaOpenPlayer) ? glassHover.get() : glassFill.get(), specTop.get(),
                      glassRim.get(), s);
    {
        const D2D1_RECT_F artRc = D2D1::RectF(194.0f * s, 26.0f * s, 232.0f * s, 64.0f * s);
        const D2D1_ROUNDED_RECT artRR = D2D1::RoundedRect(artRc, 9.0f * s, 9.0f * s);
        bool drewArt = false;
        if (!m_mediaSnap.albumArt.Empty()) {
            const auto props = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            winrt::com_ptr<ID2D1Bitmap1> bmp;
            if (SUCCEEDED(ctx->CreateBitmap(
                    D2D1::SizeU(static_cast<UINT32>(m_mediaSnap.albumArt.width),
                                static_cast<UINT32>(m_mediaSnap.albumArt.height)),
                    m_mediaSnap.albumArt.bgra.data(), static_cast<UINT32>(m_mediaSnap.albumArt.width) * 4,
                    props, bmp.put())) &&
                bmp) {
                winrt::com_ptr<ID2D1BitmapBrush1> bb;
                if (SUCCEEDED(ctx->CreateBitmapBrush(bmp.get(), bb.put())) && bb) {
                    bb->SetTransform(
                        D2D1::Matrix3x2F::Scale(38.0f * s / m_mediaSnap.albumArt.width,
                                                38.0f * s / m_mediaSnap.albumArt.height) *
                        D2D1::Matrix3x2F::Translation(artRc.left, artRc.top));
                    bb->SetInterpolationMode1(D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                    ctx->FillRoundedRectangle(artRR, bb.get());
                    drewArt = true;
                }
            }
        }
        if (!drewArt) {
            ctx->FillRoundedRectangle(artRR, pinkB.get());
            MacIcons::DrawSpeaker(ctx, 213.0f * s, 45.0f * s, 16.0f * s, whiteB.get(), whiteB.get(), 0.8f,
                                  false);
        }

        const std::wstring mTitle =
            (m_mediaSnap.hasSession && !m_mediaSnap.title.empty()) ? m_mediaSnap.title : L"点击调起播放器";
        const std::wstring mSub =
            !m_mediaSnap.currentLyric.empty()
                ? m_mediaSnap.currentLyric
                : (m_mediaSnap.hasSession
                       ? (!m_mediaSnap.artist.empty() ? m_mediaSnap.artist : m_mediaSnap.sourceApp)
                       : L"支持网易云实时同步歌词");
        if (m_titleFmt) {
            ctx->DrawTextW(mTitle.c_str(), static_cast<UINT32>(mTitle.size()), m_titleFmt.get(),
                           D2D1::RectF(194.0f * s, 70.0f * s, 322.0f * s, 90.0f * s), textB.get());
        }
        if (m_subFmt) {
            ctx->DrawTextW(mSub.c_str(), static_cast<UINT32>(mSub.size()), m_subFmt.get(),
                           D2D1::RectF(194.0f * s, 90.0f * s, 322.0f * s, 108.0f * s),
                           m_mediaSnap.hasSyncedLyrics ? pinkB.get() : subB.get());
        }

        auto drawMediaBtn = [&](HitKind hk, float cxDip) {
            const float cx = cxDip * s;
            const float cy = 133.0f * s;
            if (isHovered(hk)) {
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 14.0f * s, 14.0f * s), glassHover.get());
            }
            if (hk == HitKind::MediaPrev) MacIcons::DrawMediaPrev(ctx, cx, cy, 13.5f * s, textB.get());
            else if (hk == HitKind::MediaNext) MacIcons::DrawMediaNext(ctx, cx, cy, 13.5f * s, textB.get());
            else if (m_mediaSnap.playing) MacIcons::DrawMediaPause(ctx, cx, cy, 15.0f * s, textB.get());
            else MacIcons::DrawMediaPlay(ctx, cx, cy, 15.0f * s, textB.get());
        };
        drawMediaBtn(HitKind::MediaPrev, 212.0f);
        drawMediaBtn(HitKind::MediaPlay, 257.0f);
        drawMediaBtn(HitKind::MediaNext, 302.0f);
    }

    // ---- 3. 中上行：台前调度胶囊 + 窗口红黄绿水晶钮 + 桌面图标水晶钮 ----
    DrawLiquidCapsule(ctx, 14.0f * s, 168.0f * s, 158.0f * s, 52.0f * s, 26.0f * s,
                      m_state.stageManagerEnabled
                          ? whiteB.get()
                          : (isHovered(HitKind::StageTile) ? glassHover.get() : glassFill.get()),
                      specTop.get(), glassRim.get(), s);
    MacIcons::DrawStageManager(ctx, 40.0f * s, 194.0f * s, 17.5f * s,
                               m_state.stageManagerEnabled ? accentB.get() : textB.get());
    if (m_titleFmt) {
        ctx->DrawTextW(L"台前调度", 4, m_titleFmt.get(),
                       D2D1::RectF(62.0f * s, 175.0f * s, 162.0f * s, 195.0f * s),
                       m_state.stageManagerEnabled ? darkGlyphB.get() : textB.get());
    }
    if (m_subFmt) {
        const wchar_t* ss = m_state.stageManagerEnabled ? L"3D 舞台已开启" : L"点击开启";
        ctx->DrawTextW(ss, static_cast<UINT32>(wcslen(ss)), m_subFmt.get(),
                       D2D1::RectF(62.0f * s, 194.0f * s, 162.0f * s, 212.0f * s),
                       m_state.stageManagerEnabled ? darkGlyphB.get() : subB.get());
    }

    // 窗口红黄绿开关胶囊圆钮
    DrawLiquidCapsule(ctx, 184.0f * s, 168.0f * s, 70.0f * s, 52.0f * s, 24.0f * s,
                      m_state.windowTrafficLightsEnabled
                          ? whiteB.get()
                          : (isHovered(HitKind::TrafficLightsOrb) ? glassHover.get() : glassFill.get()),
                      specTop.get(), glassRim.get(), s);
    {
        winrt::com_ptr<ID2D1SolidColorBrush> rB, yB, gB;
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.37f, 0.34f, 1.0f), rB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.74f, 0.18f, 1.0f), yB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.15f, 0.79f, 0.25f, 1.0f), gB.put());
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(206.0f * s, 185.0f * s), 4.0f * s, 4.0f * s), rB.get());
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(219.0f * s, 185.0f * s), 4.0f * s, 4.0f * s), yB.get());
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(232.0f * s, 185.0f * s), 4.0f * s, 4.0f * s), gB.get());
        if (m_centerFmt) {
            ctx->DrawTextW(L"窗口三色", 4, m_centerFmt.get(),
                           D2D1::RectF(184.0f * s, 196.0f * s, 254.0f * s, 216.0f * s),
                           m_state.windowTrafficLightsEnabled ? darkGlyphB.get() : textB.get());
        }
    }

    // 纯净桌面图标隐藏钮
    DrawLiquidCapsule(ctx, 264.0f * s, 168.0f * s, 70.0f * s, 52.0f * s, 24.0f * s,
                      !m_desktopIconsVisible
                          ? whiteB.get()
                          : (isHovered(HitKind::DesktopIconsOrb) ? glassHover.get() : glassFill.get()),
                      specTop.get(), glassRim.get(), s);
    MacIcons::DrawDisplay(ctx, 299.0f * s, 184.0f * s, 14.5f * s,
                          !m_desktopIconsVisible ? accentB.get() : textB.get());
    if (m_centerFmt) {
        const wchar_t* dlbl = m_desktopIconsVisible ? L"桌面图标" : L"纯净桌面";
        ctx->DrawTextW(dlbl, static_cast<UINT32>(wcslen(dlbl)), m_centerFmt.get(),
                       D2D1::RectF(264.0f * s, 196.0f * s, 334.0f * s, 216.0f * s),
                       !m_desktopIconsVisible ? darkGlyphB.get() : textB.get());
    }

    // ---- 4. 中下行：4 枚液态水晶圆球按钮（1:1 复刻图2圆形玻璃按钮组！）----
    const float orbGap = 10.0f;
    const float orbW = (m_panelW - 28.0f - orbGap * 3.0f) / 4.0f;
    auto drawCrystalOrb = [&](int idx, HitKind hk, bool active, ID2D1Brush* activeB, const wchar_t* label) {
        const float xDip = 14.0f + idx * (orbW + orbGap);
        const float cx = (xDip + orbW * 0.5f) * s;
        const float cy = 251.0f * s;
        const float rad = 20.5f * s;
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad),
                         active ? activeB : (isHovered(hk) ? glassHover.get() : glassFill.get()));
        ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), glassRim.get(),
                         std::max(1.0f, 1.0f * s));

        ID2D1Brush* gb = active ? whiteB.get() : textB.get();
        if (idx == 0) MacIcons::DrawDarkMode(ctx, cx, cy, 16.0f * s, gb);
        else if (idx == 1) MacIcons::DrawNightShift(ctx, cx, cy, 16.5f * s, gb);
        else if (idx == 2) MacIcons::DrawControlCenter(ctx, cx, cy, 15.5f * s, gb, gb);
        else MacIcons::DrawDisplay(ctx, cx, cy, 15.0f * s, gb);

        if (m_centerFmt) {
            ctx->DrawTextW(label, static_cast<UINT32>(wcslen(label)), m_centerFmt.get(),
                           D2D1::RectF((xDip - 4.0f) * s, 274.0f * s, (xDip + orbW + 4.0f) * s, 294.0f * s),
                           textB.get());
        }
    };
    drawCrystalOrb(0, HitKind::DarkModeTile, m_state.darkMode, accentB.get(),
                   m_state.darkMode ? L"深色" : L"浅色");
    drawCrystalOrb(1, HitKind::NightShiftTile, m_display.nightShiftEnabled, amberB.get(), L"夜览");
    drawCrystalOrb(2, HitKind::IslandOrb, m_state.dynamicIslandEnabled, accentB.get(), L"灵动岛");
    drawCrystalOrb(3, HitKind::WidgetsOrb, m_state.desktopWidgetsEnabled, greenB.get(), L"小组件");

    // ---- 5. 声音液态玻璃胶囊（图2倒数第二条）----
    const float volY = 304.0f;
    DrawLiquidCapsule(ctx, 14.0f * s, volY * s, 320.0f * s, 60.0f * s, 22.0f * s, glassFill.get(),
                      specTop.get(), glassRim.get(), s);
    if (m_titleFmt) {
        ctx->DrawTextW(L"声音", 2, m_titleFmt.get(),
                       D2D1::RectF(28.0f * s, (volY + 6.0f) * s, 170.0f * s, (volY + 25.0f) * s), textB.get());
    }
    if (m_rightFmt) {
        const std::wstring vtxt =
            m_muted ? L"已静音" : (std::to_wstring(static_cast<int>(std::lround(m_volume * 100.0f))) + L"%");
        ctx->DrawTextW(vtxt.c_str(), static_cast<UINT32>(vtxt.size()), m_rightFmt.get(),
                       D2D1::RectF(210.0f * s, (volY + 6.0f) * s, 304.0f * s, (volY + 25.0f) * s), subB.get());
    }
    MacIcons::DrawChevron(ctx, 316.0f * s, (volY + 15.0f) * s, 10.5f * s, subB.get(), true);
    DrawLiquidSliderTrack(ctx, m_activeVolTrack.x * s, m_activeVolTrack.y * s, m_activeVolTrack.w * s,
                          m_activeVolTrack.h * s, m_muted ? 0.0f : m_volume, trackB.get(), whiteB.get(),
                          glassRim.get(), darkGlyphB.get(), false, m_muted, s);

    // ---- 6. 显示器液态玻璃胶囊（图2底部胶囊，硬件支持亮度时渲染真实滑块，绝无无效假进度条）----
    const float dispY = 374.0f;
    const float dispH = m_display.hardwareBrightnessSupported ? 62.0f : 48.0f;
    DrawLiquidCapsule(ctx, 14.0f * s, dispY * s, 320.0f * s, dispH * s, 22.0f * s,
                      (!m_display.hardwareBrightnessSupported && isHovered(HitKind::DisplayOpenSub))
                          ? glassHover.get()
                          : glassFill.get(),
                      specTop.get(), glassRim.get(), s);
    if (m_display.hardwareBrightnessSupported) {
        if (m_titleFmt) {
            ctx->DrawTextW(L"显示器", 3, m_titleFmt.get(),
                           D2D1::RectF(28.0f * s, (dispY + 6.0f) * s, 170.0f * s, (dispY + 25.0f) * s),
                           textB.get());
        }
        if (m_rightFmt) {
            const std::wstring pct =
                std::to_wstring(static_cast<int>(std::lround(m_display.brightness * 100.0f))) + L"%";
            ctx->DrawTextW(pct.c_str(), static_cast<UINT32>(pct.size()), m_rightFmt.get(),
                           D2D1::RectF(210.0f * s, (dispY + 6.0f) * s, 304.0f * s, (dispY + 25.0f) * s),
                           subB.get());
        }
        MacIcons::DrawChevron(ctx, 316.0f * s, (dispY + 15.0f) * s, 10.5f * s, subB.get(), true);
        DrawLiquidSliderTrack(ctx, m_activeBriTrack.x * s, m_activeBriTrack.y * s, m_activeBriTrack.w * s,
                              m_activeBriTrack.h * s, m_display.brightness, trackB.get(), whiteB.get(),
                              glassRim.get(), darkGlyphB.get(), true, false, s);
    } else {
        MacIcons::DrawDisplay(ctx, 38.0f * s, (dispY + dispH * 0.5f) * s, 16.0f * s, textB.get());
        if (m_titleFmt) {
            wchar_t dsub[80]{};
            swprintf_s(dsub, L"显示器 · %d×%d %dHz", m_display.currentWidth, m_display.currentHeight,
                       m_display.currentHz);
            ctx->DrawTextW(dsub, static_cast<UINT32>(wcslen(dsub)), m_titleFmt.get(),
                           D2D1::RectF(58.0f * s, dispY * s, 302.0f * s, (dispY + dispH) * s), textB.get());
        }
        MacIcons::DrawChevron(ctx, 316.0f * s, (dispY + dispH * 0.5f) * s, 11.0f * s, subB.get(), true);
    }

    // ---- 7. 底部「编辑控制」液态胶囊（对应图2「编辑控制」）----
    const float editY = dispY + dispH + 10.0f;
    DrawLiquidCapsule(ctx, 114.0f * s, editY * s, 120.0f * s, 28.0f * s, 14.0f * s,
                      isHovered(HitKind::EditControlsBtn) ? glassHover.get() : glassFill.get(), specTop.get(),
                      glassRim.get(), s);
    if (m_centerFmt) {
        ctx->DrawTextW(L"编辑控制…", 5, m_centerFmt.get(),
                       D2D1::RectF(114.0f * s, editY * s, 234.0f * s, (editY + 28.0f) * s), textB.get());
    }
}

void ControlCenterWindow::DrawBatteryView(ID2D1DeviceContext* ctx, float s) {
    winrt::com_ptr<ID2D1SolidColorBrush> cardBg, cardHover, sepB, greenB, accentB, redB, textB, subB, trackB;
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.11f) : D2D1::ColorF(1, 1, 1, 0.45f), cardBg.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.18f) : D2D1::ColorF(1, 1, 1, 0.62f), cardHover.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.12f) : D2D1::ColorF(0, 0, 0, 0.09f), sepB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(48 / 255.0f, 209 / 255.0f, 88 / 255.0f, 0.96f), greenB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f), accentB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 69 / 255.0f, 58 / 255.0f, 0.96f), redB.put());
    ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
    D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
    sc.a *= 0.66f;
    ctx->CreateSolidColorBrush(sc, subB.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.18f) : D2D1::ColorF(0, 0, 0, 0.14f), trackB.put());

    if (m_headerFmt) {
        ctx->DrawTextW(L"电池与充电状态", 7, m_headerFmt.get(),
                       D2D1::RectF(18.0f * s, 13.0f * s, 200.0f * s, 39.0f * s), textB.get());
    }
    if (m_rightFmt) {
        const wchar_t* src = m_battery.acConnected ? L"电源适配器" : L"电池供电";
        ctx->DrawTextW(src, static_cast<UINT32>(wcslen(src)), m_rightFmt.get(),
                       D2D1::RectF(190.0f * s, 14.0f * s, (m_panelW - 18.0f) * s, 38.0f * s),
                       m_battery.acConnected ? greenB.get() : subB.get());
    }
    ctx->DrawLine(D2D1::Point2F(14.0f * s, 48.0f * s), D2D1::Point2F((m_panelW - 14.0f) * s, 48.0f * s),
                  sepB.get(), std::max(1.0f, 1.0f * s));

    // 主电量与预计充满所需时间卡片
    ctx->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(14.0f * s, 58.0f * s, (m_panelW - 14.0f) * s, 194.0f * s), 16.0f * s,
                          16.0f * s),
        cardBg.get());

    const std::wstring pctStr = std::to_wstring(m_battery.percent) + L"%";
    if (m_bigPctFmt) {
        ctx->DrawTextW(pctStr.c_str(), static_cast<UINT32>(pctStr.size()), m_bigPctFmt.get(),
                       D2D1::RectF(26.0f * s, 66.0f * s, 160.0f * s, 110.0f * s), textB.get());
    }

    // 预计充满所需时间 / 预计剩余续航核心展示
    const std::wstring timeSummary = SystemAudio::FormatBatteryTimeSummary(m_battery);
    if (m_titleFmt) {
        ctx->DrawTextW(timeSummary.c_str(), static_cast<UINT32>(timeSummary.size()), m_titleFmt.get(),
                       D2D1::RectF(26.0f * s, 114.0f * s, (m_panelW - 26.0f) * s, 138.0f * s),
                       m_battery.charging ? greenB.get() : accentB.get());
    }

    // 电量进度条
    const float bx0 = 26.0f * s;
    const float bx1 = (m_panelW - 26.0f) * s;
    const float by = 145.0f * s;
    const float bh = 10.0f * s;
    ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx0, by, bx1, by + bh), bh * 0.5f, bh * 0.5f),
                              trackB.get());
    const float fw = std::max(bh, (bx1 - bx0) * (m_battery.percent / 100.0f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx0, by, bx0 + fw, by + bh), bh * 0.5f, bh * 0.5f),
                              m_battery.charging ? greenB.get()
                                                 : (m_battery.percent <= 20 ? redB.get() : accentB.get()));

    // 实时功率与电池容量参数
    if (m_subFmt) {
        wchar_t detail[128]{};
        if (m_battery.maxMwh > 0 && m_battery.powerWatts > 0.1f) {
            swprintf_s(detail, L"实时功率 %.1f W  ·  当前容量 %d / %d mWh", m_battery.powerWatts,
                       m_battery.remainingMwh, m_battery.maxMwh);
        } else if (m_battery.maxMwh > 0) {
            swprintf_s(detail, L"当前电池容量 %d / %d mWh", m_battery.remainingMwh, m_battery.maxMwh);
        } else {
            wcscpy_s(detail, L"智能电源监控已激活 · 自动优化后台功耗");
        }
        ctx->DrawTextW(detail, static_cast<UINT32>(wcslen(detail)), m_subFmt.get(),
                       D2D1::RectF(26.0f * s, 164.0f * s, (m_panelW - 26.0f) * s, 186.0f * s), subB.get());
    }

    // 底部按钮
    const D2D1_RECT_F bRc =
        D2D1::RectF(14.0f * s, 206.0f * s, (m_panelW - 14.0f) * s, 240.0f * s);
    ctx->FillRoundedRectangle(D2D1::RoundedRect(bRc, 10.0f * s, 10.0f * s), cardHover.get());
    if (m_centerFmt) {
        const wchar_t* bt = L"添加桌面「电池」小组件或管理设置…";
        ctx->DrawTextW(bt, static_cast<UINT32>(wcslen(bt)), m_centerFmt.get(), bRc, textB.get());
    }
}

void ControlCenterWindow::DrawWifiView(ID2D1DeviceContext* ctx, float s) {
    winrt::com_ptr<ID2D1SolidColorBrush> cardBg, cardHover, sepB, accentB, textB, subB, whiteB, trackB,
        iconIdleBg;
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.095f) : D2D1::ColorF(0, 0, 0, 0.055f), cardBg.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.17f) : D2D1::ColorF(0, 0, 0, 0.105f), cardHover.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.12f) : D2D1::ColorF(0, 0, 0, 0.09f), sepB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f), accentB.put());
    ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
    D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
    sc.a *= 0.62f;
    ctx->CreateSolidColorBrush(sc, subB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.22f) : D2D1::ColorF(0, 0, 0, 0.16f), trackB.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.09f), iconIdleBg.put());

    float titleX = 18.0f;
    if (m_drilledFromMain) {
        MacIcons::DrawChevron(ctx, 24.0f * s, 26.0f * s, 13.0f * s, textB.get(), false);
        titleX = 40.0f;
    }
    if (m_headerFmt) {
        ctx->DrawTextW(L"Wi-Fi", 5, m_headerFmt.get(),
                       D2D1::RectF(titleX * s, 13.0f * s, 220.0f * s, 39.0f * s), textB.get());
    }
    MacIcons::DrawRefresh(ctx, (m_panelW - 79.0f) * s, 26.0f * s, 14.5f * s, subB.get());
    DrawMacSwitch(ctx, (m_panelW - 58.0f) * s, 15.0f * s, 42.0f * s, 22.0f * s, m_wifi.radioOn,
                  accentB.get(), trackB.get(), whiteB.get());
    ctx->DrawLine(D2D1::Point2F(14.0f * s, 48.0f * s), D2D1::Point2F((m_panelW - 14.0f) * s, 48.0f * s),
                  sepB.get(), std::max(1.0f, 1.0f * s));

    float y = 56.0f;
    if (!m_wifi.radioOn) {
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(14.0f * s, y * s, (m_panelW - 14.0f) * s, (y + 110.0f) * s),
                              14.0f * s, 14.0f * s),
            cardBg.get());
        MacIcons::DrawWifi(ctx, m_panelW * 0.5f * s, (y + 38.0f) * s, 26.0f * s, subB.get(), trackB.get(), 0,
                           true);
        if (m_centerFmt) {
            const wchar_t* off = L"Wi-Fi 已关闭 · 点击右上角开关开启";
            ctx->DrawTextW(off, static_cast<UINT32>(wcslen(off)), m_centerFmt.get(),
                           D2D1::RectF(20.0f * s, (y + 68.0f) * s, (m_panelW - 20.0f) * s, (y + 92.0f) * s),
                           subB.get());
        }
        return;
    }

    if (m_wifi.connected) {
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(14.0f * s, y * s, (m_panelW - 14.0f) * s, (y + 52.0f) * s),
                              12.0f * s, 12.0f * s),
            cardBg.get());
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(38.0f * s, (y + 26.0f) * s), 13.5f * s, 13.5f * s),
                         accentB.get());
        MacIcons::DrawWifi(ctx, 38.0f * s, (y + 26.0f) * s, 14.5f * s, whiteB.get(), subB.get(),
                           SignalToBars(m_wifi.connectedSignal), false);
        if (m_titleFmt) {
            ctx->DrawTextW(m_wifi.connectedSsid.c_str(), static_cast<UINT32>(m_wifi.connectedSsid.size()),
                           m_titleFmt.get(),
                           D2D1::RectF(58.0f * s, (y + 8.0f) * s, (m_panelW - 90.0f) * s, (y + 26.0f) * s),
                           textB.get());
        }
        if (m_subFmt) {
            const std::wstring sub =
                L"已连接 · 信号 " + std::to_wstring(m_wifi.connectedSignal) + L"%";
            ctx->DrawTextW(sub.c_str(), static_cast<UINT32>(sub.size()), m_subFmt.get(),
                           D2D1::RectF(58.0f * s, (y + 27.0f) * s, (m_panelW - 90.0f) * s, (y + 44.0f) * s),
                           accentB.get());
        }
        const D2D1_RECT_F discRc =
            D2D1::RectF((m_panelW - 84.0f) * s, (y + 13.0f) * s, (m_panelW - 24.0f) * s, (y + 39.0f) * s);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(discRc, 8.0f * s, 8.0f * s), cardHover.get());
        if (m_centerFmt) {
            ctx->DrawTextW(L"断开", 2, m_centerFmt.get(), discRc, textB.get());
        }
        y += 62.0f;
    }

    if (m_enteringWifiPwd) {
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(14.0f * s, y * s, (m_panelW - 14.0f) * s, (y + 96.0f) * s),
                              12.0f * s, 12.0f * s),
            cardBg.get());
        if (m_titleFmt) {
            const std::wstring pt = L"输入「" + m_pwdTargetSsid + L"」密码";
            ctx->DrawTextW(pt.c_str(), static_cast<UINT32>(pt.size()), m_titleFmt.get(),
                           D2D1::RectF(24.0f * s, (y + 6.0f) * s, (m_panelW - 24.0f) * s, (y + 24.0f) * s),
                           textB.get());
        }
        const D2D1_RECT_F boxRc =
            D2D1::RectF(24.0f * s, (y + 26.0f) * s, (m_panelW - 24.0f) * s, (y + 52.0f) * s);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(boxRc, 7.0f * s, 7.0f * s), iconIdleBg.get());
        ctx->DrawRoundedRectangle(D2D1::RoundedRect(boxRc, 7.0f * s, 7.0f * s), accentB.get(), 1.2f * s);
        if (m_titleFmt) {
            std::wstring masked(m_pwdInput.size(), L'•');
            masked += L"|";
            ctx->DrawTextW(masked.c_str(), static_cast<UINT32>(masked.size()), m_titleFmt.get(),
                           D2D1::RectF(32.0f * s, (y + 26.0f) * s, (m_panelW - 32.0f) * s, (y + 52.0f) * s),
                           textB.get());
        }
        const D2D1_RECT_F cBtn =
            D2D1::RectF(24.0f * s, (y + 60.0f) * s, 160.0f * s, (y + 88.0f) * s);
        const D2D1_RECT_F okBtn =
            D2D1::RectF(172.0f * s, (y + 60.0f) * s, (m_panelW - 24.0f) * s, (y + 88.0f) * s);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(cBtn, 8.0f * s, 8.0f * s), cardHover.get());
        ctx->FillRoundedRectangle(D2D1::RoundedRect(okBtn, 8.0f * s, 8.0f * s), accentB.get());
        if (m_centerFmt) {
            ctx->DrawTextW(L"取消", 2, m_centerFmt.get(), cBtn, textB.get());
            ctx->DrawTextW(L"加入网络", 4, m_centerFmt.get(), okBtn, whiteB.get());
        }
        y += 104.0f;
    }

    if (m_smallFmt) {
        const wchar_t* sec = L"其他网络（滚轮滚动，点击直连）";
        ctx->DrawTextW(sec, static_cast<UINT32>(wcslen(sec)), m_smallFmt.get(),
                       D2D1::RectF(18.0f * s, y * s, (m_panelW - 18.0f) * s, (y + 18.0f) * s), subB.get());
    }
    y += 22.0f;

    const float listBot = m_panelH - 32.0f;
    ctx->PushAxisAlignedClip(D2D1::RectF(12.0f * s, y * s, (m_panelW - 12.0f) * s, listBot * s),
                             D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    float rowY = y - m_listScrollDip;
    for (size_t i = 0; i < m_wifi.networks.size(); ++i) {
        const auto& n = m_wifi.networks[i];
        if (n.connected) continue;
        if (rowY + 38.0f >= y && rowY <= listBot) {
            bool hov = false;
            if (m_hoverZone >= 0 && static_cast<size_t>(m_hoverZone) < m_zones.size()) {
                const auto& z = m_zones[m_hoverZone];
                hov = (z.kind == HitKind::WifiNetworkRow && z.index == static_cast<int>(i));
            }
            const D2D1_RECT_F rr =
                D2D1::RectF(14.0f * s, rowY * s, (m_panelW - 14.0f) * s, (rowY + 36.0f) * s);
            ctx->FillRoundedRectangle(D2D1::RoundedRect(rr, 9.0f * s, 9.0f * s),
                                      hov ? cardHover.get() : cardBg.get());
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(34.0f * s, (rowY + 18.0f) * s), 11.5f * s,
                                           11.5f * s),
                             iconIdleBg.get());
            MacIcons::DrawWifi(ctx, 34.0f * s, (rowY + 18.0f) * s, 13.0f * s, textB.get(), subB.get(),
                               SignalToBars(n.signalQuality), false);
            if (m_titleFmt) {
                ctx->DrawTextW(n.ssid.c_str(), static_cast<UINT32>(n.ssid.size()), m_titleFmt.get(),
                               D2D1::RectF(52.0f * s, rowY * s, (m_panelW - 86.0f) * s, (rowY + 36.0f) * s),
                               textB.get());
            }
            if (n.hasProfile && m_rightFmt) {
                ctx->DrawTextW(L"已知", 2, m_rightFmt.get(),
                               D2D1::RectF((m_panelW - 84.0f) * s, rowY * s, (m_panelW - 40.0f) * s,
                                           (rowY + 36.0f) * s),
                               subB.get());
            }
            if (n.secured) {
                MacIcons::DrawLock(ctx, (m_panelW - 28.0f) * s, (rowY + 18.0f) * s, 11.5f * s, subB.get());
            }
        }
        rowY += 40.0f;
    }
    ctx->PopAxisAlignedClip();

    if (m_smallFmt) {
        const std::wstring hint = m_statusHint.empty() ? L"原生 WLAN 直连引擎 · 无需系统弹窗" : m_statusHint;
        ctx->DrawTextW(hint.c_str(), static_cast<UINT32>(hint.size()), m_smallFmt.get(),
                       D2D1::RectF(18.0f * s, (m_panelH - 26.0f) * s, (m_panelW - 18.0f) * s,
                                   (m_panelH - 8.0f) * s),
                       subB.get());
    }
}

void ControlCenterWindow::DrawBluetoothView(ID2D1DeviceContext* ctx, float s) {
    winrt::com_ptr<ID2D1SolidColorBrush> cardBg, sepB, accentB, textB, subB, whiteB, trackB, iconIdleBg;
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.095f) : D2D1::ColorF(0, 0, 0, 0.055f), cardBg.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.12f) : D2D1::ColorF(0, 0, 0, 0.09f), sepB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f), accentB.put());
    ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
    D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
    sc.a *= 0.62f;
    ctx->CreateSolidColorBrush(sc, subB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.22f) : D2D1::ColorF(0, 0, 0, 0.16f), trackB.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.09f), iconIdleBg.put());

    float titleX = 18.0f;
    if (m_drilledFromMain) {
        MacIcons::DrawChevron(ctx, 24.0f * s, 26.0f * s, 13.0f * s, textB.get(), false);
        titleX = 40.0f;
    }
    if (m_headerFmt) {
        ctx->DrawTextW(L"蓝牙", 2, m_headerFmt.get(),
                       D2D1::RectF(titleX * s, 13.0f * s, 220.0f * s, 39.0f * s), textB.get());
    }
    MacIcons::DrawRefresh(ctx, (m_panelW - 79.0f) * s, 26.0f * s, 14.5f * s, subB.get());
    DrawMacSwitch(ctx, (m_panelW - 58.0f) * s, 15.0f * s, 42.0f * s, 22.0f * s, m_bt.radioOn, accentB.get(),
                  trackB.get(), whiteB.get());
    ctx->DrawLine(D2D1::Point2F(14.0f * s, 48.0f * s), D2D1::Point2F((m_panelW - 14.0f) * s, 48.0f * s),
                  sepB.get(), std::max(1.0f, 1.0f * s));

    float y = 58.0f;
    if (!m_bt.radioOn) {
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(14.0f * s, y * s, (m_panelW - 14.0f) * s, (y + 110.0f) * s),
                              14.0f * s, 14.0f * s),
            cardBg.get());
        MacIcons::DrawBluetooth(ctx, m_panelW * 0.5f * s, (y + 38.0f) * s, 26.0f * s, subB.get(), true);
        if (m_centerFmt) {
            const wchar_t* off = L"蓝牙已关闭 · 点击右上角开关开启";
            ctx->DrawTextW(off, static_cast<UINT32>(wcslen(off)), m_centerFmt.get(),
                           D2D1::RectF(20.0f * s, (y + 68.0f) * s, (m_panelW - 20.0f) * s, (y + 92.0f) * s),
                           subB.get());
        }
        return;
    }

    if (m_smallFmt) {
        const std::wstring hdr =
            L"我的设备（" + std::to_wstring(m_bt.devices.size()) + L" 台已配对）";
        ctx->DrawTextW(hdr.c_str(), static_cast<UINT32>(hdr.size()), m_smallFmt.get(),
                       D2D1::RectF(18.0f * s, y * s, (m_panelW - 18.0f) * s, (y + 18.0f) * s), subB.get());
    }
    y += 22.0f;

    if (m_bt.devices.empty()) {
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(14.0f * s, y * s, (m_panelW - 14.0f) * s, (y + 90.0f) * s),
                              12.0f * s, 12.0f * s),
            cardBg.get());
        if (m_centerFmt) {
            const wchar_t* em = L"暂无已配对的蓝牙设备";
            ctx->DrawTextW(em, static_cast<UINT32>(wcslen(em)), m_centerFmt.get(),
                           D2D1::RectF(20.0f * s, (y + 32.0f) * s, (m_panelW - 20.0f) * s, (y + 58.0f) * s),
                           subB.get());
        }
        return;
    }

    const float listBot = m_panelH - 18.0f;
    ctx->PushAxisAlignedClip(D2D1::RectF(12.0f * s, y * s, (m_panelW - 12.0f) * s, listBot * s),
                             D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    float rowY = y - m_listScrollDip;
    for (const auto& d : m_bt.devices) {
        if (rowY + 46.0f >= y && rowY <= listBot) {
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(14.0f * s, rowY * s, (m_panelW - 14.0f) * s, (rowY + 44.0f) * s),
                                  10.0f * s, 10.0f * s),
                cardBg.get());
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(36.0f * s, (rowY + 22.0f) * s), 13.0f * s,
                                           13.0f * s),
                             d.connected ? accentB.get() : iconIdleBg.get());
            MacIcons::DrawDeviceIcon(ctx, 36.0f * s, (rowY + 22.0f) * s, 14.5f * s,
                                     d.connected ? whiteB.get() : textB.get(), d.deviceKind);
            if (m_titleFmt) {
                ctx->DrawTextW(d.name.c_str(), static_cast<UINT32>(d.name.size()), m_titleFmt.get(),
                               D2D1::RectF(56.0f * s, (rowY + 6.0f) * s, (m_panelW - 22.0f) * s,
                                           (rowY + 24.0f) * s),
                               textB.get());
            }
            if (m_subFmt) {
                const wchar_t* st = d.connected ? L"已连接" : L"已配对 · 未连接";
                ctx->DrawTextW(st, static_cast<UINT32>(wcslen(st)), m_subFmt.get(),
                               D2D1::RectF(56.0f * s, (rowY + 23.0f) * s, (m_panelW - 22.0f) * s,
                                           (rowY + 40.0f) * s),
                               d.connected ? accentB.get() : subB.get());
            }
        }
        rowY += 48.0f;
    }
    ctx->PopAxisAlignedClip();
}

void ControlCenterWindow::DrawDisplayView(ID2D1DeviceContext* ctx, float s) {
    winrt::com_ptr<ID2D1SolidColorBrush> cardBg, cardHover, sepB, accentB, amberB, cyanB, textB, subB,
        whiteB, darkGlyphB, trackB, iconIdleBg;
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.095f) : D2D1::ColorF(0, 0, 0, 0.055f), cardBg.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.17f) : D2D1::ColorF(0, 0, 0, 0.105f), cardHover.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.12f) : D2D1::ColorF(0, 0, 0, 0.09f), sepB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f), accentB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 159 / 255.0f, 10 / 255.0f, 0.96f), amberB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.24f, 0.78f, 0.98f, 0.96f), cyanB.put());
    ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
    D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
    sc.a *= 0.62f;
    ctx->CreateSolidColorBrush(sc, subB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.20f, 0.22f, 0.26f, 0.90f), darkGlyphB.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(0, 0, 0, 0.28f) : D2D1::ColorF(0, 0, 0, 0.12f), trackB.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.15f) : D2D1::ColorF(0, 0, 0, 0.09f), iconIdleBg.put());

    float titleX = 18.0f;
    if (m_drilledFromMain) {
        MacIcons::DrawChevron(ctx, 24.0f * s, 26.0f * s, 13.0f * s, textB.get(), false);
        titleX = 40.0f;
    }
    if (m_headerFmt) {
        ctx->DrawTextW(L"显示器", 3, m_headerFmt.get(),
                       D2D1::RectF(titleX * s, 13.0f * s, 160.0f * s, 39.0f * s), textB.get());
    }
    if (m_rightFmt) {
        wchar_t spec[64]{};
        swprintf_s(spec, L"%d×%d · %dHz", m_display.currentWidth, m_display.currentHeight,
                   m_display.currentHz);
        ctx->DrawTextW(spec, static_cast<UINT32>(wcslen(spec)), m_rightFmt.get(),
                       D2D1::RectF(150.0f * s, 14.0f * s, (m_panelW - 18.0f) * s, 38.0f * s), subB.get());
    }
    ctx->DrawLine(D2D1::Point2F(14.0f * s, 48.0f * s), D2D1::Point2F((m_panelW - 14.0f) * s, 48.0f * s),
                  sepB.get(), std::max(1.0f, 1.0f * s));

    float y = 56.0f;

    if (m_display.hardwareBrightnessSupported) {
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(14.0f * s, y * s, (m_panelW - 14.0f) * s, (y + 64.0f) * s),
                              16.0f * s, 16.0f * s),
            cardBg.get());
        if (m_titleFmt) {
            ctx->DrawTextW(L"亮度", 2, m_titleFmt.get(),
                           D2D1::RectF(26.0f * s, (y + 6.0f) * s, 140.0f * s, (y + 26.0f) * s), textB.get());
        }
        if (m_rightFmt) {
            const std::wstring pct =
                std::to_wstring(static_cast<int>(std::lround(m_display.brightness * 100.0f))) + L"%";
            ctx->DrawTextW(pct.c_str(), static_cast<UINT32>(pct.size()), m_rightFmt.get(),
                           D2D1::RectF(210.0f * s, (y + 6.0f) * s, (m_panelW - 26.0f) * s, (y + 26.0f) * s),
                           subB.get());
        }
        DrawLiquidSliderTrack(ctx, m_activeBriTrack.x * s, m_activeBriTrack.y * s, m_activeBriTrack.w * s,
                              m_activeBriTrack.h * s, m_display.brightness, trackB.get(), whiteB.get(),
                              sepB.get(), darkGlyphB.get(), true, false, s);
        y += 74.0f;
    }

    const float modeW = (m_panelW - 44.0f) / 3.0f;
    auto drawModeCard = [&](int idx, float xDip, bool active, ID2D1Brush* activeB, const wchar_t* lbl) {
        const D2D1_RECT_F rc = D2D1::RectF(xDip * s, y * s, (xDip + modeW) * s, (y + 74.0f) * s);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(rc, 14.0f * s, 14.0f * s), cardBg.get());
        const float cx = (xDip + modeW * 0.5f) * s;
        const float cy = (y + 27.0f) * s;
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 15.0f * s, 15.0f * s),
                         active ? activeB : iconIdleBg.get());
        ID2D1Brush* gb = active ? whiteB.get() : textB.get();
        if (idx == 0) MacIcons::DrawDarkMode(ctx, cx, cy, 15.5f * s, gb);
        else if (idx == 1) MacIcons::DrawNightShift(ctx, cx, cy, 16.0f * s, gb);
        else MacIcons::DrawTrueTone(ctx, cx, cy, 16.0f * s, gb);
        if (m_centerFmt) {
            ctx->DrawTextW(lbl, static_cast<UINT32>(wcslen(lbl)), m_centerFmt.get(),
                           D2D1::RectF(xDip * s, (y + 48.0f) * s, (xDip + modeW) * s, (y + 68.0f) * s),
                           textB.get());
        }
    };
    drawModeCard(0, 14.0f, m_state.darkMode, accentB.get(), L"深色模式");
    drawModeCard(1, 14.0f + modeW + 8.0f, m_display.nightShiftEnabled, amberB.get(), L"夜览模式");
    drawModeCard(2, 14.0f + (modeW + 8.0f) * 2.0f, m_display.trueToneEnabled, cyanB.get(), L"原彩柔和");
    y += 86.0f;

    if (!m_display.availableRefreshRates.empty()) {
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(14.0f * s, y * s, (m_panelW - 14.0f) * s, (y + 64.0f) * s),
                              14.0f * s, 14.0f * s),
            cardBg.get());
        if (m_smallFmt) {
            ctx->DrawTextW(L"刷新率", 3, m_smallFmt.get(),
                           D2D1::RectF(24.0f * s, (y + 7.0f) * s, 160.0f * s, (y + 23.0f) * s), subB.get());
        }
        const size_t nHz = m_display.availableRefreshRates.size();
        const float gap = 6.0f;
        const float pillW = (m_panelW - 44.0f - gap * static_cast<float>(nHz - 1)) / static_cast<float>(nHz);
        for (size_t i = 0; i < nHz; ++i) {
            const int hz = m_display.availableRefreshRates[i];
            const bool cur = (hz == m_display.currentHz);
            const D2D1_RECT_F pr = D2D1::RectF((22.0f + i * (pillW + gap)) * s, (y + 28.0f) * s,
                                               (22.0f + i * (pillW + gap) + pillW) * s, (y + 56.0f) * s);
            ctx->FillRoundedRectangle(D2D1::RoundedRect(pr, 8.0f * s, 8.0f * s),
                                      cur ? accentB.get() : iconIdleBg.get());
            if (m_centerFmt) {
                const std::wstring t = std::to_wstring(hz) + L" Hz";
                ctx->DrawTextW(t.c_str(), static_cast<UINT32>(t.size()), m_centerFmt.get(), pr,
                               cur ? whiteB.get() : textB.get());
            }
        }
        y += 72.0f;
    }

    const float resCardH = std::max(60.0f, m_panelH - y - 14.0f);
    ctx->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(14.0f * s, y * s, (m_panelW - 14.0f) * s, (y + resCardH) * s),
                          14.0f * s, 14.0f * s),
        cardBg.get());
    if (m_smallFmt) {
        const wchar_t* rl = L"缩放与分辨率（点击直接切换）";
        ctx->DrawTextW(rl, static_cast<UINT32>(wcslen(rl)), m_smallFmt.get(),
                       D2D1::RectF(24.0f * s, (y + 7.0f) * s, (m_panelW - 24.0f) * s, (y + 23.0f) * s),
                       subB.get());
    }
    for (size_t i = 0; i < m_display.resolutionOptions.size() && i < 3; ++i) {
        const auto& opt = m_display.resolutionOptions[i];
        const float ry = y + 26.0f + static_cast<float>(i) * 30.0f;
        bool hov = false;
        if (m_hoverZone >= 0 && static_cast<size_t>(m_hoverZone) < m_zones.size()) {
            hov = (m_zones[m_hoverZone].kind == HitKind::DisplayResRow &&
                   m_zones[m_hoverZone].index == static_cast<int>(i));
        }
        if (hov) {
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(18.0f * s, ry * s, (m_panelW - 18.0f) * s, (ry + 28.0f) * s),
                                  7.0f * s, 7.0f * s),
                cardHover.get());
        }
        wchar_t rbuf[64]{};
        swprintf_s(rbuf, L"%d × %d%s", opt.width, opt.height, (i == 0 ? L"（原生默认）" : L""));
        if (m_titleFmt) {
            ctx->DrawTextW(rbuf, static_cast<UINT32>(wcslen(rbuf)), m_titleFmt.get(),
                           D2D1::RectF(28.0f * s, ry * s, (m_panelW - 46.0f) * s, (ry + 28.0f) * s),
                           opt.current ? accentB.get() : textB.get());
        }
        if (opt.current) {
            MacIcons::DrawCheckmark(ctx, (m_panelW - 32.0f) * s, (ry + 14.0f) * s, 12.5f * s, accentB.get());
        }
    }
}

void ControlCenterWindow::DrawSoundView(ID2D1DeviceContext* ctx, float s) {
    winrt::com_ptr<ID2D1SolidColorBrush> cardBg, sepB, accentB, pinkB, textB, subB, whiteB, darkGlyphB,
        trackB, iconIdleBg;
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.095f) : D2D1::ColorF(0, 0, 0, 0.055f), cardBg.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.12f) : D2D1::ColorF(0, 0, 0, 0.09f), sepB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f), accentB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.24f, 0.42f, 0.95f), pinkB.put());
    ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
    D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
    sc.a *= 0.62f;
    ctx->CreateSolidColorBrush(sc, subB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.20f, 0.22f, 0.26f, 0.90f), darkGlyphB.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(0, 0, 0, 0.28f) : D2D1::ColorF(0, 0, 0, 0.12f), trackB.put());
    ctx->CreateSolidColorBrush(
        m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.15f) : D2D1::ColorF(0, 0, 0, 0.09f), iconIdleBg.put());

    float titleX = 18.0f;
    if (m_drilledFromMain) {
        MacIcons::DrawChevron(ctx, 24.0f * s, 26.0f * s, 13.0f * s, textB.get(), false);
        titleX = 40.0f;
    }
    if (m_headerFmt) {
        ctx->DrawTextW(L"声音", 2, m_headerFmt.get(),
                       D2D1::RectF(titleX * s, 13.0f * s, 160.0f * s, 39.0f * s), textB.get());
    }
    if (m_rightFmt) {
        const std::wstring pct =
            m_muted ? L"已静音" : (std::to_wstring(static_cast<int>(std::lround(m_volume * 100.0f))) + L"%");
        ctx->DrawTextW(pct.c_str(), static_cast<UINT32>(pct.size()), m_rightFmt.get(),
                       D2D1::RectF(180.0f * s, 14.0f * s, (m_panelW - 18.0f) * s, 38.0f * s), subB.get());
    }
    ctx->DrawLine(D2D1::Point2F(14.0f * s, 48.0f * s), D2D1::Point2F((m_panelW - 14.0f) * s, 48.0f * s),
                  sepB.get(), std::max(1.0f, 1.0f * s));

    ctx->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(14.0f * s, 56.0f * s, (m_panelW - 14.0f) * s, 156.0f * s), 16.0f * s,
                          16.0f * s),
        cardBg.get());
    if (m_smallFmt) {
        const wchar_t* ol = L"输出音量（点击左侧喇叭图标可静音）";
        ctx->DrawTextW(ol, static_cast<UINT32>(wcslen(ol)), m_smallFmt.get(),
                       D2D1::RectF(26.0f * s, 63.0f * s, (m_panelW - 26.0f) * s, 80.0f * s), subB.get());
    }
    DrawLiquidSliderTrack(ctx, m_activeVolTrack.x * s, m_activeVolTrack.y * s, m_activeVolTrack.w * s,
                          m_activeVolTrack.h * s, m_muted ? 0.0f : m_volume, trackB.get(), whiteB.get(),
                          sepB.get(), darkGlyphB.get(), false, m_muted, s);

    auto drawPreset = [&](float xDip, const wchar_t* lbl, bool active) {
        const D2D1_RECT_F pr = D2D1::RectF(xDip * s, 118.0f * s, (xDip + 94.0f) * s, 144.0f * s);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(pr, 8.0f * s, 8.0f * s),
                                  active ? accentB.get() : iconIdleBg.get());
        if (m_centerFmt) {
            ctx->DrawTextW(lbl, static_cast<UINT32>(wcslen(lbl)), m_centerFmt.get(), pr,
                           active ? whiteB.get() : textB.get());
        }
    };
    drawPreset(24.0f, L"静音", m_muted || m_volume < 0.01f);
    drawPreset(127.0f, L"50%", !m_muted && std::fabs(m_volume - 0.5f) < 0.06f);
    drawPreset(230.0f, L"100%", !m_muted && m_volume > 0.94f);

    ctx->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(14.0f * s, 168.0f * s, (m_panelW - 14.0f) * s, 232.0f * s), 16.0f * s,
                          16.0f * s),
        cardBg.get());
    ctx->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(24.0f * s, 182.0f * s, 60.0f * s, 218.0f * s), 9.0f * s, 9.0f * s),
        pinkB.get());
    MacIcons::DrawSpeaker(ctx, 42.0f * s, 200.0f * s, 16.0f * s, whiteB.get(), whiteB.get(), 0.8f, false);
    const std::wstring mTitle =
        (m_mediaSnap.hasSession && !m_mediaSnap.title.empty()) ? m_mediaSnap.title : L"系统媒体播放";
    const std::wstring mSub =
        m_mediaSnap.hasSession ? (!m_mediaSnap.artist.empty() ? m_mediaSnap.artist : L"控制切歌与暂停")
                               : L"暂无活跃媒体";
    if (m_titleFmt) {
        ctx->DrawTextW(mTitle.c_str(), static_cast<UINT32>(mTitle.size()), m_titleFmt.get(),
                       D2D1::RectF(68.0f * s, 183.0f * s, 224.0f * s, 201.0f * s), textB.get());
    }
    if (m_subFmt) {
        ctx->DrawTextW(mSub.c_str(), static_cast<UINT32>(mSub.size()), m_subFmt.get(),
                       D2D1::RectF(68.0f * s, 202.0f * s, 224.0f * s, 219.0f * s), subB.get());
    }
    MacIcons::DrawMediaPrev(ctx, 245.0f * s, 199.0f * s, 14.0f * s, textB.get());
    if (m_mediaSnap.playing) MacIcons::DrawMediaPause(ctx, 277.0f * s, 199.0f * s, 15.0f * s, textB.get());
    else MacIcons::DrawMediaPlay(ctx, 277.0f * s, 199.0f * s, 15.0f * s, textB.get());
    MacIcons::DrawMediaNext(ctx, 309.0f * s, 199.0f * s, 14.0f * s, textB.get());
}

int ControlCenterWindow::HitTestIndex(float lx, float ly) const {
    for (size_t i = 0; i < m_zones.size(); ++i) {
        if (m_zones[i].rc.Contains(lx, ly)) return static_cast<int>(i);
    }
    return -1;
}

void ControlCenterWindow::UpdateSlider(HitKind kind, float lx) {
    if (kind == HitKind::VolumeSlider && m_activeVolTrack.w > 1.0f) {
        const float ratio = mathx::Clamp((lx - m_activeVolTrack.x) / m_activeVolTrack.w, 0.0f, 1.0f);
        m_volume = ratio;
        m_muted = (ratio < 0.005f);
        SystemAudio::SetVolume(ratio);
        if (!m_muted) SystemAudio::SetMute(false);
        if (m_callbacks.onStatusChanged) m_callbacks.onStatusChanged();
        Redraw();
    } else if (kind == HitKind::BrightnessSlider && m_display.hardwareBrightnessSupported &&
               m_activeBriTrack.w > 1.0f) {
        const float ratio = mathx::Clamp((lx - m_activeBriTrack.x) / m_activeBriTrack.w, 0.0f, 1.0f);
        m_display.brightness = ratio;
        SystemControl::SetHardwareBrightness(m_monitor, ratio);
        Redraw();
    }
}

LRESULT CALLBACK ControlCenterWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ControlCenterWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<ControlCenterWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<ControlCenterWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT ControlCenterWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) Hide();
            return 0;

        case WM_TIMER:
            if (wParam == kTimerRefresh && m_visible && m_dragSlider == HitKind::None && !m_enteringWifiPwd) {
                RefreshLiveValues();
                RebuildZones();
                Redraw();
            }
            return 0;

        case WM_MOUSEWHEEL: {
            if (m_mode == ControlPanelMode::Wifi || m_mode == ControlPanelMode::Bluetooth) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                const float maxScroll =
                    (m_mode == ControlPanelMode::Wifi)
                        ? std::max(0.0f, static_cast<float>(m_wifi.networks.size()) * 40.0f - 220.0f)
                        : std::max(0.0f, static_cast<float>(m_bt.devices.size()) * 48.0f - 240.0f);
                m_listScrollDip = mathx::Clamp(m_listScrollDip - (delta > 0 ? 40.0f : -40.0f), 0.0f, maxScroll);
                RebuildZones();
                Redraw();
            }
            return 0;
        }

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                if (m_enteringWifiPwd) {
                    m_enteringWifiPwd = false;
                    m_pwdInput.clear();
                    ConfigurePanelSizeAndPosition();
                    RebuildZones();
                    Redraw();
                } else if (m_drilledFromMain && m_mode != ControlPanelMode::Main) {
                    m_mode = ControlPanelMode::Main;
                    m_drilledFromMain = false;
                    ConfigurePanelSizeAndPosition();
                    RebuildZones();
                    Redraw();
                } else {
                    Hide();
                }
                return 0;
            }
            if (m_enteringWifiPwd && wParam == VK_BACK && !m_pwdInput.empty()) {
                m_pwdInput.pop_back();
                Redraw();
                return 0;
            }
            if (m_enteringWifiPwd && wParam == VK_RETURN && !m_pwdTargetSsid.empty()) {
                const bool ok = SystemControl::ConnectWifiProfile(m_pwdTargetSsid, L"", m_pwdInput);
                m_statusHint = ok ? (L"正在连接 " + m_pwdTargetSsid + L"…") : L"连接请求失败，请检查密码";
                m_enteringWifiPwd = false;
                m_pwdInput.clear();
                RefreshLiveValues();
                ConfigurePanelSizeAndPosition();
                RebuildZones();
                Redraw();
                if (m_callbacks.onStatusChanged) m_callbacks.onStatusChanged();
                return 0;
            }
            break;

        case WM_CHAR:
            if (m_enteringWifiPwd) {
                const wchar_t ch = static_cast<wchar_t>(wParam);
                if (ch >= 32 && ch != 127 && m_pwdInput.size() < 64) {
                    m_pwdInput.push_back(ch);
                    Redraw();
                }
                return 0;
            }
            break;

        case WM_MOUSEMOVE: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            if (m_dragSlider != HitKind::None) {
                UpdateSlider(m_dragSlider, lx);
                return 0;
            }
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            const int hz = HitTestIndex(lx, ly);
            if (hz != m_hoverZone) {
                m_hoverZone = hz;
                Redraw();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (m_hoverZone != -1) {
                m_hoverZone = -1;
                Redraw();
            }
            return 0;

        case WM_LBUTTONDOWN: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            const int zi = HitTestIndex(lx, ly);
            if (zi >= 0) {
                const HitKind hk = m_zones[zi].kind;
                if (hk == HitKind::VolumeSlider ||
                    (hk == HitKind::BrightnessSlider && m_display.hardwareBrightnessSupported)) {
                    m_dragSlider = hk;
                    SetCapture(hwnd);
                    UpdateSlider(hk, lx);
                }
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (m_dragSlider != HitKind::None) {
                m_dragSlider = HitKind::None;
                if (GetCapture() == hwnd) ReleaseCapture();
                return 0;
            }
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            const int zi = HitTestIndex(lx, ly);
            if (zi < 0) return 0;

            const HitZone z = m_zones[zi];
            auto drillTo = [&](ControlPanelMode nextMode) {
                m_mode = nextMode;
                m_drilledFromMain = true;
                m_listScrollDip = 0.0f;
                m_statusHint.clear();
                m_enteringWifiPwd = false;
                m_hoverZone = -1;
                RefreshLiveValues();
                ConfigurePanelSizeAndPosition();
                RebuildZones();
                Redraw();
            };

            switch (z.kind) {
                case HitKind::BackToMain:
                    m_mode = ControlPanelMode::Main;
                    m_drilledFromMain = false;
                    m_enteringWifiPwd = false;
                    m_hoverZone = -1;
                    RefreshLiveValues();
                    ConfigurePanelSizeAndPosition();
                    RebuildZones();
                    Redraw();
                    break;

                case HitKind::WifiToggleCircle:
                    SystemControl::SetWifiRadioEnabled(!m_wifi.radioOn);
                    RefreshLiveValues();
                    RebuildZones();
                    Redraw();
                    if (m_callbacks.onStatusChanged) m_callbacks.onStatusChanged();
                    break;

                case HitKind::WifiOpenSub:
                    drillTo(ControlPanelMode::Wifi);
                    break;

                case HitKind::BtToggleCircle:
                    SystemControl::SetBluetoothRadioEnabled(!m_bt.radioOn);
                    RefreshLiveValues();
                    RebuildZones();
                    Redraw();
                    if (m_callbacks.onStatusChanged) m_callbacks.onStatusChanged();
                    break;

                case HitKind::BtOpenSub:
                    drillTo(ControlPanelMode::Bluetooth);
                    break;

                case HitKind::DisplayOpenSub:
                    drillTo(ControlPanelMode::Display);
                    break;

                case HitKind::SoundOpenSub:
                    drillTo(ControlPanelMode::Sound);
                    break;

                case HitKind::TaskbarRow:
                    m_state.nativeTaskbarHidden = !m_state.nativeTaskbarHidden;
                    if (m_callbacks.onToggleNativeTaskbar) m_callbacks.onToggleNativeTaskbar();
                    Redraw();
                    break;

                case HitKind::MediaOpenPlayer:
                    Hide();
                    if (m_callbacks.onOpenMusicPlayer) m_callbacks.onOpenMusicPlayer();
                    break;

                case HitKind::StageTile:
                    m_state.stageManagerEnabled = !m_state.stageManagerEnabled;
                    if (m_callbacks.onToggleStageManager) m_callbacks.onToggleStageManager();
                    Redraw();
                    break;

                case HitKind::TrafficLightsOrb:
                    m_state.windowTrafficLightsEnabled = !m_state.windowTrafficLightsEnabled;
                    if (m_callbacks.onToggleTrafficLights) m_callbacks.onToggleTrafficLights();
                    Redraw();
                    break;

                case HitKind::DesktopIconsOrb:
                    if (m_callbacks.onToggleDesktopIcons) m_callbacks.onToggleDesktopIcons();
                    else SystemControl::ToggleDesktopIcons();
                    m_desktopIconsVisible = SystemControl::AreDesktopIconsVisible();
                    Redraw();
                    break;

                case HitKind::IslandOrb:
                    m_state.dynamicIslandEnabled = !m_state.dynamicIslandEnabled;
                    if (m_callbacks.onToggleDynamicIsland) m_callbacks.onToggleDynamicIsland();
                    Redraw();
                    break;

                case HitKind::WidgetsOrb:
                    m_state.desktopWidgetsEnabled = !m_state.desktopWidgetsEnabled;
                    if (m_callbacks.onToggleDesktopWidgets) m_callbacks.onToggleDesktopWidgets();
                    Redraw();
                    break;

                case HitKind::EditControlsBtn:
                    Hide();
                    if (m_callbacks.onOpenEditControls) m_callbacks.onOpenEditControls();
                    break;

                case HitKind::DarkModeTile:
                    m_state.darkMode = !m_state.darkMode;
                    SystemAudio::SetSystemDarkTheme(m_state.darkMode);
                    m_theme = m_state.darkMode ? Theme::Dark(m_theme.transparency)
                                               : Theme::Light(m_theme.transparency);
                    m_glass.ApplyTheme(m_theme, m_theme.dark ? 0.42f : 0.56f);
                    if (m_callbacks.onSetDarkMode) m_callbacks.onSetDarkMode(m_state.darkMode);
                    Redraw();
                    break;

                case HitKind::NightShiftTile:
                    m_display.nightShiftEnabled = !m_display.nightShiftEnabled;
                    SystemControl::SetNightShiftEnabled(m_display.nightShiftEnabled);
                    Redraw();
                    break;

                case HitKind::TrueToneTile:
                    m_display.trueToneEnabled = !m_display.trueToneEnabled;
                    SystemControl::SetTrueToneEnabled(m_display.trueToneEnabled);
                    Redraw();
                    break;

                case HitKind::VolumeMute:
                    m_muted = !m_muted;
                    SystemAudio::SetMute(m_muted);
                    if (m_callbacks.onStatusChanged) m_callbacks.onStatusChanged();
                    Redraw();
                    break;

                case HitKind::SoundPresetMute:
                    m_muted = true;
                    SystemAudio::SetMute(true);
                    if (m_callbacks.onStatusChanged) m_callbacks.onStatusChanged();
                    Redraw();
                    break;

                case HitKind::SoundPreset50:
                    m_muted = false;
                    m_volume = 0.5f;
                    SystemAudio::SetMute(false);
                    SystemAudio::SetVolume(0.5f);
                    if (m_callbacks.onStatusChanged) m_callbacks.onStatusChanged();
                    Redraw();
                    break;

                case HitKind::SoundPreset100:
                    m_muted = false;
                    m_volume = 1.0f;
                    SystemAudio::SetMute(false);
                    SystemAudio::SetVolume(1.0f);
                    if (m_callbacks.onStatusChanged) m_callbacks.onStatusChanged();
                    Redraw();
                    break;

                case HitKind::MediaPrev:
                    if (m_media) {
                        m_media->PrevTrack();
                        m_media->RequestRefresh();
                        m_mediaSnap = m_media->Snapshot();
                    }
                    Redraw();
                    break;

                case HitKind::MediaPlay:
                    if (m_media) {
                        m_media->TogglePlayPause();
                        m_mediaSnap.playing = !m_mediaSnap.playing;
                        m_media->RequestRefresh();
                    }
                    Redraw();
                    break;

                case HitKind::MediaNext:
                    if (m_media) {
                        m_media->NextTrack();
                        m_media->RequestRefresh();
                        m_mediaSnap = m_media->Snapshot();
                    }
                    Redraw();
                    break;

                case HitKind::SubMasterToggle:
                    if (m_mode == ControlPanelMode::Wifi) {
                        SystemControl::SetWifiRadioEnabled(!m_wifi.radioOn);
                    } else if (m_mode == ControlPanelMode::Bluetooth) {
                        SystemControl::SetBluetoothRadioEnabled(!m_bt.radioOn);
                    }
                    RefreshLiveValues();
                    RebuildZones();
                    Redraw();
                    if (m_callbacks.onStatusChanged) m_callbacks.onStatusChanged();
                    break;

                case HitKind::SubRefresh:
                    if (m_mode == ControlPanelMode::Wifi) {
                        SystemControl::TriggerWifiScan();
                    }
                    RefreshLiveValues();
                    RebuildZones();
                    Redraw();
                    break;

                case HitKind::WifiDisconnect:
                    SystemControl::DisconnectWifi();
                    RefreshLiveValues();
                    RebuildZones();
                    Redraw();
                    if (m_callbacks.onStatusChanged) m_callbacks.onStatusChanged();
                    break;

                case HitKind::WifiNetworkRow:
                    if (z.index >= 0 && static_cast<size_t>(z.index) < m_wifi.networks.size()) {
                        const auto net = m_wifi.networks[z.index];
                        if (net.hasProfile || !net.secured) {
                            SystemControl::ConnectWifiProfile(net.ssid, net.profileName);
                            RefreshLiveValues();
                            RebuildZones();
                            Redraw();
                            if (m_callbacks.onStatusChanged) m_callbacks.onStatusChanged();
                        } else {
                            m_enteringWifiPwd = true;
                            m_pwdTargetSsid = net.ssid;
                            m_pwdInput.clear();
                            ConfigurePanelSizeAndPosition();
                            RebuildZones();
                            Redraw();
                        }
                    }
                    break;

                case HitKind::WifiPwdCancel:
                    m_enteringWifiPwd = false;
                    m_pwdInput.clear();
                    ConfigurePanelSizeAndPosition();
                    RebuildZones();
                    Redraw();
                    break;

                case HitKind::WifiPwdConnect: {
                    SystemControl::ConnectWifiProfile(m_pwdTargetSsid, L"", m_pwdInput);
                    m_enteringWifiPwd = false;
                    m_pwdInput.clear();
                    RefreshLiveValues();
                    ConfigurePanelSizeAndPosition();
                    RebuildZones();
                    Redraw();
                    if (m_callbacks.onStatusChanged) m_callbacks.onStatusChanged();
                    break;
                }

                case HitKind::DisplayHzPill:
                    if (z.index >= 0 && static_cast<size_t>(z.index) < m_display.availableRefreshRates.size()) {
                        const int hz = m_display.availableRefreshRates[z.index];
                        if (hz != m_display.currentHz &&
                            SystemControl::SwitchDisplayMode(m_display.currentWidth, m_display.currentHeight,
                                                             hz)) {
                            RefreshLiveValues();
                            RebuildZones();
                            Redraw();
                        }
                    }
                    break;

                case HitKind::DisplayResRow:
                    if (z.index >= 0 && static_cast<size_t>(z.index) < m_display.resolutionOptions.size()) {
                        const auto& opt = m_display.resolutionOptions[z.index];
                        if (!opt.current && SystemControl::SwitchDisplayMode(opt.width, opt.height, opt.refreshHz)) {
                            RefreshLiveValues();
                            ConfigurePanelSizeAndPosition();
                            RebuildZones();
                            Redraw();
                        }
                    }
                    break;

                default:
                    break;
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
