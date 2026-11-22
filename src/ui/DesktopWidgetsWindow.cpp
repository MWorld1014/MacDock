#include "pch.h"

#include "core/MathUtil.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"
#include "ui/ContextMenuWindow.h"
#include "ui/DesktopWidgetsWindow.h"
#include "ui/MacIcons.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kWidgetsClass[] = L"MacDockDesktopWidgetItem";
constexpr float kShadowPad = 12.0f;
constexpr UINT_PTR kTimerWidgetTick = 301;
constexpr UINT_PTR kTimerNoteCaret = 302;

void WidgetDimensions(const std::wstring& type, float& outW, float& outH) {
    if (type == L"clock") {
        outW = 246.0f;
        outH = 128.0f;
    } else if (type == L"weather") {
        outW = 246.0f;
        outH = 148.0f;
    } else if (type == L"calendar") {
        outW = 246.0f;
        outH = 224.0f;
    } else if (type == L"sysmon") {
        outW = 246.0f;
        outH = 132.0f;
    } else if (type == L"battery") {
        outW = 246.0f;
        outH = 138.0f;
    } else if (type == L"music") {
        outW = 246.0f;
        outH = 148.0f;
    } else if (type == L"pomodoro") {
        outW = 246.0f;
        outH = 142.0f;
    } else {
        // note 快捷便签
        outW = 246.0f;
        outH = 172.0f;
    }
}

void PopLastUtf16(std::wstring& s) {
    if (s.empty()) return;
    if (s.size() >= 2 && s.back() >= 0xDC00 && s.back() <= 0xDFFF) {
        const wchar_t prev = s[s.size() - 2];
        if (prev >= 0xD800 && prev <= 0xDBFF) s.pop_back();
    }
    s.pop_back();
}

int DaysInMonth(int y, int m) {
    static const int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int d = kDays[std::clamp(m - 1, 0, 11)];
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0))) d = 29;
    return d;
}

int FirstWeekdayOfMonth(int y, int m) {
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) y -= 1;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + 1) % 7;
}

void DrawProgressRing(ID2D1DeviceContext* ctx, float cx, float cy, float rad, float stroke, float ratio,
                      ID2D1Brush* trackB, ID2D1Brush* fillB) {
    ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), trackB, stroke);
    const int segs = 40;
    const int active = static_cast<int>(std::lround(segs * mathx::Clamp(ratio, 0.0f, 1.0f)));
    for (int i = 0; i < active; ++i) {
        const float a0 = -mathx::kPi * 0.5f + (2.0f * mathx::kPi * i) / segs;
        const float a1 = -mathx::kPi * 0.5f + (2.0f * mathx::kPi * (i + 1)) / segs;
        ctx->DrawLine(D2D1::Point2F(cx + std::cos(a0) * rad, cy + std::sin(a0) * rad),
                      D2D1::Point2F(cx + std::cos(a1) * rad, cy + std::sin(a1) * rad), fillB, stroke);
    }
}

void DrawWeatherVectorIcon(ID2D1DeviceContext* ctx, int kind, float cx, float cy, float s,
                           ID2D1SolidColorBrush* sunB, ID2D1SolidColorBrush* cloudB,
                           ID2D1SolidColorBrush* rainB) {
    if (kind == 0) {
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 12.0f * s, 12.0f * s), sunB);
        for (int i = 0; i < 8; ++i) {
            const float a = static_cast<float>(i) * (mathx::kPi * 0.25f);
            ctx->DrawLine(D2D1::Point2F(cx + std::cos(a) * 15.5f * s, cy + std::sin(a) * 15.5f * s),
                          D2D1::Point2F(cx + std::cos(a) * 20.0f * s, cy + std::sin(a) * 20.0f * s), sunB,
                          2.2f * s);
        }
        return;
    }
    if (kind == 1) {
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 7.0f * s, cy - 8.0f * s), 9.0f * s, 9.0f * s),
                         sunB);
    }
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - 8.0f * s, cy + 2.0f * s), 9.0f * s, 9.0f * s), cloudB);
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 2.0f * s, cy - 3.0f * s), 11.0f * s, 10.5f * s),
                     cloudB);
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 12.0f * s, cy + 3.0f * s), 8.0f * s, 8.0f * s),
                     cloudB);
    ctx->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(cx - 15.0f * s, cy + 1.0f * s, cx + 18.0f * s, cy + 11.0f * s),
                          5.0f * s, 5.0f * s),
        cloudB);

    if (kind == 2 || kind == 4) {
        for (int i = -1; i <= 1; ++i) {
            const float rx = cx + i * 8.5f * s;
            ctx->DrawLine(D2D1::Point2F(rx, cy + 14.0f * s), D2D1::Point2F(rx - 2.5f * s, cy + 20.0f * s),
                          rainB, 2.0f * s);
        }
    } else if (kind == 3) {
        for (int i = -1; i <= 1; ++i) {
            ctx->FillEllipse(
                D2D1::Ellipse(D2D1::Point2F(cx + i * 8.5f * s, cy + 17.0f * s), 2.3f * s, 2.3f * s), cloudB);
        }
    }
}

}  // namespace

DesktopWidgetsWindow::~DesktopWidgetsWindow() {
    DestroyAllInstances();
}

void DesktopWidgetsWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                      WeatherService& weather, MediaSession& media,
                                      ContextMenuWindow& contextMenu, Callbacks callbacks) {
    m_hInst = hInst;
    m_host = &host;
    m_gfx = &gfx;
    m_weather = &weather;
    m_media = &media;
    m_contextMenu = &contextMenu;
    m_callbacks = std::move(callbacks);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &DesktopWidgetsWindow::WndProc;
    wc.lpszClassName = kWidgetsClass;
    RegisterClassExW(&wc);
}

void DesktopWidgetsWindow::DestroyAllInstances() {
    for (auto& inst : m_instances) {
        if (inst && inst->hwnd) {
            KillTimer(inst->hwnd, kTimerWidgetTick);
            KillTimer(inst->hwnd, kTimerNoteCaret);
            DestroyWindow(inst->hwnd);
            inst->hwnd = nullptr;
        }
    }
    m_instances.clear();
}

size_t DesktopWidgetsWindow::ActiveWidgetCount() const {
    return m_instances.size();
}

void DesktopWidgetsWindow::BeginEditNote(WidgetInstance& w) {
    if (w.cfg.type != L"note" || !w.hwnd) return;
    w.editingNote = true;
    w.caretVisible = true;
    // 移除 WS_EX_NOACTIVATE 以便获取键盘焦点与中文拼音输入法候选框
    const LONG_PTR ex = GetWindowLongPtrW(w.hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(w.hwnd, GWL_EXSTYLE, ex & ~WS_EX_NOACTIVATE);
    SetWindowPos(w.hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(w.hwnd);
    SetFocus(w.hwnd);
    SetTimer(w.hwnd, kTimerNoteCaret, 500, nullptr);
    RedrawWidget(w);
}

void DesktopWidgetsWindow::EndEditNote(WidgetInstance& w) {
    if (!w.editingNote || !w.hwnd) return;
    w.editingNote = false;
    KillTimer(w.hwnd, kTimerNoteCaret);
    const LONG_PTR ex = GetWindowLongPtrW(w.hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(w.hwnd, GWL_EXSTYLE, ex | WS_EX_NOACTIVATE);
    SetWindowPos(w.hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    RedrawWidget(w);
}

void DesktopWidgetsWindow::CreateInstance(const WidgetConfig& cfg) {
    if (!m_hInst || !m_host || !m_gfx) return;
    auto inst = std::make_unique<WidgetInstance>();
    inst->owner = this;
    inst->cfg = cfg;
    WidgetDimensions(cfg.type, inst->widthDip, inst->heightDip);

    SYSTEMTIME now{};
    GetLocalTime(&now);
    inst->calYear = now.wYear;
    inst->calMonth = now.wMonth;

    inst->hwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kWidgetsClass,
        (L"MacDockWidget_" + cfg.id).c_str(), WS_POPUP, 40, 56, 280, 180, nullptr, nullptr, m_hInst,
        inst.get());
    if (!inst->hwnd) return;

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(inst->hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
    inst->glass.Attach(inst->hwnd, *m_host, *m_gfx, true);
    inst->glass.ConfigureCard(inst->widthDip, inst->heightDip, kShadowPad, 24.0f, m_dpiScale, m_theme, 30.0f,
                              m_theme.dark ? 0.28f : 0.40f);
    inst->bigFmt =
        inst->glass.CreateTextFormat(32.0f, DWRITE_FONT_WEIGHT_LIGHT, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    inst->titleFmt =
        inst->glass.CreateTextFormat(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    inst->bodyFmt =
        inst->glass.CreateTextFormat(11.8f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    if (inst->bodyFmt) {
        inst->bodyFmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        inst->bodyFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    }
    inst->smallFmt =
        inst->glass.CreateTextFormat(11.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    inst->centerFmt =
        inst->glass.CreateTextFormat(11.2f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false);

    RedrawWidget(*inst);

    const int padPx = static_cast<int>(inst->glass.ShadowPadPx());
    const int x = m_monLeftPx + static_cast<int>(std::lround(cfg.x * m_dpiScale)) - padPx;
    const int y = m_monTopPx + static_cast<int>(std::lround(cfg.y * m_dpiScale)) - padPx;
    SetWindowPos(inst->hwnd, HWND_BOTTOM, x, y, inst->glass.WindowWidthPx(), inst->glass.WindowHeightPx(),
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);

    UINT tickMs = 2400;
    if (cfg.type == L"clock" || cfg.type == L"pomodoro" || cfg.type == L"music") tickMs = 1000;
    SetTimer(inst->hwnd, kTimerWidgetTick, tickMs, nullptr);
    m_instances.push_back(std::move(inst));
}

void DesktopWidgetsWindow::Configure(bool enabled, const std::vector<WidgetConfig>& widgets,
                                     const std::wstring& weatherCity, const std::wstring& quickNote,
                                     HMONITOR monitor, float dpiScale, const Theme& theme) {
    m_enabled = enabled;
    m_monitor = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    m_dpiScale = std::max(1.0f, dpiScale);
    m_theme = theme;
    m_weatherCity = weatherCity;
    m_quickNote = quickNote;

    DestroyAllInstances();
    if (!m_enabled) return;

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(m_monitor, &mi);
    m_monLeftPx = mi.rcMonitor.left;
    m_monTopPx = mi.rcMonitor.top;

    m_metrics = m_sampler.SampleMetrics();
    m_battery = SystemAudio::QueryBattery();
    if (m_media) m_mediaSnap = m_media->Snapshot();

    bool hasWeather = false;
    for (const auto& wc : widgets) {
        if (!wc.enabled) continue;
        if (wc.type == L"weather") hasWeather = true;
        CreateInstance(wc);
    }
    if (hasWeather && m_weather) {
        m_weather->RequestRefresh(m_weatherCity, false);
    }
}

void DesktopWidgetsWindow::ApplyTheme(const Theme& theme) {
    m_theme = theme;
    for (auto& inst : m_instances) {
        if (!inst || !inst->hwnd) continue;
        inst->glass.ApplyTheme(theme, theme.dark ? 0.28f : 0.40f);
        RedrawWidget(*inst);
    }
}

void DesktopWidgetsWindow::SyncQuickNote(const std::wstring& quickNote) {
    m_quickNote = quickNote;
    for (auto& inst : m_instances) {
        if (inst && inst->cfg.type == L"note") RedrawWidget(*inst);
    }
}

void DesktopWidgetsWindow::RedrawWidget(WidgetInstance& w) {
    const float s = m_dpiScale;
    const float wPx = w.glass.CardWidthPx();
    const float hPx = w.glass.CardHeightPx();
    const float rPx = std::round(24.0f * s);

    SYSTEMTIME now{};
    GetLocalTime(&now);
    static const wchar_t* kDays[] = {L"周日", L"周一", L"周二", L"周三", L"周四", L"周五", L"周六"};

    w.glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        winrt::com_ptr<ID2D1SolidColorBrush> outerB, innerB, textB, subB, trackB, blueB, greenB, sunB,
            cloudB, rainB, redB, pinkB, whiteB, warmTint, pillBg;
        ctx->CreateSolidColorBrush(m_theme.outerBorder.ToD2D(), outerB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, m_theme.dark ? 0.28f : 0.56f), innerB.put());
        ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
        D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
        sc.a *= 0.65f;
        ctx->CreateSolidColorBrush(sc, subB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.12f), trackB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.95f), blueB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(48 / 255.0f, 209 / 255.0f, 88 / 255.0f, 0.95f), greenB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.80f, 0.18f, 0.96f), sunB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(0.95f, 0.97f, 1.0f, 0.92f)
                         : D2D1::ColorF(0.24f, 0.30f, 0.42f, 0.86f),
            cloudB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.32f, 0.72f, 1.0f, 0.95f), rainB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 69 / 255.0f, 58 / 255.0f, 0.95f), redB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.28f, 0.46f, 0.96f), pinkB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.82f, 0.24f, 0.14f), warmTint.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.09f), pillBg.put());

        if (w.cfg.type == L"note") {
            ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0, 0, wPx, hPx), rPx, rPx),
                                      warmTint.get());
        }

        // iOS 26 液态玻璃外壳（曲面高光 + 菲涅耳折射光边，无生硬黑线框！）
        LiquidGlass::DrawGlassShell(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, m_theme.dark, s,
                                    w.editingNote);

        if (w.cfg.type == L"clock") {
            const float cx = 58.0f * s;
            const float cy = 64.0f * s;
            const float rad = 38.0f * s;
            ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), trackB.get(), 2.0f * s);
            for (int h = 0; h < 12; ++h) {
                const float a = static_cast<float>(h) * (mathx::kPi / 6.0f) - mathx::kPi * 0.5f;
                const float r0 = (h % 3 == 0 ? 30.0f : 33.0f) * s;
                ctx->DrawLine(D2D1::Point2F(cx + std::cos(a) * r0, cy + std::sin(a) * r0),
                              D2D1::Point2F(cx + std::cos(a) * 36.0f * s, cy + std::sin(a) * 36.0f * s),
                              subB.get(), (h % 3 == 0 ? 2.0f : 1.2f) * s);
            }
            const float hrA =
                (static_cast<float>(now.wHour % 12) + now.wMinute / 60.0f) * (mathx::kPi / 6.0f) -
                mathx::kPi * 0.5f;
            const float minA =
                (static_cast<float>(now.wMinute) + now.wSecond / 60.0f) * (mathx::kPi / 30.0f) -
                mathx::kPi * 0.5f;
            const float secA = static_cast<float>(now.wSecond) * (mathx::kPi / 30.0f) - mathx::kPi * 0.5f;
            ctx->DrawLine(D2D1::Point2F(cx, cy),
                          D2D1::Point2F(cx + std::cos(hrA) * 20.0f * s, cy + std::sin(hrA) * 20.0f * s),
                          textB.get(), 2.8f * s);
            ctx->DrawLine(D2D1::Point2F(cx, cy),
                          D2D1::Point2F(cx + std::cos(minA) * 28.0f * s, cy + std::sin(minA) * 28.0f * s),
                          textB.get(), 2.0f * s);
            ctx->DrawLine(D2D1::Point2F(cx, cy),
                          D2D1::Point2F(cx + std::cos(secA) * 31.0f * s, cy + std::sin(secA) * 31.0f * s),
                          redB.get(), 1.2f * s);
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 3.0f * s, 3.0f * s), redB.get());

            wchar_t timeBuf[16]{}, dateBuf[48]{};
            swprintf_s(timeBuf, L"%02u:%02u", now.wHour, now.wMinute);
            swprintf_s(dateBuf, L"%u月%u日 %s", now.wMonth, now.wDay,
                       kDays[std::clamp<int>(now.wDayOfWeek, 0, 6)]);
            if (w.bigFmt) {
                ctx->DrawTextW(timeBuf, static_cast<UINT32>(wcslen(timeBuf)), w.bigFmt.get(),
                               D2D1::RectF(112.0f * s, 26.0f * s, (w.widthDip - 14.0f) * s, 70.0f * s),
                               textB.get());
            }
            if (w.titleFmt) {
                ctx->DrawTextW(dateBuf, static_cast<UINT32>(wcslen(dateBuf)), w.titleFmt.get(),
                               D2D1::RectF(114.0f * s, 74.0f * s, (w.widthDip - 14.0f) * s, 96.0f * s),
                               subB.get());
            }
        } else if (w.cfg.type == L"weather") {
            const WeatherSnapshot ws = m_weather ? m_weather->Snapshot() : WeatherSnapshot{};
            if (w.titleFmt) {
                const std::wstring city = ws.city.empty() ? L"本地天气" : ws.city;
                ctx->DrawTextW(city.c_str(), static_cast<UINT32>(city.size()), w.titleFmt.get(),
                               D2D1::RectF(18.0f * s, 14.0f * s, 165.0f * s, 36.0f * s), textB.get());
            }
            DrawWeatherVectorIcon(ctx, ws.iconKind, (w.widthDip - 44.0f) * s, 44.0f * s, s, sunB.get(),
                                  cloudB.get(), rainB.get());
            if (w.bigFmt) {
                const std::wstring temp = ws.tempC + L"°";
                ctx->DrawTextW(temp.c_str(), static_cast<UINT32>(temp.size()), w.bigFmt.get(),
                               D2D1::RectF(18.0f * s, 38.0f * s, 165.0f * s, 86.0f * s), textB.get());
            }
            if (w.smallFmt) {
                const std::wstring cond = ws.loading ? L"正在获取实时天气…" : ws.condition;
                ctx->DrawTextW(cond.c_str(), static_cast<UINT32>(cond.size()), w.smallFmt.get(),
                               D2D1::RectF(18.0f * s, 90.0f * s, (w.widthDip - 18.0f) * s, 110.0f * s),
                               textB.get());
                const std::wstring meta = L"高/低 " + ws.highLow + L"  ·  湿度 " + ws.humidity;
                ctx->DrawTextW(meta.c_str(), static_cast<UINT32>(meta.size()), w.smallFmt.get(),
                               D2D1::RectF(18.0f * s, 114.0f * s, (w.widthDip - 18.0f) * s, 134.0f * s),
                               subB.get());
            }
        } else if (w.cfg.type == L"calendar") {
            wchar_t ymBuf[32]{};
            swprintf_s(ymBuf, L"%d年 %d月", w.calYear, w.calMonth);
            if (w.titleFmt) {
                ctx->DrawTextW(ymBuf, static_cast<UINT32>(wcslen(ymBuf)), w.titleFmt.get(),
                               D2D1::RectF(18.0f * s, 14.0f * s, 172.0f * s, 36.0f * s), redB.get());
            }
            if (w.centerFmt) {
                ctx->DrawTextW(L"<", 1, w.centerFmt.get(),
                               D2D1::RectF(186.0f * s, 12.0f * s, 208.0f * s, 34.0f * s), textB.get());
                ctx->DrawTextW(L">", 1, w.centerFmt.get(),
                               D2D1::RectF(210.0f * s, 12.0f * s, 232.0f * s, 34.0f * s), textB.get());
            }
            static const wchar_t* kWk[] = {L"日", L"一", L"二", L"三", L"四", L"五", L"六"};
            const float colW = (w.widthDip - 28.0f) / 7.0f;
            for (int c = 0; c < 7; ++c) {
                if (w.centerFmt) {
                    ctx->DrawTextW(kWk[c], 1, w.centerFmt.get(),
                                   D2D1::RectF((14.0f + c * colW) * s, 40.0f * s,
                                               (14.0f + (c + 1) * colW) * s, 58.0f * s),
                                   subB.get());
                }
            }
            const int firstWd = FirstWeekdayOfMonth(w.calYear, w.calMonth);
            const int days = DaysInMonth(w.calYear, w.calMonth);
            for (int d = 1; d <= days; ++d) {
                const int cell = firstWd + (d - 1);
                const int r = cell / 7;
                const int c = cell % 7;
                const float x0 = (14.0f + c * colW) * s;
                const float y0 = (60.0f + r * 24.5f) * s;
                const bool isToday = (w.calYear == now.wYear && w.calMonth == now.wMonth && d == now.wDay);
                if (isToday) {
                    ctx->FillEllipse(
                        D2D1::Ellipse(D2D1::Point2F(x0 + colW * 0.5f * s, y0 + 10.5f * s), 9.5f * s,
                                      9.5f * s),
                        redB.get());
                }
                if (w.centerFmt) {
                    const std::wstring ds = std::to_wstring(d);
                    ctx->DrawTextW(ds.c_str(), static_cast<UINT32>(ds.size()), w.centerFmt.get(),
                                   D2D1::RectF(x0, y0, x0 + colW * s, y0 + 21.0f * s),
                                   isToday ? whiteB.get() : textB.get());
                }
            }
        } else if (w.cfg.type == L"sysmon") {
            if (w.titleFmt) {
                ctx->DrawTextW(L"系统资源监控", 6, w.titleFmt.get(),
                               D2D1::RectF(18.0f * s, 14.0f * s, (w.widthDip - 18.0f) * s, 34.0f * s),
                               textB.get());
            }
            auto drawBar = [&](float yDip, const std::wstring& label, float pct, ID2D1SolidColorBrush* fillB) {
                if (w.smallFmt) {
                    ctx->DrawTextW(label.c_str(), static_cast<UINT32>(label.size()), w.smallFmt.get(),
                                   D2D1::RectF(18.0f * s, yDip * s, (w.widthDip - 18.0f) * s,
                                               (yDip + 16.0f) * s),
                                   textB.get());
                }
                const float bx0 = 18.0f * s;
                const float bx1 = (w.widthDip - 18.0f) * s;
                const float by = (yDip + 19.0f) * s;
                const float bh = 7.0f * s;
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(bx0, by, bx1, by + bh), bh * 0.5f, bh * 0.5f),
                    trackB.get());
                const float fw = std::max(bh, (bx1 - bx0) * mathx::Clamp(pct / 100.0f, 0.0f, 1.0f));
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(bx0, by, bx0 + fw, by + bh), bh * 0.5f, bh * 0.5f), fillB);
            };
            wchar_t cpuLbl[40]{}, ramLbl[64]{};
            swprintf_s(cpuLbl, L"CPU 处理器   %.0f%%", m_metrics.cpuPercent);
            swprintf_s(ramLbl, L"内存   %.0f%% (%.1f/%.0fGB)", m_metrics.ramPercent, m_metrics.ramUsedGb,
                       m_metrics.ramTotalGb);
            drawBar(44.0f, cpuLbl, m_metrics.cpuPercent, blueB.get());
            drawBar(86.0f, ramLbl, m_metrics.ramPercent, greenB.get());
        } else if (w.cfg.type == L"battery") {
            // 组件 6：macOS 电池圆环与预计充满时间组件
            DrawProgressRing(ctx, 56.0f * s, 69.0f * s, 34.0f * s, 6.5f * s, m_battery.percent / 100.0f,
                             trackB.get(),
                             m_battery.charging ? greenB.get()
                                                : (m_battery.percent <= 20 ? redB.get() : greenB.get()));
            if (w.centerFmt) {
                const std::wstring pct = std::to_wstring(m_battery.percent) + L"%";
                ctx->DrawTextW(pct.c_str(), static_cast<UINT32>(pct.size()), w.centerFmt.get(),
                               D2D1::RectF(22.0f * s, 57.0f * s, 90.0f * s, 81.0f * s), textB.get());
            }
            if (w.titleFmt) {
                const wchar_t* bhdr = m_battery.acConnected ? L"电池 · 正在充电" : L"电池 · 独立供电";
                ctx->DrawTextW(bhdr, static_cast<UINT32>(wcslen(bhdr)), w.titleFmt.get(),
                               D2D1::RectF(104.0f * s, 26.0f * s, (w.widthDip - 14.0f) * s, 48.0f * s),
                               textB.get());
            }
            if (w.smallFmt) {
                const std::wstring sum = SystemAudio::FormatBatteryTimeSummary(m_battery);
                ctx->DrawTextW(sum.c_str(), static_cast<UINT32>(sum.size()), w.smallFmt.get(),
                               D2D1::RectF(104.0f * s, 54.0f * s, (w.widthDip - 12.0f) * s, 76.0f * s),
                               m_battery.charging ? greenB.get() : textB.get());
                wchar_t sub[64]{};
                if (m_battery.powerWatts > 0.1f) {
                    swprintf_s(sub, L"功率 %.1f W · %d mWh", m_battery.powerWatts, m_battery.remainingMwh);
                } else {
                    wcscpy_s(sub, L"右键可管理桌面小组件");
                }
                ctx->DrawTextW(sub, static_cast<UINT32>(wcslen(sub)), w.smallFmt.get(),
                               D2D1::RectF(104.0f * s, 82.0f * s, (w.widthDip - 12.0f) * s, 104.0f * s),
                               subB.get());
            }
        } else if (w.cfg.type == L"music") {
            // 组件 7：桌面黑胶歌词播放小组件
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(46.0f * s, 50.0f * s), 26.0f * s, 26.0f * s),
                             pinkB.get());
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(46.0f * s, 50.0f * s), 7.5f * s, 7.5f * s),
                             whiteB.get());

            const std::wstring title =
                (m_mediaSnap.hasSession && !m_mediaSnap.title.empty()) ? m_mediaSnap.title : L"桌面音乐黑胶";
            const std::wstring lyr =
                !m_mediaSnap.currentLyric.empty()
                    ? (L"♪ " + m_mediaSnap.currentLyric)
                    : (m_mediaSnap.hasSession ? m_mediaSnap.artist : L"点击封面调起网易云或播放器");
            if (w.titleFmt) {
                ctx->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), w.titleFmt.get(),
                               D2D1::RectF(82.0f * s, 22.0f * s, (w.widthDip - 14.0f) * s, 44.0f * s),
                               textB.get());
            }
            if (w.smallFmt) {
                ctx->DrawTextW(lyr.c_str(), static_cast<UINT32>(lyr.size()), w.smallFmt.get(),
                               D2D1::RectF(82.0f * s, 48.0f * s, (w.widthDip - 14.0f) * s, 74.0f * s),
                               m_mediaSnap.hasSyncedLyrics ? pinkB.get() : subB.get());
            }

            // 底部控制按钮栏
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(18.0f * s, 96.0f * s, (w.widthDip - 18.0f) * s, 132.0f * s),
                                  11.0f * s, 11.0f * s),
                pillBg.get());
            MacIcons::DrawMediaPrev(ctx, 68.0f * s, 114.0f * s, 14.5f * s, textB.get());
            if (m_mediaSnap.playing) {
                MacIcons::DrawMediaPause(ctx, 123.0f * s, 114.0f * s, 16.0f * s, pinkB.get());
            } else {
                MacIcons::DrawMediaPlay(ctx, 123.0f * s, 114.0f * s, 16.0f * s, textB.get());
            }
            MacIcons::DrawMediaNext(ctx, 178.0f * s, 114.0f * s, 14.5f * s, textB.get());
        } else if (w.cfg.type == L"pomodoro") {
            // 组件 8：macOS 专注番茄钟 25 分钟环形倒计时
            const float ratio = static_cast<float>(w.pomoRemainSec) / (25.0f * 60.0f);
            DrawProgressRing(ctx, 56.0f * s, 71.0f * s, 35.0f * s, 6.0f * s, ratio, trackB.get(),
                             w.pomoRunning ? pinkB.get() : blueB.get());
            wchar_t mmss[24]{};
            swprintf_s(mmss, L"%02d:%02d", w.pomoRemainSec / 60, w.pomoRemainSec % 60);
            if (w.centerFmt) {
                ctx->DrawTextW(mmss, static_cast<UINT32>(wcslen(mmss)), w.centerFmt.get(),
                               D2D1::RectF(18.0f * s, 59.0f * s, 94.0f * s, 83.0f * s), textB.get());
            }
            if (w.titleFmt) {
                const wchar_t* ph = w.pomoRunning ? L"专注进行中" : L"macOS 专注番茄钟";
                ctx->DrawTextW(ph, static_cast<UINT32>(wcslen(ph)), w.titleFmt.get(),
                               D2D1::RectF(104.0f * s, 26.0f * s, (w.widthDip - 14.0f) * s, 48.0f * s),
                               textB.get());
            }
            const D2D1_RECT_F startBtn = D2D1::RectF(104.0f * s, 60.0f * s, 174.0f * s, 90.0f * s);
            const D2D1_RECT_F resetBtn = D2D1::RectF(180.0f * s, 60.0f * s, 230.0f * s, 90.0f * s);
            ctx->FillRoundedRectangle(D2D1::RoundedRect(startBtn, 9.0f * s, 9.0f * s),
                                      w.pomoRunning ? pinkB.get() : blueB.get());
            ctx->FillRoundedRectangle(D2D1::RoundedRect(resetBtn, 9.0f * s, 9.0f * s), pillBg.get());
            if (w.centerFmt) {
                const wchar_t* st = w.pomoRunning ? L"暂停" : L"开始";
                ctx->DrawTextW(st, static_cast<UINT32>(wcslen(st)), w.centerFmt.get(), startBtn, whiteB.get());
                ctx->DrawTextW(L"重置", 2, w.centerFmt.get(), resetBtn, textB.get());
            }
            if (w.smallFmt) {
                ctx->DrawTextW(L"25 分钟深度专注周期", 10, w.smallFmt.get(),
                               D2D1::RectF(104.0f * s, 98.0f * s, (w.widthDip - 12.0f) * s, 118.0f * s),
                               subB.get());
            }
        } else {
            // 组件 5：修复后的桌面快捷便签（直接点击即可打字、中文输入与粘贴！）
            if (w.titleFmt) {
                const wchar_t* hdr = w.editingNote ? L"正在编辑便签" : L"桌面快捷便签";
                ctx->DrawTextW(hdr, static_cast<UINT32>(wcslen(hdr)), w.titleFmt.get(),
                               D2D1::RectF(16.0f * s, 12.0f * s, 140.0f * s, 34.0f * s), sunB.get());
            }
            if (w.editingNote) {
                // 右上角「清空」与「完成」按钮
                const D2D1_RECT_F clrBtn = D2D1::RectF(140.0f * s, 11.0f * s, 182.0f * s, 33.0f * s);
                const D2D1_RECT_F okBtn = D2D1::RectF(186.0f * s, 11.0f * s, 232.0f * s, 33.0f * s);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(clrBtn, 7.0f * s, 7.0f * s), pillBg.get());
                ctx->FillRoundedRectangle(D2D1::RoundedRect(okBtn, 7.0f * s, 7.0f * s), blueB.get());
                if (w.centerFmt) {
                    ctx->DrawTextW(L"清空", 2, w.centerFmt.get(), clrBtn, textB.get());
                    ctx->DrawTextW(L"完成", 2, w.centerFmt.get(), okBtn, whiteB.get());
                }
            } else {
                const D2D1_RECT_F edBtn = D2D1::RectF(168.0f * s, 11.0f * s, 232.0f * s, 33.0f * s);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(edBtn, 7.0f * s, 7.0f * s), pillBg.get());
                if (w.centerFmt) {
                    ctx->DrawTextW(L"点击编辑", 4, w.centerFmt.get(), edBtn, textB.get());
                }
            }

            if (w.bodyFmt) {
                std::wstring body;
                if (w.editingNote) {
                    body = m_quickNote + (w.caretVisible ? L"|" : L"");
                } else {
                    body = m_quickNote.empty() ? L"轻点此处直接输入便签文字（支持中文输入法、回车换行与 Ctrl+V 粘贴）…"
                                               : m_quickNote;
                }
                ctx->DrawTextW(body.c_str(), static_cast<UINT32>(body.size()), w.bodyFmt.get(),
                               D2D1::RectF(16.0f * s, 40.0f * s, (w.widthDip - 16.0f) * s,
                                           (w.heightDip - 12.0f) * s),
                               (m_quickNote.empty() && !w.editingNote) ? subB.get() : textB.get());
            }
        }
    });
}

LRESULT CALLBACK DesktopWidgetsWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    WidgetInstance* inst = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        inst = static_cast<WidgetInstance*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(inst));
    } else {
        inst = reinterpret_cast<WidgetInstance*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return (inst && inst->owner) ? inst->owner->HandleMessage(hwnd, *inst, msg, wParam, lParam)
                                 : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT DesktopWidgetsWindow::HandleMessage(HWND hwnd, WidgetInstance& w, UINT msg, WPARAM wParam,
                                            LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return w.editingNote ? MA_ACTIVATE : MA_NOACTIVATE;

        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE && w.editingNote) {
                EndEditNote(w);
            }
            return 0;

        case WM_WINDOWPOSCHANGING: {
            auto* wp = reinterpret_cast<WINDOWPOS*>(lParam);
            if (wp && !w.editingNote) wp->hwndInsertAfter = HWND_BOTTOM;
            return 0;
        }

        case WM_IME_STARTCOMPOSITION: {
            if (w.editingNote) {
                if (HIMC himc = ImmGetContext(hwnd)) {
                    COMPOSITIONFORM cf{};
                    cf.dwStyle = CFS_POINT;
                    cf.ptCurrentPos = {static_cast<LONG>((kShadowPad + 20.0f) * m_dpiScale),
                                       static_cast<LONG>((kShadowPad + 72.0f) * m_dpiScale)};
                    ImmSetCompositionWindow(himc, &cf);
                    ImmReleaseContext(hwnd, himc);
                }
            }
            break;
        }

        case WM_TIMER:
            if (wParam == kTimerNoteCaret && w.editingNote) {
                w.caretVisible = !w.caretVisible;
                RedrawWidget(w);
                return 0;
            }
            if (wParam == kTimerWidgetTick && m_enabled) {
                if (w.cfg.type == L"sysmon") m_metrics = m_sampler.SampleMetrics();
                if (w.cfg.type == L"battery") m_battery = SystemAudio::QueryBattery();
                if (w.cfg.type == L"music" && m_media) m_mediaSnap = m_media->Snapshot();
                if (w.cfg.type == L"weather" && m_weather) m_weather->RequestRefresh(m_weatherCity, false);
                if (w.cfg.type == L"pomodoro" && w.pomoRunning) {
                    if (w.pomoRemainSec > 0) --w.pomoRemainSec;
                    else w.pomoRunning = false;
                }
                RedrawWidget(w);
            }
            return 0;

        case WM_KEYDOWN:
            if (w.editingNote) {
                if (wParam == VK_ESCAPE) {
                    EndEditNote(w);
                    return 0;
                }
                if (wParam == VK_BACK && !m_quickNote.empty()) {
                    PopLastUtf16(m_quickNote);
                    w.caretVisible = true;
                    if (m_callbacks.onNoteChanged) m_callbacks.onNoteChanged(m_quickNote);
                    RedrawWidget(w);
                    return 0;
                }
                if (wParam == VK_RETURN && m_quickNote.size() < 500) {
                    m_quickNote.push_back(L'\n');
                    w.caretVisible = true;
                    if (m_callbacks.onNoteChanged) m_callbacks.onNoteChanged(m_quickNote);
                    RedrawWidget(w);
                    return 0;
                }
                if (wParam == 'V' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
                    if (OpenClipboard(hwnd)) {
                        if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
                            if (const auto* wtxt = static_cast<const wchar_t*>(GlobalLock(hData))) {
                                for (size_t i = 0; wtxt[i] && m_quickNote.size() < 500; ++i) {
                                    if (wtxt[i] != L'\r' && (wtxt[i] >= 32 || wtxt[i] == L'\n')) {
                                        m_quickNote.push_back(wtxt[i]);
                                    }
                                }
                                GlobalUnlock(hData);
                            }
                        }
                        CloseClipboard();
                        if (m_callbacks.onNoteChanged) m_callbacks.onNoteChanged(m_quickNote);
                        RedrawWidget(w);
                    }
                    return 0;
                }
            }
            break;

        case WM_CHAR:
            if (w.editingNote) {
                const wchar_t ch = static_cast<wchar_t>(wParam);
                if (ch >= 32 && ch != 127 && m_quickNote.size() < 500) {
                    m_quickNote.push_back(ch);
                    w.caretVisible = true;
                    if (m_callbacks.onNoteChanged) m_callbacks.onNoteChanged(m_quickNote);
                    RedrawWidget(w);
                }
                return 0;
            }
            break;

        case WM_RBUTTONUP: {
            if (m_contextMenu) {
                POINT pt{};
                GetCursorPos(&pt);
                const std::wstring wid = w.cfg.id;
                const bool isWeather = (w.cfg.type == L"weather");
                const bool isNote = (w.cfg.type == L"note");
                std::vector<ContextMenuItem> menu;
                if (isNote) menu.push_back({4, L"编辑便签内容", true, false, false, false});
                if (isWeather) menu.push_back({1, L"立即刷新实时天气", true, false, false, false});
                menu.push_back({2, L"添加与管理桌面小组件…", true, false, false, false});
                menu.push_back(ContextMenuItem::Separator());
                menu.push_back({3, L"移除此小组件", true, false, true, false});
                WidgetInstance* wPtr = &w;
                m_contextMenu->Show(pt.x, pt.y, menu, m_theme, m_dpiScale, [this, wid, wPtr](int id) {
                    if (id == 4 && wPtr) {
                        BeginEditNote(*wPtr);
                    } else if (id == 1 && m_weather) {
                        m_weather->RequestRefresh(m_weatherCity, true);
                    } else if (id == 2 && m_callbacks.onOpenWidgetManager) {
                        m_callbacks.onOpenWidgetManager();
                    } else if (id == 3 && m_callbacks.onRemoveWidget) {
                        m_callbacks.onRemoveWidget(wid);
                    }
                });
            }
            return 0;
        }

        case WM_LBUTTONDOWN: {
            const float padDip = w.glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;

            // 1. 日历翻月按钮
            if (w.cfg.type == L"calendar" && ly >= 10.0f && ly <= 36.0f) {
                if (lx >= 184.0f && lx <= 209.0f) {
                    if (--w.calMonth < 1) {
                        w.calMonth = 12;
                        --w.calYear;
                    }
                    RedrawWidget(w);
                    return 0;
                }
                if (lx >= 210.0f && lx <= 236.0f) {
                    if (++w.calMonth > 12) {
                        w.calMonth = 1;
                        ++w.calYear;
                    }
                    RedrawWidget(w);
                    return 0;
                }
            }

            // 2. 番茄钟开始/暂停与重置按钮
            if (w.cfg.type == L"pomodoro" && ly >= 56.0f && ly <= 94.0f) {
                if (lx >= 102.0f && lx <= 176.0f) {
                    w.pomoRunning = !w.pomoRunning;
                    RedrawWidget(w);
                    return 0;
                }
                if (lx >= 178.0f && lx <= 234.0f) {
                    w.pomoRunning = false;
                    w.pomoRemainSec = 25 * 60;
                    RedrawWidget(w);
                    return 0;
                }
            }

            // 3. 音乐小组件切歌/播放/封面点击
            if (w.cfg.type == L"music") {
                if (ly >= 94.0f && ly <= 136.0f && m_media) {
                    if (lx >= 42.0f && lx <= 94.0f) m_media->PrevTrack();
                    else if (lx >= 96.0f && lx <= 150.0f) {
                        m_media->TogglePlayPause();
                        m_mediaSnap.playing = !m_mediaSnap.playing;
                    } else if (lx >= 152.0f && lx <= 206.0f) m_media->NextTrack();
                    m_media->RequestRefresh();
                    RedrawWidget(w);
                    return 0;
                }
            }

            // 4. 快捷便签编辑态下「清空」与「完成」按钮
            if (w.cfg.type == L"note" && w.editingNote && ly >= 8.0f && ly <= 36.0f) {
                if (lx >= 138.0f && lx <= 183.0f) {
                    m_quickNote.clear();
                    if (m_callbacks.onNoteChanged) m_callbacks.onNoteChanged(m_quickNote);
                    RedrawWidget(w);
                    return 0;
                }
                if (lx >= 184.0f && lx <= 236.0f) {
                    EndEditNote(w);
                    return 0;
                }
            }

            w.mouseDown = true;
            w.dragging = false;
            SetCapture(w.hwnd);
            GetCursorPos(&w.pressScreenPt);
            RECT wr{};
            GetWindowRect(w.hwnd, &wr);
            w.dragOffset = {w.pressScreenPt.x - wr.left, w.pressScreenPt.y - wr.top};
            return 0;
        }

        case WM_MOUSEMOVE:
            if (w.mouseDown) {
                POINT pt{};
                GetCursorPos(&pt);
                const int dx = pt.x - w.pressScreenPt.x;
                const int dy = pt.y - w.pressScreenPt.y;
                if (!w.dragging && (dx * dx + dy * dy >= 36)) {
                    w.dragging = true;
                    if (w.editingNote) EndEditNote(w);
                }
                if (w.dragging) {
                    SetWindowPos(w.hwnd, HWND_BOTTOM, pt.x - w.dragOffset.x, pt.y - w.dragOffset.y, 0, 0,
                                 SWP_NOSIZE | SWP_NOACTIVATE);
                }
            }
            return 0;

        case WM_LBUTTONUP:
            if (w.mouseDown) {
                const bool wasDragging = w.dragging;
                w.mouseDown = false;
                w.dragging = false;
                if (GetCapture() == w.hwnd) ReleaseCapture();

                if (wasDragging) {
                    RECT wr{};
                    GetWindowRect(w.hwnd, &wr);
                    const float padPx = w.glass.ShadowPadPx();
                    const float xDip =
                        std::max(0.0f, static_cast<float>(wr.left - m_monLeftPx + padPx) / m_dpiScale);
                    const float yDip =
                        std::max(0.0f, static_cast<float>(wr.top - m_monTopPx + padPx) / m_dpiScale);
                    w.cfg.x = xDip;
                    w.cfg.y = yDip;
                    if (m_callbacks.onWidgetMoved) m_callbacks.onWidgetMoved(w.cfg.id, xDip, yDip);
                } else if (w.cfg.type == L"note") {
                    // 单击便签小组件任意区域（未拖动）：立即进入实时打字编辑态！
                    BeginEditNote(w);
                } else if (w.cfg.type == L"music" && m_callbacks.onOpenMusicPlayer) {
                    m_callbacks.onOpenMusicPlayer();
                }
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
