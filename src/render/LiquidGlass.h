#pragma once

#include <d2d1_1.h>
#include <winrt/base.h>

#include <algorithm>
#include <cmath>

// iOS 26 / macOS Tahoe 液态玻璃（Liquid Glass）共享光学渲染助手：
// • 去除生硬黑色/深灰外框线，改用对角线菲涅耳棱镜折射高光描边 + 顶部弧面光学高光 + 底部环境反光
// • 控件胶囊采用通透液态层次与悬停光晕，杜绝“线条化/线框感”
namespace LiquidGlass {

inline void DrawGlassShell(ID2D1DeviceContext* ctx, const D2D1_RECT_F& rect, float radius, bool dark,
                           float dpiScale, bool accentFocus = false) {
    if (!ctx) return;
    const float w = rect.right - rect.left;
    const float h = rect.bottom - rect.top;
    if (w <= 2.0f || h <= 2.0f) return;

    const float r = std::min(radius, std::min(w, h) * 0.49f);
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, r, r);

    // 1. 顶部曲面光学折射高光（Liquid Glass 镜面光泽，模拟厚玻璃顶部聚光）
    {
        const D2D1_GRADIENT_STOP sheenStops[3] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, dark ? 0.16f : 0.42f)},
            {0.34f, D2D1::ColorF(0.92f, 0.96f, 1.0f, dark ? 0.04f : 0.12f)},
            {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(sheenStops, 3, col.put())) && col) {
            winrt::com_ptr<ID2D1LinearGradientBrush> sheen;
            if (SUCCEEDED(ctx->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                        D2D1::Point2F(rect.left, rect.top + h * 0.62f)),
                    col.get(), sheen.put())) &&
                sheen) {
                ctx->FillRoundedRectangle(rr, sheen.get());
            }
        }
    }

    // 2. 底部柔光回弹（微弱下沿环境光，强化玻璃厚度体积感）
    {
        const D2D1_GRADIENT_STOP botStops[2] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
            {1.0f, D2D1::ColorF(0.84f, 0.92f, 1.0f, dark ? 0.055f : 0.16f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(botStops, 2, col.put())) && col) {
            winrt::com_ptr<ID2D1LinearGradientBrush> bot;
            if (SUCCEEDED(ctx->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.bottom - h * 0.28f),
                                                        D2D1::Point2F(rect.left, rect.bottom)),
                    col.get(), bot.put())) &&
                bot) {
                ctx->FillRoundedRectangle(rr, bot.get());
            }
        }
    }

    // 3. 对角线菲涅耳棱镜高光描边（左上强折射白冰高光 -> 中段通透渐变 -> 右下柔和反光，彻底无黑线！）
    const float stroke = std::max(1.0f, (accentFocus ? 1.8f : 1.15f) * dpiScale);
    const float inset = stroke * 0.55f;
    const D2D1_ROUNDED_RECT rimRR = D2D1::RoundedRect(
        D2D1::RectF(rect.left + inset, rect.top + inset, rect.right - inset, rect.bottom - inset),
        std::max(1.0f, r - inset), std::max(1.0f, r - inset));

    if (accentFocus) {
        const D2D1_GRADIENT_STOP focusStops[3] = {
            {0.0f, D2D1::ColorF(0.32f, 0.78f, 1.0f, 0.92f)},
            {0.5f, D2D1::ColorF(0.10f, 0.56f, 1.0f, 0.78f)},
            {1.0f, D2D1::ColorF(0.62f, 0.88f, 1.0f, 0.90f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(focusStops, 3, col.put())) && col) {
            winrt::com_ptr<ID2D1LinearGradientBrush> rim;
            if (SUCCEEDED(ctx->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                        D2D1::Point2F(rect.right, rect.bottom)),
                    col.get(), rim.put())) &&
                rim) {
                ctx->DrawRoundedRectangle(rimRR, rim.get(), stroke);
            }
        }
        return;
    }

    const D2D1_GRADIENT_STOP rimStops[4] = {
        {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, dark ? 0.64f : 0.94f)},
        {0.34f, D2D1::ColorF(0.88f, 0.94f, 1.0f, dark ? 0.16f : 0.36f)},
        {0.70f, D2D1::ColorF(0.86f, 0.92f, 1.0f, dark ? 0.11f : 0.30f)},
        {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, dark ? 0.38f : 0.76f)},
    };
    winrt::com_ptr<ID2D1GradientStopCollection> col;
    if (SUCCEEDED(ctx->CreateGradientStopCollection(rimStops, 4, col.put())) && col) {
        winrt::com_ptr<ID2D1LinearGradientBrush> rim;
        if (SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                    D2D1::Point2F(rect.right, rect.bottom)),
                col.get(), rim.put())) &&
            rim) {
            ctx->DrawRoundedRectangle(rimRR, rim.get(), stroke);
        }
    }

    // 4. macOS Tahoe 26 顶缘镜面高光细线（模拟厚玻璃上沿直射折光，增强层次通透度）
    if (w > r * 2.2f + 12.0f) {
        const float topY = rect.top + std::max(1.0f, 1.0f * dpiScale);
        const float x0 = rect.left + r * 0.75f;
        const float x1 = rect.right - r * 0.75f;
        const D2D1_GRADIENT_STOP topEdgeStops[3] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
            {0.5f, D2D1::ColorF(1.0f, 1.0f, 1.0f, dark ? 0.34f : 0.72f)},
            {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> tCol;
        winrt::com_ptr<ID2D1LinearGradientBrush> tBr;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(topEdgeStops, 3, tCol.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(x0, topY), D2D1::Point2F(x1, topY)),
                tCol.get(), tBr.put()))) {
            ctx->DrawLine(D2D1::Point2F(x0, topY), D2D1::Point2F(x1, topY), tBr.get(),
                          std::max(0.85f, 0.95f * dpiScale));
        }
    }
}

// 液态玻璃交互胶囊/卡片：无生硬边框线，依靠柔和通透层次 + 顶部光学高光 + 悬停辉光提供触感反馈
// rimScale：描边（折射光边）透明度缩放，默认 1.0 保持既有观感；菜单栏可传入描边对比度系数（0 = 不可见）。
inline void DrawGlassPill(ID2D1DeviceContext* ctx, const D2D1_RECT_F& rect, float radius, bool hovered,
                          bool active, D2D1_COLOR_F accent, bool dark, float dpiScale,
                          float rimScale = 1.0f) {
    if (!ctx) return;
    const float w = rect.right - rect.left;
    const float h = rect.bottom - rect.top;
    if (w <= 2.0f || h <= 2.0f) return;
    const float r = std::min(radius, std::min(w, h) * 0.5f);
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, r, r);

    if (active) {
        const D2D1_COLOR_F topCol =
            D2D1::ColorF(std::min(1.0f, accent.r * 1.18f + 0.08f),
                         std::min(1.0f, accent.g * 1.16f + 0.08f),
                         std::min(1.0f, accent.b * 1.12f + 0.06f), hovered ? 0.98f : 0.92f);
        const D2D1_COLOR_F botCol = D2D1::ColorF(accent.r * 0.88f, accent.g * 0.88f, accent.b * 0.94f,
                                                 hovered ? 0.96f : 0.88f);
        const D2D1_GRADIENT_STOP stops[2] = {{0.0f, topCol}, {1.0f, botCol}};
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        winrt::com_ptr<ID2D1LinearGradientBrush> fill;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 2, col.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                    D2D1::Point2F(rect.left, rect.bottom)),
                col.get(), fill.put()))) {
            ctx->FillRoundedRectangle(rr, fill.get());
        }
    } else {
        const float topA = dark ? (hovered ? 0.24f : 0.13f) : (hovered ? 0.72f : 0.46f);
        const float botA = dark ? (hovered ? 0.14f : 0.065f) : (hovered ? 0.50f : 0.28f);
        const D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, topA)},
            {1.0f, D2D1::ColorF(dark ? 0.85f : 0.96f, dark ? 0.90f : 0.98f, 1.0f, botA)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        winrt::com_ptr<ID2D1LinearGradientBrush> fill;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 2, col.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                    D2D1::Point2F(rect.left, rect.bottom)),
                col.get(), fill.put()))) {
            ctx->FillRoundedRectangle(rr, fill.get());
        }
    }

    // 悬停或激活时的极细折射光边（非线框，仅呈现玻璃受光反射）
    const float rimBase = active ? 0.44f : (hovered ? (dark ? 0.44f : 0.82f) : (dark ? 0.18f : 0.48f));
    const float rimAlpha = std::min(1.0f, std::max(0.0f, rimBase * rimScale));
    const D2D1_GRADIENT_STOP rStops[3] = {
        {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, rimAlpha)},
        {0.55f, D2D1::ColorF(1.0f, 1.0f, 1.0f, rimAlpha * 0.22f)},
        {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, rimAlpha * 0.52f)},
    };
    winrt::com_ptr<ID2D1GradientStopCollection> rCol;
    winrt::com_ptr<ID2D1LinearGradientBrush> rim;
    if (SUCCEEDED(ctx->CreateGradientStopCollection(rStops, 3, rCol.put())) &&
        SUCCEEDED(ctx->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                D2D1::Point2F(rect.right, rect.bottom)),
            rCol.get(), rim.put()))) {
        const float sw = std::max(0.85f, (hovered ? 1.15f : 0.85f) * dpiScale);
        const float ins = sw * 0.5f;
        ctx->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(rect.left + ins, rect.top + ins, rect.right - ins, rect.bottom - ins),
                              std::max(1.0f, r - ins), std::max(1.0f, r - ins)),
            rim.get(), sw);
    }
}

// 内部柔和分组容器（用于卡片分组，仅柔和玻璃叠层，绝无死板线条边框）
inline void DrawGlassCard(ID2D1DeviceContext* ctx, const D2D1_RECT_F& rect, float radius, bool hovered,
                          bool dark, float dpiScale) {
    DrawGlassPill(ctx, rect, radius, hovered, false, D2D1::ColorF(0, 0, 0, 0), dark, dpiScale);
}

// 液态玻璃圆球交互按钮（用于控制中心 / 音乐控台等圆形按钮）
inline void DrawGlassOrb(ID2D1DeviceContext* ctx, float cx, float cy, float radius, bool hovered, bool active,
                         D2D1_COLOR_F accent, bool dark, float dpiScale) {
    if (!ctx || radius <= 1.0f) return;
    const D2D1_ELLIPSE el = D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius);
    if (active) {
        const D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, D2D1::ColorF(std::min(1.0f, accent.r * 1.18f + 0.08f),
                                std::min(1.0f, accent.g * 1.18f + 0.08f),
                                std::min(1.0f, accent.b * 1.14f + 0.06f), 0.98f)},
            {1.0f, D2D1::ColorF(accent.r * 0.86f, accent.g * 0.86f, accent.b * 0.92f, 0.92f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        winrt::com_ptr<ID2D1LinearGradientBrush> b;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 2, col.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(cx, cy - radius),
                                                    D2D1::Point2F(cx, cy + radius)),
                col.get(), b.put()))) {
            ctx->FillEllipse(el, b.get());
        }
    } else {
        const float topA = dark ? (hovered ? 0.28f : 0.16f) : (hovered ? 0.76f : 0.50f);
        const float botA = dark ? (hovered ? 0.15f : 0.08f) : (hovered ? 0.52f : 0.30f);
        const D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, topA)},
            {1.0f, D2D1::ColorF(0.90f, 0.94f, 1.0f, botA)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        winrt::com_ptr<ID2D1LinearGradientBrush> b;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 2, col.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(cx, cy - radius),
                                                    D2D1::Point2F(cx, cy + radius)),
                col.get(), b.put()))) {
            ctx->FillEllipse(el, b.get());
        }
    }

    const float rimA = active ? 0.48f : (hovered ? (dark ? 0.48f : 0.84f) : (dark ? 0.22f : 0.56f));
    const D2D1_GRADIENT_STOP rStops[3] = {
        {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, rimA)},
        {0.55f, D2D1::ColorF(1.0f, 1.0f, 1.0f, rimA * 0.20f)},
        {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, rimA * 0.48f)},
    };
    winrt::com_ptr<ID2D1GradientStopCollection> rCol;
    winrt::com_ptr<ID2D1LinearGradientBrush> rim;
    if (SUCCEEDED(ctx->CreateGradientStopCollection(rStops, 3, rCol.put())) &&
        SUCCEEDED(ctx->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(cx - radius, cy - radius),
                                                D2D1::Point2F(cx + radius, cy + radius)),
            rCol.get(), rim.put()))) {
        ctx->DrawEllipse(el, rim.get(), std::max(0.85f, 1.0f * dpiScale));
    }
}

// Apple WWDC iOS 26 / macOS Tahoe 高阶液态玻璃（Clear Liquid Glass）框体光学渲染：
// • 中心 90% 区域保持极高通透水晶净度，绝不糊上白雾遮罩；
// • 边缘模拟弧面厚玻璃折射弯月面（Meniscus Lensing）+ 四色微棱镜色散外缘（Prismatic Fresnel）+ 双层内壁焦散环（Caustic Lip）；
// • 支持实时跟随鼠标坐标的光泽聚光反射（Interactive Specular Glint）。
inline void DrawIos26LiquidGlassFrame(ID2D1DeviceContext* ctx, const D2D1_RECT_F& rect, float radius,
                                      bool dark, float dpiScale, float cursorPxX = -1.0f,
                                      float cursorPxY = -1.0f, bool auroraPrism = false) {
    if (!ctx) return;
    const float w = rect.right - rect.left;
    const float h = rect.bottom - rect.top;
    if (w <= 8.0f || h <= 8.0f) return;

    const float r = std::min(radius, std::min(w, h) * 0.49f);
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, r, r);

    // 1. 顶部极薄弯月面高光（仅覆盖顶部 18% 弧度，中心完全通透无白雾！）
    {
        const D2D1_GRADIENT_STOP topStops[3] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, auroraPrism ? 0.22f : (dark ? 0.14f : 0.20f))},
            {0.26f, D2D1::ColorF(0.86f, 0.94f, 1.0f, auroraPrism ? 0.06f : 0.03f)},
            {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        winrt::com_ptr<ID2D1LinearGradientBrush> br;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(topStops, 3, col.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                    D2D1::Point2F(rect.left, rect.top + h * 0.28f)),
                col.get(), br.put()))) {
            ctx->FillRoundedRectangle(rr, br.get());
        }
    }

    // 2. 四周边缘厚玻璃透镜厚度渐变（模拟弧形倒角聚光，仅作用于最外 8 DIP 边缘环带）
    for (int ring = 0; ring < 3; ++ring) {
        const float ins = (1.6f + ring * 2.4f) * dpiScale;
        const float rw = (2.6f - ring * 0.6f) * dpiScale;
        const float a = (0.075f - ring * 0.021f) * (auroraPrism ? 1.35f : 1.0f);
        winrt::com_ptr<ID2D1SolidColorBrush> ringB;
        ctx->CreateSolidColorBrush(
            auroraPrism ? D2D1::ColorF(0.72f, 0.88f, 1.0f, a) : D2D1::ColorF(1.0f, 1.0f, 1.0f, a),
            ringB.put());
        if (ringB) {
            ctx->DrawRoundedRectangle(
                D2D1::RoundedRect(
                    D2D1::RectF(rect.left + ins, rect.top + ins, rect.right - ins, rect.bottom - ins),
                    std::max(2.0f, r - ins), std::max(2.0f, r - ins)),
                ringB.get(), rw);
        }
    }

    // 3. 鼠标实时光学随动光泽（模拟 iOS 26 手指/指针掠过玻璃表面的柔和镜面聚光）
    if (cursorPxX >= rect.left && cursorPxX <= rect.right && cursorPxY >= rect.top && cursorPxY <= rect.bottom) {
        const float rad = std::max(w, h) * 0.34f;
        const D2D1_GRADIENT_STOP glStops[3] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.085f)},
            {0.45f, D2D1::ColorF(0.78f, 0.92f, 1.0f, 0.030f)},
            {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> gCol;
        winrt::com_ptr<ID2D1RadialGradientBrush> radB;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(glStops, 3, gCol.put())) &&
            SUCCEEDED(ctx->CreateRadialGradientBrush(
                D2D1::RadialGradientBrushProperties(D2D1::Point2F(cursorPxX, cursorPxY), D2D1::Point2F(0, 0),
                                                    rad, rad),
                gCol.get(), radB.put()))) {
            ctx->FillRoundedRectangle(rr, radB.get());
        }
    }

    // 4. 外缘菲涅耳微棱镜色散光边（左上冰钻高光 -> 冰青折射 -> 极光淡紫 -> 右下水晶反光）
    {
        const float outerStroke = std::max(1.1f, 1.35f * dpiScale);
        const float ins = outerStroke * 0.55f;
        const D2D1_GRADIENT_STOP prismStops[5] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.92f)},
            {0.26f, auroraPrism ? D2D1::ColorF(0.45f, 0.86f, 1.0f, 0.72f)
                                : D2D1::ColorF(0.78f, 0.93f, 1.0f, 0.44f)},
            {0.54f, auroraPrism ? D2D1::ColorF(0.78f, 0.68f, 1.0f, 0.58f)
                                : D2D1::ColorF(0.92f, 0.95f, 1.0f, 0.22f)},
            {0.80f, auroraPrism ? D2D1::ColorF(0.56f, 0.92f, 0.98f, 0.62f)
                                : D2D1::ColorF(0.84f, 0.94f, 1.0f, 0.36f)},
            {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.78f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> pCol;
        winrt::com_ptr<ID2D1LinearGradientBrush> pRim;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(prismStops, 5, pCol.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                    D2D1::Point2F(rect.right, rect.bottom)),
                pCol.get(), pRim.put()))) {
            ctx->DrawRoundedRectangle(
                D2D1::RoundedRect(
                    D2D1::RectF(rect.left + ins, rect.top + ins, rect.right - ins, rect.bottom - ins),
                    std::max(2.0f, r - ins), std::max(2.0f, r - ins)),
                pRim.get(), outerStroke);
        }
    }

    // 5. 内壁焦散双层光环（距离外缘 3.6 DIP 的细微内折射边，赋予玻璃真实物理厚度感）
    {
        const float innerIns = 3.6f * dpiScale;
        const float innerStroke = std::max(0.8f, 0.9f * dpiScale);
        const D2D1_GRADIENT_STOP innerStops[3] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.34f)},
            {0.5f, D2D1::ColorF(0.85f, 0.95f, 1.0f, 0.06f)},
            {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.24f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> iCol;
        winrt::com_ptr<ID2D1LinearGradientBrush> iRim;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(innerStops, 3, iCol.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                    D2D1::Point2F(rect.right, rect.bottom)),
                iCol.get(), iRim.put()))) {
            ctx->DrawRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(rect.left + innerIns, rect.top + innerIns,
                                              rect.right - innerIns, rect.bottom - innerIns),
                                  std::max(2.0f, r - innerIns), std::max(2.0f, r - innerIns)),
                iRim.get(), innerStroke);
        }
    }
}

// 参考开源软件 Lumedesktop 纯液态玻璃（Pure Liquid Glass）光学折射壳体：
// • 中心体保持清澈水滴零白雾通透感，不叠加浑浊乳白遮罩；
// • 模拟液体表面张力弯月面（Meniscus Specular Arc）、底部冰青焦散回弹（Aqua Caustic Lip）
//   以及四角高曲率菲涅尔微色散水晶亮边，适配 Dock 底托、桌面收纳筐与液态小组件。
inline void DrawLumeLiquidGlassFrame(ID2D1RenderTarget* ctx, const D2D1_RECT_F& rect, float radius,
                                     bool dark, float dpiScale, bool vertical = false) {
    if (!ctx) return;
    const float w = rect.right - rect.left;
    const float h = rect.bottom - rect.top;
    if (w <= 6.0f || h <= 6.0f) return;

    const float r = std::min(radius, std::min(w, h) * 0.49f);
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, r, r);

    // 1. 顶部液态弯月面镜面弧（仅限外沿 22%，中心完全清透如水）
    {
        const D2D1_GRADIENT_STOP topStops[3] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, dark ? 0.24f : 0.36f)},
            {0.24f, D2D1::ColorF(0.86f, 0.96f, 1.0f, dark ? 0.045f : 0.08f)},
            {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        winrt::com_ptr<ID2D1LinearGradientBrush> br;
        const D2D1_POINT_2F pEnd =
            vertical ? D2D1::Point2F(rect.left + w * 0.28f, rect.top)
                     : D2D1::Point2F(rect.left, rect.top + h * 0.28f);
        if (SUCCEEDED(ctx->CreateGradientStopCollection(topStops, 3, col.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top), pEnd),
                col.get(), br.put()))) {
            ctx->FillRoundedRectangle(rr, br.get());
        }
    }

    // 2. 底部液态水滴焦散折光唇边（冰青色环境反光，赋予纯液态立体悬浮厚度）
    {
        const D2D1_GRADIENT_STOP botStops[2] = {
            {0.0f, D2D1::ColorF(0.68f, 0.92f, 1.0f, 0.0f)},
            {1.0f, D2D1::ColorF(0.72f, 0.94f, 1.0f, dark ? 0.13f : 0.22f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        winrt::com_ptr<ID2D1LinearGradientBrush> br;
        const D2D1_POINT_2F pStart =
            vertical ? D2D1::Point2F(rect.right - w * 0.22f, rect.top)
                     : D2D1::Point2F(rect.left, rect.bottom - h * 0.22f);
        const D2D1_POINT_2F pEnd =
            vertical ? D2D1::Point2F(rect.right, rect.top) : D2D1::Point2F(rect.left, rect.bottom);
        if (SUCCEEDED(ctx->CreateGradientStopCollection(botStops, 2, col.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(pStart, pEnd),
                                                    col.get(), br.put()))) {
            ctx->FillRoundedRectangle(rr, br.get());
        }
    }

    // 3. 弧形液态边缘透镜厚度环（仅在最外 5 DIP 模拟曲面液体折射梯度）
    for (int ring = 0; ring < 2; ++ring) {
        const float ins = (1.5f + ring * 2.1f) * dpiScale;
        if (w <= ins * 2.0f + 4.0f || h <= ins * 2.0f + 4.0f) break;
        const float rw = (2.1f - ring * 0.65f) * dpiScale;
        const float a = (0.088f - ring * 0.036f);
        winrt::com_ptr<ID2D1SolidColorBrush> ringB;
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.92f, 0.98f, 1.0f, a), ringB.put());
        if (ringB) {
            ctx->DrawRoundedRectangle(
                D2D1::RoundedRect(
                    D2D1::RectF(rect.left + ins, rect.top + ins, rect.right - ins, rect.bottom - ins),
                    std::max(1.5f, r - ins), std::max(1.5f, r - ins)),
                ringB.get(), rw);
        }
    }

    // 4. Lumedesktop 标志性菲涅尔色散水晶外圈（左上钻石高光 -> 冰青折射 -> 晶透中段 -> 右下冷白焦散反光）
    {
        const float stroke = std::max(1.15f, 1.38f * dpiScale);
        const float ins = stroke * 0.52f;
        const D2D1_GRADIENT_STOP rimStops[5] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f)},
            {0.24f, D2D1::ColorF(0.74f, 0.94f, 1.0f, 0.56f)},
            {0.52f, D2D1::ColorF(0.92f, 0.97f, 1.0f, 0.24f)},
            {0.78f, D2D1::ColorF(0.80f, 0.92f, 1.0f, 0.48f)},
            {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.88f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> rCol;
        winrt::com_ptr<ID2D1LinearGradientBrush> rBr;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(rimStops, 5, rCol.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                    D2D1::Point2F(rect.right, rect.bottom)),
                rCol.get(), rBr.put()))) {
            ctx->DrawRoundedRectangle(
                D2D1::RoundedRect(
                    D2D1::RectF(rect.left + ins, rect.top + ins, rect.right - ins, rect.bottom - ins),
                    std::max(1.5f, r - ins), std::max(1.5f, r - ins)),
                rBr.get(), stroke);
        }
    }

    // 5. 内层焦散光唇（距离外沿 3.2 DIP 的纤细液态内壁亮环）
    const float innerIns = 3.2f * dpiScale;
    if (w > innerIns * 2.0f + 8.0f && h > innerIns * 2.0f + 8.0f) {
        const D2D1_GRADIENT_STOP inStops[3] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.42f)},
            {0.5f, D2D1::ColorF(0.82f, 0.96f, 1.0f, 0.08f)},
            {1.0f, D2D1::ColorF(0.90f, 0.98f, 1.0f, 0.30f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> iCol;
        winrt::com_ptr<ID2D1LinearGradientBrush> iBr;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(inStops, 3, iCol.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                    D2D1::Point2F(rect.right, rect.bottom)),
                iCol.get(), iBr.put()))) {
            ctx->DrawRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(rect.left + innerIns, rect.top + innerIns,
                                              rect.right - innerIns, rect.bottom - innerIns),
                                  std::max(1.5f, r - innerIns), std::max(1.5f, r - innerIns)),
                iBr.get(), std::max(0.8f, 0.92f * dpiScale));
        }
    }
}

// Uiverse × macOS Sequoia 原生拨动开关（内嵌顶部高光 + 滑钮柔和投影 + 悬停微光）
inline void DrawGlassSwitch(ID2D1DeviceContext* ctx, const D2D1_RECT_F& rect, bool on, bool hovered,
                            D2D1_COLOR_F accent, bool dark, float dpiScale) {
    if (!ctx) return;
    const float w = rect.right - rect.left;
    const float h = rect.bottom - rect.top;
    if (w <= 4.0f || h <= 4.0f) return;
    const float r = h * 0.5f;
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, r, r);

    if (on) {
        const D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, D2D1::ColorF(std::min(1.0f, accent.r * 1.12f + 0.06f),
                                std::min(1.0f, accent.g * 1.12f + 0.06f),
                                std::min(1.0f, accent.b * 1.06f + 0.04f), hovered ? 1.0f : 0.95f)},
            {1.0f, D2D1::ColorF(accent.r * 0.85f, accent.g * 0.85f, accent.b * 0.94f, hovered ? 0.98f : 0.92f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        winrt::com_ptr<ID2D1LinearGradientBrush> b;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 2, col.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                    D2D1::Point2F(rect.left, rect.bottom)),
                col.get(), b.put()))) {
            ctx->FillRoundedRectangle(rr, b.get());
        }
    } else {
        winrt::com_ptr<ID2D1SolidColorBrush> offB;
        ctx->CreateSolidColorBrush(
            dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, hovered ? 0.22f : 0.14f)
                 : D2D1::ColorF(0.0f, 0.0f, 0.0f, hovered ? 0.18f : 0.11f),
            offB.put());
        if (offB) ctx->FillRoundedRectangle(rr, offB.get());
    }

    // 柔和内高光描边
    winrt::com_ptr<ID2D1SolidColorBrush> rimB;
    ctx->CreateSolidColorBrush(
        D2D1::ColorF(1.0f, 1.0f, 1.0f, on ? 0.34f : (hovered ? 0.42f : (dark ? 0.20f : 0.36f))),
        rimB.put());
    if (rimB) {
        const float sw = std::max(0.8f, 0.9f * dpiScale);
        const float ins = sw * 0.5f;
        ctx->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(rect.left + ins, rect.top + ins, rect.right - ins, rect.bottom - ins),
                              std::max(1.0f, r - ins), std::max(1.0f, r - ins)),
            rimB.get(), sw);
    }

    // 圆形纯白滑钮 + 分层柔和底阴影
    const float pad = 2.0f * dpiScale;
    const float kr = (h - pad * 2.0f) * 0.5f;
    const float kx = on ? (rect.right - pad - kr) : (rect.left + pad + kr);
    const float ky = rect.top + r;
    winrt::com_ptr<ID2D1SolidColorBrush> kShB, kFillB;
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, dark ? 0.30f : 0.18f), kShB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f), kFillB.put());
    if (kShB) ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, ky + 1.0f * dpiScale), kr + 0.4f * dpiScale, kr + 0.4f * dpiScale), kShB.get());
    if (kFillB) ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, ky), kr, kr), kFillB.get());
}

// macOS Sequoia 原生窗口三色红绿灯按钮（带立体玻璃微高光内圈 + 悬停符号 × / − / ⤢）
inline void DrawMacTrafficLights(ID2D1DeviceContext* ctx, float firstCxPx, float cyPx, float spacingPx,
                                 float radiusPx, bool hoveredGroup, int hoverIdx, float dpiScale) {
    if (!ctx || radiusPx <= 1.0f) return;
    const D2D1_COLOR_F cols[3] = {
        D2D1::ColorF(1.0f, 95 / 255.0f, 86 / 255.0f, 0.98f),
        D2D1::ColorF(1.0f, 189 / 255.0f, 46 / 255.0f, 0.98f),
        D2D1::ColorF(39 / 255.0f, 201 / 255.0f, 63 / 255.0f, 0.98f),
    };
    winrt::com_ptr<ID2D1SolidColorBrush> rimB, sheenB, symB;
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.18f), rimB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.34f), sheenB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.16f, 0.09f, 0.04f, 0.88f), symB.put());

    for (int i = 0; i < 3; ++i) {
        const float cx = firstCxPx + i * spacingPx;
        const float r = (hoverIdx == i) ? radiusPx * 1.06f : radiusPx;
        winrt::com_ptr<ID2D1SolidColorBrush> fillB;
        ctx->CreateSolidColorBrush(cols[i], fillB.put());
        if (fillB) ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cyPx), r, r), fillB.get());
        if (sheenB) {
            ctx->FillEllipse(
                D2D1::Ellipse(D2D1::Point2F(cx, cyPx - r * 0.36f), r * 0.62f, r * 0.34f), sheenB.get());
        }
        if (rimB) {
            ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cyPx), r, r), rimB.get(),
                             std::max(0.75f, 0.8f * dpiScale));
        }
        if ((hoveredGroup || hoverIdx == i) && symB) {
            const float sw = std::max(1.1f, 1.25f * dpiScale);
            if (i == 0) {
                const float d = r * 0.40f;
                ctx->DrawLine(D2D1::Point2F(cx - d, cyPx - d), D2D1::Point2F(cx + d, cyPx + d), symB.get(), sw);
                ctx->DrawLine(D2D1::Point2F(cx + d, cyPx - d), D2D1::Point2F(cx - d, cyPx + d), symB.get(), sw);
            } else if (i == 1) {
                const float d = r * 0.48f;
                ctx->DrawLine(D2D1::Point2F(cx - d, cyPx), D2D1::Point2F(cx + d, cyPx), symB.get(), sw);
            } else {
                const float d = r * 0.42f;
                ctx->DrawLine(D2D1::Point2F(cx - d, cyPx), D2D1::Point2F(cx + d, cyPx), symB.get(), sw);
                ctx->DrawLine(D2D1::Point2F(cx, cyPx - d), D2D1::Point2F(cx, cyPx + d), symB.get(), sw);
            }
        }
    }
}

// macOS Sequoia 分段控件内凹毛玻璃轨道槽（Segmented Control Track）
inline void DrawSegmentedTrack(ID2D1DeviceContext* ctx, const D2D1_RECT_F& rect, float radiusPx, bool dark,
                               float dpiScale) {
    if (!ctx) return;
    const float w = rect.right - rect.left;
    const float h = rect.bottom - rect.top;
    if (w <= 4.0f || h <= 4.0f) return;
    const float r = std::min(radiusPx, std::min(w, h) * 0.5f);
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, r, r);

    const D2D1_GRADIENT_STOP stops[2] = {
        {0.0f, dark ? D2D1::ColorF(0.02f, 0.03f, 0.06f, 0.40f) : D2D1::ColorF(0.08f, 0.12f, 0.20f, 0.085f)},
        {1.0f, dark ? D2D1::ColorF(0.10f, 0.14f, 0.22f, 0.24f) : D2D1::ColorF(0.12f, 0.16f, 0.24f, 0.045f)},
    };
    winrt::com_ptr<ID2D1GradientStopCollection> col;
    winrt::com_ptr<ID2D1LinearGradientBrush> fill;
    if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 2, col.put())) &&
        SUCCEEDED(ctx->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                D2D1::Point2F(rect.left, rect.bottom)),
            col.get(), fill.put()))) {
        ctx->FillRoundedRectangle(rr, fill.get());
    }
    winrt::com_ptr<ID2D1SolidColorBrush> rimB;
    ctx->CreateSolidColorBrush(
        dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.62f), rimB.put());
    if (rimB) {
        const float sw = std::max(0.8f, 0.9f * dpiScale);
        ctx->DrawRoundedRectangle(rr, rimB.get(), sw);
    }
}

// Uiverse × Raycast 3D 磨砂键帽快捷键徽章（ESC / ↵ 打开 / ⌘K，带底部微厚度唇边与顶面镜面高光）
inline void DrawKeycapBadge(ID2D1DeviceContext* ctx, const D2D1_RECT_F& rect, const wchar_t* label,
                            IDWriteTextFormat* fmt, bool dark, bool onAccentRow, float dpiScale) {
    if (!ctx || !label) return;
    const float w = rect.right - rect.left;
    const float h = rect.bottom - rect.top;
    if (w <= 4.0f || h <= 4.0f) return;
    const float r = std::min(6.0f * dpiScale, h * 0.36f);

    winrt::com_ptr<ID2D1SolidColorBrush> lipB, capB, rimB, txtB;
    ctx->CreateSolidColorBrush(
        onAccentRow ? D2D1::ColorF(0.0f, 0.18f, 0.48f, 0.42f)
                    : (dark ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.42f) : D2D1::ColorF(0.10f, 0.14f, 0.22f, 0.16f)),
        lipB.put());
    ctx->CreateSolidColorBrush(
        onAccentRow ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.24f)
                    : (dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.78f)),
        capB.put());
    ctx->CreateSolidColorBrush(
        onAccentRow ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.46f)
                    : (dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.26f) : D2D1::ColorF(0.15f, 0.20f, 0.30f, 0.18f)),
        rimB.put());
    ctx->CreateSolidColorBrush(
        onAccentRow ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f)
                    : (dark ? D2D1::ColorF(0.90f, 0.94f, 1.0f, 0.80f)
                            : D2D1::ColorF(0.20f, 0.24f, 0.32f, 0.82f)),
        txtB.put());

    const float lipOff = 1.4f * dpiScale;
    if (lipB) {
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(rect.left, rect.top + lipOff, rect.right, rect.bottom + lipOff * 0.5f),
                              r, r),
            lipB.get());
    }
    const D2D1_ROUNDED_RECT capRR =
        D2D1::RoundedRect(D2D1::RectF(rect.left, rect.top, rect.right, rect.bottom - lipOff * 0.4f), r, r);
    if (capB) ctx->FillRoundedRectangle(capRR, capB.get());
    if (rimB) ctx->DrawRoundedRectangle(capRR, rimB.get(), std::max(0.8f, 0.9f * dpiScale));
    if (fmt && txtB) {
        ctx->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fmt, capRR.rect, txtB.get());
    }
}

// macOS Sequoia 高饱和通透高亮行（用于右键菜单、Spotlight 选中项，上下微妙光泽渐变 + 顶部柔白边缘）
inline void DrawVibrantSelectionRow(ID2D1DeviceContext* ctx, const D2D1_RECT_F& rect, float radiusPx,
                                    bool destructive, float dpiScale) {
    if (!ctx) return;
    const float w = rect.right - rect.left;
    const float h = rect.bottom - rect.top;
    if (w <= 2.0f || h <= 2.0f) return;
    const float r = std::min(radiusPx, std::min(w, h) * 0.5f);
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, r, r);

    const D2D1_GRADIENT_STOP stops[2] = {
        {0.0f, destructive ? D2D1::ColorF(1.0f, 88 / 255.0f, 76 / 255.0f, 0.95f)
                           : D2D1::ColorF(28 / 255.0f, 148 / 255.0f, 1.0f, 0.96f)},
        {1.0f, destructive ? D2D1::ColorF(228 / 255.0f, 52 / 255.0f, 44 / 255.0f, 0.93f)
                           : D2D1::ColorF(8 / 255.0f, 116 / 255.0f, 246 / 255.0f, 0.94f)},
    };
    winrt::com_ptr<ID2D1GradientStopCollection> col;
    winrt::com_ptr<ID2D1LinearGradientBrush> fill;
    if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 2, col.put())) &&
        SUCCEEDED(ctx->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                D2D1::Point2F(rect.left, rect.bottom)),
            col.get(), fill.put()))) {
        ctx->FillRoundedRectangle(rr, fill.get());
    }
    winrt::com_ptr<ID2D1SolidColorBrush> topSheen;
    ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.30f), topSheen.put());
    if (topSheen) {
        const float sw = std::max(0.8f, 0.85f * dpiScale);
        const float ins = sw * 0.5f;
        ctx->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(rect.left + ins, rect.top + ins, rect.right - ins, rect.bottom - ins),
                              std::max(1.0f, r - ins), std::max(1.0f, r - ins)),
            topSheen.get(), sw);
    }
}

}  // namespace LiquidGlass
