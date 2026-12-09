#include "pch.h"

#include "ui/OnboardingWindow.h"

#include <algorithm>
#include <cmath>

#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <winrt/base.h>

#include "render/FontManager.h"
#include "render/GraphicsDevice.h"

namespace {

using winrt::com_ptr;

constexpr wchar_t kOnboardingClass[] = L"MacDockOnboardingWindow";

D2D1_COLOR_F MakeColor(float r, float g, float b, float a) {
    return D2D1::ColorF(r, g, b, a);
}

}  // namespace

const std::vector<OnboardingWindow::Step>& OnboardingWindow::Steps() {
    // 严格沿用 4.0.5 实证文案（见 D:\MacOS\ai\notes\MacDock-4.0.5-引导与交互实证.md）。
    static const std::vector<Step> kSteps = {
        {L"核心指引：「偏好设置」快捷入口",
         L"从左上角 Finder 菜单或程序坞右键直达偏好设置",
         L"点击屏幕左上角 Finder 图标选择「偏好设置」（菜单已精简为 7 项高频操作），或在底部程序坞任意处右击选择「偏好设置」，"
         L"也可直接点击下方「立即打开偏好设置」。"},
        {L"顶部栏个性化与开合体验升级",
         L"新增顶部栏字色 / 模糊度调节与秒开秒关状态机",
         L"开放顶部 Finder 栏字体颜色（自适应 / 深色 / 亮白 / 自定义）、模糊半径与描边对比度；程序坞与 Finder 应用点击打开、"
         L"再点立即收起，托盘面板失焦自动关闭。"},
        {L"台前调度窗口编组与性能优化",
         L"多窗口点击桌面自动编组，兼容 MathType 零卡顿",
         L"多窗口同时打开时点击桌面空白即可成组收纳并一键组合恢复；深度兼容 Word 双击 MathType 公式编辑与 Ctrl+P 打印，"
         L"双屏程序坞自动隐藏全面修复。"},
        {L"小组件三尺寸、跨屏持久化与高 DPI",
         L"小 / 中 / 大三档重排，负坐标副屏与混合缩放锐利清晰",
         L"桌面小组件支持小、中、大三档尺寸切换与跨屏坐标记忆，智能对比壁纸亮度切换深浅字色，锁定桌面底层抗 Win+D，"
         L"125% / 150% / 200% 多屏高分渲染零发虚。"},
        {L"一键恢复默认设置",
         L"一键恢复默认设置与核心功能上手引导",
         L"一键恢复默认设置将重置外观主题、程序坞与顶部栏布局、小组件尺寸与快捷键为初始默认值。可在偏好设置首页点击"
         L"「一键恢复默认设置」，或重播交互式新手引导。收纳筐内已存放的用户文件将保留，不会丢失。"},
    };
    return kSteps;
}

OnboardingWindow::~OnboardingWindow() {
    ReleaseDib();
    if (m_hwnd && ::IsWindow(m_hwnd)) {
        ::DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
}

void OnboardingWindow::Initialize(HINSTANCE hInst, GraphicsDevice& gfx) {
    m_hInst = hInst;
    m_gfx = &gfx;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &OnboardingWindow::WndProc;
    wc.lpszClassName = kOnboardingClass;
    ::RegisterClassExW(&wc);  // 已注册时返回 0，可安全忽略
}

void OnboardingWindow::EnsureHwnd() {
    if (m_hwnd && ::IsWindow(m_hwnd)) return;
    m_hwnd = ::CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kOnboardingClass, L"欢迎使用 MacDock", WS_POPUP,
        0, 0, 10, 10, nullptr, nullptr, m_hInst, this);
}

void OnboardingWindow::Show(HMONITOR monitor, const Theme& theme, float dpiScale, Callbacks callbacks) {
    if (!m_hInst || !m_gfx) return;
    m_monitor = monitor;
    m_theme = theme;
    m_dpiScale = (dpiScale > 0.1f) ? dpiScale : 1.0f;
    m_callbacks = std::move(callbacks);
    m_step = 0;
    m_hoverBtn = -1;
    m_finishedNotified = false;
    EnsureHwnd();
    if (!m_hwnd) return;
    m_visible = true;
    RelayoutAndRender();
    ::ShowWindow(m_hwnd, SW_SHOWNOACTIVATE);
    ::SetWindowPos(m_hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    CommitLayered();
}

void OnboardingWindow::Hide() {
    if (m_hwnd && ::IsWindow(m_hwnd)) ::ShowWindow(m_hwnd, SW_HIDE);
    ReleaseDib();
    m_visible = false;
    m_hoverBtn = -1;
}

void OnboardingWindow::Finish() {
    if (!m_finishedNotified) {
        m_finishedNotified = true;
        if (m_callbacks.onFinished) m_callbacks.onFinished();
    }
    Hide();
}

void OnboardingWindow::ReleaseDib() {
    if (m_memDc) {
        if (m_oldBmp) {
            ::SelectObject(m_memDc, m_oldBmp);
            m_oldBmp = nullptr;
        }
        ::DeleteDC(m_memDc);
        m_memDc = nullptr;
    }
    if (m_dib) {
        ::DeleteObject(m_dib);
        m_dib = nullptr;
    }
    m_bmpW = 0;
    m_bmpH = 0;
}

int OnboardingWindow::HitTestButton(int px, int py) const {
    auto inside = [&](const RECT& r) {
        return r.right > r.left && r.bottom > r.top && px >= r.left && px < r.right && py >= r.top && py < r.bottom;
    };
    if (inside(m_skipRect)) return 0;
    if (inside(m_prevRect)) return 1;
    if (inside(m_nextRect)) return 2;
    if (inside(m_openRect)) return 3;
    return -1;
}

void OnboardingWindow::RelayoutAndRender() {
    if (!m_hwnd) return;
    if (!RenderIntoBitmap()) return;

    // 居中对齐到目标显示器工作区（按物理像素），副屏/负坐标同样适用。
    HMONITOR mon = m_monitor ? m_monitor : ::MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!::GetMonitorInfoW(mon, &mi)) {
        mi.rcWork = RECT{0, 0, 1920, 1080};
    }
    const int workW = mi.rcWork.right - mi.rcWork.left;
    const int workH = mi.rcWork.bottom - mi.rcWork.top;
    int x = mi.rcWork.left + (workW - m_bmpW) / 2;
    int y = mi.rcWork.top + (workH - m_bmpH) / 2;
    x = std::max<int>(mi.rcWork.left + 8, x);
    y = std::max<int>(mi.rcWork.top + 8, y);
    m_winPos = POINT{x, y};
}

bool OnboardingWindow::RenderIntoBitmap() {
    if (!m_gfx) return false;
    IDWriteFactory* dw = m_gfx->DWriteFactory();
    ID2D1Factory1* d2dFac = m_gfx->D2DFactory();
    if (!dw || !d2dFac) return false;

    const float s = m_dpiScale;
    const float cardW = 820.0f * s;
    const float cardH = 580.0f * s;
    const float pad = 22.0f * s;  // 柔和外投影留白
    const int totalW = static_cast<int>(std::ceil(cardW + pad * 2.0f));
    const int totalH = static_cast<int>(std::ceil(cardH + pad * 2.0f));
    if (totalW <= 0 || totalH <= 0) return false;

    com_ptr<IWICImagingFactory> wic;
    if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put()))) ||
        !wic) {
        return false;
    }
    com_ptr<IWICBitmap> wicBmp;
    if (FAILED(wic->CreateBitmap(static_cast<UINT>(totalW), static_cast<UINT>(totalH), GUID_WICPixelFormat32bppPBGRA,
                                 WICBitmapCacheOnLoad, wicBmp.put())) ||
        !wicBmp) {
        return false;
    }
    const D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    com_ptr<ID2D1RenderTarget> rt;
    if (FAILED(d2dFac->CreateWicBitmapRenderTarget(wicBmp.get(), rtProps, rt.put())) || !rt) return false;

    const bool dark = m_theme.dark;
    const D2D1_COLOR_F textPrimary = dark ? MakeColor(0.96f, 0.96f, 0.98f, 1.0f) : MakeColor(0.11f, 0.12f, 0.15f, 1.0f);
    const D2D1_COLOR_F textSecondary = dark ? MakeColor(0.66f, 0.69f, 0.75f, 1.0f) : MakeColor(0.36f, 0.38f, 0.44f, 1.0f);
    const D2D1_COLOR_F accent = MakeColor(0.10f, 0.54f, 1.0f, 1.0f);

    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0, 0, 0.0f));

    const D2D1_RECT_F card = D2D1::RectF(pad, pad, pad + cardW, pad + cardH);
    const float cardRadius = 14.0f * s;

    // 柔和外投影
    for (int i = 0; i < 4; ++i) {
        const float e = (3.0f + i * 4.0f) * s;
        com_ptr<ID2D1SolidColorBrush> sh;
        rt->CreateSolidColorBrush(MakeColor(0.02f, 0.03f, 0.06f, 0.10f - i * 0.022f), sh.put());
        if (sh) {
            rt->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(card.left - e * 0.4f, card.top + e * 0.6f, card.right + e * 0.4f,
                                               card.bottom + e),
                                   cardRadius + e * 0.4f, cardRadius + e * 0.4f),
                sh.get());
        }
    }

    // 卡片渐变底色
    {
        D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, dark ? MakeColor(0.12f, 0.13f, 0.16f, 0.985f) : MakeColor(0.975f, 0.98f, 0.992f, 0.99f)},
            {1.0f, dark ? MakeColor(0.085f, 0.095f, 0.125f, 0.985f) : MakeColor(0.93f, 0.945f, 0.975f, 0.99f)}};
        com_ptr<ID2D1GradientStopCollection> col;
        com_ptr<ID2D1LinearGradientBrush> br;
        if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, col.put())) &&
            SUCCEEDED(rt->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(card.left, card.top),
                                                    D2D1::Point2F(card.left, card.bottom)),
                col.get(), br.put()))) {
            rt->FillRoundedRectangle(D2D1::RoundedRect(card, cardRadius, cardRadius), br.get());
        }
        com_ptr<ID2D1SolidColorBrush> rim;
        rt->CreateSolidColorBrush(dark ? MakeColor(1, 1, 1, 0.10f) : MakeColor(0, 0, 0, 0.08f), rim.put());
        if (rim) rt->DrawRoundedRectangle(D2D1::RoundedRect(card, cardRadius, cardRadius), rim.get(), std::max(1.0f, 1.0f * s));
    }

    auto drawText = [&](const std::wstring& t, const D2D1_RECT_F& rc, float sizePx, DWRITE_FONT_WEIGHT weight,
                        const D2D1_COLOR_F& color, DWRITE_TEXT_ALIGNMENT ha, DWRITE_PARAGRAPH_ALIGNMENT va,
                        bool wrap) {
        if (t.empty()) return;
        auto fmt = FontManager::CreateTextFormat(dw, sizePx, weight);
        if (!fmt) return;
        fmt->SetTextAlignment(ha);
        fmt->SetParagraphAlignment(va);
        fmt->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
        com_ptr<ID2D1SolidColorBrush> b;
        rt->CreateSolidColorBrush(color, b.put());
        if (b) rt->DrawText(t.c_str(), static_cast<UINT32>(t.size()), fmt.get(), rc, b.get());
    };

    // ---- 标题栏：红黄绿按钮 + 居中标题 + 右上角「跳过」----
    {
        const float cy = card.top + 22.0f * s;
        const float r = 6.0f * s;
        const D2D1_COLOR_F lights[3] = {MakeColor(1.0f, 0.37f, 0.34f, 1.0f), MakeColor(1.0f, 0.74f, 0.18f, 1.0f),
                                        MakeColor(0.27f, 0.80f, 0.34f, 1.0f)};
        for (int i = 0; i < 3; ++i) {
            com_ptr<ID2D1SolidColorBrush> lb;
            rt->CreateSolidColorBrush(lights[i], lb.put());
            if (lb) {
                const float cx = card.left + 22.0f * s + i * 17.0f * s;
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), lb.get());
            }
        }
        drawText(L"欢迎使用 MacDock", D2D1::RectF(card.left + 120.0f * s, card.top, card.right - 120.0f * s, card.top + 44.0f * s),
                 12.5f * s, DWRITE_FONT_WEIGHT_SEMI_BOLD, textPrimary, DWRITE_TEXT_ALIGNMENT_CENTER,
                 DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);

        m_skipRect = RECT{static_cast<LONG>(card.right - 100.0f * s), static_cast<LONG>(card.top),
                          static_cast<LONG>(card.right - 16.0f * s), static_cast<LONG>(card.top + 44.0f * s)};
        const bool skipHover = (m_hoverBtn == 0);
        drawText(L"跳过 Skip",
                 D2D1::RectF(static_cast<float>(m_skipRect.left), card.top, static_cast<float>(m_skipRect.right),
                             card.top + 44.0f * s),
                 12.0f * s, DWRITE_FONT_WEIGHT_NORMAL, skipHover ? accent : textSecondary, DWRITE_TEXT_ALIGNMENT_TRAILING,
                 DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
    }

    // ---- 顶部大幅示意图（渐变占位，替代 4.0.5 插画）----
    const D2D1_RECT_F illo = D2D1::RectF(card.left + 20.0f * s, card.top + 46.0f * s, card.right - 20.0f * s,
                                         card.top + 46.0f * s + 300.0f * s);
    {
        D2D1_GRADIENT_STOP stops[2] = {{0.0f, MakeColor(0.14f, 0.45f, 0.98f, 0.92f)},
                                       {1.0f, MakeColor(0.42f, 0.30f, 0.92f, 0.92f)}};
        com_ptr<ID2D1GradientStopCollection> col;
        com_ptr<ID2D1LinearGradientBrush> br;
        if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, col.put())) &&
            SUCCEEDED(rt->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(illo.left, illo.top),
                                                    D2D1::Point2F(illo.right, illo.bottom)),
                col.get(), br.put()))) {
            rt->FillRoundedRectangle(D2D1::RoundedRect(illo, 12.0f * s, 12.0f * s), br.get());
        }
        // 角标大号步骤数字（低透明度水印感）
        {
            const std::wstring num = std::to_wstring(m_step + 1);
            auto fmt = FontManager::CreateTextFormat(dw, 150.0f * s, DWRITE_FONT_WEIGHT_BOLD);
            if (fmt) {
                fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
                fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_FAR);
                com_ptr<ID2D1SolidColorBrush> nb;
                rt->CreateSolidColorBrush(MakeColor(1, 1, 1, 0.16f), nb.put());
                if (nb) {
                    rt->DrawText(num.c_str(), static_cast<UINT32>(num.size()), fmt.get(),
                                 D2D1::RectF(illo.left, illo.top, illo.right - 24.0f * s, illo.bottom - 12.0f * s),
                                 nb.get());
                }
            }
        }
    }

    // ---- 文案块：步骤指示 + 标题 + 正文 ----
    const float contentX = illo.left;
    const float contentR = illo.right;
    const std::wstring indicator = L"步骤 " + std::to_wstring(m_step + 1) + L" / " + std::to_wstring(Steps().size()) +
                                   L" · " + Steps()[static_cast<size_t>(m_step)].subtitle;
    float ty = illo.bottom + 16.0f * s;
    drawText(indicator, D2D1::RectF(contentX, ty, contentR, ty + 24.0f * s), 12.5f * s, DWRITE_FONT_WEIGHT_SEMI_BOLD,
             accent, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
    ty += 26.0f * s;
    drawText(Steps()[static_cast<size_t>(m_step)].heading, D2D1::RectF(contentX, ty, contentR, ty + 28.0f * s),
             16.5f * s, DWRITE_FONT_WEIGHT_BOLD, textPrimary, DWRITE_TEXT_ALIGNMENT_LEADING,
             DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
    ty += 34.0f * s;
    drawText(Steps()[static_cast<size_t>(m_step)].body,
             D2D1::RectF(contentX, ty, contentR, card.bottom - 62.0f * s), 12.5f * s, DWRITE_FONT_WEIGHT_NORMAL,
             textSecondary, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);

    // ---- 底部：进度点 + 按钮组 ----
    const bool last = (m_step == static_cast<int>(Steps().size()) - 1);
    const auto drawButton = [&](const RECT& rr, const D2D1_COLOR_F& fill, const D2D1_COLOR_F& border,
                                const D2D1_COLOR_F& textColor, const std::wstring& label, float textSize) {
        const D2D1_RECT_F rc = D2D1::RectF(static_cast<float>(rr.left), static_cast<float>(rr.top),
                                           static_cast<float>(rr.right), static_cast<float>(rr.bottom));
        const float rad = (rc.bottom - rc.top) * 0.5f;
        com_ptr<ID2D1SolidColorBrush> fb;
        rt->CreateSolidColorBrush(fill, fb.put());
        if (fb) rt->FillRoundedRectangle(D2D1::RoundedRect(rc, rad, rad), fb.get());
        com_ptr<ID2D1SolidColorBrush> bb;
        rt->CreateSolidColorBrush(border, bb.put());
        if (bb) rt->DrawRoundedRectangle(D2D1::RoundedRect(rc, rad, rad), bb.get(), std::max(1.0f, 1.0f * s));
        drawText(label, rc, textSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, textColor, DWRITE_TEXT_ALIGNMENT_CENTER,
                 DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
    };

    // 进度点
    {
        const float dotR = 3.5f * s;
        const float dcy = card.bottom - 30.0f * s;
        float dx = card.left + 24.0f * s;
        for (int i = 0; i < static_cast<int>(Steps().size()); ++i) {
            com_ptr<ID2D1SolidColorBrush> db;
            const bool cur = (i == m_step);
            rt->CreateSolidColorBrush(cur ? accent : (dark ? MakeColor(1, 1, 1, 0.28f) : MakeColor(0, 0, 0, 0.20f)),
                                      db.put());
            if (db) rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dx, dcy), dotR, dotR), db.get());
            dx += 15.0f * s;
        }
    }

    const float btnH = 32.0f * s;
    const float btnY = card.bottom - 48.0f * s;
    const float gap = 10.0f * s;
    const D2D1_COLOR_F secondaryFill = dark ? MakeColor(1, 1, 1, 0.10f) : MakeColor(0, 0, 0, 0.06f);
    const D2D1_COLOR_F secondaryBorder = dark ? MakeColor(1, 1, 1, 0.14f) : MakeColor(0, 0, 0, 0.10f);
    const D2D1_COLOR_F white = MakeColor(1, 1, 1, 1);

    const float nextW = 96.0f * s;
    const float prevW = 78.0f * s;
    const float openW = 138.0f * s;
    const float nextRight = card.right - 18.0f * s;
    const float nextLeft = nextRight - nextW;
    m_nextRect = RECT{static_cast<LONG>(nextLeft), static_cast<LONG>(btnY), static_cast<LONG>(nextRight),
                      static_cast<LONG>(btnY + btnH)};

    float leftCursor = nextLeft;
    if (m_step > 0) {
        const float prevRight = nextLeft - gap;
        const float prevLeft = prevRight - prevW;
        m_prevRect = RECT{static_cast<LONG>(prevLeft), static_cast<LONG>(btnY), static_cast<LONG>(prevRight),
                          static_cast<LONG>(btnY + btnH)};
        leftCursor = prevLeft;
    } else {
        m_prevRect = RECT{0, 0, 0, 0};
    }
    const float openRight = leftCursor - gap;
    const float openLeft = openRight - openW;
    m_openRect = RECT{static_cast<LONG>(openLeft), static_cast<LONG>(btnY), static_cast<LONG>(openRight),
                      static_cast<LONG>(btnY + btnH)};

    // 次要按钮（打开偏好设置 / 上一步）
    const bool openHover = (m_hoverBtn == 3);
    const D2D1_COLOR_F openFill = openHover ? (dark ? MakeColor(1, 1, 1, 0.16f) : MakeColor(0, 0, 0, 0.10f)) : secondaryFill;
    drawButton(m_openRect, openFill, secondaryBorder, textPrimary, (m_step == 0) ? L"立即打开偏好设置" : L"打开偏好设置",
               12.0f * s);
    if (m_step > 0) {
        const bool prevHover = (m_hoverBtn == 1);
        const D2D1_COLOR_F prevFill = prevHover ? (dark ? MakeColor(1, 1, 1, 0.16f) : MakeColor(0, 0, 0, 0.10f)) : secondaryFill;
        drawButton(m_prevRect, prevFill, secondaryBorder, textPrimary, L"上一步", 12.0f * s);
    }
    // 主按钮（继续 / 开始使用）
    const bool nextHover = (m_hoverBtn == 2);
    const D2D1_COLOR_F nextFill = nextHover ? MakeColor(0.24f, 0.62f, 1.0f, 1.0f) : accent;
    drawButton(m_nextRect, nextFill, MakeColor(0, 0, 0, 0.0f), white, last ? L"开始使用" : L"继续", 12.5f * s);

    if (FAILED(rt->EndDraw())) return false;

    // 复制到 DIB + 保留句柄，供 UpdateLayeredWindow 呈现
    ReleaseDib();
    HDC screenDc = ::GetDC(nullptr);
    if (!screenDc) return false;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = totalW;
    bmi.bmiHeader.biHeight = -totalH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    m_dib = ::CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!m_dib || !bits) {
        ::ReleaseDC(nullptr, screenDc);
        ReleaseDib();
        return false;
    }
    if (FAILED(wicBmp->CopyPixels(nullptr, static_cast<UINT>(totalW * 4), static_cast<UINT>(totalW * totalH * 4),
                                  reinterpret_cast<BYTE*>(bits)))) {
        ::ReleaseDC(nullptr, screenDc);
        ReleaseDib();
        return false;
    }
    m_memDc = ::CreateCompatibleDC(screenDc);
    m_oldBmp = ::SelectObject(m_memDc, m_dib);
    ::ReleaseDC(nullptr, screenDc);
    m_bmpW = totalW;
    m_bmpH = totalH;
    return true;
}

void OnboardingWindow::CommitLayered() {
    if (!m_hwnd || !m_memDc || m_bmpW <= 0 || m_bmpH <= 0) return;
    HDC screenDc = ::GetDC(nullptr);
    if (!screenDc) return;
    SIZE sz{m_bmpW, m_bmpH};
    POINT srcPt{0, 0};
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    ::UpdateLayeredWindow(m_hwnd, screenDc, &m_winPos, &sz, m_memDc, &srcPt, 0, &bf, ULW_ALPHA);
    ::ReleaseDC(nullptr, screenDc);
}

LRESULT CALLBACK OnboardingWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    OnboardingWindow* self = reinterpret_cast<OnboardingWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<OnboardingWindow*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self) self->m_hwnd = hwnd;
    }
    if (self) return self->HandleMessage(hwnd, msg, wParam, lParam);
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT OnboardingWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEMOVE: {
            const int x = GET_X_LPARAM(lParam);
            const int y = GET_Y_LPARAM(lParam);
            const int hit = HitTestButton(x, y);
            if (hit != m_hoverBtn) {
                m_hoverBtn = hit;
                if (RenderIntoBitmap()) CommitLayered();
            }
            // 悬停区域用小手/箭头反馈
            ::SetCursor(::LoadCursorW(nullptr, (hit >= 0) ? IDC_HAND : IDC_ARROW));
            return 0;
        }
        case WM_LBUTTONUP: {
            const int x = GET_X_LPARAM(lParam);
            const int y = GET_Y_LPARAM(lParam);
            const int hit = HitTestButton(x, y);
            if (hit == 0) {
                Finish();
            } else if (hit == 1) {
                if (m_step > 0) {
                    --m_step;
                    m_hoverBtn = -1;
                    if (RenderIntoBitmap()) CommitLayered();
                }
            } else if (hit == 2) {
                if (m_step >= static_cast<int>(Steps().size()) - 1) {
                    Finish();
                } else {
                    ++m_step;
                    m_hoverBtn = -1;
                    if (RenderIntoBitmap()) CommitLayered();
                }
            } else if (hit == 3) {
                if (m_callbacks.onOpenSettings) m_callbacks.onOpenSettings();
            }
            return 0;
        }
        case WM_KEYDOWN: {
            if (wParam == VK_ESCAPE) {
                Finish();
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            Finish();
            return 0;
        case WM_DESTROY:
            ReleaseDib();
            m_hwnd = nullptr;
            m_visible = false;
            return 0;
        default:
            break;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}
