#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <d2d1_1.h>
#include <d2d1effects.h>
#include <d2d1effects_2.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>
#include <map>
#include <tuple>
#include <algorithm>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

namespace promo_ui {

using Microsoft::WRL::ComPtr;

static constexpr float PIF = 3.14159265358979323846f;

inline float clamp01(float x) { return std::max(0.0f, std::min(1.0f, x)); }
inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
inline float smoothstep(float t) { t = clamp01(t); return t * t * (3.0f - 2.0f * t); }
inline float smootherstep(float t) { t = clamp01(t); return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }
inline float easeOutCubic(float t) { t = clamp01(t); float u = 1.0f - t; return 1.0f - u * u * u; }
inline float easeInOutCubic(float t) {
    t = clamp01(t);
    return t < 0.5f ? 4.0f * t * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) / 2.0f;
}
inline float easeOutExpo(float t) { t = clamp01(t); return t >= 1.0f ? 1.0f : 1.0f - std::pow(2.0f, -10.0f * t); }
inline float easeOutBack(float t, float s = 1.25f) {
    t = clamp01(t);
    float u = t - 1.0f;
    return 1.0f + (s + 1.0f) * u * u * u + s * u * u;
}
inline float springPop(float t) {
    t = clamp01(t);
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    return 1.0f - std::exp(-7.8f * t) * std::cos(10.5f * t);
}
inline float seg(float t, float t0, float t1) {
    if (t1 <= t0) return t >= t0 ? 1.0f : 0.0f;
    return clamp01((t - t0) / (t1 - t0));
}

inline D2D1_COLOR_F rgba(uint8_t r, uint8_t g, uint8_t b, float a = 1.0f) {
    return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, a);
}
inline D2D1_COLOR_F hexColor(uint32_t hex, float a = 1.0f) {
    return D2D1::ColorF(((hex >> 16) & 0xFF) / 255.0f,
                        ((hex >> 8) & 0xFF) / 255.0f,
                        (hex & 0xFF) / 255.0f, a);
}

struct PromoGpu {
    int W = 1920;
    int H = 1080;

    ComPtr<ID3D11Device> d3dDev;
    ComPtr<ID3D11DeviceContext> d3dCtx;
    ComPtr<ID2D1Factory1> d2dFac;
    ComPtr<ID2D1Device> d2dDev;
    ComPtr<ID2D1DeviceContext> dc;
    ComPtr<IDWriteFactory> dwFac;
    ComPtr<IWICImagingFactory> wicFac;

    ComPtr<ID3D11Texture2D> finalTex;
    ComPtr<ID3D11Texture2D> stagingTex;
    ComPtr<ID2D1Bitmap1> finalBmp;

    ComPtr<ID3D11Texture2D> sceneTex;
    ComPtr<ID2D1Bitmap1> sceneBmp;

    ComPtr<ID3D11Texture2D> camViewTex;
    ComPtr<ID2D1Bitmap1> camViewBmp;

    ComPtr<ID3D11Texture2D> bgRenderTex;
    ComPtr<ID2D1Bitmap1> bgRenderBmp;
    ComPtr<ID3D11Texture2D> blurTex;
    ComPtr<ID2D1Bitmap1> blurBmp;
    ComPtr<ID2D1Effect> blurFx;

    ComPtr<ID2D1Bitmap1> wallpaperBmp;
    ComPtr<ID2D1Bitmap1> wallpaperBmp2;
    ComPtr<ID2D1Bitmap1> wallpaperBmp3;

    // Pre-rendered authentic macOS Sonoma Light/Vibrancy windows (840 x 520)
    ComPtr<ID2D1Bitmap1> winBmpFinder;
    ComPtr<ID2D1Bitmap1> winBmpMusic;
    ComPtr<ID2D1Bitmap1> winBmpWeChat;

    struct RealDockIcon {
        ComPtr<ID2D1Bitmap1> bmp;
        std::wstring name;
    };
    std::vector<RealDockIcon> realPinned;
    ComPtr<ID2D1Bitmap1> realModDownloads;
    ComPtr<ID2D1Bitmap1> realModTrash;
    ComPtr<ID2D1Bitmap1> realModFinder;
    ComPtr<ID2D1Bitmap1> realModSettings;

    ComPtr<ID2D1SolidColorBrush> solid;
    std::map<std::tuple<int, int, int, int>, ComPtr<IDWriteTextFormat>> fmtCache;

    bool makeTarget(int tw, int th, ComPtr<ID3D11Texture2D>& tex, ComPtr<ID2D1Bitmap1>& bmp) {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = tw;
        td.Height = th;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(d3dDev->CreateTexture2D(&td, nullptr, &tex))) return false;
        ComPtr<IDXGISurface> surf;
        if (FAILED(tex.As(&surf))) return false;
        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f, 96.0f);
        return SUCCEEDED(dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &bmp));
    }

    bool init(int width, int height, const std::wstring& wallpaperPath) {
        W = width;
        H = height;
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);

        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
        D3D_FEATURE_LEVEL outLvl;
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                       levels, 2, D3D11_SDK_VERSION, &d3dDev, &outLvl, &d3dCtx);
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                                   levels, 2, D3D11_SDK_VERSION, &d3dDev, &outLvl, &d3dCtx);
        }
        if (FAILED(hr)) return false;

        D2D1_FACTORY_OPTIONS opts = {};
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &opts, &d2dFac)))
            return false;

        ComPtr<IDXGIDevice> dxgiDev;
        if (FAILED(d3dDev.As(&dxgiDev))) return false;
        if (FAILED(d2dFac->CreateDevice(dxgiDev.Get(), &d2dDev))) return false;
        if (FAILED(d2dDev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc))) return false;

        dc->SetDpi(96.0f, 96.0f);
        dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        dc->SetUnitMode(D2D1_UNIT_MODE_PIXELS);

        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dwFac.GetAddressOf()))))
            return false;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&wicFac))))
            return false;

        if (!makeTarget(W, H, finalTex, finalBmp)) return false;
        if (!makeTarget(W, H, sceneTex, sceneBmp)) return false;
        if (!makeTarget(W, H, camViewTex, camViewBmp)) return false;
        if (!makeTarget(W, H, bgRenderTex, bgRenderBmp)) return false;
        if (!makeTarget(W, H, blurTex, blurBmp)) return false;

        D3D11_TEXTURE2D_DESC sd = {};
        sd.Width = W;
        sd.Height = H;
        sd.MipLevels = 1;
        sd.ArraySize = 1;
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(d3dDev->CreateTexture2D(&sd, nullptr, &stagingTex))) return false;

        if (FAILED(dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &solid))) return false;
        if (FAILED(dc->CreateEffect(CLSID_D2D1GaussianBlur, &blurFx))) return false;

        if (!wallpaperPath.empty()) {
            loadBitmap(wallpaperPath, wallpaperBmp);
        }

        ComPtr<ID3D11Texture2D> t1, t2, t3;
        makeTarget(840, 520, t1, winBmpFinder);
        makeTarget(840, 520, t2, winBmpMusic);
        makeTarget(840, 520, t3, winBmpWeChat);
        prerenderMacWindow(winBmpFinder.Get(), 0);
        prerenderMacWindow(winBmpMusic.Get(), 1);
        prerenderMacWindow(winBmpWeChat.Get(), 2);

        return true;
    }

    bool loadBitmap(const std::wstring& path, ComPtr<ID2D1Bitmap1>& outBmp) {
        ComPtr<IWICBitmapDecoder> dec;
        if (FAILED(wicFac->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                     WICDecodeMetadataCacheOnLoad, &dec)))
            return false;
        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(dec->GetFrame(0, &frame))) return false;
        ComPtr<IWICFormatConverter> conv;
        if (FAILED(wicFac->CreateFormatConverter(&conv))) return false;
        if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                    WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
            return false;
        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f, 96.0f);
        return SUCCEEDED(dc->CreateBitmapFromWicBitmap(conv.Get(), &bp, &outBmp));
    }

    static std::wstring utf8ToW(const std::string& s) {
        if (s.empty()) return L"";
        int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
        std::wstring w(n, 0);
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
        return w;
    }

    bool loadRealIcons(const std::wstring& dir) {
        if (dir.empty()) return false;
        realPinned.clear();
        std::wstring manifest = dir + L"\\icons.txt";
        FILE* fp = nullptr;
        _wfopen_s(&fp, manifest.c_str(), L"rb");
        if (fp) {
            char lineBuf[512]{};
            while (fgets(lineBuf, sizeof(lineBuf), fp)) {
                std::string line(lineBuf);
                while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
                auto sep = line.find('|');
                if (sep == std::string::npos) continue;
                std::wstring fname = utf8ToW(line.substr(0, sep));
                std::wstring appName = utf8ToW(line.substr(sep + 1));
                ComPtr<ID2D1Bitmap1> bmp;
                if (loadBitmap(dir + L"\\" + fname, bmp) && bmp) {
                    realPinned.push_back({ bmp, appName });
                }
            }
            fclose(fp);
        }
        loadBitmap(dir + L"\\mod_downloads.png", realModDownloads);
        loadBitmap(dir + L"\\mod_trash.png", realModTrash);
        loadBitmap(dir + L"\\mod_finder.png", realModFinder);
        loadBitmap(dir + L"\\mod_settings.png", realModSettings);
        return !realPinned.empty();
    }

    ID2D1Bitmap1* getRealIconByIndex(int idx) const {
        if (idx >= 0 && idx < (int)realPinned.size()) return realPinned[idx].bmp.Get();
        return nullptr;
    }

    ID2D1Bitmap1* findRealIcon(const std::wstring& keyword) const {
        for (const auto& item : realPinned) {
            if (item.name.find(keyword) != std::wstring::npos) return item.bmp.Get();
        }
        return nullptr;
    }

    int findRealIndex(const std::wstring& keyword) const {
        for (int i = 0; i < (int)realPinned.size(); ++i) {
            if (realPinned[i].name.find(keyword) != std::wstring::npos) return i;
        }
        return -1;
    }

    IDWriteTextFormat* getFont(float px, DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_SEMI_BOLD,
                               DWRITE_TEXT_ALIGNMENT hAlign = DWRITE_TEXT_ALIGNMENT_LEADING,
                               DWRITE_PARAGRAPH_ALIGNMENT vAlign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER) {
        int keyPx = static_cast<int>(std::round(px * 10.0f));
        auto key = std::make_tuple(keyPx, (int)weight, (int)hAlign, (int)vAlign);
        auto it = fmtCache.find(key);
        if (it != fmtCache.end()) return it->second.Get();
        ComPtr<IDWriteTextFormat> fmt;
        HRESULT hr = dwFac->CreateTextFormat(L"PingFang SC", nullptr, weight,
                                             DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                             px, L"zh-CN", &fmt);
        if (FAILED(hr) || !fmt) {
            hr = dwFac->CreateTextFormat(L"Microsoft YaHei UI", nullptr, weight,
                                         DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                         px, L"zh-CN", &fmt);
        }
        if (fmt) {
            fmt->SetTextAlignment(hAlign);
            fmt->SetParagraphAlignment(vAlign);
            fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
        fmtCache[key] = fmt;
        return fmt.Get();
    }

    ComPtr<ID2D1LinearGradientBrush> makeLinGrad(float x0, float y0, float x1, float y1,
                                                 const std::vector<D2D1_GRADIENT_STOP>& stops) {
        ComPtr<ID2D1GradientStopCollection> coll;
        dc->CreateGradientStopCollection(stops.data(), (UINT32)stops.size(), &coll);
        ComPtr<ID2D1LinearGradientBrush> br;
        dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({ x0, y0 }, { x1, y1 }),
                                      coll.Get(), &br);
        return br;
    }

    ComPtr<ID2D1RadialGradientBrush> makeRadGrad(float cx, float cy, float rx, float ry,
                                                 const std::vector<D2D1_GRADIENT_STOP>& stops) {
        ComPtr<ID2D1GradientStopCollection> coll;
        dc->CreateGradientStopCollection(stops.data(), (UINT32)stops.size(), &coll);
        ComPtr<ID2D1RadialGradientBrush> br;
        dc->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties({ cx, cy }, { 0, 0 }, rx, ry),
                                      coll.Get(), &br);
        return br;
    }

    void drawText(const std::wstring& txt, D2D1_RECT_F r, float px,
                  D2D1_COLOR_F col,
                  DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_SEMI_BOLD,
                  DWRITE_TEXT_ALIGNMENT hAlign = DWRITE_TEXT_ALIGNMENT_LEADING,
                  DWRITE_PARAGRAPH_ALIGNMENT vAlign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                  bool shadow = false) {
        auto* fmt = getFont(px, weight, hAlign, vAlign);
        if (!fmt) return;
        if (shadow) {
            solid->SetColor(rgba(0, 0, 0, 0.36f * col.a));
            D2D1_RECT_F sr = { r.left, r.top + 1.2f, r.right, r.bottom + 1.2f };
            dc->DrawText(txt.c_str(), (UINT32)txt.size(), fmt, sr, solid.Get());
        }
        solid->SetColor(col);
        dc->DrawText(txt.c_str(), (UINT32)txt.size(), fmt, r, solid.Get());
    }

    void updateBackdropBlur(float blurSigma = 24.0f) {
        dc->SetTarget(blurBmp.Get());
        dc->BeginDraw();
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        dc->Clear(D2D1::ColorF(0, 0, 0, 1));
        blurFx->SetInput(0, bgRenderBmp.Get());
        blurFx->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, blurSigma);
        blurFx->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
        blurFx->SetValue(D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION, D2D1_GAUSSIANBLUR_OPTIMIZATION_QUALITY);
        dc->DrawImage(blurFx.Get(), D2D1_INTERPOLATION_MODE_LINEAR);
        dc->EndDraw();
    }

    // Authentic macOS Sonoma / Tahoe Daylight Liquid Glass Panel
    void drawLiquidGlass(D2D1_RECT_F r, float radius,
                         D2D1_COLOR_F tint,
                         float borderAlpha = 0.62f,
                         float shadowAlpha = 0.28f,
                         float specularBoost = 0.85f) {
        if (shadowAlpha > 0.005f) {
            for (int k = 3; k >= 1; --k) {
                float pad = k * 5.5f;
                float yOff = k * 3.8f;
                D2D1_ROUNDED_RECT sr = D2D1::RoundedRect(
                    D2D1::RectF(r.left - pad * 0.45f, r.top + yOff - pad * 0.25f,
                                r.right + pad * 0.45f, r.bottom + yOff + pad * 0.45f),
                    radius + pad * 0.35f, radius + pad * 0.35f);
                solid->SetColor(rgba(8, 12, 20, shadowAlpha * (0.24f / k)));
                dc->FillRoundedRectangle(sr, solid.Get());
            }
        }

        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, radius, radius);
        ComPtr<ID2D1RoundedRectangleGeometry> geo;
        d2dFac->CreateRoundedRectangleGeometry(rr, &geo);

        D2D1_MATRIX_3X2_F savedMat;
        dc->GetTransform(&savedMat);

        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), geo.Get(),
                                             D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                             D2D1::Matrix3x2F::Identity(), 1.0f, nullptr,
                                             D2D1_LAYER_OPTIONS1_NONE), nullptr);
        {
            dc->SetTransform(D2D1::Matrix3x2F::Identity());
            dc->DrawBitmap(blurBmp.Get(), D2D1::RectF(0, 0, (float)W, (float)H),
                           1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
            dc->SetTransform(savedMat);

            solid->SetColor(tint);
            dc->FillRectangle(r, solid.Get());

            auto sheen = makeLinGrad(r.left, r.top, r.left, r.bottom, {
                { 0.00f, rgba(255, 255, 255, 0.22f * specularBoost) },
                { 0.35f, rgba(255, 255, 255, 0.04f * specularBoost) },
                { 1.00f, rgba(255, 255, 255, 0.08f * specularBoost) }
            });
            dc->FillRectangle(r, sheen.Get());
        }
        dc->PopLayer();

        solid->SetColor(rgba(0, 0, 0, 0.14f * borderAlpha));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(
            D2D1::RectF(r.left - 0.5f, r.top - 0.5f, r.right + 0.5f, r.bottom + 0.5f),
            radius + 0.5f, radius + 0.5f), solid.Get(), 1.0f);

        auto rim = makeLinGrad(r.left, r.top, r.right, r.bottom, {
            { 0.00f, rgba(255, 255, 255, 0.82f * borderAlpha) },
            { 0.50f, rgba(255, 255, 255, 0.38f * borderAlpha) },
            { 1.00f, rgba(255, 255, 255, 0.56f * borderAlpha) }
        });
        dc->DrawRoundedRectangle(D2D1::RoundedRect(
            D2D1::RectF(r.left + 0.6f, r.top + 0.6f, r.right - 0.6f, r.bottom - 0.6f),
            std::max(1.0f, radius - 0.6f), std::max(1.0f, radius - 0.6f)), rim.Get(), 1.25f);
    }

    void drawRealIcon(float cx, float cy, float sz, ID2D1Bitmap1* bmp, float alpha = 1.0f, bool withShadow = true) {
        if (!bmp || alpha <= 0.005f) return;
        float h = sz * 0.5f;
        if (withShadow) {
            auto sh = makeRadGrad(cx, cy + h * 0.84f, h * 0.86f, h * 0.22f, {
                { 0.0f, rgba(8, 12, 22, 0.26f * alpha) },
                { 1.0f, rgba(8, 12, 22, 0.0f) }
            });
            dc->FillEllipse(D2D1::Ellipse({ cx, cy + h * 0.84f }, h * 0.86f, h * 0.22f), sh.Get());
        }
        D2D1_RECT_F dst = { cx - h, cy - h, cx + h, cy + h };
        dc->DrawBitmap(bmp, dst, clamp01(alpha), D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    }

    // 1:1 Authentic MacDock Launchpad squircle icon (exact match to leftmost Dock icon in screenshot)
    void drawRealisticLaunchpadIcon(float cx, float cy, float sz, float alpha = 1.0f) {
        float h = sz * 0.5f;
        D2D1_RECT_F r = { cx - h, cy - h, cx + h, cy + h };
        float rad = sz * 0.235f;

        auto sh = makeRadGrad(cx, cy + h * 0.84f, h * 0.86f, h * 0.22f, {
            { 0.0f, rgba(8, 12, 22, 0.26f * alpha) },
            { 1.0f, rgba(8, 12, 22, 0.0f) }
        });
        dc->FillEllipse(D2D1::Ellipse({ cx, cy + h * 0.84f }, h * 0.86f, h * 0.22f), sh.Get());

        auto outer = makeLinGrad(r.left, r.top, r.right, r.bottom, {
            { 0.0f, rgba(244, 247, 252, 0.96f * alpha) },
            { 1.0f, rgba(198, 208, 222, 0.96f * alpha) }
        });
        dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), outer.Get());

        float pad = sz * 0.085f;
        D2D1_RECT_F inner = { r.left + pad, r.top + pad, r.right - pad, r.bottom - pad };
        auto innerBg = makeLinGrad(inner.left, inner.top, inner.right, inner.bottom, {
            { 0.0f, hexColor(0x283040, 0.98f * alpha) },
            { 1.0f, hexColor(0x161a24, 0.98f * alpha) }
        });
        dc->FillRoundedRectangle(D2D1::RoundedRect(inner, rad * 0.72f, rad * 0.72f), innerBg.Get());

        const uint32_t cols[9] = {
            0xff5f57, 0xff9f0a, 0x30d158,
            0x38bdf8, 0x0a84ff, 0xbf5af2,
            0xff375f, 0xffd60a, 0x64d2ff
        };
        float gap = sz * 0.215f;
        float boxR = sz * 0.072f;
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col) {
                float px = cx + (col - 1) * gap;
                float py = cy + (row - 1) * gap;
                solid->SetColor(hexColor(cols[row * 3 + col], alpha));
                dc->FillRoundedRectangle(D2D1::RoundedRect(
                    { px - boxR, py - boxR, px + boxR, py + boxR }, boxR * 0.42f, boxR * 0.42f), solid.Get());
            }
        }
    }

    // Crisp macOS vector folder icon (blue or golden)
    void drawMacFolderGlyph(float cx, float cy, float sz, bool golden, float alpha = 1.0f) {
        float w = sz, h = sz * 0.80f;
        float l = cx - w * 0.5f, t = cy - h * 0.5f;
        uint32_t topHex = golden ? 0xfbbf24 : 0x60c8ff;
        uint32_t botHex = golden ? 0xd97706 : 0x0a84ff;
        solid->SetColor(hexColor(topHex, 0.95f * alpha));
        dc->FillRoundedRectangle(D2D1::RoundedRect({ l, t, l + w * 0.44f, t + h * 0.36f }, sz * 0.10f, sz * 0.10f), solid.Get());
        auto bodyBr = makeLinGrad(l, t + h * 0.16f, l, t + h, {
            { 0.0f, hexColor(topHex, alpha) },
            { 1.0f, hexColor(botHex, alpha) }
        });
        dc->FillRoundedRectangle(D2D1::RoundedRect({ l, t + h * 0.16f, l + w, t + h }, sz * 0.13f, sz * 0.13f), bodyBr.Get());
    }

    // Soft glowing pastel orb MacDock desktop shortcut icon (matches top-left desktop icon in user's screenshot!)
    void drawMacDockDesktopShortcut(float cx, float cy, float sz, float alpha = 1.0f) {
        float h = sz * 0.5f;
        D2D1_RECT_F r = { cx - h, cy - h, cx + h, cy + h };
        float rad = sz * 0.24f;

        solid->SetColor(rgba(0, 0, 0, 0.22f * alpha));
        dc->FillRoundedRectangle(D2D1::RoundedRect({ r.left, r.top + 3.0f, r.right, r.bottom + 3.0f }, rad, rad), solid.Get());

        auto bg = makeLinGrad(r.left, r.top, r.right, r.bottom, {
            { 0.0f, hexColor(0x5b7cfa, alpha) },
            { 0.55f, hexColor(0x88b4ff, alpha) },
            { 1.0f, hexColor(0x4c63d2, alpha) }
        });
        dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), bg.Get());

        // Pastel colorful orbs inside icon matching screenshot's MacDock icon
        solid->SetColor(hexColor(0x7ef3d0, 0.88f * alpha));
        dc->FillEllipse(D2D1::Ellipse({ cx - sz * 0.14f, cy + sz * 0.08f }, sz * 0.20f, sz * 0.18f), solid.Get());
        solid->SetColor(hexColor(0xffb8d2, 0.88f * alpha));
        dc->FillEllipse(D2D1::Ellipse({ cx + sz * 0.14f, cy + sz * 0.10f }, sz * 0.19f, sz * 0.17f), solid.Get());
        solid->SetColor(rgba(255, 255, 255, 0.92f * alpha));
        dc->FillEllipse(D2D1::Ellipse({ cx, cy - sz * 0.06f }, sz * 0.20f, sz * 0.18f), solid.Get());

        // Tiny white shortcut arrow badge at bottom-left
        D2D1_RECT_F ar = { r.left - 1.0f, r.bottom - 13.0f, r.left + 12.0f, r.bottom };
        solid->SetColor(rgba(255, 255, 255, 0.96f * alpha));
        dc->FillRoundedRectangle(D2D1::RoundedRect(ar, 3.5f, 3.5f), solid.Get());
        solid->SetColor(hexColor(0x1d4ed8, alpha));
        dc->DrawLine({ ar.left + 3.5f, ar.bottom - 3.5f }, { ar.right - 3.5f, ar.top + 3.5f }, solid.Get(), 1.5f);

        drawText(L"MacDock", { cx - 44.0f, r.bottom + 4.0f, cx + 44.0f, r.bottom + 22.0f },
                 11.8f, rgba(255, 255, 255, 0.96f * alpha), DWRITE_FONT_WEIGHT_SEMI_BOLD,
                 DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    }

    // Pre-render 3 Authentic macOS Sonoma Daylight Windows (Finder, Apple Music, WeChat)
    void prerenderMacWindow(ID2D1Bitmap1* target, int kind) {
        const float w = 840.0f, h = 520.0f;
        dc->SetTarget(target);
        dc->BeginDraw();
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        dc->Clear(D2D1::ColorF(0, 0, 0, 0));

        D2D1_RECT_F full = { 10, 10, w - 10, h - 10 };
        float rad = 16.0f;

        ComPtr<ID2D1RoundedRectangleGeometry> clipG;
        d2dFac->CreateRoundedRectangleGeometry(D2D1::RoundedRect(full, rad, rad), &clipG);
        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clipG.Get()), nullptr);

        if (kind == 0) {
            // Authentic macOS Sonoma Light-Mode Finder Window
            solid->SetColor(hexColor(0xf6f7f9, 0.98f));
            dc->FillRectangle(full, solid.Get());
            // Translucent warm-cool vibrancy sidebar
            auto sb = makeLinGrad(full.left, full.top, full.left + 196.0f, full.bottom, {
                { 0.0f, hexColor(0xebedf2, 0.98f) },
                { 1.0f, hexColor(0xe2e6ee, 0.98f) }
            });
            dc->FillRectangle({ full.left, full.top, full.left + 196.0f, full.bottom }, sb.Get());
            // Top toolbar
            solid->SetColor(hexColor(0xfafbfc, 0.98f));
            dc->FillRectangle({ full.left + 196.0f, full.top, full.right, full.top + 52.0f }, solid.Get());
            solid->SetColor(rgba(0, 0, 0, 0.08f));
            dc->DrawLine({ full.left + 196.0f, full.top }, { full.left + 196.0f, full.bottom }, solid.Get(), 1.0f);
            dc->DrawLine({ full.left + 196.0f, full.top + 52.0f }, { full.right, full.top + 52.0f }, solid.Get(), 1.0f);

            drawText(L"个人收藏", { full.left + 20, full.top + 64, full.left + 180, full.top + 84 },
                     11.5f, rgba(90, 98, 112, 0.78f), DWRITE_FONT_WEIGHT_BOLD);
            const wchar_t* navs[6] = { L"隔空投送", L"最近项目", L"应用程序", L"桌面", L"文稿", L"下载" };
            for (int i = 0; i < 6; ++i) {
                float y = full.top + 90.0f + i * 34.0f;
                if (i == 4) {
                    solid->SetColor(hexColor(0x0a84ff, 0.15f));
                    dc->FillRoundedRectangle(D2D1::RoundedRect({ full.left + 12, y, full.left + 184, y + 28 }, 7, 7), solid.Get());
                }
                solid->SetColor(hexColor(0x0a84ff, 0.90f));
                dc->FillEllipse(D2D1::Ellipse({ full.left + 26.0f, y + 14.0f }, 4.5f, 4.5f), solid.Get());
                drawText(navs[i], { full.left + 40, y, full.left + 180, y + 28 }, 13.5f,
                         i == 4 ? hexColor(0x0066cc) : hexColor(0x1e2430), DWRITE_FONT_WEIGHT_SEMI_BOLD);
            }

            drawText(L"‹   ›     文稿", { full.left + 216, full.top + 10, full.left + 480, full.top + 42 },
                     15.5f, hexColor(0x181c24), DWRITE_FONT_WEIGHT_BOLD);

            // 4x2 macOS Folder & File Grid inside Finder
            const wchar_t* fNames[8] = {
                L"Grok-bot", L"LataloS4", L"SteamLibrary", L"Design Kit",
                L"Xcode Projects", L"Sonoma 4K", L"Keynote 演示", L"归档文稿"
            };
            float gx0 = full.left + 236.0f, gy0 = full.top + 96.0f;
            for (int i = 0; i < 8; ++i) {
                int r = i / 4, c = i % 4;
                float cx = gx0 + c * 142.0f + 42.0f;
                float cy = gy0 + r * 168.0f + 42.0f;
                drawMacFolderGlyph(cx, cy, 68.0f, false, 1.0f);
                drawText(fNames[i], { cx - 64, cy + 38, cx + 64, cy + 62 }, 12.8f,
                         hexColor(0x1f2430), DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
            }
        } else if (kind == 1) {
            // Authentic macOS Apple Music Window (Light Sidebar + Warm Coral Lyric Stage)
            auto bg = makeLinGrad(full.left, full.top, full.right, full.bottom, {
                { 0.0f, hexColor(0x2a1820, 0.98f) },
                { 0.55f, hexColor(0x1d1626, 0.98f) },
                { 1.0f, hexColor(0x12131c, 0.98f) }
            });
            dc->FillRectangle(full, bg.Get());
            solid->SetColor(rgba(255, 255, 255, 0.06f));
            dc->FillRectangle({ full.left, full.top, full.left + 192.0f, full.bottom }, solid.Get());
            solid->SetColor(rgba(255, 255, 255, 0.10f));
            dc->DrawLine({ full.left + 192.0f, full.top }, { full.left + 192.0f, full.bottom }, solid.Get(), 1.0f);

            drawText(L"♫  Apple Music", { full.left + 20, full.top + 56, full.left + 182, full.top + 84 },
                     15.5f, rgba(255, 255, 255, 0.96f), DWRITE_FONT_WEIGHT_BOLD);
            const wchar_t* mNav[5] = { L"主页", L"新发现", L"广播", L"资料库", L"喜爱的歌曲" };
            for (int i = 0; i < 5; ++i) {
                float y = full.top + 98.0f + i * 36.0f;
                if (i == 4) {
                    solid->SetColor(hexColor(0xfa2d48, 0.28f));
                    dc->FillRoundedRectangle(D2D1::RoundedRect({ full.left + 12, y, full.left + 180, y + 30 }, 8, 8), solid.Get());
                }
                drawText(mNav[i], { full.left + 26, y, full.left + 176, y + 30 }, 13.5f,
                         rgba(245, 246, 250, i == 4 ? 0.98f : 0.72f), DWRITE_FONT_WEIGHT_SEMI_BOLD);
            }

            // Album Art Card on left of main stage
            D2D1_RECT_F art = { full.left + 236, full.top + 86, full.left + 446, full.top + 296 };
            auto artBr = makeLinGrad(art.left, art.top, art.right, art.bottom, {
                { 0.0f, hexColor(0xf43f5e) }, { 0.5f, hexColor(0xfb923c) }, { 1.0f, hexColor(0x31102f) }
            });
            dc->FillRoundedRectangle(D2D1::RoundedRect(art, 20, 20), artBr.Get());
            drawText(L"MONTAGEM\nCORAL", art, 24.0f, rgba(255, 255, 255, 0.95f),
                     DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);

            drawText(L"MONTAGEM CORAL", { full.left + 236, full.top + 318, full.left + 460, full.top + 348 },
                     18.0f, rgba(255, 255, 255, 0.98f), DWRITE_FONT_WEIGHT_BOLD);
            drawText(L"Apple Music 无损 · 60ms 实时追词", { full.left + 236, full.top + 348, full.left + 468, full.top + 374 },
                     12.8f, hexColor(0xff7a90, 0.92f), DWRITE_FONT_WEIGHT_SEMI_BOLD);

            // Flowing Apple Music Sing Lyrics on right half
            const wchar_t* lyr[5] = {
                L"Golden coastal light across the tide",
                L"Every wave in crystal motion",
                L"Feel the horizon breathing slow",
                L"Drifting into Sonoma twilight",
                L"Pure glass, weightless in time"
            };
            for (int i = 0; i < 5; ++i) {
                float y = full.top + 96.0f + i * 64.0f;
                bool cur = (i == 1);
                drawText(lyr[i], { full.left + 482, y, full.right - 28, y + 48 },
                         cur ? 22.0f : 17.5f,
                         rgba(255, 255, 255, cur ? 0.98f : 0.34f),
                         DWRITE_FONT_WEIGHT_BOLD);
            }
        } else {
            // Authentic macOS Clean Light-Mode WeChat Conversation Window
            solid->SetColor(hexColor(0xf5f5f7, 0.98f));
            dc->FillRectangle(full, solid.Get());
            solid->SetColor(hexColor(0xeaecef, 0.98f));
            dc->FillRectangle({ full.left, full.top, full.left + 220.0f, full.bottom }, solid.Get());
            solid->SetColor(rgba(0, 0, 0, 0.07f));
            dc->DrawLine({ full.left + 220.0f, full.top }, { full.left + 220.0f, full.bottom }, solid.Get(), 1.0f);
            dc->DrawLine({ full.left + 220.0f, full.top + 50.0f }, { full.right, full.top + 50.0f }, solid.Get(), 1.0f);

            drawText(L"设计工作室群 (8)", { full.left + 244, full.top + 10, full.right - 24, full.top + 42 },
                     15.5f, hexColor(0x181c24), DWRITE_FONT_WEIGHT_BOLD);

            const wchar_t* chats[4] = { L"设计工作室群", L"爱运动的Cc", L"文件传输助手", L"产品视觉组" };
            for (int i = 0; i < 4; ++i) {
                float y = full.top + 66.0f + i * 58.0f;
                if (i == 0) {
                    solid->SetColor(hexColor(0xd8dde6));
                    dc->FillRoundedRectangle(D2D1::RoundedRect({ full.left + 10, y, full.left + 210, y + 50 }, 8, 8), solid.Get());
                }
                solid->SetColor(hexColor(i == 0 ? 0x07c160 : 0x38bdf8));
                dc->FillRoundedRectangle(D2D1::RoundedRect({ full.left + 20, y + 9, full.left + 52, y + 41 }, 7, 7), solid.Get());
                drawText(chats[i], { full.left + 62, y + 8, full.left + 202, y + 30 }, 13.5f,
                         hexColor(0x181c24), DWRITE_FONT_WEIGHT_BOLD);
                drawText(L"这套海景桌面真的跟 Mac 一模一样！", { full.left + 62, y + 28, full.left + 202, y + 46 }, 11.0f,
                         hexColor(0x64748b), DWRITE_FONT_WEIGHT_REGULAR);
            }

            // Chat bubbles
            D2D1_RECT_F b1 = { full.left + 248, full.top + 78, full.left + 568, full.top + 124 };
            solid->SetColor(hexColor(0xffffff));
            dc->FillRoundedRectangle(D2D1::RoundedRect(b1, 10, 10), solid.Get());
            drawText(L"刚截了张桌面，完全分不出是 Win 还是 Mac", { b1.left + 14, b1.top, b1.right - 14, b1.bottom },
                     13.8f, hexColor(0x181c24), DWRITE_FONT_WEIGHT_REGULAR);

            D2D1_RECT_F b2 = { full.right - 340, full.top + 146, full.right - 32, full.top + 192 };
            solid->SetColor(hexColor(0x95ec69));
            dc->FillRoundedRectangle(D2D1::RoundedRect(b2, 10, 10), solid.Get());
            drawText(L"点击灵动岛圆形图标秒回，丝滑满帧 ✨", { b2.left + 14, b2.top, b2.right - 14, b2.bottom },
                     13.8f, hexColor(0x111827), DWRITE_FONT_WEIGHT_REGULAR);
        }

        // Authentic macOS Traffic Lights (Red / Yellow / Green)
        const uint32_t tl[3] = { 0xff5f57, 0xfebc2e, 0x28c840 };
        for (int i = 0; i < 3; ++i) {
            solid->SetColor(hexColor(tl[i]));
            dc->FillEllipse(D2D1::Ellipse({ full.left + 24.0f + i * 20.0f, full.top + 24.0f }, 6.2f, 6.2f), solid.Get());
        }

        dc->PopLayer();

        solid->SetColor(rgba(255, 255, 255, 0.55f));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(full, rad, rad), solid.Get(), 1.2f);
        solid->SetColor(rgba(0, 0, 0, 0.16f));
        dc->DrawRoundedRectangle(D2D1::RoundedRect({ full.left - 0.6f, full.top - 0.6f, full.right + 0.6f, full.bottom + 0.6f }, rad + 0.6f, rad + 0.6f), solid.Get(), 1.0f);

        dc->EndDraw();
    }

    // 220-Strip Silky Cubic-Bezier Genie Minimize Effect
    void drawGenieWindow(ID2D1Bitmap1* bmp, D2D1_RECT_F srcRect, D2D1_POINT_2F dstPt, float p) {
        p = clamp01(p);
        if (!bmp || p >= 0.999f) return;

        float bw = (float)bmp->GetPixelSize().width;
        float bh = (float)bmp->GetPixelSize().height;

        if (p <= 0.001f) {
            for (int k = 3; k >= 1; --k) {
                float pad = k * 9.0f;
                solid->SetColor(rgba(6, 10, 18, 0.12f / k));
                dc->FillRoundedRectangle(D2D1::RoundedRect(
                    { srcRect.left - pad * 0.4f, srcRect.top + k * 7.0f, srcRect.right + pad * 0.4f, srcRect.bottom + k * 9.0f + pad * 0.4f },
                    20.0f, 20.0f), solid.Get());
            }
            dc->DrawBitmap(bmp, srcRect, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
            return;
        }

        float funnelT = easeOutCubic(clamp01(p / 0.48f));
        float slideT  = easeInOutCubic(clamp01((p - 0.12f) / 0.88f));
        float topY = lerpf(srcRect.top, dstPt.y - 8.0f, slideT);
        float botY = lerpf(srcRect.bottom, dstPt.y + 4.0f, easeOutCubic(clamp01(p * 1.35f)));

        float dstHalfW = lerpf(22.0f, 9.0f, slideT);
        const int STRIPS = 220;
        float alpha = (p > 0.86f) ? clamp01(1.0f - (p - 0.86f) / 0.14f) : 1.0f;

        for (int i = 0; i < STRIPS; ++i) {
            float u0 = (float)i / STRIPS;
            float u1 = (float)(i + 1) / STRIPS;
            float y0 = lerpf(topY, botY, u0);
            float y1 = lerpf(topY, botY, u1);
            if (y1 - y0 < 0.1f) continue;

            float ny = clamp01((0.5f * (y0 + y1) - srcRect.top) / std::max(1.0f, dstPt.y - srcRect.top));
            float pinch = clamp01(smootherstep(ny) * funnelT + slideT * 0.42f);

            float xL = lerpf(srcRect.left,  dstPt.x - dstHalfW, pinch);
            float xR = lerpf(srcRect.right, dstPt.x + dstHalfW, pinch);

            D2D1_RECT_F sR = { 0.0f, u0 * bh, bw, u1 * bh };
            D2D1_RECT_F dR = { xL, y0, xR, y1 + 0.55f };
            dc->DrawBitmap(bmp, dR, alpha, D2D1_INTERPOLATION_MODE_LINEAR, sR);
        }
    }

    // 3D Perspective Stage Manager Strip on Left Edge
    void drawStageManager3D(float leftX, float topY, float cardW, float cardH, float gapY,
                            int activeIdx, float appear, float t) {
        if (appear <= 0.01f) return;
        ID2D1Bitmap1* bmps[3] = { winBmpFinder.Get(), winBmpMusic.Get(), winBmpWeChat.Get() };
        ID2D1Bitmap1* badges[3] = {
            realModFinder.Get(),
            findRealIcon(L"网易云"),
            findRealIcon(L"微信")
        };

        ComPtr<ID2D1Effect> fx3d;
        dc->CreateEffect(CLSID_D2D13DPerspectiveTransform, &fx3d);

        for (int i = 0; i < 3; ++i) {
            float itemAppear = springPop(clamp01((appear - i * 0.07f) / 0.72f));
            float xOff = lerpf(-150.0f, 0.0f, itemAppear);
            float y = topY + i * (cardH + gapY);
            bool isSel = (i == activeIdx);
            float cx = leftX + xOff + (isSel ? 10.0f : 0.0f);
            float cy = y + std::sin(t * 1.8f + i * 1.2f) * 2.0f;

            solid->SetColor(rgba(0, 0, 0, 0.24f * itemAppear));
            dc->FillRoundedRectangle(D2D1::RoundedRect({ cx + 10, cy + 12, cx + cardW - 8, cy + cardH + 6 }, 12, 12), solid.Get());

            if (fx3d && bmps[i]) {
                D2D1_MATRIX_3X2_F saved;
                dc->GetTransform(&saved);
                float sx = cardW / 840.0f, sy = cardH / 520.0f;
                fx3d->SetInput(0, bmps[i]);
                fx3d->SetValue(D2D1_3DPERSPECTIVETRANSFORM_PROP_DEPTH, 1100.0f);
                fx3d->SetValue(D2D1_3DPERSPECTIVETRANSFORM_PROP_PERSPECTIVE_ORIGIN, D2D1::Vector2F(420.0f, 260.0f));
                fx3d->SetValue(D2D1_3DPERSPECTIVETRANSFORM_PROP_ROTATION_ORIGIN, D2D1::Vector3F(0.0f, 260.0f, 0.0f));
                fx3d->SetValue(D2D1_3DPERSPECTIVETRANSFORM_PROP_ROTATION,
                               D2D1::Vector3F(0.0f, isSel ? -15.0f : -24.0f, 0.0f));
                dc->SetTransform(D2D1::Matrix3x2F::Scale(sx, sy) * D2D1::Matrix3x2F::Translation(cx, cy) * saved);
                dc->DrawImage(fx3d.Get(), D2D1_INTERPOLATION_MODE_LINEAR);
                dc->SetTransform(saved);
            }
            if (badges[i]) {
                drawRealIcon(cx + 22.0f, cy + cardH - 10.0f, 38.0f, badges[i], itemAppear);
            }
        }
    }

    // 1:1 EXACT Top Adaptive Transparent Finder Bar + Dynamic Island + Circular App Droplet (Matches User Screenshot!)
    void drawDaylightFinderAndIsland(float barW, float barH, float t,
                                     float glassTintPct,          // 0.0 = pure adaptive transparent sky; >0 = 1% linear glass demo
                                     bool wechatDropletMode,      // false = music droplet, true = incoming WeChat icon droplet
                                     float dropletPop,            // 0..1 spring scale of right circular droplet
                                     float& outDropletCenterX,
                                     float& outCcCenterX) {
        if (glassTintPct > 0.002f) {
            drawLiquidGlass({ 0, 0, barW, barH }, 0.0f, rgba(18, 22, 30, glassTintPct), 0.18f, 0.0f, 0.25f);
        }

        // Crisp dark charcoal macOS ink over bright Sonoma sky (switches smoothly to white if user drags glassTintPct > 42%)
        const bool useWhiteInk = (glassTintPct > 0.42f);
        const D2D1_COLOR_F inkStrong = useWhiteInk ? rgba(255, 255, 255, 0.96f) : rgba(18, 22, 30, 0.92f);
        const D2D1_COLOR_F inkMed    = useWhiteInk ? rgba(242, 246, 255, 0.86f) : rgba(24, 30, 40, 0.82f);

        float midY = barH * 0.5f;
        float fs = 13.2f;

        // Left: Outline user icon + "Admin   桌面   窗口   前往" (exact match to screenshot!)
        float lx = 14.0f;
        solid->SetColor(inkStrong);
        dc->DrawEllipse(D2D1::Ellipse({ lx + 7.2f, midY }, 7.2f, 7.2f), solid.Get(), 1.25f);
        dc->DrawEllipse(D2D1::Ellipse({ lx + 7.2f, midY - 1.6f }, 2.2f, 2.2f), solid.Get(), 1.15f);
        dc->DrawLine({ lx + 3.4f, midY + 4.2f }, { lx + 11.0f, midY + 4.2f }, solid.Get(), 1.15f);
        lx += 22.0f;

        drawText(L"Admin", { lx, 0, lx + 52.0f, barH }, fs, inkStrong, DWRITE_FONT_WEIGHT_BOLD);
        lx += 54.0f;
        const wchar_t* menus[3] = { L"桌面", L"窗口", L"前往" };
        for (int i = 0; i < 3; ++i) {
            drawText(menus[i], { lx, 0, lx + 42.0f, barH }, fs, inkMed, DWRITE_FONT_WEIGHT_SEMI_BOLD);
            lx += 44.0f;
        }

        // Right cluster (exact match to screenshot: "11月27日 周五 23:38", CC, Search, [中] IME keycap, Battery, Wi-Fi, 2x2 Grid, Real Tray Icons!)
        float rx = barW - 14.0f;
        float clkW = 128.0f;
        rx -= clkW;
        drawText(L"11月27日 周五 23:38", { rx, 0, rx + clkW, barH }, 12.6f, inkStrong,
                 DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING);

        // Control Center switches
        rx -= 26.0f;
        outCcCenterX = rx + 11.0f;
        {
            float cx = outCcCenterX, cy = midY;
            solid->SetColor(inkStrong);
            dc->DrawRoundedRectangle(D2D1::RoundedRect({ cx - 7.0f, cy - 5.2f, cx + 7.0f, cy - 0.6f }, 2.3f, 2.3f), solid.Get(), 1.15f);
            dc->FillEllipse(D2D1::Ellipse({ cx + 4.0f, cy - 2.9f }, 1.7f, 1.7f), solid.Get());
            dc->FillRoundedRectangle(D2D1::RoundedRect({ cx - 7.0f, cy + 0.8f, cx + 7.0f, cy + 5.4f }, 2.3f, 2.3f), solid.Get());
            solid->SetColor(useWhiteInk ? rgba(20, 24, 32, 0.95f) : rgba(245, 248, 252, 0.95f));
            dc->FillEllipse(D2D1::Ellipse({ cx - 4.0f, cy + 3.1f }, 1.6f, 1.6f), solid.Get());
        }

        // Search Magnifier
        rx -= 23.0f;
        {
            float sx = rx + 10.0f, sy = midY - 0.8f;
            solid->SetColor(inkStrong);
            dc->DrawEllipse(D2D1::Ellipse({ sx - 1.0f, sy - 1.0f }, 4.3f, 4.3f), solid.Get(), 1.35f);
            dc->DrawLine({ sx + 2.0f, sy + 2.0f }, { sx + 5.4f, sy + 5.4f }, solid.Get(), 1.45f);
        }

        // Solid macOS [中] Input Method Keycap Badge (exact match to screenshot!)
        rx -= 24.0f;
        {
            D2D1_RECT_F imeR = { rx + 2.0f, midY - 6.8f, rx + 18.0f, midY + 6.8f };
            solid->SetColor(inkStrong);
            dc->FillRoundedRectangle(D2D1::RoundedRect(imeR, 3.2f, 3.2f), solid.Get());
            drawText(L"中", imeR, 9.8f,
                     useWhiteInk ? rgba(16, 20, 28, 0.98f) : rgba(255, 255, 255, 0.98f),
                     DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
        }

        // Battery capsule
        rx -= 32.0f;
        {
            float bx = rx + 3.0f, by = midY - 5.6f, bw = 22.0f, bh = 11.2f;
            solid->SetColor(inkMed);
            dc->DrawRoundedRectangle(D2D1::RoundedRect({ bx, by, bx + bw, by + bh }, 3.0f, 3.0f), solid.Get(), 1.15f);
            solid->SetColor(inkStrong);
            dc->FillRoundedRectangle(D2D1::RoundedRect({ bx + 1.8f, by + 1.8f, bx + bw * 0.84f, by + bh - 1.8f }, 1.6f, 1.6f), solid.Get());
            dc->FillRoundedRectangle(D2D1::RoundedRect({ bx + bw + 1.0f, by + 3.4f, bx + bw + 2.6f, by + bh - 3.4f }, 0.8f, 0.8f), solid.Get());
        }

        // Wi-Fi 3-arc glyph
        rx -= 23.0f;
        {
            float wx = rx + 10.5f, wy = midY + 4.0f;
            solid->SetColor(inkStrong);
            dc->FillEllipse(D2D1::Ellipse({ wx, wy }, 1.5f, 1.5f), solid.Get());
            for (int arc = 1; arc <= 3; ++arc) {
                float r = arc * 2.9f;
                ComPtr<ID2D1PathGeometry> pg;
                d2dFac->CreatePathGeometry(&pg);
                ComPtr<ID2D1GeometrySink> sk;
                pg->Open(&sk);
                sk->BeginFigure({ wx - r * 0.72f, wy - r * 0.68f }, D2D1_FIGURE_BEGIN_HOLLOW);
                sk->AddQuadraticBezier({ { wx, wy - r * 1.16f }, { wx + r * 0.72f, wy - r * 0.68f } });
                sk->EndFigure(D2D1_FIGURE_END_OPEN);
                sk->Close();
                dc->DrawGeometry(pg.Get(), solid.Get(), 1.3f);
            }
        }

        // 2x2 Tray Grid Icon
        rx -= 22.0f;
        {
            float gx = rx + 9.5f, gy = midY;
            solid->SetColor(inkMed);
            for (int r = 0; r < 2; ++r) {
                for (int c = 0; c < 2; ++c) {
                    dc->FillRoundedRectangle(D2D1::RoundedRect(
                        { gx - 4.4f + c * 5.2f, gy - 4.4f + r * 5.2f, gx - 0.8f + c * 5.2f, gy - 0.8f + r * 5.2f },
                        1.0f, 1.0f), solid.Get());
                }
            }
        }

        // 9 Real Full-Color Tray Icons (matching screenshot's vibrant top-right tray strip!)
        if (!realPinned.empty()) {
            const wchar_t* trayKeys[8] = { L"百度", L"UU", L"Clash", L"QQ", L"微信", L"抖音", L"网易云", L"Gemini" };
            for (int i = 0; i < 8; ++i) {
                if (i == 3) {
                    rx -= 16.0f;
                    drawText(L"›", { rx, 0, rx + 14.0f, barH - 1.0f }, 14.0f, inkMed,
                             DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
                }
                ID2D1Bitmap1* bm = findRealIcon(trayKeys[i]);
                if (bm) {
                    rx -= 23.0f;
                    drawRealIcon(rx + 9.0f, midY, 16.0f, bm, 0.96f, false);
                }
            }
        }

        // === CENTER PURE-BLACK CAPSULE DYNAMIC ISLAND + RIGHT CIRCULAR DROPLET ===
        float icx = barW * 0.5f - 12.0f;
        float iw = wechatDropletMode ? 248.0f : 216.0f;
        float ih = 25.0f;
        float iy = 3.5f;
        D2D1_RECT_F ir = { icx - iw * 0.5f, iy, icx + iw * 0.5f, iy + ih };

        // Subtle elevation shadow under obsidian capsule
        solid->SetColor(rgba(0, 0, 0, 0.24f));
        dc->FillRoundedRectangle(D2D1::RoundedRect({ ir.left, ir.top + 2.0f, ir.right, ir.bottom + 2.5f }, ih * 0.5f, ih * 0.5f), solid.Get());

        solid->SetColor(rgba(8, 10, 14, 0.98f));
        dc->FillRoundedRectangle(D2D1::RoundedRect(ir, ih * 0.5f, ih * 0.5f), solid.Get());
        solid->SetColor(rgba(255, 255, 255, 0.14f));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(ir, ih * 0.5f, ih * 0.5f), solid.Get(), 0.9f);

        float iMidY = (ir.top + ir.bottom) * 0.5f;
        // Mini rounded album art on left of Dynamic Island (matches screenshot's B&W portrait thumbnail!)
        D2D1_RECT_F ma = { ir.left + 5.0f, iMidY - 8.5f, ir.left + 22.0f, iMidY + 8.5f };
        auto maBr = makeLinGrad(ma.left, ma.top, ma.right, ma.bottom, {
            { 0.0f, hexColor(0xe2e8f0) }, { 1.0f, hexColor(0x475569) }
        });
        dc->FillRoundedRectangle(D2D1::RoundedRect(ma, 5.5f, 5.5f), maBr.Get());
        solid->SetColor(rgba(15, 23, 42, 0.85f));
        dc->FillEllipse(D2D1::Ellipse({ (ma.left + ma.right) * 0.5f, iMidY + 2.5f }, 4.5f, 4.8f), solid.Get());
        solid->SetColor(rgba(248, 250, 252, 0.95f));
        dc->FillEllipse(D2D1::Ellipse({ (ma.left + ma.right) * 0.5f, iMidY - 2.5f }, 3.0f, 3.0f), solid.Get());

        drawText(wechatDropletMode ? L"微信 · 收到新消息  点击查看" : L"MONTAGEM CORAL...",
                 { ma.right + 7.0f, ir.top, ir.right - 30.0f, ir.bottom },
                 11.2f, rgba(248, 250, 252, 0.95f), DWRITE_FONT_WEIGHT_BOLD);

        // Live 4-bar equalizer on right of Dynamic Island
        for (int b = 0; b < 4; ++b) {
            float bh = 3.5f + 7.5f * (0.5f + 0.5f * std::sin(t * 10.0f + b * 1.5f));
            float bx = ir.right - 22.0f + b * 4.0f;
            solid->SetColor(wechatDropletMode ? hexColor(0x30d158) : rgba(244, 114, 182, 0.92f));
            dc->FillRoundedRectangle(D2D1::RoundedRect({ bx, iMidY - bh * 0.5f, bx + 2.2f, iMidY + bh * 0.5f }, 1.1f, 1.1f), solid.Get());
        }

        // Independent Circular App Droplet beside Dynamic Island (matches screenshot & Req #17!)
        outDropletCenterX = ir.right + 18.0f;
        if (dropletPop > 0.01f) {
            float dp = springPop(dropletPop);
            float dr = 12.5f * dp;
            D2D1_POINT_2F dpt = { outDropletCenterX, iMidY };

            solid->SetColor(rgba(8, 10, 14, 0.96f * clamp01(dropletPop * 2.0f)));
            dc->FillEllipse(D2D1::Ellipse(dpt, dr, dr), solid.Get());

            if (wechatDropletMode) {
                // Pulsing green ring + real WeChat icon inside circular droplet!
                float pulse = 0.5f + 0.5f * std::sin(t * 7.5f);
                solid->SetColor(hexColor(0x30d158, (0.45f + 0.45f * pulse) * dp));
                dc->DrawEllipse(D2D1::Ellipse(dpt, dr + 1.5f * pulse, dr + 1.5f * pulse), solid.Get(), 1.4f);
                if (ID2D1Bitmap1* wx = findRealIcon(L"微信")) {
                    drawRealIcon(dpt.x, dpt.y, dr * 1.45f, wx, dp, false);
                }
            } else {
                // Subtle green music emblem matching user's screenshot!
                solid->SetColor(hexColor(0x22c55e, 0.92f * dp));
                dc->DrawEllipse(D2D1::Ellipse(dpt, dr * 0.62f, dr * 0.62f), solid.Get(), 1.5f);
                dc->FillEllipse(D2D1::Ellipse(dpt, 2.6f * dp, 2.6f * dp), solid.Get());
            }
        }
    }

    // 1:1 EXACT 4-Card Right-Side Stacked Frosted Glass Column (Clock + Weather + Organizer Box + Document Mapping!)
    void drawExactUserRightStack(float screenW, float barH, float t, float alpha,
                                 float fileDropProgress, int docHoverRow, float docScrollOffset) {
        if (alpha <= 0.01f) return;
        float a = clamp01(alpha);
        const float w = 266.0f;
        const float x0 = screenW - 18.0f - w;
        float y = barH + 16.0f;

        // 1. Clock Widget (266 x 118, warm silver-daylight frosted glass matching screenshot!)
        D2D1_RECT_F clkR = { x0, y, x0 + w, y + 118.0f };
        drawLiquidGlass(clkR, 22.0f, rgba(186, 194, 204, 0.48f * a), 0.72f * a, 0.22f * a, 0.95f);
        {
            float dcx = clkR.left + 62.0f, dcy = (clkR.top + clkR.bottom) * 0.5f, drad = 39.0f;
            solid->SetColor(rgba(255, 255, 255, 0.36f * a));
            dc->DrawEllipse(D2D1::Ellipse({ dcx, dcy }, drad, drad), solid.Get(), 1.1f);
            for (int k = 0; k < 12; ++k) {
                float ang = k * PIF / 6.0f;
                float rIn = (k % 3 == 0) ? (drad - 6.0f) : (drad - 3.6f);
                solid->SetColor(rgba(255, 255, 255, (k % 3 == 0 ? 0.88f : 0.48f) * a));
                dc->DrawLine({ dcx + std::cos(ang) * rIn, dcy + std::sin(ang) * rIn },
                             { dcx + std::cos(ang) * (drad - 1.2f), dcy + std::sin(ang) * (drad - 1.2f) },
                             solid.Get(), (k % 3 == 0) ? 1.5f : 1.0f);
            }
            float hAng = -PIF * 0.5f + (11.0f + 38.0f / 60.0f) * PIF / 6.0f;
            float mAng = -PIF * 0.5f + 38.0f * PIF / 30.0f;
            float sAng = -PIF * 0.5f + (t * 1.0472f + 3.6f);
            solid->SetColor(rgba(255, 255, 255, 0.95f * a));
            dc->DrawLine({ dcx, dcy }, { dcx + std::cos(hAng) * 19.0f, dcy + std::sin(hAng) * 19.0f }, solid.Get(), 2.1f);
            dc->DrawLine({ dcx, dcy }, { dcx + std::cos(mAng) * 28.0f, dcy + std::sin(mAng) * 28.0f }, solid.Get(), 1.6f);
            solid->SetColor(hexColor(0xff3b30, 0.96f * a));
            dc->DrawLine({ dcx - std::cos(sAng) * 6.5f, dcy - std::sin(sAng) * 6.5f },
                         { dcx + std::cos(sAng) * 32.0f, dcy + std::sin(sAng) * 32.0f }, solid.Get(), 1.25f);
            dc->FillEllipse(D2D1::Ellipse({ dcx, dcy }, 2.2f, 2.2f), solid.Get());

            drawText(L"23:38", { clkR.left + 120.0f, clkR.top + 22.0f, clkR.right - 14.0f, clkR.top + 70.0f },
                     36.0f, rgba(255, 255, 255, 0.96f * a), DWRITE_FONT_WEIGHT_LIGHT);
            drawText(L"11月27日 周五", { clkR.left + 122.0f, clkR.top + 70.0f, clkR.right - 14.0f, clkR.top + 96.0f },
                     12.8f, rgba(242, 246, 252, 0.88f * a), DWRITE_FONT_WEIGHT_REGULAR);
        }
        y = clkR.bottom + 12.0f;

        // 2. Weather Widget (266 x 128, "Shanghai / 12° / Smoky haze / 高/低 10° / 19° · 湿度 64%")
        D2D1_RECT_F wR = { x0, y, x0 + w, y + 128.0f };
        drawLiquidGlass(wR, 22.0f, rgba(146, 152, 160, 0.50f * a), 0.68f * a, 0.22f * a, 0.90f);
        {
            drawText(L"Shanghai", { wR.left + 18.0f, wR.top + 12.0f, wR.right - 74.0f, wR.top + 34.0f },
                     14.5f, rgba(255, 255, 255, 0.96f * a), DWRITE_FONT_WEIGHT_SEMI_BOLD);
            drawText(L"12°", { wR.left + 16.0f, wR.top + 36.0f, wR.left + 120.0f, wR.top + 82.0f },
                     38.0f, rgba(255, 255, 255, 0.96f * a), DWRITE_FONT_WEIGHT_LIGHT);
            drawText(L"Smoky haze", { wR.left + 18.0f, wR.top + 82.0f, wR.left + 160.0f, wR.top + 102.0f },
                     12.0f, rgba(244, 247, 252, 0.90f * a), DWRITE_FONT_WEIGHT_REGULAR);
            drawText(L"高/低 10° / 19°  ·  湿度 64%", { wR.left + 18.0f, wR.top + 101.0f, wR.right - 12.0f, wR.top + 120.0f },
                     11.0f, rgba(232, 238, 248, 0.80f * a), DWRITE_FONT_WEIGHT_REGULAR);

            float sx = wR.right - 36.0f, sy = wR.top + 38.0f;
            solid->SetColor(hexColor(0xfacc15, 0.96f * a));
            dc->FillEllipse(D2D1::Ellipse({ sx - 4.0f, sy - 5.5f }, 9.0f, 9.0f), solid.Get());
            solid->SetColor(rgba(255, 255, 255, 0.96f * a));
            dc->FillEllipse(D2D1::Ellipse({ sx - 3.0f, sy + 2.5f }, 9.0f, 7.8f), solid.Get());
            dc->FillEllipse(D2D1::Ellipse({ sx + 6.0f, sy + 4.0f }, 8.0f, 6.8f), solid.Get());
            dc->FillRoundedRectangle(D2D1::RoundedRect({ sx - 12.0f, sy + 1.5f, sx + 14.0f, sy + 11.0f }, 4.8f, 4.8f), solid.Get());
        }
        y = wR.bottom + 12.0f;

        // 3. Desktop File Organizer Box (266 x 194, matching screenshot's "工作收纳筐" + 5 micro buttons + items!)
        D2D1_RECT_F boxR = { x0, y, x0 + w, y + 194.0f };
        drawLiquidGlass(boxR, 20.0f, rgba(132, 142, 154, 0.50f * a), 0.68f * a, 0.22f * a, 0.88f);
        {
            drawMacFolderGlyph(boxR.left + 22.0f, boxR.top + 20.0f, 16.0f, true, a);
            drawText(L"工作收纳", { boxR.left + 35.0f, boxR.top + 8.0f, boxR.left + 112.0f, boxR.top + 32.0f },
                     12.5f, rgba(255, 255, 255, 0.95f * a), DWRITE_FONT_WEIGHT_BOLD);

            const wchar_t* btns[5] = { L"🔍", L"⇅", L"+", L"−", L"×" };
            for (int b = 0; b < 5; ++b) {
                float bx = boxR.right - 118.0f + b * 22.0f;
                D2D1_RECT_F br = { bx, boxR.top + 10.0f, bx + 18.0f, boxR.top + 28.0f };
                solid->SetColor(rgba(255, 255, 255, 0.16f * a));
                dc->FillEllipse(D2D1::Ellipse({ bx + 9.0f, boxR.top + 19.0f }, 9.0f, 9.0f), solid.Get());
                drawText(btns[b], br, 10.5f, rgba(255, 255, 255, 0.92f * a),
                         DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
            }

            // Item 1: Google Flow
            float ic1x = boxR.left + 64.0f, ic1y = boxR.top + 72.0f;
            solid->SetColor(hexColor(0x090b10, 0.96f * a));
            dc->FillRoundedRectangle(D2D1::RoundedRect({ ic1x - 20, ic1y - 20, ic1x + 20, ic1y + 20 }, 9, 9), solid.Get());
            auto prism = makeLinGrad(ic1x - 16, ic1y - 12, ic1x + 16, ic1y + 12, {
                { 0.0f, hexColor(0xffffff, a) }, { 0.5f, hexColor(0x38bdf8, a) }, { 1.0f, hexColor(0xf97316, a) }
            });
            dc->FillRoundedRectangle(D2D1::RoundedRect({ ic1x - 14, ic1y - 10, ic1x + 14, ic1y + 10 }, 5, 5), prism.Get());
            drawText(L"Google Flow", { ic1x - 48, ic1y + 23, ic1x + 48, ic1y + 40 }, 11.0f,
                     rgba(255, 255, 255, 0.94f * a), DWRITE_FONT_WEIGHT_REGULAR, DWRITE_TEXT_ALIGNMENT_CENTER,
                     DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);

            // Item 2: MacDock
            float ic2x = boxR.right - 64.0f, ic2y = boxR.top + 72.0f;
            drawMacDockDesktopShortcut(ic2x, ic2y, 40.0f, a);

            // Item 3: 下载网址.txt
            float ic3x = boxR.left + 64.0f, ic3y = boxR.top + 144.0f;
            solid->SetColor(rgba(250, 252, 255, 0.96f * a));
            dc->FillRoundedRectangle(D2D1::RoundedRect({ ic3x - 15, ic3y - 19, ic3x + 15, ic3y + 19 }, 4, 4), solid.Get());
            solid->SetColor(rgba(148, 163, 184, 0.75f * a));
            for (int l = 0; l < 3; ++l) {
                dc->DrawLine({ ic3x - 9, ic3y - 6.0f + l * 6.0f }, { ic3x + 9, ic3y - 6.0f + l * 6.0f }, solid.Get(), 1.3f);
            }
            drawText(L"下载网址.txt", { ic3x - 48, ic3y + 22, ic3x + 48, ic3y + 39 }, 11.0f,
                     rgba(255, 255, 255, 0.94f * a), DWRITE_FONT_WEIGHT_REGULAR, DWRITE_TEXT_ALIGNMENT_CENTER,
                     DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);

            // Animated Item 4 gliding into organizer box during Shot 3!
            if (fileDropProgress > 0.01f) {
                float fp = easeOutBack(clamp01(fileDropProgress), 0.95f);
                float dx = lerpf(boxR.left - 140.0f, ic2x, fp);
                float dy = lerpf(boxR.top + 110.0f, ic3y, fp);
                solid->SetColor(hexColor(0xef4444, 0.95f * a));
                dc->FillRoundedRectangle(D2D1::RoundedRect({ dx - 15, dy - 19, dx + 15, dy + 19 }, 5, 5), solid.Get());
                drawText(L"PDF", { dx - 15, dy - 10, dx + 15, dy + 10 }, 9.5f, rgba(255, 255, 255, a),
                         DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
                drawText(L"视觉方案.pdf", { dx - 48, dy + 22, dx + 48, dy + 39 }, 11.0f,
                         rgba(255, 255, 255, 0.94f * a * clamp01(fileDropProgress * 1.5f)),
                         DWRITE_FONT_WEIGHT_REGULAR, DWRITE_TEXT_ALIGNMENT_CENTER,
                         DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
            }
        }
        y = boxR.bottom + 12.0f;

        // 4. macOS Document Mapping Widget ("📁 文档 (24)" + [最近] [打开↗] + 4 Folder Rows — exact match to screenshot!)
        D2D1_RECT_F docR = { x0, y, x0 + w, y + 210.0f };
        drawLiquidGlass(docR, 22.0f, rgba(38, 48, 60, 0.68f * a), 0.65f * a, 0.28f * a, 0.85f);
        {
            drawMacFolderGlyph(docR.left + 22.0f, docR.top + 21.0f, 15.0f, false, a);
            drawText(L"文档 (24)", { docR.left + 34.0f, docR.top + 9.0f, docR.left + 140.0f, docR.top + 33.0f },
                     12.8f, rgba(255, 255, 255, 0.96f * a), DWRITE_FONT_WEIGHT_BOLD);

            D2D1_RECT_F p1 = { docR.right - 98.0f, docR.top + 11.0f, docR.right - 58.0f, docR.top + 29.0f };
            D2D1_RECT_F p2 = { docR.right - 52.0f, docR.top + 11.0f, docR.right - 12.0f, docR.top + 29.0f };
            solid->SetColor(rgba(255, 255, 255, 0.14f * a));
            dc->FillRoundedRectangle(D2D1::RoundedRect(p1, 9, 9), solid.Get());
            dc->FillRoundedRectangle(D2D1::RoundedRect(p2, 9, 9), solid.Get());
            drawText(L"最近", p1, 10.2f, rgba(240, 246, 255, 0.92f * a), DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
            drawText(L"打开↗", p2, 10.2f, rgba(240, 246, 255, 0.92f * a), DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);

            const wchar_t* dRows[5] = { L"Grok-bot", L"LataloS4(9999)", L"SteamLibrary", L"Documents", L"Sonoma_Assets" };
            ComPtr<ID2D1RoundedRectangleGeometry> listClip;
            d2dFac->CreateRoundedRectangleGeometry(
                D2D1::RoundedRect({ docR.left + 8.0f, docR.top + 38.0f, docR.right - 8.0f, docR.bottom - 10.0f }, 14, 14),
                &listClip);
            dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), listClip.Get()), nullptr);

            for (int r = 0; r < 5; ++r) {
                float ry = docR.top + 40.0f + r * 41.0f - docScrollOffset * 38.0f;
                D2D1_RECT_F rr = { docR.left + 10.0f, ry, docR.right - 10.0f, ry + 36.0f };
                bool hov = (r == docHoverRow);
                solid->SetColor(hov ? hexColor(0x0a84ff, 0.32f * a) : rgba(255, 255, 255, 0.085f * a));
                dc->FillRoundedRectangle(D2D1::RoundedRect(rr, 10, 10), solid.Get());
                if (hov) {
                    solid->SetColor(rgba(255, 255, 255, 0.35f * a));
                    dc->DrawRoundedRectangle(D2D1::RoundedRect(rr, 10, 10), solid.Get(), 1.0f);
                }
                drawMacFolderGlyph(rr.left + 18.0f, (rr.top + rr.bottom) * 0.5f, 17.0f, false, a);
                drawText(dRows[r], { rr.left + 34.0f, rr.top + 3.0f, rr.right - 10.0f, rr.top + 21.0f },
                         11.8f, rgba(255, 255, 255, 0.96f * a), DWRITE_FONT_WEIGHT_SEMI_BOLD);
                drawText(L"文件夹", { rr.left + 34.0f, rr.top + 19.0f, rr.right - 10.0f, rr.bottom - 2.0f },
                         9.6f, rgba(205, 218, 235, 0.72f * a), DWRITE_FONT_WEIGHT_REGULAR);
            }
            dc->PopLayer();
        }
    }

    // 1:1 Pure Symmetrical 21-Icon Sonoma Daylight Liquid Glass Dock (Matches User's Screenshot 1:1!)
    void drawExactUserDock(float cx, float bottomY, float baseIconSz, float t,
                           float cursorX, bool cursorActive,
                           int bounceSlotIdx, float bouncePhase,
                           int wechatUnreadBadge,
                           D2D1_POINT_2F& outFinderPt,
                           D2D1_POINT_2F& outMusicPt,
                           D2D1_POINT_2F& outWeChatPt,
                           D2D1_POINT_2F& outLaunchpadPt) {
        struct SlotItem {
            bool isLaunchpad = false;
            ID2D1Bitmap1* bmp = nullptr;
            std::wstring name;
            bool running = false;
            int badge = 0;
        };

        std::vector<SlotItem> leftSlots;
        leftSlots.push_back({ true, nullptr, L"启动台", false, 0 });

        for (int i = 0; i < (int)realPinned.size(); ++i) {
            const auto& nm = realPinned[i].name;
            bool isDouyin = (nm.find(L"抖音") != std::wstring::npos);
            bool isWx     = (nm.find(L"微信") != std::wstring::npos);
            bool run = (i == 0 || i == 1 || i == 2 || isDouyin || isWx ||
                        nm.find(L"网易云") != std::wstring::npos ||
                        nm.find(L"Gemini") != std::wstring::npos ||
                        nm.find(L"Antigravity") != std::wstring::npos);
            int bdg = isDouyin ? 1 : (isWx ? wechatUnreadBadge : 0);
            leftSlots.push_back({ false, realPinned[i].bmp.Get(), nm, run, bdg });
        }

        const float padX = 11.0f;
        const float gap  = 6.6f;
        const int nL = (int)leftSlots.size();
        const int nR = 2; // Downloads + Trash

        std::vector<float> scales(nL + nR, 1.0f);
        float estW = padX * 2 + (nL + nR) * (baseIconSz + gap) + 14.0f;
        if (cursorActive) {
            float tx = cx - estW * 0.5f + padX;
            for (int i = 0; i < nL + nR; ++i) {
                if (i == nL) tx += 14.0f;
                float icx = tx + baseIconSz * 0.5f;
                float d = (cursorX - icx) / (baseIconSz * 2.1f);
                scales[i] = 1.0f + 0.42f * std::exp(-d * d * 1.85f);
                tx += baseIconSz + gap;
            }
        }

        float totalW = padX * 2 + 14.0f - gap;
        for (int i = 0; i < nL + nR; ++i) {
            totalW += baseIconSz * scales[i] + gap;
        }

        float dockH = baseIconSz + 15.0f;
        float dockRad = 18.5f;
        D2D1_RECT_F dockR = { cx - totalW * 0.5f, bottomY - dockH, cx + totalW * 0.5f, bottomY };

        // Pure Sonoma Daylight Liquid Glass Plate (refract golden coastal grass & turquoise ocean!)
        drawLiquidGlass(dockR, dockRad, rgba(236, 242, 248, 0.38f), 0.76f, 0.28f, 0.95f);

        float x = dockR.left + padX;
        float baseCy = bottomY - dockH * 0.52f;
        int hoveredIdx = -1;
        float bestSc = 1.15f, hovX = 0.0f, hovTop = 0.0f;
        std::wstring hovName;

        for (int i = 0; i < nL + nR; ++i) {
            if (i == nL) {
                x += 2.0f;
                solid->SetColor(rgba(20, 28, 40, 0.22f));
                dc->DrawLine({ x, dockR.top + 10.0f }, { x, dockR.bottom - 10.0f }, solid.Get(), 1.0f);
                x += 12.0f;
            }

            float sz = baseIconSz * scales[i];
            float icx = x + sz * 0.5f;
            float lift = (sz - baseIconSz) * 0.56f;
            float bOff = (i == bounceSlotIdx && bouncePhase > 0.0f)
                       ? (std::abs(std::sin(bouncePhase * PIF * 2.0f)) * 22.0f * (1.0f - bouncePhase * 0.45f))
                       : 0.0f;
            float icy = baseCy - lift - bOff;

            ID2D1Bitmap1* bmp = nullptr;
            std::wstring itemName;
            bool isLp = false, running = false;
            int badge = 0;

            if (i < nL) {
                isLp = leftSlots[i].isLaunchpad;
                bmp = leftSlots[i].bmp;
                itemName = leftSlots[i].name;
                running = leftSlots[i].running;
                badge = leftSlots[i].badge;
                if (i == 0) outLaunchpadPt = { icx, icy };
                if (i == 1) outFinderPt = { icx, icy };
                if (itemName.find(L"网易云") != std::wstring::npos) outMusicPt = { icx, icy };
                if (itemName.find(L"微信") != std::wstring::npos) outWeChatPt = { icx, icy };
            } else if (i == nL) {
                bmp = realModDownloads.Get();
                itemName = L"下载";
            } else {
                bmp = realModTrash.Get();
                itemName = L"废纸篓";
            }

            // Subtle glass floor reflection inside Dock plate
            if (bOff < 14.0f) {
                D2D1_ROUNDED_RECT drr = D2D1::RoundedRect(dockR, dockRad, dockRad);
                ComPtr<ID2D1RoundedRectangleGeometry> dGeo;
                d2dFac->CreateRoundedRectangleGeometry(drr, &dGeo);
                auto mask = makeLinGrad(icx, icy + sz * 0.5f, icx, dockR.bottom, {
                    { 0.0f, rgba(255, 255, 255, 0.14f) },
                    { 1.0f, rgba(255, 255, 255, 0.0f) }
                });
                D2D1_MATRIX_3X2_F sv;
                dc->GetTransform(&sv);
                dc->PushLayer(D2D1::LayerParameters1(dockR, dGeo.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                     D2D1::Matrix3x2F::Identity(), 1.0f, mask.Get()), nullptr);
                float rcy = icy + sz * 0.72f;
                dc->SetTransform(D2D1::Matrix3x2F::Scale(0.95f, -0.40f, { icx, rcy }) * sv);
                if (isLp) drawRealisticLaunchpadIcon(icx, rcy, sz, 1.0f);
                else if (bmp) drawRealIcon(icx, rcy, sz, bmp, 1.0f, false);
                dc->SetTransform(sv);
                dc->PopLayer();
            }

            if (isLp) drawRealisticLaunchpadIcon(icx, icy, sz, 1.0f);
            else if (bmp) drawRealIcon(icx, icy, sz, bmp, 1.0f, true);

            // Crisp macOS red numeric unread badge (e.g. Douyin "1" in screenshot, WeChat "2" on incoming msg!)
            if (badge > 0) {
                float bx = icx + sz * 0.34f, by = icy - sz * 0.34f;
                float br = 8.2f;
                solid->SetColor(hexColor(0xff3b30, 0.98f));
                dc->FillEllipse(D2D1::Ellipse({ bx, by }, br, br), solid.Get());
                solid->SetColor(rgba(255, 255, 255, 0.92f));
                dc->DrawEllipse(D2D1::Ellipse({ bx, by }, br, br), solid.Get(), 1.0f);
                wchar_t bTxt[16]{};
                swprintf_s(bTxt, L"%d", badge);
                drawText(bTxt, { bx - br, by - br, bx + br, by + br }, 9.8f, rgba(255, 255, 255, 0.99f),
                         DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
            }

            if (running) {
                solid->SetColor(rgba(20, 26, 36, 0.68f));
                dc->FillEllipse(D2D1::Ellipse({ icx, bottomY - 3.8f }, 2.0f, 2.0f), solid.Get());
            }

            if (scales[i] > bestSc) {
                bestSc = scales[i];
                hoveredIdx = i;
                hovX = icx;
                hovTop = icy - sz * 0.5f;
                hovName = itemName;
            }
            x += sz + gap;
        }

        if (hoveredIdx >= 0 && !hovName.empty()) {
            float tw = std::max(68.0f, std::min(168.0f, (float)hovName.size() * 12.0f + 26.0f));
            D2D1_RECT_F tt = { hovX - tw * 0.5f, hovTop - 33.0f, hovX + tw * 0.5f, hovTop - 8.0f };
            drawLiquidGlass(tt, 11.0f, rgba(245, 248, 252, 0.78f), 0.75f, 0.18f, 0.9f);
            drawText(hovName, tt, 11.8f, hexColor(0x141822, 0.96f),
                     DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }

    // Unified Sonoma Daylight Liquid Glass Windowed Launchpad (Matches Req #14!)
    void drawDaylightLaunchpad(float cx, float cy, float w, float h, float appear) {
        if (appear <= 0.01f) return;
        float p = springPop(appear);
        D2D1_MATRIX_3X2_F saved;
        dc->GetTransform(&saved);
        dc->SetTransform(D2D1::Matrix3x2F::Scale(lerpf(0.92f, 1.0f, p), lerpf(0.92f, 1.0f, p), { cx, cy }) * saved);

        D2D1_RECT_F box = { cx - w * 0.5f, cy - h * 0.5f, cx + w * 0.5f, cy + h * 0.5f };
        drawLiquidGlass(box, 28.0f, rgba(236, 242, 248, 0.42f * p), 0.82f * p, 0.36f * p, 1.05f);

        D2D1_RECT_F sbar = { cx - 140.0f, box.top + 22.0f, cx + 140.0f, box.top + 52.0f };
        solid->SetColor(rgba(255, 255, 255, 0.46f * p));
        dc->FillRoundedRectangle(D2D1::RoundedRect(sbar, 15, 15), solid.Get());
        solid->SetColor(rgba(255, 255, 255, 0.75f * p));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(sbar, 15, 15), solid.Get(), 1.0f);
        drawText(L"🔍  搜索应用", sbar, 12.5f, rgba(24, 30, 42, 0.76f * p),
                 DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);

        int cols = 6, rows = 3;
        int totalShow = std::min((int)realPinned.size(), cols * rows);
        float cellW = (w - 96.0f) / cols;
        float cellH = (h - 124.0f) / rows;
        for (int i = 0; i < totalShow; ++i) {
            int r = i / cols, c = i % cols;
            float icx = box.left + 48.0f + cellW * (c + 0.5f);
            float icy = box.top + 86.0f + cellH * (r + 0.42f);
            drawRealIcon(icx, icy, 56.0f, realPinned[i].bmp.Get(), p);
            drawText(realPinned[i].name, { icx - 56.0f, icy + 32.0f, icx + 56.0f, icy + 54.0f },
                     11.5f, rgba(255, 255, 255, 0.96f * p), DWRITE_FONT_WEIGHT_SEMI_BOLD,
                     DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
        }

        // Page dots
        for (int d = 0; d < 3; ++d) {
            solid->SetColor(rgba(255, 255, 255, (d == 0 ? 0.95f : 0.42f) * p));
            dc->FillEllipse(D2D1::Ellipse({ cx + (d - 1) * 14.0f, box.bottom - 20.0f }, 3.2f, 3.2f), solid.Get());
        }

        dc->SetTransform(saved);
    }

    // Daylight macOS Notification Banner (Top-Right)
    void drawDaylightNotification(float screenW, float topY, float slideP) {
        if (slideP <= 0.01f) return;
        float sp = easeOutBack(slideP, 0.85f);
        float a = clamp01(slideP * 1.5f);
        float nw = 344.0f, nh = 78.0f;
        float x = lerpf(screenW + 30.0f, screenW - nw - 18.0f, sp);
        D2D1_RECT_F r = { x, topY, x + nw, topY + nh };

        drawLiquidGlass(r, 20.0f, rgba(244, 247, 252, 0.76f * a), 0.82f * a, 0.28f * a, 1.0f);
        if (ID2D1Bitmap1* wx = findRealIcon(L"微信")) {
            drawRealIcon(r.left + 36.0f, (r.top + r.bottom) * 0.5f, 42.0f, wx, a);
        }
        drawText(L"微信  ·  设计工作室群", { r.left + 68.0f, r.top + 13.0f, r.right - 56.0f, r.top + 35.0f },
                 13.5f, hexColor(0x141822, 0.96f * a), DWRITE_FONT_WEIGHT_BOLD);
        drawText(L"现在", { r.right - 52.0f, r.top + 13.0f, r.right - 16.0f, r.top + 34.0f },
                 11.2f, hexColor(0x64748b, 0.85f * a), DWRITE_FONT_WEIGHT_REGULAR, DWRITE_TEXT_ALIGNMENT_TRAILING);
        drawText(L"刚截了张桌面，完全分不出是 Win 还是 Mac", { r.left + 68.0f, r.top + 36.0f, r.right - 16.0f, r.bottom - 12.0f },
                 12.2f, hexColor(0x334155, 0.90f * a), DWRITE_FONT_WEIGHT_REGULAR);
    }

    // Daylight Control Center with 1% Precision Optical Glass Slider
    void drawDaylightControlCenter(float anchorX, float anchorY, float openP, float glassPct) {
        if (openP <= 0.01f) return;
        float sp = easeOutBack(openP, 1.0f);
        float a = clamp01(openP * 1.5f);
        float pw = 312.0f, ph = 214.0f;
        float left = std::min((float)W - pw - 18.0f, anchorX - pw * 0.72f);
        float top = anchorY + 8.0f;

        D2D1_MATRIX_3X2_F saved;
        dc->GetTransform(&saved);
        dc->SetTransform(D2D1::Matrix3x2F::Scale(lerpf(0.88f, 1.0f, sp), lerpf(0.88f, 1.0f, sp), { anchorX, top }) * saved);

        drawLiquidGlass({ left, top, left + pw, top + ph }, 24.0f, rgba(242, 246, 252, 0.74f * a), 0.82f * a, 0.32f * a, 1.0f);

        // Top connectivity pills
        D2D1_RECT_F c1 = { left + 14, top + 14, left + 150, top + 78 };
        D2D1_RECT_F c2 = { left + 162, top + 14, left + pw - 14, top + 78 };
        solid->SetColor(rgba(255, 255, 255, 0.55f * a));
        dc->FillRoundedRectangle(D2D1::RoundedRect(c1, 16, 16), solid.Get());
        dc->FillRoundedRectangle(D2D1::RoundedRect(c2, 16, 16), solid.Get());
        solid->SetColor(hexColor(0x0a84ff, a));
        dc->FillEllipse(D2D1::Ellipse({ c1.left + 24, (c1.top + c1.bottom) * 0.5f }, 13, 13), solid.Get());
        drawText(L"Wi-Fi 6E", { c1.left + 44, c1.top + 12, c1.right - 8, c1.top + 36 }, 12.5f, hexColor(0x141822, a), DWRITE_FONT_WEIGHT_BOLD);
        drawText(L"已连接", { c1.left + 44, c1.top + 34, c1.right - 8, c1.bottom - 10 }, 10.5f, hexColor(0x64748b, a), DWRITE_FONT_WEIGHT_REGULAR);

        solid->SetColor(hexColor(0x30d158, a));
        dc->FillEllipse(D2D1::Ellipse({ c2.left + 24, (c2.top + c2.bottom) * 0.5f }, 13, 13), solid.Get());
        drawText(L"台前调度", { c2.left + 44, c2.top + 12, c2.right - 8, c2.top + 36 }, 12.5f, hexColor(0x141822, a), DWRITE_FONT_WEIGHT_BOLD);
        drawText(L"240Hz 开启", { c2.left + 44, c2.top + 34, c2.right - 8, c2.bottom - 10 }, 10.5f, hexColor(0x64748b, a), DWRITE_FONT_WEIGHT_REGULAR);

        // 1% Precision Optical Slider
        auto drawPillSlider = [&](float sy, const wchar_t* title, float normVal, const std::wstring& rightVal) {
            D2D1_RECT_F sr = { left + 14, sy, left + pw - 14, sy + 54 };
            solid->SetColor(rgba(255, 255, 255, 0.55f * a));
            dc->FillRoundedRectangle(D2D1::RoundedRect(sr, 16, 16), solid.Get());
            drawText(title, { sr.left + 12, sr.top + 5, sr.right - 56, sr.top + 22 }, 11.0f, hexColor(0x334155, a), DWRITE_FONT_WEIGHT_BOLD);
            drawText(rightVal, { sr.right - 54, sr.top + 5, sr.right - 12, sr.top + 22 }, 11.0f, hexColor(0x0a84ff, a), DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING);
            D2D1_RECT_F trk = { sr.left + 12, sr.top + 27, sr.right - 12, sr.bottom - 9 };
            solid->SetColor(rgba(15, 23, 42, 0.12f * a));
            dc->FillRoundedRectangle(D2D1::RoundedRect(trk, 9, 9), solid.Get());
            float fx = lerpf(trk.left + 18.0f, trk.right, clamp01(normVal));
            solid->SetColor(rgba(255, 255, 255, 0.98f * a));
            dc->FillRoundedRectangle(D2D1::RoundedRect({ trk.left, trk.top, fx, trk.bottom }, 9, 9), solid.Get());
            solid->SetColor(rgba(0, 0, 0, 0.18f * a));
            dc->DrawEllipse(D2D1::Ellipse({ fx - 8.5f, (trk.top + trk.bottom) * 0.5f }, 8.5f, 8.5f), solid.Get(), 1.0f);
        };

        int pctInt = (int)std::round(glassPct * 100.0f);
        wchar_t pctBuf[16]{};
        swprintf_s(pctBuf, L"%d%%", pctInt);
        drawPillSlider(top + 90.0f, L"Finder 线性毛玻璃浓度 (1% 步进)", glassPct / 0.45f, pctBuf);
        drawPillSlider(top + 150.0f, L"显示器亮度", 0.86f, L"86%");

        dc->SetTransform(saved);
    }

    // Crisp macOS Black/White Cursor Arrow + Subtle Taptic Click Ring
    void drawCursor(float x, float y, float clickRipple = 0.0f, float alpha = 1.0f) {
        if (alpha <= 0.01f) return;
        if (clickRipple > 0.01f && clickRipple < 0.99f) {
            float rad = lerpf(5.0f, 26.0f, easeOutCubic(clickRipple));
            float ra = (1.0f - clickRipple) * 0.55f * alpha;
            solid->SetColor(rgba(255, 255, 255, ra));
            dc->DrawEllipse(D2D1::Ellipse({ x, y }, rad, rad), solid.Get(), 2.0f);
        }
        ComPtr<ID2D1PathGeometry> pg;
        d2dFac->CreatePathGeometry(&pg);
        ComPtr<ID2D1GeometrySink> sk;
        pg->Open(&sk);
        sk->BeginFigure({ x, y }, D2D1_FIGURE_BEGIN_FILLED);
        sk->AddLine({ x, y + 22.0f });
        sk->AddLine({ x + 5.8f, y + 17.4f });
        sk->AddLine({ x + 10.0f, y + 25.4f });
        sk->AddLine({ x + 13.2f, y + 23.8f });
        sk->AddLine({ x + 9.0f, y + 15.8f });
        sk->AddLine({ x + 16.2f, y + 15.8f });
        sk->EndFigure(D2D1_FIGURE_END_CLOSED);
        sk->Close();

        D2D1_MATRIX_3X2_F saved;
        dc->GetTransform(&saved);
        dc->SetTransform(D2D1::Matrix3x2F::Translation(1.6f, 2.4f) * saved);
        solid->SetColor(rgba(0, 0, 0, 0.32f * alpha));
        dc->FillGeometry(pg.Get(), solid.Get());
        dc->SetTransform(saved);

        solid->SetColor(rgba(14, 16, 22, 0.98f * alpha));
        dc->FillGeometry(pg.Get(), solid.Get());
        solid->SetColor(rgba(255, 255, 255, 0.98f * alpha));
        dc->DrawGeometry(pg.Get(), solid.Get(), 1.6f);
    }

    // Minimalist Apple Cupertino Whisper Caption (Zero dark mud scrim! Pure editorial typography)
    void drawAppleMinimalCaption(float x, float y, const std::wstring& eyebrow, const std::wstring& headline,
                                 float enterP, float exitP, bool darkInkOnSky) {
        float vis = easeOutCubic(enterP) * (1.0f - easeInOutCubic(exitP));
        if (vis <= 0.01f) return;
        float dy = lerpf(16.0f, 0.0f, easeOutCubic(enterP)) - lerpf(0.0f, 10.0f, easeInOutCubic(exitP));

        D2D1_COLOR_F eyeCol  = darkInkOnSky ? rgba(20, 26, 38, 0.62f * vis) : rgba(255, 255, 255, 0.72f * vis);
        D2D1_COLOR_F headCol = darkInkOnSky ? rgba(14, 18, 28, 0.94f * vis) : rgba(255, 255, 255, 0.96f * vis);

        if (!eyebrow.empty()) {
            drawText(eyebrow, { x, y + dy, x + 520.0f, y + dy + 24.0f },
                     13.5f, eyeCol, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,
                     DWRITE_PARAGRAPH_ALIGNMENT_CENTER, !darkInkOnSky);
        }
        drawText(headline, { x, y + dy + 24.0f, x + 680.0f, y + dy + 82.0f },
                 42.0f, headCol, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,
                 DWRITE_PARAGRAPH_ALIGNMENT_CENTER, !darkInkOnSky);
    }

    bool saveFinalBmpAsJpg(const std::wstring& jpgPath) {
        d3dCtx->CopyResource(stagingTex.Get(), finalTex.Get());
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (FAILED(d3dCtx->Map(stagingTex.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;

        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapEncoder> enc;
        ComPtr<IWICBitmapFrameEncode> frame;
        ComPtr<IPropertyBag2> props;
        bool ok = false;
        if (SUCCEEDED(wicFac->CreateStream(&stream)) &&
            SUCCEEDED(stream->InitializeFromFilename(jpgPath.c_str(), GENERIC_WRITE)) &&
            SUCCEEDED(wicFac->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &enc)) &&
            SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
            SUCCEEDED(enc->CreateNewFrame(&frame, &props))) {
            PROPBAG2 opt{};
            wchar_t qName[] = L"ImageQuality";
            opt.pstrName = qName;
            VARIANT var{};
            VariantInit(&var);
            var.vt = VT_R4;
            var.fltVal = 0.93f;
            props->Write(1, &opt, &var);
            if (SUCCEEDED(frame->Initialize(props.Get())) &&
                SUCCEEDED(frame->SetSize(W, H))) {
                std::vector<uint8_t> bgr((size_t)W * H * 3);
                const uint8_t* src = static_cast<const uint8_t*>(mapped.pData);
                for (int y = 0; y < H; ++y) {
                    const uint8_t* row = src + (size_t)y * mapped.RowPitch;
                    uint8_t* dst = bgr.data() + (size_t)y * W * 3;
                    for (int x = 0; x < W; ++x) {
                        dst[x * 3 + 0] = row[x * 4 + 0];
                        dst[x * 3 + 1] = row[x * 4 + 1];
                        dst[x * 3 + 2] = row[x * 4 + 2];
                    }
                }
                WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
                frame->SetPixelFormat(&pf);
                if (SUCCEEDED(frame->WritePixels(H, (UINT)(W * 3), (UINT)bgr.size(), bgr.data())) &&
                    SUCCEEDED(frame->Commit()) &&
                    SUCCEEDED(enc->Commit())) {
                    ok = true;
                }
            }
        }
        d3dCtx->Unmap(stagingTex.Get(), 0);
        return ok;
    }
};

} // namespace promo_ui
