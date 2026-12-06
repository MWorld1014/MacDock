#include "pch.h"

#include "core/MathUtil.h"
#include "dock/DockPreviewWindow.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kPreviewClass[] = L"MacDockPreviewWindow";
constexpr float kShadowPad = 12.0f;
constexpr float kCardPad = 10.0f;
constexpr float kCardGap = 10.0f;
constexpr float kCardW = 212.0f;
constexpr float kCardH = 156.0f;
constexpr float kHeaderH = 26.0f;
constexpr float kCloseRadius = 6.5f;

}  // namespace

DockPreviewWindow::~DockPreviewWindow() {
    UnregisterThumbnails();
    if (m_hwnd) DestroyWindow(m_hwnd);
}

void DockPreviewWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                   Callbacks callbacks) {
    m_callbacks = std::move(callbacks);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &DockPreviewWindow::WndProc;
    wc.lpszClassName = kPreviewClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
                             kPreviewClass, L"MacDockPreview", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr,
                             hInst, this);
    if (!m_hwnd) winrt::throw_last_error();

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(m_hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
    // targetTopmost = false：使 DwmRegisterThumbnail 活体缩略图直接叠加绘制在毛玻璃底板之上！
    m_glass.Attach(m_hwnd, host, gfx, false);
}

void DockPreviewWindow::UnregisterThumbnails() {
    for (auto& c : m_cards) {
        if (c.thumb) {
            DwmUnregisterThumbnail(c.thumb);
            c.thumb = nullptr;
        }
    }
    m_cards.clear();
}

void DockPreviewWindow::Show(const std::wstring& appName, const std::vector<TrackedWindow>& windows,
                             int anchorScreenX, int anchorScreenY, const Theme& theme, float dpiScale, int sideMode) {
    if (!m_hwnd || windows.empty()) {
        Hide();
        return;
    }

    UnregisterThumbnails();
    m_appName = appName;
    m_theme = theme;
    m_dpiScale = std::max(1.0f, dpiScale);
    m_hoverCard = -1;
    m_hoverClose = false;

    const size_t count = std::min<size_t>(windows.size(), 5);
    const float panelW = kCardPad * 2.0f + static_cast<float>(count) * kCardW +
                         static_cast<float>(count > 1 ? count - 1 : 0) * kCardGap;
    const float panelH = kCardPad * 2.0f + kCardH;

    m_glass.ConfigureCard(panelW, panelH, kShadowPad, 22.0f, m_dpiScale, m_theme, 34.0f,
                          m_theme.dark ? 0.42f : 0.56f);
    m_titleFmt = m_glass.CreateTextFormat(11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);

    const int winW = m_glass.WindowWidthPx();
    const int winH = m_glass.WindowHeightPx();
    const int padPx = static_cast<int>(m_glass.ShadowPadPx());

    HMONITOR mon = MonitorFromPoint(POINT{anchorScreenX, anchorScreenY}, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        mi.rcMonitor = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    }

    const int margin = static_cast<int>(8.0f * m_dpiScale);
    // UX-13 & UX-14：将悬停缝隙收紧至 6 DIP（顺滑跨越不断触），并原生适配左/右竖排 Dock 侧向弹出！
    const int gapPx = static_cast<int>(6.0f * m_dpiScale);
    int left = anchorScreenX - winW / 2;
    int top = anchorScreenY - static_cast<int>(m_glass.CardHeightPx() + padPx) - gapPx;
    if (sideMode == 2) {  // Left dock -> pop to right
        left = anchorScreenX + gapPx - padPx;
        top = anchorScreenY - winH / 2;
    } else if (sideMode == 3) {  // Right dock -> pop to left
        left = anchorScreenX - static_cast<int>(m_glass.CardWidthPx()) - padPx - gapPx;
        top = anchorScreenY - winH / 2;
    } else if (sideMode == 1 || top + padPx < mi.rcMonitor.top + margin) {  // Top dock -> pop below
        top = anchorScreenY - padPx + gapPx;
    }
    const int minLeft = static_cast<int>(mi.rcMonitor.left + margin - padPx);
    const int maxLeft = std::max(minLeft, static_cast<int>(mi.rcMonitor.right - margin - m_glass.CardWidthPx() - padPx));
    const int minTop = static_cast<int>(mi.rcMonitor.top + margin - padPx);
    const int maxTop = std::max(minTop, static_cast<int>(mi.rcMonitor.bottom - margin - m_glass.CardHeightPx() - padPx));
    left = std::clamp(left, minLeft, maxLeft);
    top = std::clamp(top, minTop, maxTop);

    SetWindowPos(m_hwnd, HWND_TOPMOST, left, top, winW, winH, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    m_visible = true;

    // 注册 DWM 实时窗口缩略图，按纵横比等比居中贴合卡片预览区域
    m_cards.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        CardSlot slot;
        slot.win = windows[i];
        slot.xDip = kCardPad + static_cast<float>(i) * (kCardW + kCardGap);
        slot.yDip = kCardPad;
        slot.wDip = kCardW;
        slot.hDip = kCardH;
        slot.closeCxDip = slot.xDip + slot.wDip - 12.0f;
        slot.closeCyDip = slot.yDip + kHeaderH * 0.5f;

        if (IsWindow(slot.win.hwnd) && SUCCEEDED(DwmRegisterThumbnail(m_hwnd, slot.win.hwnd, &slot.thumb)) &&
            slot.thumb) {
            SIZE srcSz{16, 9};
            DwmQueryThumbnailSourceSize(slot.thumb, &srcSz);
            if (srcSz.cx <= 0) srcSz.cx = 16;
            if (srcSz.cy <= 0) srcSz.cy = 9;

            const float areaX = m_glass.ShadowPadPx() + (slot.xDip + 6.0f) * m_dpiScale;
            const float areaY = m_glass.ShadowPadPx() + (slot.yDip + kHeaderH + 2.0f) * m_dpiScale;
            const float areaW = (slot.wDip - 12.0f) * m_dpiScale;
            const float areaH = (slot.hDip - kHeaderH - 8.0f) * m_dpiScale;

            const float scale = std::min(areaW / static_cast<float>(srcSz.cx),
                                         areaH / static_cast<float>(srcSz.cy));
            const float drawW = std::max(1.0f, static_cast<float>(srcSz.cx) * scale);
            const float drawH = std::max(1.0f, static_cast<float>(srcSz.cy) * scale);
            const LONG dstL = static_cast<LONG>(std::lround(areaX + (areaW - drawW) * 0.5f));
            const LONG dstT = static_cast<LONG>(std::lround(areaY + (areaH - drawH) * 0.5f));

            DWM_THUMBNAIL_PROPERTIES props{};
            props.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_OPACITY |
                            DWM_TNP_SOURCECLIENTAREAONLY;
            props.rcDestination = {dstL, dstT, dstL + static_cast<LONG>(std::lround(drawW)),
                                   dstT + static_cast<LONG>(std::lround(drawH))};
            props.fVisible = TRUE;
            props.opacity = 255;
            props.fSourceClientAreaOnly = FALSE;
            DwmUpdateThumbnailProperties(slot.thumb, &props);
        }
        m_cards.push_back(std::move(slot));
    }

    Redraw();
}

void DockPreviewWindow::Hide() {
    if (!m_visible) return;
    if (m_hwnd && GetCapture() == m_hwnd) ReleaseCapture();
    m_visible = false;
    m_pointerOver = false;
    m_hoverCard = -1;
    m_hoverClose = false;
    m_pressedCard = -1;
    m_pressedClose = false;
    UnregisterThumbnails();
    ShowWindow(m_hwnd, SW_HIDE);
    m_glass.ReleaseSurfaces();
}

void DockPreviewWindow::Redraw() {
    const float s = m_dpiScale;
    const float wPx = m_glass.CardWidthPx();
    const float hPx = m_glass.CardHeightPx();
    const float rPx = std::round(22.0f * s);
    const bool dark = m_theme.dark;

    m_glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        auto makeBrush = [&](D2D1_COLOR_F col) {
            winrt::com_ptr<ID2D1SolidColorBrush> br;
            if (FAILED(ctx->CreateSolidColorBrush(col, br.put()))) {
                br = nullptr;
            }
            return br;
        };

        // macOS Tahoe 26 液态玻璃窗口预览卡片：去除生硬厚蓝框，改用通透玻璃层次 + 极细镜面光边 + 活跃微点
        auto cardBgBr = makeBrush(dark ? D2D1::ColorF(1, 1, 1, 0.055f) : D2D1::ColorF(1, 1, 1, 0.36f));
        auto cardHoverBr = makeBrush(dark ? D2D1::ColorF(1, 1, 1, 0.13f) : D2D1::ColorF(1, 1, 1, 0.62f));
        auto cardIdleRim = makeBrush(dark ? D2D1::ColorF(1, 1, 1, 0.10f) : D2D1::ColorF(0, 0, 0, 0.08f));
        auto cardHoverRim = makeBrush(dark ? D2D1::ColorF(1, 1, 1, 0.36f) : D2D1::ColorF(1, 1, 1, 0.88f));
        auto thumbWellBr = makeBrush(dark ? D2D1::ColorF(0, 0, 0, 0.24f) : D2D1::ColorF(0, 0, 0, 0.07f));
        auto activeDotBr = makeBrush(D2D1::ColorF(0.20f, 0.78f, 0.35f, 0.95f));
        auto textBr = makeBrush(m_theme.tooltipText.ToD2D());
        auto closeRed = makeBrush(D2D1::ColorF(1.0f, 95 / 255.0f, 87 / 255.0f, 1.0f));
        auto closeMuted = makeBrush(dark ? D2D1::ColorF(1, 1, 1, 0.16f) : D2D1::ColorF(0, 0, 0, 0.12f));
        auto whiteBr = makeBrush(D2D1::ColorF(1, 1, 1, 0.96f));
        if (!cardBgBr || !cardHoverBr || !cardIdleRim || !cardHoverRim || !thumbWellBr || !activeDotBr || !textBr ||
            !closeRed || !closeMuted || !whiteBr) {
            return;
        }

        LiquidGlass::DrawGlassShell(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, dark, s);

        for (size_t i = 0; i < m_cards.size(); ++i) {
            const auto& c = m_cards[i];
            const bool hovered = (static_cast<int>(i) == m_hoverCard);
            const D2D1_ROUNDED_RECT cr = D2D1::RoundedRect(
                D2D1::RectF(c.xDip * s, c.yDip * s, (c.xDip + c.wDip) * s, (c.yDip + c.hDip) * s),
                12.0f * s, 12.0f * s);
            ctx->FillRoundedRectangle(cr, hovered ? cardHoverBr.get() : cardBgBr.get());
            ctx->DrawRoundedRectangle(cr, hovered ? cardHoverRim.get() : cardIdleRim.get(),
                                      (hovered ? 1.05f : 0.8f) * s);

            // 缩略图凹槽底衬（强化窗口边界清晰度，贴近 macOS Mission Control 质感）
            const D2D1_ROUNDED_RECT thumbWell = D2D1::RoundedRect(
                D2D1::RectF((c.xDip + 5.0f) * s, (c.yDip + kHeaderH + 1.0f) * s,
                            (c.xDip + c.wDip - 5.0f) * s, (c.yDip + c.hDip - 6.0f) * s),
                7.0f * s, 7.0f * s);
            ctx->FillRoundedRectangle(thumbWell, thumbWellBr.get());

            float titleLeftDip = c.xDip + 9.0f;
            if (c.win.foreground) {
                const float dotCx = (c.xDip + 11.5f) * s;
                const float dotCy = (c.yDip + kHeaderH * 0.5f) * s;
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dotCx, dotCy), 2.7f * s, 2.7f * s), activeDotBr.get());
                titleLeftDip = c.xDip + 18.0f;
            }

            if (m_titleFmt) {
                const std::wstring& label = c.win.title.empty() ? m_appName : c.win.title;
                ctx->DrawTextW(label.c_str(), static_cast<UINT32>(label.size()), m_titleFmt.get(),
                               D2D1::RectF(titleLeftDip * s, c.yDip * s, (c.xDip + c.wDip - 24.0f) * s,
                                           (c.yDip + kHeaderH) * s),
                               textBr.get());
            }

            // 右上角 macOS 风格圆润关闭微钮
            const bool closeHot = hovered && m_hoverClose;
            const float cx = c.closeCxDip * s;
            const float cy = c.closeCyDip * s;
            const float crPx = kCloseRadius * s;
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), crPx, crPx),
                             closeHot ? closeRed.get() : closeMuted.get());
            if (hovered) {
                const float d = 2.5f * s;
                ctx->DrawLine(D2D1::Point2F(cx - d, cy - d), D2D1::Point2F(cx + d, cy + d), whiteBr.get(),
                              1.25f * s);
                ctx->DrawLine(D2D1::Point2F(cx + d, cy - d), D2D1::Point2F(cx - d, cy + d), whiteBr.get(),
                              1.25f * s);
            }
        }
    });
}

int DockPreviewWindow::HitTestCard(float localDipX, float localDipY, bool& outHitClose) const {
    outHitClose = false;
    for (size_t i = 0; i < m_cards.size(); ++i) {
        const auto& c = m_cards[i];
        if (localDipX >= c.xDip && localDipX <= c.xDip + c.wDip && localDipY >= c.yDip &&
            localDipY <= c.yDip + c.hDip) {
            const float dx = localDipX - c.closeCxDip;
            const float dy = localDipY - c.closeCyDip;
            const float closeHitR = kCloseRadius + 5.0f;
            outHitClose = (dx * dx + dy * dy <= closeHitR * closeHitR);
            return static_cast<int>(i);
        }
    }
    return -1;
}

LRESULT CALLBACK DockPreviewWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    DockPreviewWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<DockPreviewWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<DockPreviewWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT DockPreviewWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    const float padDip = (m_dpiScale > 0.0f) ? (m_glass.ShadowPadPx() / m_dpiScale) : kShadowPad;
    switch (msg) {
        case WM_NCHITTEST: {
            // 透明阴影外扩带彻底穿透鼠标，严禁覆盖 Dock 图标顶部边缘吞掉点击！
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(hwnd, &pt);
            const int padPx = static_cast<int>(std::lround(m_glass.ShadowPadPx()));
            const int cardR = padPx + static_cast<int>(std::lround(m_glass.CardWidthPx()));
            const int cardB = padPx + static_cast<int>(std::lround(m_glass.CardHeightPx()));
            if (pt.x < padPx || pt.x > cardR || pt.y < padPx || pt.y > cardB) {
                return HTTRANSPARENT;
            }
            return HTCLIENT;
        }
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_MOUSEMOVE: {
            if (!m_pointerOver) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                m_pointerOver = true;
            }
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            bool hitClose = false;
            const int hit = HitTestCard(lx, ly, hitClose);
            if (hit != m_hoverCard || hitClose != m_hoverClose) {
                m_hoverCard = hit;
                m_hoverClose = hitClose;
                Redraw();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (GetCapture() == hwnd) return 0;
            m_pointerOver = false;
            m_hoverCard = -1;
            m_hoverClose = false;
            if (m_callbacks.onPointerLeave) m_callbacks.onPointerLeave();
            return 0;

        case WM_LBUTTONDOWN: {
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            bool hitClose = false;
            const int hit = HitTestCard(lx, ly, hitClose);
            m_pressedCard = hit;
            m_pressedClose = hitClose;
            if (hit >= 0) {
                SetCapture(hwnd);
            }
            return 0;
        }

        case WM_CAPTURECHANGED:
            m_pressedCard = -1;
            m_pressedClose = false;
            return 0;

        case WM_MBUTTONUP: {
            // UX-21：中键点击窗口预览卡片直接关闭该窗口（对齐 Windows 原生任务栏肌肉记忆）
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            bool dummyClose = false;
            const int hit = HitTestCard(lx, ly, dummyClose);
            if (hit >= 0 && static_cast<size_t>(hit) < m_cards.size()) {
                const HWND target = m_cards[hit].win.hwnd;
                Hide();
                if (m_callbacks.onCloseWindow) m_callbacks.onCloseWindow(target);
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            const int pressedCard = m_pressedCard;
            const bool pressedClose = m_pressedClose;
            m_pressedCard = -1;
            m_pressedClose = false;
            if (GetCapture() == hwnd) ReleaseCapture();

            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            bool hitClose = false;
            const int hit = HitTestCard(lx, ly, hitClose);
            if (pressedClose) {
                if (hit == pressedCard && hitClose && hit >= 0 && static_cast<size_t>(hit) < m_cards.size()) {
                    const HWND target = m_cards[hit].win.hwnd;
                    Hide();
                    if (m_callbacks.onCloseWindow) m_callbacks.onCloseWindow(target);
                }
                return 0;
            }
            if (hit >= 0 && static_cast<size_t>(hit) < m_cards.size() && (pressedCard < 0 || hit == pressedCard)) {
                const HWND target = m_cards[hit].win.hwnd;
                Hide();
                if (hitClose && pressedCard < 0) {
                    if (m_callbacks.onCloseWindow) m_callbacks.onCloseWindow(target);
                } else if (!hitClose) {
                    if (m_callbacks.onActivateWindow) m_callbacks.onActivateWindow(target);
                }
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
