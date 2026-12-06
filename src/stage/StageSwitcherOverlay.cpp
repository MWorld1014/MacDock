#include "pch.h"

#include "core/MathUtil.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"
#include "stage/StageSwitcherOverlay.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kSwitcherClass[] = L"MacDockStageSwitcher";
constexpr float kShadowPad = 18.0f;
constexpr float kCardW = 192.0f;
constexpr float kCardH = 146.0f;
constexpr float kGap = 14.0f;

}  // namespace

StageSwitcherOverlay::~StageSwitcherOverlay() {
    UnregisterThumbnails();
    if (m_hwnd) DestroyWindow(m_hwnd);
}

void StageSwitcherOverlay::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                      CommitCallback onCommit) {
    m_onCommit = std::move(onCommit);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &StageSwitcherOverlay::WndProc;
    wc.lpszClassName = kSwitcherClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kSwitcherClass, L"MacDockStageSwitcher", WS_POPUP, 0, 0, 680, 260, nullptr, nullptr, hInst, this);
    if (!m_hwnd) return;

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(m_hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
    // targetTopmost=false，确保 DwmRegisterThumbnail 实时窗口缩略图可直接叠加渲染在卡片上
    m_glass.Attach(m_hwnd, host, gfx, false);
}

void StageSwitcherOverlay::UnregisterThumbnails() {
    for (auto& c : m_cards) {
        if (c.thumb) {
            DwmUnregisterThumbnail(c.thumb);
            c.thumb = nullptr;
        }
    }
}

void StageSwitcherOverlay::Step(const std::vector<TrackedApp>& apps, bool reverse, HMONITOR monitor,
                                float dpiScale, const Theme& theme) {
    if (!m_hwnd) return;

    if (m_visible && !m_cards.empty()) {
        const int n = static_cast<int>(m_cards.size());
        m_selectedIndex = (m_selectedIndex + (reverse ? n - 1 : 1)) % n;
        Redraw();
        return;
    }

    UnregisterThumbnails();
    m_cards.clear();
    m_theme = theme;
    m_dpiScale = std::max(1.0f, dpiScale);

    std::vector<TrackedApp> list;
    const HWND curFg = GetForegroundWindow();
    int fgSrcIdx = -1;
    for (size_t i = 0; i < apps.size(); ++i) {
        const auto& a = apps[i];
        if (a.windows.empty()) continue;
        bool hasFg = false;
        for (const auto& w : a.windows) {
            if (w.foreground || (curFg && w.hwnd == curFg)) {
                hasFg = true;
                break;
            }
        }
        if (hasFg) {
            fgSrcIdx = static_cast<int>(i);
            break;
        }
    }

    // Item 6 / BUG-P2-26 修复：先在完整 apps 中定位前台应用并稳定置顶到 list[0]，
    // 即使前台应用排在第 9+ 位也不丢失，杜绝无法切出或跳过 list[0]！
    if (fgSrcIdx >= 0) {
        list.push_back(apps[static_cast<size_t>(fgSrcIdx)]);
    }
    for (size_t i = 0; i < apps.size() && list.size() < 8; ++i) {
        if (static_cast<int>(i) == fgSrcIdx) continue;
        if (apps[i].windows.empty()) continue;
        list.push_back(apps[i]);
    }
    if (list.empty()) return;

    HMONITOR mon = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    const float monWDip = static_cast<float>(mi.rcWork.right - mi.rcWork.left) / m_dpiScale;

    const int maxCols = std::clamp(static_cast<int>((monWDip - 96.0f) / (kCardW + kGap)), 2, 5);
    const int count = static_cast<int>(list.size());
    const int cols = std::min(count, maxCols);
    const int rows = (count + cols - 1) / cols;

    m_panelW = 36.0f + cols * kCardW + (cols - 1) * kGap;
    m_panelH = 88.0f + rows * kCardH + (rows - 1) * kGap;

    m_glass.ConfigureCard(m_panelW, m_panelH, kShadowPad, 20.0f, m_dpiScale, m_theme, 26.0f,
                          m_theme.dark ? 0.68f : 0.78f);
    m_headerFmt =
        m_glass.CreateTextFormat(13.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_titleFmt = m_glass.CreateTextFormat(12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, true);
    m_hintFmt = m_glass.CreateTextFormat(11.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, true);

    const float padPx = m_glass.ShadowPadPx();
    for (int i = 0; i < count; ++i) {
        const int r = i / cols;
        const int c = i % cols;
        CardSlot slot;
        slot.app = list[i];
        slot.xDip = 18.0f + c * (kCardW + kGap);
        slot.yDip = 44.0f + r * (kCardH + kGap);
        slot.wDip = kCardW;
        slot.hDip = kCardH;

        HWND src = slot.app.PrimaryHwnd();
        if (src && IsWindow(src)) {
            if (SUCCEEDED(DwmRegisterThumbnail(m_hwnd, src, &slot.thumb)) && slot.thumb) {
                SIZE srcSize{};
                DwmQueryThumbnailSourceSize(slot.thumb, &srcSize);
                const float areaX = padPx + (slot.xDip + 8.0f) * m_dpiScale;
                const float areaY = padPx + (slot.yDip + 8.0f) * m_dpiScale;
                const float areaW = (slot.wDip - 16.0f) * m_dpiScale;
                const float areaH = (slot.hDip - 36.0f) * m_dpiScale;
                float dstW = areaW;
                float dstH = areaH;
                if (srcSize.cx > 0 && srcSize.cy > 0) {
                    const float ar = static_cast<float>(srcSize.cx) / static_cast<float>(srcSize.cy);
                    if (areaW / areaH > ar) {
                        dstH = areaH;
                        dstW = areaH * ar;
                    } else {
                        dstW = areaW;
                        dstH = areaW / ar;
                    }
                }
                const float ox = areaX + (areaW - dstW) * 0.5f;
                const float oy = areaY + (areaH - dstH) * 0.5f;
                DWM_THUMBNAIL_PROPERTIES props{};
                props.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_OPACITY | DWM_TNP_VISIBLE |
                                DWM_TNP_SOURCECLIENTAREAONLY;
                props.rcDestination = {static_cast<LONG>(std::lround(ox)), static_cast<LONG>(std::lround(oy)),
                                       static_cast<LONG>(std::lround(ox + dstW)),
                                       static_cast<LONG>(std::lround(oy + dstH))};
                props.opacity = 248;
                props.fVisible = TRUE;
                props.fSourceClientAreaOnly = FALSE;
                DwmUpdateThumbnailProperties(slot.thumb, &props);
            }
        }
        m_cards.push_back(std::move(slot));
    }

    // 默认选中下一个窗口（与原生 Alt+Tab 习惯一致）
    m_selectedIndex = (m_cards.size() > 1) ? (reverse ? static_cast<int>(m_cards.size()) - 1 : 1) : 0;

    const int left = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - m_glass.WindowWidthPx()) / 2;
    const int top = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - m_glass.WindowHeightPx()) / 2;

    Redraw();
    SetWindowPos(m_hwnd, HWND_TOPMOST, left, top, m_glass.WindowWidthPx(), m_glass.WindowHeightPx(),
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    m_visible = true;
}

void StageSwitcherOverlay::Commit() {
    if (!m_visible) return;
    TrackedApp chosen;
    bool hasChosen = false;
    if (m_selectedIndex >= 0 && static_cast<size_t>(m_selectedIndex) < m_cards.size()) {
        chosen = m_cards[m_selectedIndex].app;
        hasChosen = true;
    }
    Cancel();
    if (hasChosen && m_onCommit) {
        m_onCommit(chosen);
    }
}

void StageSwitcherOverlay::Cancel() {
    if (!m_visible) return;
    m_visible = false;
    UnregisterThumbnails();
    m_cards.clear();
    ShowWindow(m_hwnd, SW_HIDE);
    m_glass.ReleaseSurfaces();
}

int StageSwitcherOverlay::HitTestCard(float lx, float ly) const {
    for (size_t i = 0; i < m_cards.size(); ++i) {
        const auto& c = m_cards[i];
        if (lx >= c.xDip && lx <= c.xDip + c.wDip && ly >= c.yDip && ly <= c.yDip + c.hDip) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void StageSwitcherOverlay::Redraw() {
    const float s = m_dpiScale;
    const float wPx = m_glass.CardWidthPx();
    const float hPx = m_glass.CardHeightPx();
    const float rPx = std::round(20.0f * s);

    m_glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        winrt::com_ptr<ID2D1SolidColorBrush> outerB, innerB, cardBg, selBg, accentB, textB, subB;
        ctx->CreateSolidColorBrush(m_theme.outerBorder.ToD2D(), outerB.put());
        ctx->CreateSolidColorBrush(m_theme.innerTop.ToD2D(), innerB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.08f) : D2D1::ColorF(0, 0, 0, 0.055f), cardBg.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.22f), selBg.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f), accentB.put());
        ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
        D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
        sc.a *= 0.62f;
        ctx->CreateSolidColorBrush(sc, subB.put());

        LiquidGlass::DrawIos26LiquidGlassFrame(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, m_theme.dark, s);

        if (m_headerFmt) {
            const wchar_t* hdr = L"台前调度 · 应用组任务切换器";
            ctx->DrawTextW(hdr, static_cast<UINT32>(wcslen(hdr)), m_headerFmt.get(),
                           D2D1::RectF(20.0f * s, 12.0f * s, (m_panelW - 20.0f) * s, 36.0f * s), textB.get());
        }

        for (size_t i = 0; i < m_cards.size(); ++i) {
            const auto& c = m_cards[i];
            const bool sel = (static_cast<int>(i) == m_selectedIndex);
            const D2D1_RECT_F rc =
                D2D1::RectF(c.xDip * s, c.yDip * s, (c.xDip + c.wDip) * s, (c.yDip + c.hDip) * s);
            LiquidGlass::DrawGlassCard(ctx, rc, 13.0f * s, sel, m_theme.dark, s);
            if (sel) {
                ctx->DrawRoundedRectangle(D2D1::RoundedRect(rc, 13.0f * s, 13.0f * s), accentB.get(),
                                          2.2f * s);
            }
            if (m_titleFmt) {
                std::wstring label = c.app.displayName;
                if (c.app.windows.size() > 1) {
                    label += L" (" + std::to_wstring(c.app.windows.size()) + L")";
                }
                ctx->DrawTextW(label.c_str(), static_cast<UINT32>(label.size()), m_titleFmt.get(),
                               D2D1::RectF((c.xDip + 8.0f) * s, (c.yDip + c.hDip - 26.0f) * s,
                                           (c.xDip + c.wDip - 8.0f) * s, (c.yDip + c.hDip - 4.0f) * s),
                               textB.get());
            }
        }

        if (m_hintFmt) {
            const wchar_t* hint =
                L"松开 Alt 切换到选中应用组  ·  Esc 取消  ·  可在偏好设置随时恢复 Windows 原生 Alt+Tab";
            ctx->DrawTextW(hint, static_cast<UINT32>(wcslen(hint)), m_hintFmt.get(),
                           D2D1::RectF(14.0f * s, (m_panelH - 30.0f) * s, (m_panelW - 14.0f) * s,
                                       (m_panelH - 8.0f) * s),
                           subB.get());
        }
    });
}

LRESULT CALLBACK StageSwitcherOverlay::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    StageSwitcherOverlay* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<StageSwitcherOverlay*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<StageSwitcherOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT StageSwitcherOverlay::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_MOUSEMOVE: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            const int hit = HitTestCard(lx, ly);
            if (hit >= 0 && hit != m_selectedIndex) {
                m_selectedIndex = hit;
                Redraw();
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            const int hit = HitTestCard(lx, ly);
            if (hit >= 0) {
                m_selectedIndex = hit;
                Commit();
            } else {
                Cancel();
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
