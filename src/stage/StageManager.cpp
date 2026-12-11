#include "pch.h"

#include "core/Log.h"
#include "core/MathUtil.h"
#include "render/CompositionHost.h"
#include "render/FontManager.h"
#include "render/GraphicsDevice.h"
#include "shell/AppResolver.h"
#include "shell/Launcher.h"
#include "shell/WorkAreaLogic.h"
#include "stage/StageManager.h"
#include "ui/MacAppIcons.h"

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif
#ifndef DWMWA_TRANSITIONS_FORCEDISABLED
#define DWMWA_TRANSITIONS_FORCEDISABLED 3
#endif

namespace {

constexpr wchar_t kStageStripClass[] = L"MacDockStageManagerStrip";
constexpr wchar_t kStageTriggerClass[] = L"MacDockStageManagerTrigger";
constexpr wchar_t kStageFlyClass[] = L"MacDockStageManagerFlyOverlay";
constexpr UINT_PTR kTimerRestoreDwmTransitions = 9101;

std::mutex g_stageMutex;
std::vector<HWND> g_stageHiddenHwnds;
std::vector<HWND> g_stageDwmSuppressedHwnds;

void SyncGlobalHiddenSet(const std::unordered_set<HWND>& hwnds) {
    std::lock_guard<std::mutex> lock(g_stageMutex);
    g_stageHiddenHwnds.assign(hwnds.begin(), hwnds.end());
}

void SyncGlobalDwmSuppressedSet(const std::vector<HWND>& hwnds) {
    std::lock_guard<std::mutex> lock(g_stageMutex);
    g_stageDwmSuppressedHwnds = hwnds;
}

// 左侧卡片组首卡的纵向位置（与 RebuildCards 的整屏居中算法保持一致，供“最小化飞向左侧条”动画复用）
float StageFirstCardTopYDip(bool menuBarVisible, int cardCount, float dpiScale, const MONITORINFO& mi) {
    constexpr float kCardH = 104.0f;
    constexpr float kCardGap = 20.0f;
    constexpr float kTopPad = 12.0f;
    const float topOffsetDip = menuBarVisible ? 36.0f : 14.0f;
    const float safeDpi = std::max(0.01f, dpiScale);
    const float monHDip = static_cast<float>(mi.rcMonitor.bottom - mi.rcMonitor.top) / safeDpi;
    const float availHDip = std::max(260.0f, monHDip - topOffsetDip - 82.0f);
    const int n = std::max(0, cardCount);
    const float cardsSpanDip = n > 0 ? (n * kCardH + (n - 1) * kCardGap) : 0.0f;
    float startTopDip = std::max(kTopPad, monHDip * 0.5f - topOffsetDip - cardsSpanDip * 0.5f);
    return std::min(startTopDip, std::max(kTopPad, availHDip - cardsSpanDip));
}

IconBitmap CaptureWindowThumb(HWND hwnd, bool allowPrintWindow, int maxWidth = 640) {
    if (!hwnd || !IsWindow(hwnd) || IsIconic(hwnd) || !IsWindowVisible(hwnd) || IsHungAppWindow(hwnd)) {
        return {};
    }
    RECT wr{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
        if (!GetWindowRect(hwnd, &wr)) return {};
    }
    const int srcW = wr.right - wr.left;
    const int srcH = wr.bottom - wr.top;
    if (srcW < 60 || srcH < 45) return {};

    const float scale = std::min(1.0f, static_cast<float>(maxWidth) / static_cast<float>(srcW));
    const int dstW = std::max(48, static_cast<int>(std::lround(srcW * scale)));
    const int dstH = std::max(36, static_cast<int>(std::lround(srcH * scale)));

    HDC scr = GetDC(nullptr);
    if (!scr) return {};

    BITMAPINFO bmiDst{};
    bmiDst.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmiDst.bmiHeader.biWidth = dstW;
    bmiDst.bmiHeader.biHeight = -dstH;
    bmiDst.bmiHeader.biPlanes = 1;
    bmiDst.bmiHeader.biBitCount = 32;
    bmiDst.bmiHeader.biCompression = BI_RGB;
    void* dstBits = nullptr;
    HDC hdcDst = CreateCompatibleDC(scr);
    HBITMAP hbmDst = CreateDIBSection(scr, &bmiDst, DIB_RGB_COLORS, &dstBits, nullptr, 0);
    if (!hdcDst || !hbmDst || !dstBits) {
        if (hbmDst) DeleteObject(hbmDst);
        if (hdcDst) DeleteDC(hdcDst);
        ReleaseDC(nullptr, scr);
        return {};
    }

    HGDIOBJ oldD = SelectObject(hdcDst, hbmDst);
    SetStretchBltMode(hdcDst, HALFTONE);
    SetBrushOrgEx(hdcDst, 0, 0, nullptr);
    BOOL ok = FALSE;

    const HWND fg = GetForegroundWindow();
    const bool isForeground = (fg == hwnd || GetAncestor(fg, GA_ROOTOWNER) == hwnd);
    if (isForeground) {
        ok = StretchBlt(hdcDst, 0, 0, dstW, dstH, scr, wr.left, wr.top, srcW, srcH, SRCCOPY);
    }

    // 需求 4 防线：对 Electron/Chromium/UWP/Qt/WPS 硬件加速窗口严禁调用 PrintWindow(PW_RENDERFULLCONTENT)，
    // 防止破坏目标 GPU SwapChain 导致黑屏或后台渲染进程闪退！
    wchar_t stageCls[96]{};
    GetClassNameW(hwnd, stageCls, ARRAYSIZE(stageCls));
    const bool isGpuUnsafeStage =
        (wcscmp(stageCls, L"Chrome_WidgetWin_1") == 0) ||
        (wcscmp(stageCls, L"Chrome_WidgetWin_0") == 0) ||
        (wcscmp(stageCls, L"ApplicationFrameWindow") == 0) ||
        (wcscmp(stageCls, L"mmui::MainWindow") == 0) ||
        (wcsncmp(stageCls, L"Qt", 2) == 0) ||
        (wcsncmp(stageCls, L"Avalonia", 8) == 0) ||
        (wcsncmp(stageCls, L"KSO", 3) == 0) ||
        (wcsstr(stageCls, L"WPS") != nullptr);

    // 仅对传统非 GPU 合成窗口在非前台缺失预览时经 12ms 探活后 PrintWindow 抓取
    if (!ok && allowPrintWindow && !isGpuUnsafeStage && !IsHungAppWindow(hwnd)) {
        DWORD_PTR probeRes = 0;
        if (SendMessageTimeoutW(hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 12, &probeRes) != 0) {
            RECT winRc{};
            if (GetWindowRect(hwnd, &winRc)) {
                const int fullW = std::clamp(static_cast<int>(winRc.right - winRc.left), 60, 4096);
                const int fullH = std::clamp(static_cast<int>(winRc.bottom - winRc.top), 45, 2560);
                HDC hdcFull = CreateCompatibleDC(scr);
                HBITMAP hbmFull = CreateCompatibleBitmap(scr, fullW, fullH);
                if (hdcFull && hbmFull) {
                    HGDIOBJ oldF = SelectObject(hdcFull, hbmFull);
                    if (PrintWindow(hwnd, hdcFull, PW_RENDERFULLCONTENT) || PrintWindow(hwnd, hdcFull, 0)) {
                        const int offX = std::clamp(static_cast<int>(wr.left - winRc.left), 0, fullW - 1);
                        const int offY = std::clamp(static_cast<int>(wr.top - winRc.top), 0, fullH - 1);
                        const int cropW = std::clamp(srcW, 1, fullW - offX);
                        const int cropH = std::clamp(srcH, 1, fullH - offY);
                        ok = StretchBlt(hdcDst, 0, 0, dstW, dstH, hdcFull, offX, offY, cropW, cropH, SRCCOPY);
                    }
                    SelectObject(hdcFull, oldF);
                }
                if (hbmFull) DeleteObject(hbmFull);
                if (hdcFull) DeleteDC(hdcFull);
            }
        }
    }

    IconBitmap out;
    if (ok) {
        out.width = dstW;
        out.height = dstH;
        out.bgra.resize(static_cast<size_t>(dstW) * dstH * 4);
        std::memcpy(out.bgra.data(), dstBits, out.bgra.size());
    }

    SelectObject(hdcDst, oldD);
    DeleteObject(hbmDst);
    DeleteDC(hdcDst);
    ReleaseDC(nullptr, scr);
    return out;
}

// 无窗口快照时的飞行缩略图兜底：把应用图标等比居中合成到“卡片比例”的深色底板上，
// 供历史窗口从左侧卡片滑出时复用，避免因抓不到快照而无动画直接弹出。
// 注意：飞行层以 D2D1_ALPHA_MODE_IGNORE 绘制（真实窗口快照是不透明截图），
// 因此这里直接把图标预乘合成到不透明底板上，不能留透明底，否则会被当成黑色块盖住卡片底板。
IconBitmap ComposeIconCardBitmap(const IconBitmap& icon, int cardW, int cardH) {
    IconBitmap out;
    if (icon.Empty() || cardW <= 0 || cardH <= 0) return out;
    out.width = cardW;
    out.height = cardH;
    out.bgra.assign(static_cast<size_t>(cardW) * static_cast<size_t>(cardH) * 4, 0);
    // 与 DrawTiltedWindowQuadGpu 的卡片底板 (0.13, 0.15, 0.20) 一致，保证滑出时与左侧卡片同色
    constexpr int kPlateR = 33, kPlateG = 38, kPlateB = 51;
    for (size_t i = 0; i < out.bgra.size(); i += 4) {
        out.bgra[i + 0] = static_cast<uint8_t>(kPlateB);
        out.bgra[i + 1] = static_cast<uint8_t>(kPlateG);
        out.bgra[i + 2] = static_cast<uint8_t>(kPlateR);
        out.bgra[i + 3] = 255;
    }

    // 图标占卡片内约 60%，等比缩放后居中（绝不拉伸变形）
    constexpr float kIconFill = 0.60f;
    const float scale = std::min(static_cast<float>(cardW) * kIconFill / static_cast<float>(icon.width),
                                 static_cast<float>(cardH) * kIconFill / static_cast<float>(icon.height));
    const int dw = std::max(1, static_cast<int>(std::lround(icon.width * scale)));
    const int dh = std::max(1, static_cast<int>(std::lround(icon.height * scale)));
    const int ox = (cardW - dw) / 2;
    const int oy = (cardH - dh) / 2;
    for (int y = 0; y < dh; ++y) {
        const int syI = std::min(icon.height - 1, y * icon.height / dh);
        const uint8_t* srcRow = icon.bgra.data() + static_cast<size_t>(syI) * icon.width * 4;
        uint8_t* dstRow = out.bgra.data() + static_cast<size_t>(oy + y) * cardW * 4;
        for (int x = 0; x < dw; ++x) {
            const int sxI = std::min(icon.width - 1, x * icon.width / dw);
            const uint8_t* s = srcRow + static_cast<size_t>(sxI) * 4;
            uint8_t* d = dstRow + static_cast<size_t>(ox + x) * 4;
            // src 为预乘 Alpha：out = src + dst * (1 - srcA)，底板不透明
            const int invA = 255 - static_cast<int>(s[3]);
            for (int c = 0; c < 3; ++c) {
                const int v = static_cast<int>(s[c]) + static_cast<int>(d[c]) * invA / 255;
                d[c] = static_cast<uint8_t>(std::min(255, v));
            }
            d[3] = 255;
        }
    }
    return out;
}

winrt::com_ptr<ID2D1Bitmap1> EnsureGpuBitmap(ID2D1DeviceContext* ctx, const IconBitmap& src,
                                             D2D1_ALPHA_MODE alphaMode) {
    winrt::com_ptr<ID2D1Bitmap1> out;
    if (!ctx || src.Empty()) return out;
    const auto props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, alphaMode));
    ctx->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(src.width), static_cast<UINT32>(src.height)),
                      src.bgra.data(), static_cast<UINT32>(src.width) * 4, props, out.put());
    return out;
}

// 绘制 macOS 原生质感真 GPU 3D 透视圆角窗口卡片（CLSID_D2D13DPerspectiveTransform + 各向异性滤波 + 12 DIP 圆角 + 双轴空间倾角）
void DrawTiltedWindowQuadGpu(ID2D1DeviceContext* ctx, ID2D1Bitmap1* bmp, int bmpW, int bmpH, float x,
                             float y, float w, float h, float yawDeg, float pitchDeg, float alpha,
                             float hoverVal, float cornerR, const std::wstring& fallbackTitle,
                             IDWriteTextFormat* tipFmt) {
    if (w < 4.0f || h < 4.0f || alpha <= 0.01f) return;

    const float hv = mathx::Clamp(hoverVal, 0.0f, 1.0f);
    const float rad = std::clamp(cornerR, 4.0f, std::min(w, h) * 0.25f);
    const float clampedYaw = mathx::Clamp(yawDeg, 0.0f, 38.0f);
    const float clampedPitch = mathx::Clamp(pitchDeg, -14.0f, 14.0f);

    // 1. 柔和圆角环境投影（贴合透视方向自然向右下方延展，悬停时微抬浮深）
    const float shadowScale = 1.0f + hv * 0.42f;
    const float perspShrink = std::sin(clampedYaw * mathx::kPi / 180.0f) * 0.14f;
    for (int sIdx = 3; sIdx >= 1; --sIdx) {
        const float ox = (1.6f + sIdx * 2.1f) * shadowScale;
        const float oy = (2.2f + sIdx * 2.8f) * shadowScale;
        const float expand = sIdx * 1.4f * shadowScale;
        const D2D1_RECT_F shRc = D2D1::RectF(
            x + ox - expand * 0.35f,
            y + oy + h * perspShrink * 0.28f - expand * 0.25f,
            x + w * (1.0f - perspShrink * 0.42f) + ox + expand * 0.5f,
            y + h * (1.0f - perspShrink * 0.25f) + oy + expand * 0.5f);
        winrt::com_ptr<ID2D1SolidColorBrush> shB;
        ctx->CreateSolidColorBrush(
            D2D1::ColorF(0.0f, 0.0f, 0.0f, (0.065f + hv * 0.025f) * alpha * (4 - sIdx)), shB.put());
        if (shB) {
            ctx->FillRoundedRectangle(D2D1::RoundedRect(shRc, rad + expand * 0.3f, rad + expand * 0.3f),
                                      shB.get());
        }
    }

    // 2. 在局部坐标 (0,0,w,h) 录制高保真圆角卡片内容（底板 + 真实窗口画面 + 玻璃高光 + 边框）
    auto drawCardLocal = [&](ID2D1DeviceContext* targetCtx, float ox, float oy) {
        const D2D1_RECT_F rc = D2D1::RectF(ox, oy, ox + w, oy + h);
        const D2D1_ROUNDED_RECT rrc = D2D1::RoundedRect(rc, rad, rad);

        winrt::com_ptr<ID2D1SolidColorBrush> plateB;
        targetCtx->CreateSolidColorBrush(D2D1::ColorF(0.13f, 0.15f, 0.20f, 0.94f * alpha), plateB.put());
        if (plateB) targetCtx->FillRoundedRectangle(rrc, plateB.get());

        if (bmp && bmpW > 0 && bmpH > 0) {
            winrt::com_ptr<ID2D1Factory> factory;
            targetCtx->GetFactory(factory.put());
            winrt::com_ptr<ID2D1RoundedRectangleGeometry> clipGeo;
            winrt::com_ptr<ID2D1Layer> layer;
            if (factory && SUCCEEDED(factory->CreateRoundedRectangleGeometry(rrc, clipGeo.put())) &&
                SUCCEEDED(targetCtx->CreateLayer(nullptr, layer.put()))) {
                targetCtx->PushLayer(D2D1::LayerParameters(rc, clipGeo.get()), layer.get());
                targetCtx->DrawBitmap(bmp, &rc, alpha, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);

                // macOS 玻璃微高光反射层（顶部 28% 极淡斜向高光，悬停时略提亮质感）
                const D2D1_GRADIENT_STOP sheenStops[2] = {
                    {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, (0.11f + 0.06f * hv) * alpha)},
                    {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
                };
                winrt::com_ptr<ID2D1GradientStopCollection> sheenCol;
                winrt::com_ptr<ID2D1LinearGradientBrush> sheenB;
                if (SUCCEEDED(targetCtx->CreateGradientStopCollection(sheenStops, 2, sheenCol.put())) &&
                    SUCCEEDED(targetCtx->CreateLinearGradientBrush(
                        D2D1::LinearGradientBrushProperties(D2D1::Point2F(ox, oy),
                                                            D2D1::Point2F(ox + w * 0.45f, oy + h * 0.38f)),
                        sheenCol.get(), sheenB.put()))) {
                    targetCtx->FillRectangle(rc, sheenB.get());
                }
                targetCtx->PopLayer();
            } else {
                targetCtx->DrawBitmap(bmp, &rc, alpha, D2D1_INTERPOLATION_MODE_LINEAR);
            }
        } else {
            // 无预览快照时的磨砂质感占位卡（带优雅微渐变底与居中应用标题）
            const D2D1_GRADIENT_STOP phStops[2] = {
                {0.0f, D2D1::ColorF(0.20f, 0.24f, 0.34f, 0.94f * alpha)},
                {1.0f, D2D1::ColorF(0.11f, 0.13f, 0.19f, 0.96f * alpha)},
            };
            winrt::com_ptr<ID2D1GradientStopCollection> phCol;
            winrt::com_ptr<ID2D1LinearGradientBrush> phB;
            if (SUCCEEDED(targetCtx->CreateGradientStopCollection(phStops, 2, phCol.put())) &&
                SUCCEEDED(targetCtx->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(ox, oy), D2D1::Point2F(ox + w, oy + h)),
                    phCol.get(), phB.put()))) {
                targetCtx->FillRoundedRectangle(rrc, phB.get());
            }
            if (tipFmt && !fallbackTitle.empty()) {
                winrt::com_ptr<ID2D1SolidColorBrush> txtB;
                targetCtx->CreateSolidColorBrush(D2D1::ColorF(0.94f, 0.96f, 1.0f, 0.92f * alpha), txtB.put());
                if (txtB) {
                    targetCtx->DrawTextW(fallbackTitle.c_str(), static_cast<UINT32>(fallbackTitle.size()),
                                         tipFmt, D2D1::RectF(ox + 10.0f, oy + h * 0.26f, ox + w - 10.0f,
                                                             oy + h * 0.74f),
                                         txtB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
            }
        }

        // 精细 macOS 液态玻璃描边（静息细腻银白，悬停点亮冰蓝光晕）
        const D2D1_GRADIENT_STOP rimStops[3] = {
            {0.0f, D2D1::ColorF(mathx::Lerp(1.0f, 0.45f, hv), mathx::Lerp(1.0f, 0.84f, hv), 1.0f,
                                mathx::Lerp(0.62f, 0.98f, hv) * alpha)},
            {0.50f, D2D1::ColorF(mathx::Lerp(0.88f, 0.18f, hv), mathx::Lerp(0.94f, 0.62f, hv), 1.0f,
                                 mathx::Lerp(0.22f, 0.82f, hv) * alpha)},
            {1.0f, D2D1::ColorF(mathx::Lerp(1.0f, 0.58f, hv), mathx::Lerp(1.0f, 0.88f, hv), 1.0f,
                                mathx::Lerp(0.45f, 0.96f, hv) * alpha)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> rCol;
        winrt::com_ptr<ID2D1LinearGradientBrush> rimB;
        if (SUCCEEDED(targetCtx->CreateGradientStopCollection(rimStops, 3, rCol.put())) &&
            SUCCEEDED(targetCtx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(ox, oy), D2D1::Point2F(ox + w, oy + h)),
                rCol.get(), rimB.put()))) {
            targetCtx->DrawRoundedRectangle(rrc, rimB.get(), mathx::Lerp(1.1f, 2.1f, hv));
        }
    };

    // 3. 零倾角（已完全展开为中央主舞台窗口）直接高效绘制，否则启用 GPU 3D Perspective Transform！
    if (clampedYaw < 0.25f && std::fabs(clampedPitch) < 0.25f) {
        drawCardLocal(ctx, x, y);
        return;
    }

    winrt::com_ptr<ID2D1CommandList> cmdList;
    winrt::com_ptr<ID2D1Effect> perspFx;
    if (SUCCEEDED(ctx->CreateCommandList(cmdList.put())) &&
        SUCCEEDED(ctx->CreateEffect(CLSID_D2D13DPerspectiveTransform, perspFx.put()))) {
        winrt::com_ptr<ID2D1Image> prevTarget;
        ctx->GetTarget(prevTarget.put());

        D2D1_MATRIX_3X2_F savedXf;
        ctx->GetTransform(&savedXf);

        ctx->SetTarget(cmdList.get());
        ctx->SetTransform(D2D1::Matrix3x2F::Identity());
        drawCardLocal(ctx, 0.0f, 0.0f);
        cmdList->Close();

        ctx->SetTarget(prevTarget.get());
        ctx->SetTransform(savedXf);

        const float depth = std::max(w, h) * 12.0f;
        perspFx->SetInput(0, cmdList.get());
        perspFx->SetValue(D2D1_3DPERSPECTIVETRANSFORM_PROP_INTERPOLATION_MODE,
                          D2D1_3DPERSPECTIVETRANSFORM_INTERPOLATION_MODE_ANISOTROPIC);
        perspFx->SetValue(D2D1_3DPERSPECTIVETRANSFORM_PROP_BORDER_MODE, D2D1_BORDER_MODE_SOFT);
        perspFx->SetValue(D2D1_3DPERSPECTIVETRANSFORM_PROP_DEPTH, depth);
        perspFx->SetValue(D2D1_3DPERSPECTIVETRANSFORM_PROP_PERSPECTIVE_ORIGIN,
                          D2D1::Vector2F(w * 0.5f, h * 0.5f));
        // 左缘中点为 3D 铰链，让卡片自然向中央舞台内折而不偏离左对齐视觉基准线
        perspFx->SetValue(D2D1_3DPERSPECTIVETRANSFORM_PROP_ROTATION_ORIGIN,
                          D2D1::Vector3F(0.0f, h * 0.5f, 0.0f));
        perspFx->SetValue(D2D1_3DPERSPECTIVETRANSFORM_PROP_ROTATION,
                          D2D1::Vector3F(clampedPitch, clampedYaw, 0.0f));

        ctx->DrawImage(perspFx.get(), D2D1::Point2F(x, y), D2D1_INTERPOLATION_MODE_ANISOTROPIC);
    } else {
        drawCardLocal(ctx, x, y);
    }
}

}  // namespace

StageManager::~StageManager() {
    RestoreAllDwmTransitions();
    RestoreAllManagedWindows();
    if (m_flyHwnd) DestroyWindow(m_flyHwnd);
    if (m_triggerHwnd) DestroyWindow(m_triggerHwnd);
    if (m_stripHwnd) DestroyWindow(m_stripHwnd);
}

void StageManager::ReleaseSurfaces() {
    for (auto& c : m_cards) {
        c.gpuWinBmp = nullptr;
        c.gpuBackBmp = nullptr;
        c.gpuIconBmp = nullptr;
    }
    m_fly.outGpuBmp = nullptr;
    m_fly.inGpuBmp = nullptr;
    m_flySurface = nullptr;
    m_flySurfaceW = 0;
    m_flySurfaceH = 0;
    if (m_flyCanvas) m_flyCanvas.Brush(nullptr);
    m_surface = nullptr;
    m_surfaceW = 0;
    m_surfaceH = 0;
    if (m_canvas) m_canvas.Brush(nullptr);
}

void StageManager::SuppressDwmTransitionFor(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    DWORD selfPid = GetCurrentProcessId();
    DWORD winPid = 0;
    GetWindowThreadProcessId(hwnd, &winPid);
    if (winPid == selfPid) return;
    if (std::find(m_dwmSuppressedHwnds.begin(), m_dwmSuppressedHwnds.end(), hwnd) != m_dwmSuppressedHwnds.end()) {
        return;
    }
    BOOL alreadyDisabled = FALSE;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED,
                                        &alreadyDisabled, sizeof(alreadyDisabled))) &&
        alreadyDisabled) {
        return;
    }
    BOOL disable = TRUE;
    if (SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disable, sizeof(disable)))) {
        m_dwmSuppressedHwnds.push_back(hwnd);
        SyncGlobalDwmSuppressedSet(m_dwmSuppressedHwnds);
    }
}

void StageManager::RestoreAllDwmTransitions() {
    if (m_stripHwnd) {
        KillTimer(m_stripHwnd, kTimerRestoreDwmTransitions);
    }
    for (HWND h : m_dwmSuppressedHwnds) {
        if (h && IsWindow(h)) {
            BOOL disable = FALSE;
            DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &disable, sizeof(disable));
        }
    }
    m_dwmSuppressedHwnds.clear();
    SyncGlobalDwmSuppressedSet(m_dwmSuppressedHwnds);
}

void StageManager::FinishFlySwapAndCommit() {
    const bool wasShrinkToStage = m_fly.shrinkToStage;
    m_forcedInactiveKey.clear();
    // 若动画中途被打断，确保待恢复目标窗口一定被恢复激活，不丢失窗口！
    if (m_fly.active && !m_fly.restoreTriggered) {
        m_fly.restoreTriggered = true;
        for (size_t i = 0; i < m_fly.pendingRestoreHwnds.size(); ++i) {
            HWND h = m_fly.pendingRestoreHwnds[i];
            if (!h || !IsWindow(h)) continue;
            m_minimizedByUs.erase(h);
            if (i == 0) {
                Launcher::ActivateWindow(h);
            } else if (IsIconic(h)) {
                ShowWindowAsync(h, SW_RESTORE);
            }
        }
    }
    m_fly.active = false;
    m_fly.restoreTriggered = false;
    m_fly.waitingRestoreCommit = false;
    m_fly.handoffFade = 1.0f;
    m_fly.pendingRestoreHwnds.clear();
    m_fly.launchingKey.clear();
    m_fly.shrinkToStage = false;
    m_fly.outGpuBmp = nullptr;
    m_fly.inGpuBmp = nullptr;
    if (m_flyHwnd) ShowWindow(m_flyHwnd, SW_HIDE);
    // 保留 m_flySurface 常驻，避免下次切换重新分配 2K/4K CompositionDrawingSurface 引起首帧掉帧！
    RestoreAllDwmTransitions();
    if (wasShrinkToStage && m_enabled) {
        // 最小化飞行结束后立即重排左侧条并重新判断自动隐藏：不依赖鼠标移入触发区才把卡片摆出来
        CheckAutoHide();
        RebuildCards();
        RequestWake();
    }
}

void StageManager::RequestWake() {
    if (m_onWake) m_onWake();
}

void StageManager::EmergencyRestoreWindows() {
    std::vector<HWND> toRestore;
    std::vector<HWND> toRestoreDwm;
    {
        std::lock_guard<std::mutex> lock(g_stageMutex);
        toRestore.swap(g_stageHiddenHwnds);
        toRestoreDwm.swap(g_stageDwmSuppressedHwnds);
    }
    for (HWND h : toRestoreDwm) {
        if (h && IsWindow(h)) {
            BOOL disable = FALSE;
            DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &disable, sizeof(disable));
        }
    }
    for (HWND h : toRestore) {
        if (h && IsWindow(h) && IsIconic(h)) {
            ShowWindowAsync(h, SW_RESTORE);
        }
    }
}

void StageManager::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                              std::function<void()> onWakeAnimation) {
    m_host = &host;
    m_gfx = &gfx;
    m_onWake = std::move(onWakeAnimation);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    wc.lpfnWndProc = &StageManager::StripWndProc;
    wc.lpszClassName = kStageStripClass;
    RegisterClassExW(&wc);

    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &StageManager::TriggerWndProc;
    wc.lpszClassName = kStageTriggerClass;
    RegisterClassExW(&wc);

    wc.lpfnWndProc = &StageManager::FlyWndProc;
    wc.lpszClassName = kStageFlyClass;
    RegisterClassExW(&wc);

    m_stripHwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kStageStripClass, L"MacDockStageManager", WS_POPUP, 0, 0, 196, 560, nullptr, nullptr, hInst, this);

    // 关键闪屏修复：无 DComp 树的触边热区窗口采用 WS_EX_LAYERED (alpha=1)，杜绝空 NOREDIRECTIONBITMAP 闪屏！
    m_triggerHwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kStageTriggerClass, L"MacDockStageTrigger", WS_POPUP, 0, 0, 5, 420, nullptr, nullptr, hInst, this);
    if (m_triggerHwnd) {
        SetLayeredWindowAttributes(m_triggerHwnd, 0, 1, LWA_ALPHA);
    }

    // 120~240Hz 全屏穿透式 3D 舞台飞入切换过渡层（必须同时具备 WS_EX_LAYERED | WS_EX_TRANSPARENT 才能实现跨进程内核级穿透！）
    m_flyHwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_TOPMOST |
            WS_EX_NOACTIVATE,
        kStageFlyClass, L"MacDockStageFly", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, hInst, this);
    if (m_flyHwnd) {
        // 分层窗口必须显式设置 LWA_ALPHA 才会显示 DComp 内容（默认全透明，导致飞入动画不可见）
        SetLayeredWindowAttributes(m_flyHwnd, 0, 255, LWA_ALPHA);
    }

    const auto& c = host.GetCompositor();
    if (m_stripHwnd) {
        m_target = host.CreateWindowTarget(m_stripHwnd, true);
        m_root = c.CreateContainerVisual();
        m_root.RelativeSizeAdjustment({1.0f, 1.0f});
        m_canvas = c.CreateSpriteVisual();
        m_canvas.RelativeSizeAdjustment({1.0f, 1.0f});
        m_root.Children().InsertAtTop(m_canvas);
        m_target.Root(m_root);
    }
    if (m_flyHwnd) {
        m_flyTarget = host.CreateWindowTarget(m_flyHwnd, true);
        m_flyRoot = c.CreateContainerVisual();
        m_flyRoot.RelativeSizeAdjustment({1.0f, 1.0f});
        m_flyCanvas = c.CreateSpriteVisual();
        m_flyCanvas.RelativeSizeAdjustment({1.0f, 1.0f});
        m_flyRoot.Children().InsertAtTop(m_flyCanvas);
        m_flyTarget.Root(m_flyRoot);
    }
}

void StageManager::Configure(bool enabled, bool autoHide, int maxGroups, HMONITOR monitor, float dpiScale,
                             const Theme& theme, bool menuBarVisible, bool useMacIcons) {
    const bool wasEnabled = m_enabled;
    const float nextDpi = std::max(1.0f, dpiScale);
    const bool iconCacheStale = (m_useMacIcons != useMacIcons) ||
                                (std::fabs(m_dpiScale - nextDpi) > 0.01f) ||
                                (m_theme.dark != theme.dark);
    m_enabled = enabled;
    m_autoHide = autoHide;
    m_useMacIcons = useMacIcons;
    m_maxGroups = std::clamp(maxGroups, 3, 7);
    m_monitor = monitor;
    m_dpiScale = nextDpi;
    m_theme = theme;
    m_menuBarVisible = menuBarVisible;

    if (iconCacheStale) {
        m_iconCache.clear();
        m_lastCardsSig.clear();
    }

    if (!m_enabled) {
        FinishFlySwapAndCommit();
        if (wasEnabled) RestoreAllManagedWindows();
        m_logic.ResetTracking();
        ReleaseSurfaces();
        m_lastCardsSig.clear();
        m_desktopHiddenKeys.clear();
        m_desktopHiddenRebuildDueMs = 0;
        m_restoringKeys.clear();
        m_restoringDeadlineMs = 0;
        m_stripShownOnce = false;
        if (m_stripHwnd) ShowWindow(m_stripHwnd, SW_HIDE);
        if (m_triggerHwnd) ShowWindow(m_triggerHwnd, SW_HIDE);
        if (m_flyHwnd) ShowWindow(m_flyHwnd, SW_HIDE);
        return;
    }

    if (!wasEnabled) {
        m_logic.ResetTracking();
        m_stripHiddenByAutoHide = false;
        m_stripHideProgress.Snap(0.0f);
        m_menuDimOpacity.Snap(m_menuOverlayActive ? 0.42f : 1.0f);
        m_lastCardsSig.clear();
        m_stripShownOnce = false;
        m_pointerOverStrip = false;
        m_lastCaptureMs = 0;
        if (!m_apps.empty()) {
            std::vector<std::wstring> keys;
            std::wstring fgKey;
            for (const auto& a : m_apps) {
                keys.push_back(a.key);
                if (a.HasForeground()) fgKey = a.key;
            }
            m_logic.SyncRunningKeys(keys, fgKey, GetTickCount64());
            CaptureLiveStageSnapshots();
            ApplyStageVisibility();
        }
    }
    RebuildCards();
    if (!wasEnabled) NudgeActiveStageWindowsAwayFromStrip();
    CheckAutoHide();
    RequestWake();
}

void StageManager::SetFullscreenHidden(bool hidden) {
    if (m_fullscreenHidden == hidden) return;
    m_fullscreenHidden = hidden;
    if (!m_enabled) return;
    if (hidden) {
        if (m_fly.active) {
            FinishFlySwapAndCommit();
            m_deferredUpdateAfterFly = false;
        }
        m_stripShownOnce = false;
        if (m_stripHwnd) ShowWindow(m_stripHwnd, SW_HIDE);
        if (m_triggerHwnd) ShowWindow(m_triggerHwnd, SW_HIDE);
        if (m_flyHwnd) ShowWindow(m_flyHwnd, SW_HIDE);
    } else {
        UpdateStripPlacement();
        RequestWake();
    }
}

void StageManager::SetMenuOverlayActive(bool active, HWND menuHwnd) {
    m_menuOverlayActive = active;
    m_menuOverlayHwnd = active ? menuHwnd : nullptr;
    m_menuDimOpacity.target = active ? 0.42f : 1.0f;

    if (!m_enabled) return;

    if (active) {
        m_pointerOverStrip = false;
        if (m_hoverIndex != -1) {
            m_hoverIndex = -1;
        }
        // 严格将 3D 舞台条与触边热区锚定在菜单面板之后，彻底根治台前调度遮挡顶部“用户/窗口”等弹出面板！
        if (menuHwnd && IsWindow(menuHwnd)) {
            if (m_stripHwnd && IsWindowVisible(m_stripHwnd)) {
                SetWindowPos(m_stripHwnd, menuHwnd, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            if (m_triggerHwnd && IsWindowVisible(m_triggerHwnd)) {
                SetWindowPos(m_triggerHwnd, menuHwnd, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            if (m_flyHwnd && IsWindowVisible(m_flyHwnd)) {
                SetWindowPos(m_flyHwnd, menuHwnd, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
        }
    }
    RequestWake();
}

void StageManager::ApplyTheme(const Theme& theme) {
    const bool darkChanged = (m_theme.dark != theme.dark);
    m_theme = theme;
    if (darkChanged) {
        m_iconCache.clear();
        m_lastCardsSig.clear();
        if (m_enabled && m_stripHwnd) {
            RebuildCards();
            return;
        }
    }
    if (m_enabled && m_stripHwnd && !m_cards.empty()) Redraw();
}

bool StageManager::WasRecentlyMinimizedByStage(HWND hwnd) const {
    if (!hwnd) return false;
    auto it = m_recentlyMinimizedByStageMs.find(hwnd);
    if (it == m_recentlyMinimizedByStageMs.end()) return false;
    return (GetTickCount64() - it->second) < 1600;
}

HWND StageManager::LastStowedWindow() const {
    if (!m_lastStowedHwnd || !IsWindow(m_lastStowedHwnd)) return nullptr;
    return m_lastStowedHwnd;
}

void StageManager::RestoreAllManagedWindows() {
    for (HWND h : m_minimizedByUs) {
        if (h && IsWindow(h) && IsIconic(h)) {
            ShowWindowAsync(h, SW_RESTORE);
        }
    }
    m_minimizedByUs.clear();
    m_recentlyMinimizedByStageMs.clear();
    m_activationGraceUntilMs = 0;
    m_pendingActiveKey.clear();
    SyncGlobalHiddenSet(m_minimizedByUs);
    RestoreAllDwmTransitions();
}

// 显示桌面托管：把壁纸点击藏下去的应用键记入独立集合，供 RebuildCards 强制建卡。
// 不塞进 m_minimizedByUs —— 否则 ApplyStageVisibility 会对“活动应用”立刻把它们恢复，刚藏下就弹回。
void StageManager::NotifyShowDesktopHidden(const std::vector<HWND>& hwnds) {
    if (!m_enabled || hwnds.empty()) return;
    m_reconcileTries = 0;
    m_lastReconcileMs = 0;
    const ULONGLONG now = GetTickCount64();
    for (const auto& app : m_apps) {
        for (const auto& w : app.windows) {
            if (!w.hwnd) continue;
            if (std::find(hwnds.begin(), hwnds.end(), w.hwnd) != hwnds.end()) {
                m_desktopHiddenKeys.insert(app.key);
                break;
            }
        }
    }
    // 这批窗口由显示桌面整批托管：标记为“调度收纳”，Dock 收到逐窗最小化回声时不再
    // 给每个窗口补播“飞向左侧条/底部沙漏”动画（macOS 显示桌面是整批收起，不是逐窗飞走）。
    for (HWND h : hwnds) {
        if (h) m_recentlyMinimizedByStageMs[h] = now;
    }
    // ShowWindowAsync(SW_MINIMIZE) 是异步的：此帧窗口往往尚未进入 IsIconic，
    // RebuildCards 的“全部窗口已最小化”判定会漏掉这批应用。先立即重建一次，
    // 再排一次 120ms 后的补建（由 Step 驱动），确保左侧条一定长出可点回的卡片。
    RebuildCards();
    m_desktopHiddenRebuildDueMs = GetTickCount64() + 120;
    RequestWake();
}

void StageManager::NotifyShowDesktopRestoring(const std::vector<HWND>& hwnds) {
    if (hwnds.empty()) return;
    m_reconcileTries = 0;
    m_lastReconcileMs = 0;
    // 回显抑制持续到窗口真正离开最小化（见 RebuildCards 的 prune），另设 2s 兜底解除，
    // 防止个别窗口恢复失败导致该应用卡片永久缺席。
    m_restoringDeadlineMs = GetTickCount64() + 2000;
    for (const auto& app : m_apps) {
        for (const auto& w : app.windows) {
            if (!w.hwnd) continue;
            if (std::find(hwnds.begin(), hwnds.end(), w.hwnd) != hwnds.end()) {
                m_restoringKeys.insert(app.key);
                if (app.key == m_lastStowedKey) {
                    m_lastStowedKey.clear();
                    m_lastStowedHwnd = nullptr;
                }
                break;
            }
        }
    }
    // 抑制这批窗口的原生恢复动画（否则 SW_RESTORE 会播放 DWM 缩放，观感像“窗口闪一下”），
    // 恢复结束由 NotifyShowDesktopRestored 统一还原。
    for (HWND h : hwnds) {
        if (h && IsWindow(h) && IsIconic(h)) SuppressDwmTransitionFor(h);
    }
    RebuildCards();
    RequestWake();
}

void StageManager::NotifyShowDesktopRestored() {
    RestoreAllDwmTransitions();
    if (m_desktopHiddenKeys.empty() && m_restoringKeys.empty()) return;
    m_desktopHiddenKeys.clear();
    // 不在此处清空 m_restoringKeys：ExitShowDesktop 的 SW_RESTORE 是异步的，此刻窗口往往仍是 IsIconic。
    // 若提前清空，紧接着的重建会把“正在回显、仍最小化”的应用当成普通最小化重新补一张卡插到首位，
    // 把刚顶上来的下一张卡挤掉（日志表现为“卡片少一张、200ms 后又回来”）。
    // 改由 RebuildCards 在窗口真正可见后逐键解除，m_restoringDeadlineMs 做兜底。
    m_desktopHiddenRebuildDueMs = GetTickCount64() + 60;  // 尽快重建一次，窗口一经可见即解除抑制
    RequestWake();
}

void StageManager::CaptureLiveStageSnapshots() {
    if (!m_enabled) return;
    const ULONGLONG now = GetTickCount64();
    // BUG 1 性能优化：日常轮询仅对当前前台窗口低频 (3.2s) 走零阻塞 StretchBlt，严禁在 UI 主线程高频调用阻塞性 PrintWindow！
    const bool allowBatchRefresh = (now - m_lastCaptureMs >= 3200);
    if (allowBatchRefresh) m_lastCaptureMs = now;

    bool changed = false;
    for (const auto& app : m_apps) {
        for (const auto& w : app.windows) {
            if (!w.hwnd || !IsWindow(w.hwnd) || IsIconic(w.hwnd) || !IsWindowVisible(w.hwnd)) continue;
            if (!w.foreground) continue;
            const bool missing = (m_liveWindowSnapshots.find(w.hwnd) == m_liveWindowSnapshots.end());
            if (!missing && !allowBatchRefresh) continue;
            IconBitmap cap = CaptureWindowThumb(w.hwnd, /*allowPrintWindow=*/false, 520);
            if (!cap.Empty()) {
                m_liveWindowSnapshots[w.hwnd] = std::move(cap);
                changed = true;
            }
        }
    }
    for (auto it = m_liveWindowSnapshots.begin(); it != m_liveWindowSnapshots.end();) {
        if (!IsWindow(it->first)) {
            it = m_liveWindowSnapshots.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    if (changed) ++m_snapshotRev;
}

void StageManager::RefreshExistingCardSnapshotsInPlace() {
    if (!m_enabled || m_cards.empty() || !m_surface) return;
    bool updatedAny = false;
    for (auto& c : m_cards) {
        if (c.hwnds.empty()) continue;
        if (auto sIt = m_liveWindowSnapshots.find(c.hwnds[0]); sIt != m_liveWindowSnapshots.end()) {
            if (c.windowSnap.width != sIt->second.width || c.windowSnap.height != sIt->second.height ||
                c.windowSnap.bgra.size() != sIt->second.bgra.size() || c.windowSnap.Empty()) {
                c.windowSnap = sIt->second;
                c.gpuWinBmp = nullptr;
                updatedAny = true;
            }
        }
        if (c.hwnds.size() > 1) {
            if (auto bIt = m_liveWindowSnapshots.find(c.hwnds[1]); bIt != m_liveWindowSnapshots.end()) {
                if (c.backWindowSnap.Empty()) {
                    c.backWindowSnap = bIt->second;
                    c.gpuBackBmp = nullptr;
                    updatedAny = true;
                }
            }
        }
    }
    if (updatedAny && m_stripHwnd && IsWindowVisible(m_stripHwnd) && m_stripHideProgress.value < 0.99f) {
        Redraw();
    }
}

void StageManager::NudgeActiveStageWindowsAwayFromStrip() {
    // 贴合 macOS 原生行为：开启台前调度自动隐藏时，允许用户窗口自由靠左摆放，由左侧条自动隐去避让而不强推窗口！
    if (!m_enabled || m_autoHide || m_cards.empty() || m_stripHiddenByAutoHide) return;
    if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) return;
    if (HWND fg = GetForegroundWindow(); fg && workarea_logic::IsLiveScreenshotOverlayWindow(fg)) return;

    HMONITOR mon = m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;

    const int safeLeft = mi.rcWork.left + static_cast<int>(std::lround(176.0f * m_dpiScale));
    const int maxStageW = std::max(480, static_cast<int>(mi.rcWork.right - safeLeft - 14 * m_dpiScale));

    for (const auto& app : m_apps) {
        if (!m_logic.IsActive(app.key)) continue;
        for (const auto& w : app.windows) {
            if (!w.hwnd || !IsWindow(w.hwnd) || IsIconic(w.hwnd) || IsZoomed(w.hwnd) || IsHungAppWindow(w.hwnd))
                continue;
            if (MonitorFromWindow(w.hwnd, MONITOR_DEFAULTTONEAREST) != mon) continue;
            if (workarea_logic::IsLiveScreenshotOverlayWindow(w.hwnd)) continue;
            const LONG_PTR style = GetWindowLongPtrW(w.hwnd, GWL_STYLE);
            RECT wr{};
            if (!GetWindowRect(w.hwnd, &wr)) continue;
            if (workarea_logic::IsSpanningMultipleMonitors(wr, mi.rcMonitor)) continue;
            if (m_snappedBypassNudgeHwnds.count(w.hwnd) > 0) continue;
            if (wr.left < safeLeft && wr.left >= mi.rcMonitor.left - 16) {
                const int origW = static_cast<int>(wr.right - wr.left);
                // 仅对允许自由缩放（带 WS_THICKFRAME）的窗口限制最大宽度，固定尺寸对话框绝不硬裁切宽度！
                const int curW = ((style & WS_THICKFRAME) != 0) ? std::min(origW, maxStageW) : origW;
                const int curH = wr.bottom - wr.top;
                SetWindowPos(w.hwnd, nullptr, safeLeft, wr.top, curW, curH,
                             SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
            }
        }
    }
}

void StageManager::UpdateApps(const std::vector<TrackedApp>& apps) {
    // UX-08 + v4.0.0：多屏隔离——仅纳管位于当前台前调度监视器 (m_monitor) 上的窗口；
    // 对已最小化窗口（坐标为 -32000,-32000）必须通过 GetWindowPlacement(rcNormalPosition) 解析真实归属屏，
    // 彻底防止副屏存在时最小化卡片被误判掉出列表导致点击无反应！
    HMONITOR stageMon = m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    auto resolveWindowMonitor = [](HWND h) -> HMONITOR {
        if (IsIconic(h)) {
            WINDOWPLACEMENT wp{sizeof(wp)};
            if (GetWindowPlacement(h, &wp) &&
                (wp.rcNormalPosition.right > wp.rcNormalPosition.left) &&
                (wp.rcNormalPosition.bottom > wp.rcNormalPosition.top)) {
                return MonitorFromRect(&wp.rcNormalPosition, MONITOR_DEFAULTTONEAREST);
            }
        }
        return MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST);
    };
    m_apps.clear();
    m_apps.reserve(apps.size());
    for (const auto& a : apps) {
        TrackedApp filtered = a;
        filtered.windows.clear();
        for (const auto& w : a.windows) {
            if (!w.hwnd || !IsWindow(w.hwnd)) continue;
            if (resolveWindowMonitor(w.hwnd) == stageMon) {
                filtered.windows.push_back(w);
            }
        }
        if (!filtered.windows.empty()) {
            m_apps.push_back(std::move(filtered));
        }
    }
    if (!m_iconCache.empty()) {
        std::unordered_set<std::wstring> runningKeys;
        runningKeys.reserve(m_apps.size());
        for (const auto& a : m_apps) {
            runningKeys.insert(a.key);
        }
        for (auto it = m_iconCache.begin(); it != m_iconCache.end();) {
            if (runningKeys.find(it->first) == runningKeys.end()) {
                it = m_iconCache.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (!m_enabled || m_fullscreenHidden) {
        std::vector<std::wstring> keys;
        keys.reserve(m_apps.size());
        std::wstring fgKey;
        for (const auto& a : m_apps) {
            keys.push_back(a.key);
            if (a.HasForeground()) fgKey = a.key;
        }
        m_logic.SyncRunningKeys(keys, fgKey, GetTickCount64());
        return;
    }

    // 飞入过渡动画播放期间暂缓重建卡片与 CheckAutoHide，彻底杜绝 45ms 后中断动画导致左栏重绘闪跳与 Z 序倒置！
    if (m_fly.active) {
        m_deferredUpdateAfterFly = true;
        return;
    }

    CaptureLiveStageSnapshots();

    std::vector<std::wstring> keys;
    keys.reserve(m_apps.size());
    std::wstring fgKey;
    for (const auto& a : m_apps) {
        keys.push_back(a.key);
        if (a.HasForeground()) fgKey = a.key;
    }

    const ULONGLONG now = GetTickCount64();
    if (now < m_activationGraceUntilMs && !m_pendingActiveKey.empty()) {
        if (fgKey == m_pendingActiveKey) {
            m_activationGraceUntilMs = 0;
            m_pendingActiveKey.clear();
            m_prevActiveKey.clear();
        } else if (fgKey.empty() || fgKey == m_prevActiveKey) {
            // 宽限期内若目标窗口尚未拿到前台，或前台仍短暂停留在刚退场的旧应用上，继续锁定目标应用防反弹！
            fgKey = m_pendingActiveKey;
        } else {
            // 仅当用户主动切向第 3 个新应用时立即尊重用户选择
            m_activationGraceUntilMs = 0;
            m_pendingActiveKey.clear();
            m_prevActiveKey.clear();
        }
    }

    m_logic.SyncRunningKeys(keys, fgKey, now);
    ApplyStageVisibility();
    RebuildCards();
    // 收敛式收窗：刚发生的切屏若把某个后台窗口落下没收，第一时间补齐，避免“卡片在、大窗也在”。
    if (m_reconcileTries < 24) {
        if (ReconcileStageWindowVisibility()) ++m_reconcileTries;
        else m_reconcileTries = 0;
    }
    RefreshExistingCardSnapshotsInPlace();
    NudgeActiveStageWindowsAwayFromStrip();
    CheckAutoHide();
}

bool StageManager::StartFlySwapTransition(const GroupCard& clickedCard, const TrackedApp& targetApp) {
    if (!m_flyHwnd || !m_host || m_fullscreenHidden) return false;

    // 若上一次过渡尚未结束，先收尾并隐藏 m_flyHwnd，防止截屏时拍进半透明过渡层自身！
    if (m_fly.active) {
        FinishFlySwapAndCommit();
    }

    HMONITOR mon = m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return false;
    if (!EnsureFlySurfaceForMonitor(mon)) return false;

    m_fly.outGpuBmp = nullptr;
    m_fly.inGpuBmp = nullptr;
    m_fly.inSnap = clickedCard.windowSnap;
    m_fly.outSnap = {};
    m_fly.pendingRestoreHwnds.clear();
    m_fly.pendingTargetKey = targetApp.key;
    m_fly.launchingKey = clickedCard.appKey;
    m_fly.shrinkToStage = false;
    m_fly.restoreTriggered = false;
    m_fly.waitingRestoreCommit = false;
    m_fly.handoffFade = 1.0f;

    for (const auto& w : targetApp.windows) {
        if (w.hwnd && IsWindow(w.hwnd)) {
            m_fly.pendingRestoreHwnds.push_back(w.hwnd);
            if (m_fly.inSnap.Empty()) {
                if (auto sIt = m_liveWindowSnapshots.find(w.hwnd); sIt != m_liveWindowSnapshots.end()) {
                    m_fly.inSnap = sIt->second;
                }
            }
        }
    }

    const float cardLeftPx = static_cast<float>(m_stripScreenX - m_monLeftPx) + clickedCard.xDip * m_dpiScale;
    const float cardTopPx = static_cast<float>(m_stripScreenY - m_monTopPx) + clickedCard.yDip * m_dpiScale;
    const float cardWPx = clickedCard.wDip * m_dpiScale;
    const float cardHPx = clickedCard.hDip * m_dpiScale;

    m_fly.inStartPx = D2D1::RectF(cardLeftPx, cardTopPx, cardLeftPx + cardWPx, cardTopPx + cardHPx);

    // 精准换算目标舞台窗口展开后的屏幕相对像素矩形（支持最大化窗口 + rcWork 偏移修正，落点 1:1 零跳变！）
    StageRectF stageTarget = ResolveStageMonitorTargetRect(
        false, 0, 0, 0, 0,
        mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.bottom,
        mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom, m_dpiScale);
    if (!targetApp.windows.empty() && targetApp.windows[0].hwnd && IsWindow(targetApp.windows[0].hwnd)) {
        HWND th = targetApp.windows[0].hwnd;
        WINDOWPLACEMENT wp{sizeof(wp)};
        if (GetWindowPlacement(th, &wp)) {
            const bool isMax = ((wp.flags & WPF_RESTORETOMAXIMIZED) != 0) || (wp.showCmd == SW_SHOWMAXIMIZED);
            stageTarget = ResolveStageMonitorTargetRect(
                isMax,
                wp.rcNormalPosition.left, wp.rcNormalPosition.top,
                wp.rcNormalPosition.right, wp.rcNormalPosition.bottom,
                mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.bottom,
                mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom, m_dpiScale);
        }
    }
    m_fly.inEndPx = D2D1::RectF(stageTarget.left, stageTarget.top, stageTarget.right, stageTarget.bottom);

    // 旧活跃舞台会进入 recentOrder[1] 即左侧条第 0 号最顶部槽位，按固定画布居中基准修正落点！
    const float slot0YDip = !m_cards.empty() ? m_cards.front().targetYDip : 12.0f;
    const float slot0TopPx = static_cast<float>(m_stripScreenY - m_monTopPx) + slot0YDip * m_dpiScale;
    const float slot0LeftPx = static_cast<float>(m_stripScreenX - m_monLeftPx) + 14.0f * m_dpiScale;
    const D2D1_RECT_F slot0Rect = D2D1::RectF(slot0LeftPx, slot0TopPx, slot0LeftPx + cardWPx, slot0TopPx + cardHPx);

    for (const auto& app : m_apps) {
        if (!m_logic.IsActive(app.key) || app.key == clickedCard.appKey) continue;
        for (const auto& w : app.windows) {
            if (!w.hwnd || !IsWindow(w.hwnd) || IsIconic(w.hwnd) || !IsWindowVisible(w.hwnd)) continue;
            RECT wr{};
            if (FAILED(DwmGetWindowAttribute(w.hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
                GetWindowRect(w.hwnd, &wr);
            }
            if (wr.right - wr.left > 120 && wr.bottom - wr.top > 90) {
                m_fly.outStartPx = D2D1::RectF(static_cast<float>(wr.left - m_monLeftPx),
                                               static_cast<float>(wr.top - m_monTopPx),
                                               static_cast<float>(wr.right - m_monLeftPx),
                                               static_cast<float>(wr.bottom - m_monTopPx));
                m_fly.outEndPx = slot0Rect;
                IconBitmap freshCap = CaptureWindowThumb(w.hwnd, true, 1120);
                if (!freshCap.Empty()) {
                    m_fly.outSnap = freshCap;
                    m_liveWindowSnapshots[w.hwnd] = std::move(freshCap);
                    ++m_snapshotRev;
                } else if (auto it = m_liveWindowSnapshots.find(w.hwnd); it != m_liveWindowSnapshots.end()) {
                    m_fly.outSnap = it->second;
                }
                break;
            }
        }
        if (!m_fly.outSnap.Empty()) break;
    }

    if (m_fly.inSnap.Empty() && m_fly.outSnap.Empty()) return false;

    m_fly.progress.Snap(0.0f);
    m_fly.progress.target = 1.0f;
    m_fly.active = true;

    // 关键原生质感修复：先立即刷新左侧台前调度条隐藏正起飞的卡片（绝不留原地分身鬼影），
    // 再以 t=0 (outAlpha=1.0) 1:1 盖住旧窗口并置于最顶层！
    if (m_stripHwnd && IsWindowVisible(m_stripHwnd)) {
        Redraw();
    }
    RedrawFlyOverlay();
    const HWND insertAfter =
        (m_menuOverlayActive && m_menuOverlayHwnd && IsWindow(m_menuOverlayHwnd)) ? m_menuOverlayHwnd : HWND_TOPMOST;
    SetWindowPos(m_flyHwnd, insertAfter, m_monLeftPx, m_monTopPx, m_flyW, m_flyH,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    RequestWake();
    return true;
}

bool StageManager::EnsureFlySurfaceForMonitor(HMONITOR mon) {
    if (!m_flyHwnd || !m_host || m_fullscreenHidden) return false;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return false;

    m_monLeftPx = mi.rcMonitor.left;
    m_monTopPx = mi.rcMonitor.top;
    m_flyW = std::max(320, static_cast<int>(mi.rcMonitor.right - mi.rcMonitor.left));
    m_flyH = std::max(240, static_cast<int>(mi.rcMonitor.bottom - mi.rcMonitor.top));

    if (!m_flySurface) {
        m_flySurface = m_host->CreateDrawingSurface(m_flyW, m_flyH);
        m_flySurfaceW = m_flyW;
        m_flySurfaceH = m_flyH;
        auto sb = m_host->GetCompositor().CreateSurfaceBrush(m_flySurface);
        sb.Stretch(wuc::CompositionStretch::Fill);
        m_flyCanvas.Brush(sb);
    } else if (m_flySurfaceW != m_flyW || m_flySurfaceH != m_flyH) {
        m_flySurface.Resize({m_flyW, m_flyH});
        m_flySurfaceW = m_flyW;
        m_flySurfaceH = m_flyH;
    }
    return true;
}

bool StageManager::AnimateMinimizeToStage(HWND hwnd) {
    if (!m_enabled || m_fullscreenHidden || !m_flyHwnd || !m_host || !hwnd || !IsWindow(hwnd)) return false;

    // 只处理当前台前调度监视器纳管的应用窗口，避免副屏/无关窗口被错误飞向左栏
    const TrackedApp* owner = nullptr;
    for (const auto& a : m_apps) {
        for (const auto& w : a.windows) {
            if (w.hwnd == hwnd) {
                owner = &a;
                break;
            }
        }
        if (owner) break;
    }
    if (!owner) return false;
    // “显示桌面”是整批隐藏，由显示桌面卡片托管，不逐窗飞向左栏（避免多窗同时飞向同一槽位）
    if (m_desktopHiddenKeys.count(owner->key) > 0) return false;

    HMONITOR mon = m_monitor ? m_monitor : MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return false;
    if (m_fly.active) FinishFlySwapAndCommit();
    if (!EnsureFlySurfaceForMonitor(mon)) return false;

    // 外部最小化事件到达时窗口可能已经是 IsIconic：此时用最小化前缓存帧，并沿 WINDOWPLACEMENT 还原真实矩形
    const bool iconic = (IsIconic(hwnd) != FALSE);
    IconBitmap snap;
    RECT wr{};
    bool rectOk = false;
    if (!iconic) {
        snap = CaptureWindowThumb(hwnd, /*allowPrintWindow=*/true, 1120);
        if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
            GetWindowRect(hwnd, &wr);
        }
        rectOk = (wr.right - wr.left >= 60 && wr.bottom - wr.top >= 45);
    }
    if (snap.Empty()) {
        if (auto it = m_liveWindowSnapshots.find(hwnd); it != m_liveWindowSnapshots.end()) snap = it->second;
    }
    if (!rectOk) {
        WINDOWPLACEMENT wp{sizeof(wp)};
        if (GetWindowPlacement(hwnd, &wp)) {
            HMONITOR wmon = MonitorFromRect(&wp.rcNormalPosition, MONITOR_DEFAULTTONEAREST);
            MONITORINFO wmi{};
            wmi.cbSize = sizeof(wmi);
            if (wmon && GetMonitorInfoW(wmon, &wmi)) {
                if ((wp.flags & WPF_RESTORETOMAXIMIZED) != 0 || wp.showCmd == SW_SHOWMAXIMIZED) {
                    wr = wmi.rcWork;
                } else {
                    const int offX = wmi.rcWork.left - wmi.rcMonitor.left;
                    const int offY = wmi.rcWork.top - wmi.rcMonitor.top;
                    wr = {wp.rcNormalPosition.left + offX, wp.rcNormalPosition.top + offY,
                          wp.rcNormalPosition.right + offX, wp.rcNormalPosition.bottom + offY};
                }
                rectOk = (wr.right - wr.left >= 60 && wr.bottom - wr.top >= 45);
            }
        }
    }
    if (snap.Empty() || !rectOk) {
        return false;
    }

    const auto cardIt = std::find_if(m_cards.begin(), m_cards.end(),
                                     [&](const GroupCard& c) { return c.appKey == owner->key; });
    const bool hasCard = (cardIt != m_cards.end());
    const int cardCount =
        hasCard ? static_cast<int>(m_cards.size())
                : std::min(m_maxGroups, static_cast<int>(m_cards.size()) + 1);
    const float targetYDip =
        hasCard ? cardIt->targetYDip : StageFirstCardTopYDip(m_menuBarVisible, cardCount, m_dpiScale, mi);
    constexpr float kCardWDip = 144.0f;
    constexpr float kCardHDip = 104.0f;
    // 落点直接用当前监视器 + 菜单栏偏移现算：左侧条没有卡片或处于自动隐藏时
    // UpdateStripPlacement 不会刷新缓存，沿用旧值会把飞行终点算到屏幕左上角。
    const int stripTopPx =
        mi.rcMonitor.top + static_cast<int>(std::lround((m_menuBarVisible ? 36.0f : 14.0f) * m_dpiScale));
    const int stripLeftPx = mi.rcMonitor.left + static_cast<int>(std::lround(4.0f * m_dpiScale));
    m_stripScreenX = stripLeftPx;
    m_stripScreenY = stripTopPx;
    const float slotLeftPx = static_cast<float>(stripLeftPx - m_monLeftPx) + 14.0f * m_dpiScale;
    const float slotTopPx = static_cast<float>(stripTopPx - m_monTopPx) + targetYDip * m_dpiScale;

    m_fly.outGpuBmp = nullptr;
    m_fly.inGpuBmp = nullptr;
    m_fly.inSnap = {};
    m_fly.outSnap = std::move(snap);
    m_fly.pendingRestoreHwnds.clear();
    m_fly.pendingTargetKey.clear();
    m_fly.launchingKey = owner->key;
    m_fly.shrinkToStage = true;
    m_fly.restoreTriggered = true;  // 最小化单向过渡，没有需要恢复的真实窗口
    m_fly.waitingRestoreCommit = false;
    m_fly.handoffFade = 1.0f;
    m_fly.outStartPx = D2D1::RectF(static_cast<float>(wr.left - m_monLeftPx),
                                   static_cast<float>(wr.top - m_monTopPx),
                                   static_cast<float>(wr.right - m_monLeftPx),
                                   static_cast<float>(wr.bottom - m_monTopPx));
    m_fly.outEndPx = D2D1::RectF(slotLeftPx, slotTopPx, slotLeftPx + kCardWDip * m_dpiScale,
                                 slotTopPx + kCardHDip * m_dpiScale);
    m_fly.progress.Snap(0.0f);
    m_fly.progress.target = 1.0f;
    m_fly.active = true;

    if (!m_fly.outSnap.Empty()) {
        m_liveWindowSnapshots[hwnd] = m_fly.outSnap;
        ++m_snapshotRev;
    }

    SuppressDwmTransitionFor(hwnd);
    // 记录“台前调度收纳”时间戳：Dock 的窗口事件回声（EVENT_SYSTEM_MINIMIZESTART）不会再补播底部沙漏
    m_recentlyMinimizedByStageMs[hwnd] = GetTickCount64();
    m_lastStowedHwnd = hwnd;
    m_lastStowedKey = owner->key;
    // 收缩动画期间这张卡在左侧条隐身（见 Redraw），它“从上一格滑入”的入场弹簧没有观感价值，
    // 却会让动画进行中卡片尚未落到最终槽位，落点交接后再回弹一下。这里直接把它的 y 钉到最终槽位。
    if (auto ait = m_cardAnims.find(owner->key); ait != m_cardAnims.end()) {
        ait->second.yDip.Snap(targetYDip);
        ait->second.yDip.target = targetYDip;
    }
    // 立即把该应用按最终槽位插入左侧条模型，其余卡片同步让位；起飞卡片此刻已在栏目隐身（launchingKey）。
    // 不再等窗口同步（飞行期间被整体跳过），避免“先飞到占位、落点后再整组重排”。
    m_forcedInactiveKey = owner->key;
    RebuildCards();

    // 起飞的卡片在左侧条立即隐身，避免飞行途中与栏内新卡片同时出现“分身”重影
    if (m_stripHwnd && IsWindowVisible(m_stripHwnd)) {
        Redraw();
    }
    RedrawFlyOverlay();
    const HWND insertAfter =
        (m_menuOverlayActive && m_menuOverlayHwnd && IsWindow(m_menuOverlayHwnd)) ? m_menuOverlayHwnd : HWND_TOPMOST;
    SetWindowPos(m_flyHwnd, insertAfter, m_monLeftPx, m_monTopPx, m_flyW, m_flyH,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (!iconic) ShowWindowAsync(hwnd, SW_MINIMIZE);  // 外部最小化事件到达时窗口已是最小化态，无需重复
    m_deferredUpdateAfterFly = true;
    RequestWake();
    return true;
}

bool StageManager::ActivateAppGroup(const std::wstring& appKey, bool addToStage, bool skipFlyAnim,
                                    HWND preferredHwnd) {
    if (appKey.empty() && !preferredHwnd) return false;

    // 新一轮切换：重置收敛式收窗的预算，让异步收窗重试从本次切换起重新计数。
    m_reconcileTries = 0;
    m_lastReconcileMs = 0;

    auto findTargetApp = [&]() -> std::vector<TrackedApp>::iterator {
        if (!appKey.empty()) {
            auto exact = std::find_if(m_apps.begin(), m_apps.end(),
                                      [&](const TrackedApp& a) { return a.key == appKey; });
            if (exact != m_apps.end()) return exact;
        }
        if (preferredHwnd) {
            for (auto iter = m_apps.begin(); iter != m_apps.end(); ++iter) {
                for (const auto& w : iter->windows) {
                    if (w.hwnd == preferredHwnd) return iter;
                }
            }
        }
        if (!appKey.empty()) {
            const std::wstring lowKey = AppResolver::NormalizeLower(appKey);
            for (auto iter = m_apps.begin(); iter != m_apps.end(); ++iter) {
                if (!iter->exePath.empty()) {
                    const std::wstring exeLow = AppResolver::NormalizeLower(iter->exePath);
                    if (exeLow == lowKey || AppResolver::CanonicalAppKey(exeLow) == lowKey) return iter;
                }
                if (!iter->aumid.empty()) {
                    const std::wstring aumidLow = AppResolver::NormalizeLower(iter->aumid);
                    if (aumidLow == lowKey || AppResolver::CanonicalAppKey(aumidLow) == lowKey) return iter;
                }
            }
        }
        return m_apps.end();
    };

    auto it = findTargetApp();
    if (it == m_apps.end()) return false;

    const std::wstring resolvedKey = it->key;
    m_desktopHiddenKeys.erase(resolvedKey);  // 用户从卡片点回该应用，显示桌面托管卡即时退场
    // 该应用被恢复到舞台后不再算“最近收纳”，清掉游标，避免后续重建仍把它当作隐身/待回显卡而残留或抖动。
    if (resolvedKey == m_lastStowedKey) {
        m_lastStowedKey.clear();
        m_lastStowedHwnd = nullptr;
    }

    // 从“已最小化”状态回显时 SW_RESTORE 是异步的：窗口真正可见前，先把它并入回显抑制集
    // （与显示桌面回显 NotifyShowDesktopRestoring 同一套机制）。否则紧随其后的延迟重建会把
    // “仍在恢复、暂未可见”的应用当成“活动组全最小化”补一张卡、挤掉一张真实后台卡，
    // 且恢复后不再收敛——正是用户反馈的“点桌面回显后左侧卡片少一个且不更新”。
    // 窗口一旦可见由 RebuildCards 的 restoring 清理自动摘除；2s 兜底强制解除防永久缺席。
    if (m_enabled && !it->windows.empty()) {
        bool anyVisibleNow = false;
        for (const auto& w : it->windows) {
            if (w.hwnd && IsWindow(w.hwnd) && IsWindowVisible(w.hwnd) && !IsIconic(w.hwnd)) {
                anyVisibleNow = true;
                break;
            }
        }
        if (!anyVisibleNow) {
            m_restoringKeys.insert(resolvedKey);
            m_restoringDeadlineMs = GetTickCount64() + 2000;
            RequestWake();
        }
    }

    // 记录切换前的原前台组键，供激活宽限期抵御刚最小化旧窗口的瞬态前台残留防反弹！
    m_prevActiveKey.clear();
    for (const auto& a : m_apps) {
        if (m_logic.IsActive(a.key) && a.key != resolvedKey) {
            m_prevActiveKey = a.key;
            break;
        }
    }

    bool startedFly = false;
    if (m_enabled && !addToStage && !skipFlyAnim) {
        auto cardIt = std::find_if(m_cards.begin(), m_cards.end(),
                                   [&](const GroupCard& c) { return c.appKey == resolvedKey; });
        if (cardIt != m_cards.end()) {
            const GroupCard clickedCopy = *cardIt;
            startedFly = StartFlySwapTransition(clickedCopy, *it);
        } else if (!m_logic.IsActive(resolvedKey) || (preferredHwnd && IsIconic(preferredHwnd))) {
            // 从 Dock 图标点击非活跃台前调度应用时，同样合成卡片起点播放丝滑 3D 飞入切换！
            // 活动组若只剩最小化窗口（左侧条卡片尚未重建），也从左侧虚拟卡位飞入，避免无动画直接弹出。
            GroupCard synth;
            synth.appKey = it->key;
            synth.appName = it->displayName;
            synth.xDip = 14.0f;
            synth.yDip = 12.0f;
            synth.wDip = 144.0f;
            synth.hDip = 104.0f;
            // 卡片总数受显示上限约束：不在显示列表里的应用，按“循环槽位”合成起点，
            // 保证仍从左侧条对应卡片位置飞入，而不是屏幕左上角或无动画直出。
            // 隐藏卡按“最近使用→最旧”在全部非活动应用里取 1 起排名 rank，起点槽位 = (rank-1) mod 上限：
            // 视觉上等同隐藏卡循环叠在已显示的槽位之后。
            // 例：上限 5、共 13 个应用，倒数第 8 个 → 第 3 个槽位，倒数第 12 个 → 第 2 个槽位。
            int rank = 0;
            int seenInactive = 0;
            for (const auto& k : m_logic.recentOrder) {
                if (m_logic.IsActive(k)) continue;
                ++seenInactive;
                if (k == resolvedKey) {
                    rank = seenInactive;
                    break;
                }
            }
            if (rank <= 0) rank = 1;
            const int maxGroups = std::clamp(m_maxGroups, 1, 8);
            const int slotIdx = (rank - 1) % maxGroups;

            HMONITOR synthMon = m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
            MONITORINFO synthMi{sizeof(synthMi)};
            if (GetMonitorInfoW(synthMon, &synthMi)) {
                // 起点 y 与该槽位实际卡片一致：先按当前可见卡数求整组居中基准，再顺延 slotIdx 个卡距。
                const int visibleCount = std::max(1, static_cast<int>(m_cards.size()));
                const float baseTopDip =
                    StageFirstCardTopYDip(m_menuBarVisible, visibleCount, m_dpiScale, synthMi);
                constexpr float kCardPitchDip = 104.0f + 20.0f;
                synth.yDip = baseTopDip + static_cast<float>(slotIdx) * kCardPitchDip;
                m_stripScreenX = synthMi.rcMonitor.left + static_cast<int>(std::lround(4.0f * m_dpiScale));
                m_stripScreenY =
                    synthMi.rcMonitor.top + static_cast<int>(std::lround((m_menuBarVisible ? 36.0f : 14.0f) * m_dpiScale));
            }
            // 优先用真实窗口快照当飞行缩略图。
            for (const auto& w : it->windows) {
                if (!w.hwnd) continue;
                if (auto sIt = m_liveWindowSnapshots.find(w.hwnd); sIt != m_liveWindowSnapshots.end()) {
                    synth.windowSnap = sIt->second;
                    break;
                }
            }
            // 历史窗口常已最小化、抓不到快照：用应用图标合成一张卡片比例缩略图兜底，
            // 确保仍有一次“从左侧卡片滑出”的动画，而不是无动画直接出现。
            if (synth.windowSnap.Empty()) {
                IconBitmap ico;
                auto icIt = m_iconCache.find(it->key);
                if (icIt != m_iconCache.end()) {
                    ico = icIt->second;
                } else {
                    const std::wstring iconTarget =
                        !it->aumid.empty() ? (L"shell:AppsFolder\\" + it->aumid) : it->exePath;
                    const int iconPx = std::clamp(static_cast<int>(std::lround(48.0f * m_dpiScale)), 48, 128);
                    if (m_useMacIcons) {
                        ico = MacAppIcons::TryRenderForTarget(iconTarget, it->displayName, iconPx);
                    }
                    if (ico.Empty()) {
                        ico = IconExtractor::ExtractForWindow(
                            it->windows.empty() ? nullptr : it->windows.front().hwnd,
                            it->exePath, it->aumid, iconPx);
                    }
                    icIt = m_iconCache.emplace(it->key, std::move(ico)).first;
                    ico = icIt->second;
                }
                const int cardPxW = std::max(2, static_cast<int>(std::lround(synth.wDip * m_dpiScale)));
                const int cardPxH = std::max(2, static_cast<int>(std::lround(synth.hDip * m_dpiScale)));
                IconBitmap composed = ComposeIconCardBitmap(ico, cardPxW, cardPxH);
                if (!composed.Empty()) synth.windowSnap = std::move(composed);
            }
            startedFly = StartFlySwapTransition(synth, *it);
        }
    }

    if (m_enabled) {
        m_pendingActiveKey = resolvedKey;
        // 放宽激活宽限期至 1600ms，防止 Electron / 微信 / 游戏客户端切换恢复时被中途误判未聚焦而秒收回！
        m_activationGraceUntilMs = GetTickCount64() + 1600;
        m_logic.ActivateGroup(resolvedKey, addToStage);
    }

    if (startedFly) {
        // 抑制目标窗口的 Windows 原生恢复动画，延后到飞入进度达到 84% 时再在 1:1 遮罩下方零闪烁恢复真窗口！
        for (HWND h : m_fly.pendingRestoreHwnds) {
            SuppressDwmTransitionFor(h);
        }
        // 在 m_flyHwnd 已 100% 不透明覆盖旧窗口后，静默无闪烁最小化旧舞台窗口
        ApplyStageVisibility();
        // 保持 m_flyHwnd 压过 m_stripHwnd（若菜单栏下拉激活则严格退居菜单下方），不在此刻重建卡片避免闪跳
        if (m_flyHwnd) {
            const HWND insertAfter =
                (m_menuOverlayActive && m_menuOverlayHwnd && IsWindow(m_menuOverlayHwnd)) ? m_menuOverlayHwnd : HWND_TOPMOST;
            SetWindowPos(m_flyHwnd, insertAfter, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
        m_deferredUpdateAfterFly = true;
        RequestWake();
        return true;
    }

    HWND primaryToActivate = (preferredHwnd && IsWindow(preferredHwnd)) ? preferredHwnd : nullptr;
    for (size_t i = 0; i < it->windows.size(); ++i) {
        const auto& w = it->windows[i];
        if (w.hwnd && IsWindow(w.hwnd)) {
            m_minimizedByUs.erase(w.hwnd);
            if (!primaryToActivate && i == 0) primaryToActivate = w.hwnd;
            if (w.hwnd != primaryToActivate && IsIconic(w.hwnd)) {
                ShowWindowAsync(w.hwnd, SW_RESTORE);
            }
        }
    }
    if (primaryToActivate && IsWindow(primaryToActivate)) {
        Launcher::ActivateWindow(primaryToActivate);
    }

    if (m_enabled) {
        ApplyStageVisibility();
        RebuildCards();
        NudgeActiveStageWindowsAwayFromStrip();
        CheckAutoHide();
        RequestWake();
    }
    return true;
}

void StageManager::ApplyStageVisibility() {
    if (!m_enabled || m_apps.size() <= 1) return;

    const ULONGLONG now = GetTickCount64();

    if (!m_fly.active) {
        for (const auto& app : m_apps) {
            if (!m_logic.IsActive(app.key)) continue;
            for (const auto& w : app.windows) {
                if (!w.hwnd || !IsWindow(w.hwnd)) continue;
                if (m_minimizedByUs.erase(w.hwnd) > 0 && IsIconic(w.hwnd)) {
                    SuppressDwmTransitionFor(w.hwnd);
                    ShowWindowAsync(w.hwnd, SW_RESTORE);
                }
            }
        }
    }

    HMONITOR stageMon = m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    for (const auto& app : m_apps) {
        if (m_logic.IsActive(app.key)) continue;
        // BUG 2 铁律防线：刚打开处于 1200ms 激活宽限期的新窗口绝不立即自动最小化收回，等待其自然完成前台交接！
        if (m_logic.IsProtectedNewWindow(app.key, now)) continue;
        for (const auto& w : app.windows) {
            if (!w.hwnd || !IsWindow(w.hwnd)) continue;
            if (MonitorFromWindow(w.hwnd, MONITOR_DEFAULTTONEAREST) != stageMon) continue;
            if (!IsIconic(w.hwnd) && IsWindowVisible(w.hwnd)) {
                if (m_liveWindowSnapshots.find(w.hwnd) == m_liveWindowSnapshots.end()) {
                    IconBitmap cap = CaptureWindowThumb(w.hwnd, /*allowPrintWindow=*/false, 520);
                    if (!cap.Empty()) {
                        m_liveWindowSnapshots[w.hwnd] = std::move(cap);
                        ++m_snapshotRev;
                    }
                }
                SuppressDwmTransitionFor(w.hwnd);
                m_recentlyMinimizedByStageMs[w.hwnd] = now;
                ShowWindowAsync(w.hwnd, SW_MINIMIZE);
                m_minimizedByUs.insert(w.hwnd);
            }
        }
    }

    for (auto it = m_minimizedByUs.begin(); it != m_minimizedByUs.end();) {
        if (!*it || !IsWindow(*it)) it = m_minimizedByUs.erase(it);
        else ++it;
    }
    for (auto it = m_recentlyMinimizedByStageMs.begin(); it != m_recentlyMinimizedByStageMs.end();) {
        if (!IsWindow(it->first) || now - it->second > 4000) it = m_recentlyMinimizedByStageMs.erase(it);
        else ++it;
    }
    SyncGlobalHiddenSet(m_minimizedByUs);

    // BUG-P1-31 修复：非 FlySwap 路径最小化/恢复后短延时恢复 DWMWA_TRANSITIONS_FORCEDISABLED，严禁永久泄露
    if (!m_fly.active && !m_dwmSuppressedHwnds.empty()) {
        if (m_stripHwnd && IsWindow(m_stripHwnd)) {
            SetTimer(m_stripHwnd, kTimerRestoreDwmTransitions, 180, nullptr);
        } else {
            RestoreAllDwmTransitions();
        }
    }
}

// 收敛式收窗（根治“已经缩成卡片，但大窗口还留着”）：左侧条里已经有一张卡的应用，
// 若它的窗口此刻仍在本监视器上可见且未最小化，就再次强制收起，直到“有卡即已收窗”一致为止。
// 单独兜底的原因：ApplyStageVisibility 的收纳是异步的 ShowWindowAsync(SW_MINIMIZE)，且会跳过“新窗口保护期”；
// 而 RebuildCards 只看逻辑是否非活动就建卡，不校验窗口是否真的已最小化，于是快速切屏 / 飞入交棒把上一个
// 目标窗口重新激活后，就会残留“卡片在、大窗口也在”。这里按 150ms 逐窗节流重试，异步收窗落地后自动停止。
bool StageManager::ReconcileStageWindowVisibility() {
    if (!m_enabled || m_cards.empty()) return false;
    HMONITOR stageMon = m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    std::unordered_set<std::wstring> cardKeys;
    cardKeys.reserve(m_cards.size() * 2 + 1);
    for (const auto& c : m_cards) cardKeys.insert(c.appKey);

    const ULONGLONG now = GetTickCount64();
    bool issued = false;
    for (auto& app : m_apps) {
        if (cardKeys.find(app.key) == cardKeys.end()) continue;       // 只处理“已经有卡片”的应用
        if (m_logic.IsActive(app.key)) continue;                      // 活动应用不收起
        if (m_restoringKeys.count(app.key) > 0) continue;             // 正在从显示桌面/最小化回显
        if (m_logic.IsProtectedNewWindow(app.key, now)) continue;     // 新开窗口保护期内不硬收，避免开窗即缩的闪烁
        if (m_fly.active && app.key == m_fly.launchingKey) continue;  // 正在飞入/飞出的目标交给过渡动画处理
        for (const auto& w : app.windows) {
            if (!w.hwnd || !IsWindow(w.hwnd)) continue;
            if (MonitorFromWindow(w.hwnd, MONITOR_DEFAULTTONEAREST) != stageMon) continue;
            if (IsIconic(w.hwnd) || !IsWindowVisible(w.hwnd)) continue;
            auto rmm = m_recentlyMinimizedByStageMs.find(w.hwnd);
            if (rmm != m_recentlyMinimizedByStageMs.end() && now - rmm->second < 150) continue;  // 刚发过收起指令，等异步落地
            if (m_liveWindowSnapshots.find(w.hwnd) == m_liveWindowSnapshots.end()) {
                IconBitmap cap = CaptureWindowThumb(w.hwnd, /*allowPrintWindow=*/false, 520);
                if (!cap.Empty()) {
                    m_liveWindowSnapshots[w.hwnd] = std::move(cap);
                    ++m_snapshotRev;
                }
            }
            SuppressDwmTransitionFor(w.hwnd);
            m_recentlyMinimizedByStageMs[w.hwnd] = now;
            ShowWindowAsync(w.hwnd, SW_MINIMIZE);
            m_minimizedByUs.insert(w.hwnd);
            issued = true;
        }
    }
    if (issued) SyncGlobalHiddenSet(m_minimizedByUs);
    return issued;
}

void StageManager::RebuildCards() {
    if (!m_enabled || !m_stripHwnd || !m_host || !m_gfx) {
        m_cards.clear();
        m_hoverIndex = -1;
        m_lastCardsSig.clear();
        return;
    }
    // 显示桌面回显是异步 SW_RESTORE：窗口真正可见（非 IsIconic）之前继续保持“不建卡”抑制，
    // 否则会把仍在恢复中的应用当成刚被最小化而补卡，挤掉其它卡片。2s 兜底后强制解除，防止永久缺席。
    if (!m_restoringKeys.empty()) {
        if (m_restoringDeadlineMs != 0 && GetTickCount64() >= m_restoringDeadlineMs) {
            m_restoringKeys.clear();
            m_restoringDeadlineMs = 0;
        } else {
            for (auto rk = m_restoringKeys.begin(); rk != m_restoringKeys.end();) {
                bool visibleNow = false;
                for (const auto& app : m_apps) {
                    if (app.key != *rk) continue;
                    for (const auto& w : app.windows) {
                        if (w.hwnd && IsWindow(w.hwnd) && IsWindowVisible(w.hwnd) && !IsIconic(w.hwnd)) {
                            visibleNow = true;
                            break;
                        }
                    }
                    break;
                }
                if (visibleNow) rk = m_restoringKeys.erase(rk);
                else ++rk;
            }
            // 仍有窗口未落地（异步 SW_RESTORE 尚在进行）：排一次短延迟复检，窗口一经可见即解除抑制并
            // 按最新可见性收敛卡片集合；避免“回显后少一张卡且不再更新”。由 m_restoringDeadlineMs 兜底终止。
            if (!m_restoringKeys.empty() && m_desktopHiddenRebuildDueMs == 0) {
                m_desktopHiddenRebuildDueMs = GetTickCount64() + 120;
            }
            if (m_restoringKeys.empty()) m_restoringDeadlineMs = 0;
        }
    }

    // 多取一些候选（多取 8 个），以便在下面过滤掉重复/失效键后仍能补足上限；
    // InactiveGroups 仅做“排序取前 N”，不感知应用是否真有窗口，重复键会白占名额。
    auto inactiveKeys = m_logic.InactiveGroups(m_maxGroups + 8);
    // 收缩动画一开始就预放行正在收纳的应用：此刻窗口可能尚未报告 IsIconic，窗口同步也被飞行期间跳过，
    // 若不预先建卡，卡片会等到落点后才出现并整组重排（“落点后又跳一下”）。这里把它并入非活动列表，
    // 后续的“钉到首位 + 上限截断”会把它放到最终槽位，其余卡片同时让位。
    if (m_fly.active && m_fly.shrinkToStage && !m_forcedInactiveKey.empty() &&
        std::find(inactiveKeys.begin(), inactiveKeys.end(), m_forcedInactiveKey) == inactiveKeys.end()) {
        inactiveKeys.insert(inactiveKeys.begin(), m_forcedInactiveKey);
    }
    // 显示桌面藏下去、但台前调度仍视为活动的应用：补进卡片列表，用户可点卡恢复。
    // 仅当该应用所有窗口都已最小化才补卡，避免给仍在桌面的应用多画一张卡。
    // 这批卡片要优先占用显示名额（插到最前），否则在卡片已满时会被上限直接截掉，
    // 点桌面藏下去的窗口就会没有卡片、回显时左侧条闪一下。
    std::vector<std::wstring> desktopHiddenCards;
    for (auto it = m_desktopHiddenKeys.begin(); it != m_desktopHiddenKeys.end();) {
        auto appIt = std::find_if(m_apps.begin(), m_apps.end(),
                                  [&](const TrackedApp& a) { return a.key == *it; });
        if (appIt == m_apps.end()) {
            it = m_desktopHiddenKeys.erase(it);
            continue;
        }
        bool anyVisible = false;
        for (const auto& w : appIt->windows) {
            if (w.hwnd && IsWindow(w.hwnd) && IsWindowVisible(w.hwnd) && !IsIconic(w.hwnd)) {
                anyVisible = true;
                break;
            }
        }
        if (!anyVisible && !m_restoringKeys.count(*it) &&
            std::find(inactiveKeys.begin(), inactiveKeys.end(), *it) == inactiveKeys.end())
            desktopHiddenCards.push_back(*it);
        ++it;
    }
    for (auto it = desktopHiddenCards.rbegin(); it != desktopHiddenCards.rend(); ++it) {
        inactiveKeys.insert(inactiveKeys.begin(), *it);
    }

    // macOS 台前调度：活动应用的全部窗口都被最小化时，应用离开舞台、缩略图仍留在左侧最近应用条。
    // 保留 activeKeys 以免打乱舞台选择状态机，仅在左侧条补一张卡，供点击/Dock 恢复时从左侧飞入。
    {
        const ULONGLONG now = GetTickCount64();
        std::vector<std::wstring> minimizedActiveKeys;
        for (const auto& activeKey : m_logic.activeKeys) {
            if (std::find(inactiveKeys.begin(), inactiveKeys.end(), activeKey) != inactiveKeys.end()) continue;
            if (m_restoringKeys.count(activeKey) > 0) continue;  // 正在从显示桌面回显，卡片先撤下避免闪动
            if (m_logic.IsProtectedNewWindow(activeKey, now)) continue;  // 新开窗口尚未拿到前台时不要误补“最小化卡片”
            auto appIt = std::find_if(m_apps.begin(), m_apps.end(),
                                      [&](const TrackedApp& a) { return a.key == activeKey; });
            if (appIt == m_apps.end() || appIt->windows.empty()) continue;
            bool anyVisible = false;
            for (const auto& w : appIt->windows) {
                if (w.hwnd && IsWindow(w.hwnd) && !IsIconic(w.hwnd) && IsWindowVisible(w.hwnd)) {
                    anyVisible = true;
                    break;
                }
            }
            if (!anyVisible) minimizedActiveKeys.push_back(activeKey);
        }
        // 最近退场的应用排在最上，与 macOS 左侧条“最近使用在上”的顺序一致
        for (auto it = minimizedActiveKeys.rbegin(); it != minimizedActiveKeys.rend(); ++it) {
            inactiveKeys.insert(inactiveKeys.begin(), *it);
        }
    }

    // 兜底：刚被收纳进左栏的应用，若窗口同步延迟把它仍判为活动组（如新开窗口保护期），
    // 只要其窗口确实都已最小化，也保留一张可点回的卡片，避免落点后卡片突然消失。
    if (!m_lastStowedKey.empty() &&
        std::find(inactiveKeys.begin(), inactiveKeys.end(), m_lastStowedKey) == inactiveKeys.end()) {
        auto appIt = std::find_if(m_apps.begin(), m_apps.end(),
                                  [&](const TrackedApp& a) { return a.key == m_lastStowedKey; });
        if (appIt != m_apps.end() && !appIt->windows.empty()) {
            bool anyVisible = false;
            for (const auto& w : appIt->windows) {
                if (w.hwnd && IsWindow(w.hwnd) && IsWindowVisible(w.hwnd) && !IsIconic(w.hwnd)) {
                    anyVisible = true;
                    break;
                }
            }
            if (!anyVisible) inactiveKeys.insert(inactiveKeys.begin(), m_lastStowedKey);
        }
    }

    // 本次收纳的应用固定排首位：飞入动画的落点按“第一张卡片槽位”预测，
// 若真实排序把它放到后面，动画结束后卡片会被重排下移，出现“先偏高再落下”的跳变。
    // 仅在“收缩动画进行中”才钉首位：动画落点需要它对齐。动画结束后改由 recentOrder 自然排序，
    // 否则它会被永久钉在首位，快速切屏时每次重建都整组重排（“卡片位置时好时坏”的主因之一）。
    if (m_fly.active && m_fly.shrinkToStage && !m_lastStowedKey.empty()) {
        auto pin = std::find(inactiveKeys.begin(), inactiveKeys.end(), m_lastStowedKey);
        if (pin != inactiveKeys.end() && pin != inactiveKeys.begin()) {
            std::wstring key = std::move(*pin);
            inactiveKeys.erase(pin);
            inactiveKeys.insert(inactiveKeys.begin(), std::move(key));
        }
    }

    // 关键修复：按“能真正建成卡片的应用”过滤并去重后，再截到上限。
    // 否则 recentOrder 里的重复键（同一应用出现两次）或已无存活窗口的失效键会白占名额，
    // 使左侧条实际卡片数比设置上限少一张、且每次重建都少（即用户反馈的“少一个且不更新”）。
    {
        std::vector<std::wstring> finalKeys;
        finalKeys.reserve(inactiveKeys.size());
        std::unordered_set<std::wstring> keptApps;
        for (const auto& key : inactiveKeys) {
            auto it = std::find_if(m_apps.begin(), m_apps.end(),
                                   [&](const TrackedApp& a) { return a.key == key; });
            if (it == m_apps.end() || it->windows.empty()) continue;
            bool alive = false;
            for (const auto& w : it->windows) {
                if (w.hwnd && IsWindow(w.hwnd)) { alive = true; break; }
            }
            if (!alive) continue;
            if (!keptApps.insert(it->key).second) continue;  // 同一应用只保留一张卡
            finalKeys.push_back(it->key);
            if (m_maxGroups > 0 && static_cast<int>(finalKeys.size()) >= m_maxGroups) break;
        }
        inactiveKeys.swap(finalKeys);
    }

    if (inactiveKeys.empty()) {
        m_cards.clear();
        m_hoverIndex = -1;
        m_lastCardsSig.clear();
        m_stripShownOnce = false;
        ShowWindow(m_stripHwnd, SW_HIDE);
        if (m_triggerHwnd) ShowWindow(m_triggerHwnd, SW_HIDE);
        return;
    }

    // 沉降防抖（针对「后台数量减少 → 整组卡片上下抖」的固定复现）：
    // 当本次集合是「纯删除」（⊆ 当前卡片集合、数量变少、且无新增键）时，先暂缓 220ms 再应用重排，
    // 等集合稳定后再一次性重排，避免 5→4→5 这种来回跳动的瞬时拓扑变化把整组卡片推上去又弹回来。
    // 新增卡片（hasNewKey）立即应用，不延迟，保证新窗口快速出现，也不会卡死。
    {
        std::unordered_set<std::wstring> newSet;
        newSet.reserve(inactiveKeys.size() * 2 + 1);
        for (const auto& k : inactiveKeys) newSet.insert(k);
        bool pureRemoval = false;
        if (!m_cards.empty()) {
            std::unordered_set<std::wstring> curSet;
            curSet.reserve(m_cards.size() * 2 + 1);
            for (const auto& c : m_cards) curSet.insert(c.appKey);
            bool hasNewKey = false;
            for (const auto& k : newSet) {
                if (curSet.find(k) == curSet.end()) { hasNewKey = true; break; }
            }
            pureRemoval = !hasNewKey && newSet.size() < curSet.size();
            if (pureRemoval) {
                // 若被移除的卡片对应“应用被恢复/激活”（不再是后台最小化），这是用户直接操作的结果，
                // 必须立即生效，不能被 220ms 纯删除沉降防抖拖延，否则卡片会残留、延迟消失并导致左侧条闪动。
                bool activationRemoval = false;
                for (const auto& c : m_cards) {
                    if (newSet.find(c.appKey) == newSet.end() && m_logic.IsActive(c.appKey)) {
                        activationRemoval = true;
                        break;
                    }
                }
                if (!activationRemoval) {
                    const uint64_t nowMs = GetTickCount64();
                    if (m_removalSettleStartMs == 0) m_removalSettleStartMs = nowMs;
                    if (nowMs - m_removalSettleStartMs < 220) return;  // 暂缓纯删除重排
                }
            }
        }
        m_removalSettleStartMs = 0;
    }

    // 增量脏检查（BUG 1 核心修复）：移除每 1.8s 跳变的 m_snapshotRev！
    // 仅当卡片拓扑、窗口句柄、DPI 或图标模式真正变更时才重排卡片；快照更新走原位纹理刷新，0 重建、0 闪烁！
    std::wstring nextSig;
    nextSig.reserve(256);
    nextSig += std::to_wstring(static_cast<int>(std::lround(m_dpiScale * 100.0f)));
    nextSig += m_useMacIcons ? L"|M|" : L"|W|";
    nextSig += m_menuBarVisible ? L"B1|" : L"B0|";
    for (const auto& key : inactiveKeys) {
        auto it = std::find_if(m_apps.begin(), m_apps.end(),
                               [&](const TrackedApp& a) { return a.key == key; });
        if (it == m_apps.end() || it->windows.empty()) continue;
        nextSig += key;
        nextSig += L":";
        for (const auto& w : it->windows) {
            if (w.hwnd && IsWindow(w.hwnd)) {
                nextSig += std::to_wstring(reinterpret_cast<uintptr_t>(w.hwnd));
                nextSig += L",";
            }
        }
        nextSig += L";";
    }
    if (nextSig == m_lastCardsSig && !m_cards.empty() && m_surface) {
        return;
    }
    m_lastCardsSig = std::move(nextSig);

    std::wstring prevHoverKey;
    if (m_hoverIndex >= 0 && static_cast<size_t>(m_hoverIndex) < m_cards.size()) {
        prevHoverKey = m_cards[m_hoverIndex].appKey;
    }
    // 变动前的卡键序列，用于判断新卡是“把已有卡挤下去”还是“顶替空出的槽位”
    std::vector<std::wstring> oldKeysForEntry;
    oldKeysForEntry.reserve(m_cards.size());
    for (const auto& oc : m_cards) oldKeysForEntry.push_back(oc.appKey);
    m_cards.clear();
    m_hoverIndex = -1;

    constexpr float kLeftPad = 14.0f;
    constexpr float kCardW = 144.0f;
    constexpr float kCardH = 104.0f;
    constexpr float kCardGap = 20.0f;

    // BUG 1 根治上下闪烁：采用与显示器可用高度匹配的稳定固定透明画布（透明空白区经 WM_NCHITTEST 自动穿透），
    // 增删卡片时绝不 Resize m_surface 或跳变窗口 stripY，全由卡片内部 yDip 弹簧在画布内顺滑居中移动！
    HMONITOR mon = m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    const float topOffsetDip = m_menuBarVisible ? 36.0f : 14.0f;
    const float monHDip = static_cast<float>(mi.rcMonitor.bottom - mi.rcMonitor.top) / m_dpiScale;
    const float availHDip = std::max(260.0f, monHDip - topOffsetDip - 82.0f);
    m_canvasHDip = availHDip;

    size_t validCardCount = 0;
    for (const auto& key : inactiveKeys) {
        auto it = std::find_if(m_apps.begin(), m_apps.end(),
                               [&](const TrackedApp& a) { return a.key == key; });
        if (it == m_apps.end() || it->windows.empty()) continue;
        bool hasAlive = false;
        for (const auto& w : it->windows) {
            if (w.hwnd && IsWindow(w.hwnd)) {
                hasAlive = true;
                break;
            }
        }
        if (hasAlive) ++validCardCount;
    }
    // 整组垂直居中到「整屏」：以屏幕物理中心为基准（而非仅居中在“菜单栏下方~程序坞上方”这块画布内）。
    // 与“最小化飞向左侧条”动画共用同一套定位算法，保证终帧落点与卡片实际位置一致。
    float startTopDip = StageFirstCardTopYDip(m_menuBarVisible, static_cast<int>(validCardCount), m_dpiScale, mi);

    const int iconPx = std::clamp(static_cast<int>(std::lround(48.0f * m_dpiScale)), 48, 128);
    float curY = startTopDip;
    std::unordered_set<std::wstring> aliveKeys;

    for (const auto& key : inactiveKeys) {
        // 防御：同一 appKey 若重复出现在 inactiveKeys，只建一张卡，避免两张卡共用同一个 anim 弹簧对象、
        // 目标被反复覆盖而导致整组上下抖动（日志曾出现 antumi 重复）。
        if (aliveKeys.find(key) != aliveKeys.end()) continue;
        auto it = std::find_if(m_apps.begin(), m_apps.end(),
                               [&](const TrackedApp& a) { return a.key == key; });
        if (it == m_apps.end() || it->windows.empty()) continue;

        GroupCard card;
        card.appKey = it->key;
        card.appName = it->displayName;
        card.exePath = it->exePath;
        card.aumid = it->aumid;
        for (const auto& w : it->windows) {
            if (w.hwnd && IsWindow(w.hwnd)) card.hwnds.push_back(w.hwnd);
        }
        if (card.hwnds.empty()) continue;

        if (auto sIt = m_liveWindowSnapshots.find(card.hwnds[0]); sIt != m_liveWindowSnapshots.end()) {
            card.windowSnap = sIt->second;
        }
        if (card.hwnds.size() > 1) {
            if (auto bIt = m_liveWindowSnapshots.find(card.hwnds[1]); bIt != m_liveWindowSnapshots.end()) {
                card.backWindowSnap = bIt->second;
            }
        }

        auto icIt = m_iconCache.find(it->key);
        if (icIt == m_iconCache.end()) {
            const std::wstring target =
                !it->aumid.empty() ? (L"shell:AppsFolder\\" + it->aumid) : it->exePath;
            IconBitmap ico;
            if (m_useMacIcons) {
                ico = MacAppIcons::TryRenderForTarget(target, it->displayName, iconPx);
            }
            if (ico.Empty()) {
                ico = IconExtractor::ExtractForWindow(card.hwnds[0], it->exePath, it->aumid, iconPx);
            }
            icIt = m_iconCache.emplace(it->key, std::move(ico)).first;
        }
        card.appIcon = icIt->second;

        auto& anim = m_cardAnims[card.appKey];
        if (!anim.initialized) {
            // 修复“第1/2张之间空隙忽大忽小的抖动”：新卡若插入到已有卡之前（entryIdx < 变动前卡数），
            // 不要瞬间站到该槽（会让被挤下去的原卡与它叠着穿过），而是从上方“一格”滑入；
            // 被挤下去的原卡同向同步下滑，两者始终相差一个槽距、绝不横向穿越重叠。
            const size_t entryIdx = m_cards.size();
            const float pitch = kCardH + kCardGap;
            // 仅当“该槽位原来那张卡仍在本卡集中（即被挤到后面）”时才从上方一格滑入，
            // 这样它与下移的原卡始终相差一格、不穿越；若只是顶替空槽（原卡已不在），直接就位，避免多滑一格造成的大空隙。
            bool pushDown = false;
            if (entryIdx < oldKeysForEntry.size() && oldKeysForEntry[entryIdx] != card.appKey) {
                pushDown = std::find(inactiveKeys.begin(), inactiveKeys.end(), oldKeysForEntry[entryIdx]) != inactiveKeys.end();
            }
            const bool snapStowed = (card.appKey == m_lastStowedKey);
            const float startY = (pushDown && !snapStowed) ? (curY - pitch) : curY;
            anim.yDip.Snap(startY);
            anim.yDip.target = curY;
            anim.hover.Snap(0.0f);
            anim.hover.target = 0.0f;
            anim.appear.Snap(1.0f);
            anim.appear.target = 1.0f;
            anim.initialized = true;
        } else {
            anim.yDip.target = curY;
            anim.appear.target = 1.0f;
        }
        aliveKeys.insert(card.appKey);

        card.xDip = kLeftPad;
        card.targetYDip = curY;
        card.yDip = anim.yDip.value;
        card.wDip = kCardW;
        card.hDip = kCardH;
        card.hoverVal = anim.hover.value;
        card.appearVal = anim.appear.value;
        curY += kCardH + kCardGap;
        m_cards.push_back(std::move(card));
    }

    for (auto it = m_cardAnims.begin(); it != m_cardAnims.end();) {
        if (aliveKeys.find(it->first) == aliveKeys.end()) it = m_cardAnims.erase(it);
        else ++it;
    }

    if (m_cards.empty()) {
        ShowWindow(m_stripHwnd, SW_HIDE);
        if (m_triggerHwnd) ShowWindow(m_triggerHwnd, SW_HIDE);
        return;
    }

    if (!prevHoverKey.empty() && m_pointerOverStrip) {
        for (size_t i = 0; i < m_cards.size(); ++i) {
            if (m_cards[i].appKey == prevHoverKey) {
                m_hoverIndex = static_cast<int>(i);
                break;
            }
        }
    }

    const float totalW = kCardW + kLeftPad + 28.0f;
    const float totalH = std::max(m_canvasHDip, curY + 16.0f);
    m_winW = std::max(120, static_cast<int>(std::ceil(totalW * m_dpiScale)));
    m_winH = std::max(260, static_cast<int>(std::ceil(totalH * m_dpiScale)));

    if (!m_surface) {
        m_surface = m_host->CreateDrawingSurface(m_winW, m_winH);
        m_surfaceW = m_winW;
        m_surfaceH = m_winH;
        auto sb = m_host->GetCompositor().CreateSurfaceBrush(m_surface);
        sb.Stretch(wuc::CompositionStretch::Fill);
        m_canvas.Brush(sb);
    } else if (m_surfaceW != m_winW || m_surfaceH != m_winH) {
        m_surface.Resize({m_winW, m_winH});
        m_surfaceW = m_winW;
        m_surfaceH = m_winH;
    }

    if (m_gfx->DWriteFactory() && (!m_badgeFmt || !m_tipFmt || std::fabs(m_textFmtDpi - m_dpiScale) > 0.01f)) {
        m_textFmtDpi = m_dpiScale;
        m_badgeFmt = FontManager::CreateTextFormat(m_gfx->DWriteFactory(), 10.0f * m_dpiScale,
                                                   DWRITE_FONT_WEIGHT_BOLD);
        if (m_badgeFmt) {
            m_badgeFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            m_badgeFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        m_tipFmt = FontManager::CreateTextFormat(m_gfx->DWriteFactory(), 11.0f * m_dpiScale,
                                                 DWRITE_FONT_WEIGHT_SEMI_BOLD);
        if (m_tipFmt) {
            m_tipFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            m_tipFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    }

    // 先提交新帧画面，再更新窗口位置与显示（彻底消除几何改变早于重绘的 1 帧空闪！）
    Redraw();
    UpdateStripPlacement();
    RequestWake();
}

bool StageManager::Step(float dt) {
    if (!m_enabled || m_fullscreenHidden) return false;

    const float safeDt = mathx::Clamp(dt, 0.0005f, 0.045f);
    bool animating = false;

    // 0. 壁纸藏窗的异步最小化落地后补建左侧条卡片（见 NotifyShowDesktopHidden）。
    // 截止前保持帧循环唤醒，确保补建一定发生，而不是等下一次随机的窗口同步。
    if (m_desktopHiddenRebuildDueMs != 0) {
        if (GetTickCount64() >= m_desktopHiddenRebuildDueMs) {
            m_desktopHiddenRebuildDueMs = 0;
            RebuildCards();
        }
        animating = true;
    }

    // 0.5 收敛式收窗持续推进：卡片已显示但对应窗口仍未真正最小化时（快速切屏 / 异步收窗 / 飞入交棒残留），
    // 每 100ms 重试一次，单次切换内最多 24 次，收窗落地即停；避免“卡片在、大窗口也在”。
    if (!m_cards.empty()) {
        const ULONGLONG nowRec = GetTickCount64();
        if (nowRec - m_lastReconcileMs >= 100) {
            const int beforeTries = m_reconcileTries;
            if (m_reconcileTries < 24) {
                if (ReconcileStageWindowVisibility()) ++m_reconcileTries;
                else m_reconcileTries = 0;
            }
            if (m_reconcileTries != beforeTries) {
                m_lastReconcileMs = nowRec;
                animating = true;
            }
        } else if (m_reconcileTries > 0) {
            animating = true;  // 节流窗口内保持帧循环，尽快重试收窗
        }
    }
    const SpringParams hoverSp = SpringParams::FromResponse(0.18f, 0.84f);
    // 纵向重排/入场改为更柔的弹簧（响应 0.34、阻尼 0.92）：数量增减时整组 62 DIP 的重心迁移平滑滑过去，
// 不再“一下到位”的硬跳，效果保留垂直居中。
    const SpringParams moveSp = SpringParams::FromResponse(0.34f, 0.92f);
    const SpringParams slideSp = SpringParams::FromResponse(0.24f, 0.90f);
    const SpringParams dimSp = SpringParams::FromResponse(0.16f, 0.92f);

    // 1. 步进左侧 3D 卡片悬停、重排与入场弹簧
    bool stripDirty = false;
    for (size_t i = 0; i < m_cards.size(); ++i) {
        auto& c = m_cards[i];
        auto& anim = m_cardAnims[c.appKey];
        anim.hover.target = (!m_menuOverlayActive && static_cast<int>(i) == m_hoverIndex) ? 1.0f : 0.0f;
        anim.yDip.target = c.targetYDip;

        // 收缩动画期间，正被收纳的那张卡在栏目里隐身（由飞行层代表），它自身的重排/入场弹簧没有观感价值，
        // 却会让它在落点交接时还没到位（曾出现 yDip 比目标高一整格的“先更靠上再落下”）。这里每帧把它钉死在目标槽位。
        if (m_fly.active && m_fly.shrinkToStage && !m_fly.waitingRestoreCommit && !m_lastStowedKey.empty() &&
            c.appKey == m_lastStowedKey) {
            anim.yDip.Snap(c.targetYDip);
            anim.appear.Snap(1.0f);
            c.yDip = c.targetYDip;
            c.appearVal = 1.0f;
            stripDirty = true;
            animating = true;
            continue;
        }

        const bool m1 = anim.hover.Step(safeDt, hoverSp, 0.002f);
        const bool m2 = anim.yDip.Step(safeDt, moveSp, 0.04f);
        const bool m3 = anim.appear.Step(safeDt, moveSp, 0.003f);
        if (m1 || m2 || m3) {
            c.hoverVal = anim.hover.value;
            c.yDip = anim.yDip.value;
            c.appearVal = anim.appear.value;
            stripDirty = true;
            animating = true;
        }
    }

    // 2. 步进左侧台前调度条自动收起/滑出弹性抽屉动画 + 菜单弹出时的柔化退让透明度
    m_stripHideProgress.target = m_stripHiddenByAutoHide ? 1.0f : 0.0f;
    m_menuDimOpacity.target = m_menuOverlayActive ? 0.42f : 1.0f;
    const bool slideMoving = m_stripHideProgress.Step(safeDt, slideSp, 0.002f);
    const bool dimMoving = m_menuDimOpacity.Step(safeDt, dimSp, 0.003f);
    if (slideMoving || dimMoving) {
        animating = true;
        const float slidePx = -m_stripHideProgress.value * static_cast<float>(m_winW + 12);
        const float baseOp = mathx::Clamp(1.0f - m_stripHideProgress.value * 1.1f, 0.0f, 1.0f);
        if (m_canvas) {
            m_canvas.Offset({slidePx, 0.0f, 0.0f});
            m_canvas.Opacity(mathx::Clamp(baseOp * m_menuDimOpacity.value, 0.0f, 1.0f));
        }
        if (m_stripHideProgress.value >= 0.992f && m_stripHiddenByAutoHide) {
            m_stripShownOnce = false;
            if (m_stripHwnd) ShowWindow(m_stripHwnd, SW_HIDE);
        }
    }

    if (stripDirty && !m_cards.empty() && m_stripHideProgress.value < 0.99f) {
        Redraw();
    }

    // 3. 步进 120~240Hz 全屏 3D 舞台零闪烁双向飞入飞出切换动画 + 精准交棒状态机
    if (m_fly.active) {
        if (!m_fly.waitingRestoreCommit) {
            // 采用高阻尼临界弹簧（无过冲抖动，响应 ~0.30s），在 120~240Hz 显示器上极其顺滑
            const SpringParams flySp = SpringParams::FromResponse(0.30f, 0.96f);
            const bool flyMoving = m_fly.progress.Step(safeDt, flySp, 0.002f);

            // 当新舞台已滑入至目标位置 >= 88% 时，在 100% 不透明遮罩正下方静默恢复真实窗口（杜绝早期弹出闪烁！）
            if (!m_fly.restoreTriggered && m_fly.progress.value >= 0.88f) {
                m_fly.restoreTriggered = true;
                for (size_t i = 0; i < m_fly.pendingRestoreHwnds.size(); ++i) {
                    HWND h = m_fly.pendingRestoreHwnds[i];
                    if (!h || !IsWindow(h)) continue;
                    m_minimizedByUs.erase(h);
                    if (i == 0) {
                        Launcher::ActivateWindow(h);
                    } else if (IsIconic(h)) {
                        ShowWindowAsync(h, SW_RESTORE);
                    }
                }
            }

            if (flyMoving && m_fly.progress.value < 0.990f) {
                RedrawFlyOverlay();
                animating = true;
            } else {
                m_fly.progress.Snap(1.0f);
                if (!m_fly.restoreTriggered) {
                    m_fly.restoreTriggered = true;
                    for (size_t i = 0; i < m_fly.pendingRestoreHwnds.size(); ++i) {
                        HWND h = m_fly.pendingRestoreHwnds[i];
                        if (!h || !IsWindow(h)) continue;
                        m_minimizedByUs.erase(h);
                        if (i == 0) {
                            Launcher::ActivateWindow(h);
                        } else if (IsIconic(h)) {
                            ShowWindowAsync(h, SW_RESTORE);
                        }
                    }
                }
                m_fly.waitingRestoreCommit = true;
                m_fly.restoreCommitStartMs = GetTickCount64();
                m_fly.handoffFade = 1.0f;
                RedrawFlyOverlay();
                animating = true;
            }
        } else {
            const ULONGLONG waited = GetTickCount64() - m_fly.restoreCommitStartMs;
            bool primaryReady = true;
            if (!m_fly.pendingRestoreHwnds.empty()) {
                HWND ph = m_fly.pendingRestoreHwnds[0];
                if (ph && IsWindow(ph)) {
                    primaryReady = (!IsIconic(ph) && IsWindowVisible(ph));
                }
            }
            if ((primaryReady && waited >= 26) || waited >= 160) {
                // 真窗口已在正下方完成首帧提交，45ms 丝滑柔化淡出遮罩，实现肉眼零察觉交棒！
                m_fly.handoffFade = std::max(0.0f, m_fly.handoffFade - safeDt / 0.045f);
                if (m_fly.handoffFade > 0.02f) {
                    RedrawFlyOverlay();
                    animating = true;
                } else {
                    FinishFlySwapAndCommit();
                    if (m_deferredUpdateAfterFly) {
                        m_deferredUpdateAfterFly = false;
                        CaptureLiveStageSnapshots();
                        std::vector<std::wstring> keys;
                        keys.reserve(m_apps.size());
                        // 关键根治（v4.0.0）：飞入动画期间 m_apps 被冻结，绝不可读取过期的 a.HasForeground()
                        // （否则会读到切走前的旧应用，触发反向最小化新应用并弹回旧界面！），必须查询系统实时 GetForegroundWindow()！
                        const HWND liveFg = GetForegroundWindow();
                        std::wstring fgKey;
                        for (const auto& a : m_apps) {
                            keys.push_back(a.key);
                            if (liveFg) {
                                for (const auto& w : a.windows) {
                                    if (w.hwnd == liveFg) {
                                        fgKey = a.key;
                                        break;
                                    }
                                }
                            }
                        }
                        const ULONGLONG now = GetTickCount64();
                        if (now < m_activationGraceUntilMs && !m_pendingActiveKey.empty()) {
                            if (fgKey == m_pendingActiveKey) {
                                m_activationGraceUntilMs = 0;
                                m_pendingActiveKey.clear();
                                m_prevActiveKey.clear();
                            } else if (fgKey.empty() || fgKey == m_prevActiveKey) {
                                fgKey = m_pendingActiveKey;
                            } else {
                                m_activationGraceUntilMs = 0;
                                m_pendingActiveKey.clear();
                                m_prevActiveKey.clear();
                            }
                        }
                        m_logic.SyncRunningKeys(keys, fgKey, now);
                        ApplyStageVisibility();
                        m_lastCardsSig.clear();
                        RebuildCards();
                        RefreshExistingCardSnapshotsInPlace();
                        NudgeActiveStageWindowsAwayFromStrip();
                        CheckAutoHide();
                    }
                }
            } else {
                animating = true;
            }
        }
    }

    return animating;
}

void StageManager::CheckAutoHide() {
    if (!m_enabled || !m_stripHwnd || m_cards.empty() || m_fullscreenHidden) return;

    if (m_pointerOverStrip && IsWindowVisible(m_stripHwnd)) {
        POINT curPt{};
        RECT stripRc{};
        if (GetCursorPos(&curPt) && GetWindowRect(m_stripHwnd, &stripRc)) {
            if (curPt.x > stripRc.right + static_cast<int>(18.0f * m_dpiScale) ||
                curPt.y < stripRc.top - 18 || curPt.y > stripRc.bottom + 18) {
                m_pointerOverStrip = false;
            }
        }
    }

    bool shouldHide = false;
    if (m_autoHide && !m_pointerOverStrip) {
        HMONITOR mon = m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            const int leftZone = mi.rcWork.left + static_cast<int>(std::ceil(162.0f * m_dpiScale));
            for (const auto& app : m_apps) {
                if (!m_logic.IsActive(app.key)) continue;
                for (const auto& w : app.windows) {
                    if (!w.hwnd || !IsWindow(w.hwnd) || IsIconic(w.hwnd) || !IsWindowVisible(w.hwnd)) continue;
                    if (IsZoomed(w.hwnd)) {
                        shouldHide = true;
                        break;
                    }
                    RECT wr{};
                    if (GetWindowRect(w.hwnd, &wr) && wr.left < leftZone) {
                        shouldHide = true;
                        break;
                    }
                }
                if (shouldHide) break;
            }
        }
    }

    if (shouldHide != m_stripHiddenByAutoHide) {
        m_stripHiddenByAutoHide = shouldHide;
        UpdateStripPlacement();
        RequestWake();
    }
}

void StageManager::UpdateStripPlacement() {
    if (!m_stripHwnd || !m_enabled || m_cards.empty() || m_fullscreenHidden) return;

    HMONITOR mon = m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    const int topOffset = static_cast<int>(std::lround((m_menuBarVisible ? 36.0f : 14.0f) * m_dpiScale));
    // 固定顶部基准锚定（画布覆盖可用垂直区，卡片在画布内部由弹簧居中移动，彻底根除增删卡片时的窗口上下跳闪！）
    const int stripY = mi.rcMonitor.top + topOffset;
    const int stripX = mi.rcMonitor.left + static_cast<int>(std::lround(4.0f * m_dpiScale));
    m_stripScreenX = stripX;
    m_stripScreenY = stripY;

    const bool menuAnchored = (m_menuOverlayActive && m_menuOverlayHwnd && IsWindow(m_menuOverlayHwnd));
    const HWND zTarget = menuAnchored ? m_menuOverlayHwnd : HWND_TOPMOST;

    if (m_stripHiddenByAutoHide) {
        if (m_triggerHwnd) {
            SetWindowPos(m_triggerHwnd, zTarget, mi.rcMonitor.left, stripY, 5, std::max(180, m_winH),
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
        // 不立即粗暴隐藏 m_stripHwnd，交由 Step(dt) 中的 m_stripHideProgress 弹簧丝滑向左滑出后再 SW_HIDE！
    } else {
        if (m_triggerHwnd) ShowWindow(m_triggerHwnd, SW_HIDE);
        if (m_canvas) {
            const float slidePx = -m_stripHideProgress.value * static_cast<float>(m_winW + 12);
            const float baseOp = mathx::Clamp(1.0f - m_stripHideProgress.value * 1.1f, 0.0f, 1.0f);
            m_canvas.Offset({slidePx, 0.0f, 0.0f});
            m_canvas.Opacity(mathx::Clamp(baseOp * m_menuDimOpacity.value, 0.0f, 1.0f));
        }
        const bool visibleNow = (IsWindowVisible(m_stripHwnd) != FALSE);
        const bool rectSame = (m_stripShownOnce && visibleNow &&
                               m_lastStripX == stripX && m_lastStripY == stripY &&
                               m_lastStripW == m_winW && m_lastStripH == m_winH);
        if (rectSame) {
            // 几何未变且已显示：仅当菜单弹出需严格退居其后时调整 Z-order，平时绝不反复抢占 HWND_TOPMOST！
            if (menuAnchored) {
                SetWindowPos(m_stripHwnd, m_menuOverlayHwnd, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            return;
        }
        UINT flags = SWP_NOACTIVATE | SWP_SHOWWINDOW;
        if (visibleNow && !menuAnchored) {
            // 已显示仅变尺寸/位置时保持当前 Z-order，避免意外覆盖顶部下拉菜单或系统弹层
            flags |= SWP_NOZORDER;
        }
        SetWindowPos(m_stripHwnd, zTarget, stripX, stripY, m_winW, m_winH, flags);
        m_lastStripX = stripX;
        m_lastStripY = stripY;
        m_lastStripW = m_winW;
        m_lastStripH = m_winH;
        m_stripShownOnce = true;
    }
}

void StageManager::RedrawFlyOverlay() {
    if (!m_host || !m_flySurface) return;
    const float t = mathx::Clamp(m_fly.progress.value, 0.0f, 1.0f);
    const float fade = mathx::Clamp(m_fly.handoffFade, 0.0f, 1.0f);

    // 收缩到台前调度条：飞行终点不是一次性预测坐标，而是每帧对齐该卡片当前的真实位置。
    // 收缩期间卡片模型已提交（见 UpdateApps 的 shrinkToStage 例外分支），其 yDip 由弹簧逐帧逼近最终槽位；
    // 这里读实时 yDip，让缩窗图像与卡片落位在同一段运动、同一帧重合，杜绝“落点后再重排”的跳变。
    if (m_fly.shrinkToStage && !m_fly.waitingRestoreCommit && !m_lastStowedKey.empty()) {
        auto it = std::find_if(m_cards.begin(), m_cards.end(),
                               [&](const GroupCard& c) { return c.appKey == m_lastStowedKey; });
        if (it != m_cards.end()) {
            const float leftPx = static_cast<float>(m_stripScreenX - m_monLeftPx) + it->xDip * m_dpiScale;
            const float topPx = static_cast<float>(m_stripScreenY - m_monTopPx) + it->targetYDip * m_dpiScale;
            m_fly.outEndPx = D2D1::RectF(leftPx, topPx, leftPx + it->wDip * m_dpiScale,
                                         topPx + it->hDip * m_dpiScale);
        }
    }

    m_host->Draw(m_flySurface, m_flyW, m_flyH, [&](ID2D1DeviceContext* ctx) {
        if (!m_fly.outGpuBmp && !m_fly.outSnap.Empty()) {
            m_fly.outGpuBmp = EnsureGpuBitmap(ctx, m_fly.outSnap, D2D1_ALPHA_MODE_IGNORE);
        }
        if (!m_fly.inGpuBmp && !m_fly.inSnap.Empty()) {
            m_fly.inGpuBmp = EnsureGpuBitmap(ctx, m_fly.inSnap, D2D1_ALPHA_MODE_IGNORE);
        }

        const float arcPeak = std::sin(t * mathx::kPi);

        // 1. 旧舞台窗口：首帧 100% 完整不透明无缝覆盖旧真窗，真 GPU 3D 透视旋转 (0° -> 21°) 沿优雅下弧退回左侧第 0 槽位
        if (m_fly.outGpuBmp && !m_fly.waitingRestoreCommit) {
            const float ox0 = mathx::Lerp(m_fly.outStartPx.left, m_fly.outEndPx.left, t);
            const float oy0 = mathx::Lerp(m_fly.outStartPx.top, m_fly.outEndPx.top, t) + arcPeak * 22.0f * m_dpiScale;
            const float ow = mathx::Lerp(m_fly.outStartPx.right - m_fly.outStartPx.left,
                                         m_fly.outEndPx.right - m_fly.outEndPx.left, t);
            const float oh = mathx::Lerp(m_fly.outStartPx.bottom - m_fly.outStartPx.top,
                                         m_fly.outEndPx.bottom - m_fly.outEndPx.top, t);
            const float yawDeg = m_fly.shrinkToStage ? 0.0f : mathx::Lerp(0.0f, 21.0f, t);
            const float rad = mathx::Lerp(8.0f, 12.0f, t) * m_dpiScale;
            const float outAlpha = (t < 0.82f) ? 1.0f : mathx::Clamp((1.0f - t) / 0.18f, 0.0f, 1.0f);
            DrawTiltedWindowQuadGpu(ctx, m_fly.outGpuBmp.get(), m_fly.outSnap.width, m_fly.outSnap.height,
                                    ox0, oy0, ow, oh, yawDeg, 0.0f, outAlpha, 0.0f, rad, L"", nullptr);
        }

        // 2. 新舞台卡片：真 GPU 3D 透视从左侧栏 21° 丝滑回正到 0° 并飞入精确落点，待真窗口就绪后再随 handoffFade 柔化交棒！
        if (m_fly.inGpuBmp) {
            const float ix0 = mathx::Lerp(m_fly.inStartPx.left, m_fly.inEndPx.left, t);
            const float iy0 = mathx::Lerp(m_fly.inStartPx.top, m_fly.inEndPx.top, t) - arcPeak * 18.0f * m_dpiScale;
            const float iw = mathx::Lerp(m_fly.inStartPx.right - m_fly.inStartPx.left,
                                         m_fly.inEndPx.right - m_fly.inEndPx.left, t);
            const float ih = mathx::Lerp(m_fly.inStartPx.bottom - m_fly.inStartPx.top,
                                         m_fly.inEndPx.bottom - m_fly.inEndPx.top, t);
            const float yawDeg = mathx::Lerp(21.0f, 0.0f, mathx::Clamp(t * 1.15f, 0.0f, 1.0f));
            const float rad = mathx::Lerp(12.0f, 8.0f, t) * m_dpiScale;
            const float inAlpha = fade;
            DrawTiltedWindowQuadGpu(ctx, m_fly.inGpuBmp.get(), m_fly.inSnap.width, m_fly.inSnap.height,
                                    ix0, iy0, iw, ih, yawDeg, 0.0f, inAlpha, 1.0f - t, rad, L"", nullptr);
        }
    });
}

void StageManager::Redraw() {
    if (!m_host || !m_surface) return;
    const float s = m_dpiScale;

    m_host->Draw(m_surface, m_winW, m_winH, [&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        winrt::com_ptr<ID2D1SolidColorBrush> badgeBg, whiteB, iconShadowB, pillBg, pillBorder;
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f), badgeBg.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.36f), iconShadowB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.08f, 0.10f, 0.14f, 0.84f), pillBg.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.24f), pillBorder.put());

        const float midIdx = (m_cards.size() > 1) ? static_cast<float>(m_cards.size() - 1) * 0.5f : 0.0f;

        for (size_t i = 0; i < m_cards.size(); ++i) {
            auto& c = m_cards[i];
            // 正在执行起飞过渡的原位卡片在左侧栏立即隐身，杜绝“飞出一张、原地还留一张克隆分身”的违和感！
            if (m_fly.active && !m_fly.launchingKey.empty() && c.appKey == m_fly.launchingKey) {
                continue;
            }
            if (!c.gpuWinBmp && !c.windowSnap.Empty()) {
                c.gpuWinBmp = EnsureGpuBitmap(ctx, c.windowSnap, D2D1_ALPHA_MODE_IGNORE);
            }
            if (!c.gpuBackBmp && !c.backWindowSnap.Empty()) {
                c.gpuBackBmp = EnsureGpuBitmap(ctx, c.backWindowSnap, D2D1_ALPHA_MODE_IGNORE);
            }
            if (!c.gpuIconBmp && !c.appIcon.Empty()) {
                c.gpuIconBmp = EnsureGpuBitmap(ctx, c.appIcon, D2D1_ALPHA_MODE_PREMULTIPLIED);
            }

            const float hVal = mathx::Clamp(c.hoverVal, 0.0f, 1.2f);
            const float hClamp = mathx::Clamp(hVal, 0.0f, 1.0f);
            const float appScale = mathx::Clamp(c.appearVal, 0.5f, 1.08f) * (1.0f + 0.055f * hVal);
            const float liftX = 9.0f * hVal * s;
            const float baseW = (c.wDip - 10.0f) * s * appScale;
            const float baseH = (c.hDip - 8.0f) * s * appScale;
            const float x = (c.xDip + 6.0f) * s + liftX;
            const float y = c.yDip * s - (baseH - (c.hDip - 8.0f) * s) * 0.5f;

            // macOS 原生空间扇形 3D 透视：静息 Y 偏航 21°，悬停回正到 8.5°；上下槽位带 ±4.5° 微微朝向舞台中央的 X 轴俯仰角！
            const float yawDeg = mathx::Lerp(21.0f, 8.5f, hClamp);
            const float slotNorm = (midIdx > 0.01f) ? ((static_cast<float>(i) - midIdx) / midIdx) : 0.0f;
            const float pitchDeg = -slotNorm * 4.5f * (1.0f - hClamp * 0.65f);
            const float cornerR = 11.5f * s;

            if (c.hwnds.size() > 1) {
                ID2D1Bitmap1* backBmp = c.gpuBackBmp ? c.gpuBackBmp.get() : c.gpuWinBmp.get();
                const int bw = !c.backWindowSnap.Empty() ? c.backWindowSnap.width : c.windowSnap.width;
                const int bh = !c.backWindowSnap.Empty() ? c.backWindowSnap.height : c.windowSnap.height;
                DrawTiltedWindowQuadGpu(ctx, backBmp, bw, bh, x + (9.5f + 3.0f * hVal) * s,
                                        y - (6.5f + 2.0f * hVal) * s, baseW * 0.92f, baseH * 0.92f,
                                        yawDeg + 3.0f, pitchDeg, 0.78f, 0.0f, cornerR, L"", nullptr);
            }

            DrawTiltedWindowQuadGpu(ctx, c.gpuWinBmp.get(), c.windowSnap.width, c.windowSnap.height, x, y,
                                    baseW, baseH, yawDeg, pitchDeg, 1.0f, hVal, cornerR, c.appName,
                                    m_tipFmt.get());

            const float icoSz = (33.0f + 4.0f * hVal) * s;
            const float icoX = x - 8.0f * s;
            const float icoY = y + baseH - icoSz + 6.0f * s;
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(
                    D2D1::RectF(icoX + 1.5f * s, icoY + 2.5f * s, icoX + icoSz + 1.5f * s,
                                icoY + icoSz + 2.5f * s),
                    8.0f * s, 8.0f * s),
                iconShadowB.get());

            if (c.gpuIconBmp) {
                const D2D1_RECT_F dst = D2D1::RectF(icoX, icoY, icoX + icoSz, icoY + icoSz);
                ctx->DrawBitmap(c.gpuIconBmp.get(), &dst, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
            }

            // 悬停时柔和淡入 macOS 风格玻璃应用名胶囊，一眼识别卡片归属
            if (hClamp > 0.08f && m_tipFmt && !c.appName.empty() && pillBg && pillBorder && whiteB) {
                const float pillH = 20.0f * s;
                const float pillLeft = icoX + icoSz + 4.0f * s;
                const float pillRight = std::min(static_cast<float>(m_winW) - 4.0f * s, x + baseW + 2.0f * s);
                if (pillRight - pillLeft >= 38.0f * s) {
                    const float pillTop = y + baseH - pillH + 2.0f * s;
                    const D2D1_RECT_F pRc = D2D1::RectF(pillLeft, pillTop, pillRight, pillTop + pillH);
                    const D2D1_ROUNDED_RECT pRrc = D2D1::RoundedRect(pRc, pillH * 0.5f, pillH * 0.5f);
                    pillBg->SetOpacity(hClamp);
                    pillBorder->SetOpacity(hClamp);
                    whiteB->SetOpacity(hClamp);
                    ctx->FillRoundedRectangle(pRrc, pillBg.get());
                    ctx->DrawRoundedRectangle(pRrc, pillBorder.get(), 1.0f * s);
                    ctx->DrawTextW(c.appName.c_str(), static_cast<UINT32>(c.appName.size()), m_tipFmt.get(),
                                   D2D1::RectF(pillLeft + 5.0f * s, pillTop, pillRight - 5.0f * s, pillTop + pillH),
                                   whiteB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    whiteB->SetOpacity(1.0f);
                }
            }

            if (c.hwnds.size() > 1 && m_badgeFmt) {
                const float bx = x + baseW - 4.0f * s;
                const float by = y + 10.0f * s;
                const float br = 8.5f * s;
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), br, br), badgeBg.get());
                const std::wstring cnt = std::to_wstring(c.hwnds.size());
                ctx->DrawTextW(cnt.c_str(), static_cast<UINT32>(cnt.size()), m_badgeFmt.get(),
                               D2D1::RectF(bx - br, by - br, bx + br, by + br), whiteB.get());
            }
        }
    });
}

int StageManager::HitTestCard(float lx, float ly) const {
    for (size_t i = 0; i < m_cards.size(); ++i) {
        const auto& c = m_cards[i];
        if (lx >= c.xDip - 8.0f && lx <= c.xDip + c.wDip + 16.0f && ly >= c.yDip - 4.0f &&
            ly <= c.yDip + c.hDip + 8.0f) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

LRESULT CALLBACK StageManager::FlyWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK StageManager::StripWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    StageManager* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<StageManager*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<StageManager*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleStripMessage(hwnd, msg, wParam, lParam)
                : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK StageManager::TriggerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    StageManager* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<StageManager*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<StageManager*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleTriggerMessage(hwnd, msg, wParam, lParam)
                : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT StageManager::HandleTriggerMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (!m_menuOverlayActive && msg == WM_MOUSEMOVE && m_stripHiddenByAutoHide) {
        m_pointerOverStrip = true;
        m_stripHiddenByAutoHide = false;
        UpdateStripPlacement();
        RequestWake();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void StageManager::RegisterSnappedWindowExempt(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    if (m_snappedBypassNudgeHwnds.size() > 64) m_snappedBypassNudgeHwnds.clear();
    m_snappedBypassNudgeHwnds.insert(hwnd);
}

void StageManager::MergeAndSnapCardWithForeground(const std::wstring& cardAppKey, bool placeDraggedOnLeft) {
    if (cardAppKey.empty()) return;
    auto it = std::find_if(m_apps.begin(), m_apps.end(),
                           [&](const TrackedApp& a) { return a.key == cardAppKey; });
    if (it == m_apps.end() || it->windows.empty()) return;

    HWND draggedHwnd = it->PrimaryHwnd();
    if (!draggedHwnd || !IsWindow(draggedHwnd)) return;

    // 找出当前前台正在使用的另一应用主窗，与拖入窗口合并为同一活跃台前组并左右并排！
    HWND fgHwnd = GetForegroundWindow();
    std::wstring fgAppKey;
    for (const auto& a : m_apps) {
        if (a.key == cardAppKey || a.windows.empty()) continue;
        bool isFgOrActive = m_logic.IsActive(a.key);
        for (const auto& w : a.windows) {
            if (w.hwnd == fgHwnd) {
                isFgOrActive = true;
                break;
            }
        }
        if (isFgOrActive) {
            fgHwnd = a.PrimaryHwnd();
            fgAppKey = a.key;
            break;
        }
    }

    if (m_enabled) {
        m_pendingActiveKey = cardAppKey;
        m_activationGraceUntilMs = GetTickCount64() + 750;
        if (!fgAppKey.empty()) {
            m_logic.ActivateGroup(fgAppKey, false);
            m_logic.ActivateGroup(cardAppKey, true);
        } else {
            m_logic.ActivateGroup(cardAppKey, true);
        }
    }

    m_minimizedByUs.erase(draggedHwnd);
    RegisterSnappedWindowExempt(draggedHwnd);
    if (!fgAppKey.empty() && fgHwnd && fgHwnd != draggedHwnd && IsWindow(fgHwnd)) {
        m_minimizedByUs.erase(fgHwnd);
        RegisterSnappedWindowExempt(fgHwnd);
        HMONITOR mon = m_monitor ? m_monitor : MonitorFromWindow(fgHwnd, MONITOR_DEFAULTTONEAREST);
        if (placeDraggedOnLeft) {
            Launcher::SnapPairSideBySide(draggedHwnd, fgHwnd, mon);
        } else {
            Launcher::SnapPairSideBySide(fgHwnd, draggedHwnd, mon);
        }
    } else {
        Launcher::TileWindow(draggedHwnd, placeDraggedOnLeft ? 1 : 2);
    }

    if (m_enabled) {
        ApplyStageVisibility();
        RebuildCards();
        CheckAutoHide();
        RequestWake();
    }
}

LRESULT StageManager::HandleStripMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_NCHITTEST: {
            if (m_menuOverlayActive) return HTTRANSPARENT;
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(hwnd, &pt);
            const float lx = static_cast<float>(pt.x) / std::max(1.0f, m_dpiScale);
            const float ly = static_cast<float>(pt.y) / std::max(1.0f, m_dpiScale);
            return (HitTestCard(lx, ly) >= 0) ? HTCLIENT : HTTRANSPARENT;
        }

        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_TIMER:
            if (wParam == kTimerRestoreDwmTransitions) {
                KillTimer(hwnd, kTimerRestoreDwmTransitions);
                if (!m_fly.active) {
                    RestoreAllDwmTransitions();
                }
                return 0;
            }
            break;

        case WM_LBUTTONDOWN: {
            if (m_menuOverlayActive) return 0;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;
            const int hit = HitTestCard(lx, ly);
            if (hit >= 0 && static_cast<size_t>(hit) < m_cards.size()) {
                m_dragCardDown = true;
                m_draggingCard = false;
                m_dragCardIdx = hit;
                m_dragCardKey = m_cards[static_cast<size_t>(hit)].appKey;
                GetCursorPos(&m_dragStartPt);
                SetCapture(hwnd);
            }
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (m_menuOverlayActive && !m_dragCardDown) return 0;
            if (m_dragCardDown) {
                POINT cur{};
                GetCursorPos(&cur);
                const int dx = cur.x - m_dragStartPt.x;
                const int dy = cur.y - m_dragStartPt.y;
                const int thresh = static_cast<int>(std::lround(18.0f * m_dpiScale));
                if (!m_draggingCard && (dx * dx + dy * dy >= thresh * thresh)) {
                    m_draggingCard = true;
                }
                if (m_draggingCard) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                }
                return 0;
            }
            if (!m_pointerOverStrip) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                m_pointerOverStrip = true;
            }
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;
            const int hit = HitTestCard(lx, ly);
            if (hit != m_hoverIndex) {
                m_hoverIndex = hit;
                RequestWake();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (!m_dragCardDown) {
                m_pointerOverStrip = false;
                if (m_hoverIndex != -1) {
                    m_hoverIndex = -1;
                    RequestWake();
                }
                CheckAutoHide();
            }
            return 0;

        case WM_CAPTURECHANGED:
            m_dragCardDown = false;
            m_draggingCard = false;
            m_dragCardIdx = -1;
            m_dragCardKey.clear();
            return 0;

        case WM_LBUTTONUP: {
            const bool wasDragging = m_draggingCard;
            const std::wstring dragKey = m_dragCardKey;
            m_dragCardDown = false;
            m_draggingCard = false;
            m_dragCardIdx = -1;
            m_dragCardKey.clear();
            if (GetCapture() == hwnd) ReleaseCapture();

            if (wasDragging && !dragKey.empty()) {
                POINT dropPt{};
                GetCursorPos(&dropPt);
                RECT stripRc{};
                GetWindowRect(hwnd, &stripRc);
                // 拖出左侧条到桌面区域 -> 触发双窗并排分屏（松手在屏幕左半区则拖入窗放左、原前台窗放右；反之放右）
                if (dropPt.x > stripRc.right + static_cast<int>(std::lround(16.0f * m_dpiScale))) {
                    HMONITOR mon = m_monitor ? m_monitor : MonitorFromPoint(dropPt, MONITOR_DEFAULTTOPRIMARY);
                    MONITORINFO mi{sizeof(mi)};
                    GetMonitorInfoW(mon, &mi);
                    const int midX = (mi.rcWork.left + mi.rcWork.right) / 2;
                    MergeAndSnapCardWithForeground(dragKey, dropPt.x < midX);
                    return 0;
                }
                // 若仅在左侧卡片栏内轻微手抖松手，仍按正常点击切回该应用，绝不吞掉点击！
                const bool shiftHeld = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                ActivateAppGroup(dragKey, shiftHeld);
                return 0;
            }

            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;
            const int hit = HitTestCard(lx, ly);
            if (hit >= 0 && static_cast<size_t>(hit) < m_cards.size()) {
                const bool shiftHeld = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                ActivateAppGroup(m_cards[hit].appKey, shiftHeld);
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
