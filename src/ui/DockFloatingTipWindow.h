#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#ifdef _WIN32
#include <d2d1_1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <windows.h>
#include <winrt/base.h>

#include "app/Theme.h"
#include "render/FontManager.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"
#endif

namespace dock_drop_logic {

inline constexpr const wchar_t* kDragShortcutTipText =
    L"请不要直接拖入桌面上的快捷图标，在启动台固定到程序坞即可";

inline std::wstring ToLowerAsciiOrWide(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& c : out) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        else if (c == L'/') c = L'\\';
    }
    return out;
}

inline bool EndsWithExt(const std::wstring& low, const wchar_t* ext) {
    const size_t n = std::char_traits<wchar_t>::length(ext);
    return low.size() >= n && low.compare(low.size() - n, n, ext) == 0;
}

// 判定拖入路径是否为软件可执行文件或快捷图标（触发非模态悬浮引导提示）
inline bool IsSoftwareOrShortcutDropPath(const std::wstring& path) {
    if (path.empty()) return false;
    const std::wstring low = ToLowerAsciiOrWide(path);
    return EndsWithExt(low, L".lnk") || EndsWithExt(low, L".url") ||
           EndsWithExt(low, L".appref-ms") || EndsWithExt(low, L".exe") ||
           EndsWithExt(low, L".msi") || EndsWithExt(low, L".bat") ||
           EndsWithExt(low, L".cmd");
}

// 判定拖入路径是否为快捷方式图标（尤其是桌面快捷图标，避免将易失效的桌面 .lnk 直接钉入程序坞）
inline bool IsShortcutFileDropPath(const std::wstring& path) {
    if (path.empty()) return false;
    const std::wstring low = ToLowerAsciiOrWide(path);
    if (EndsWithExt(low, L".lnk") || EndsWithExt(low, L".url") || EndsWithExt(low, L".appref-ms")) {
        return true;
    }
    if ((low.find(L"\\desktop\\") != std::wstring::npos || low.find(L"\\桌面\\") != std::wstring::npos) &&
        IsSoftwareOrShortcutDropPath(low)) {
        return true;
    }
    return false;
}

inline bool AnySoftwareOrShortcutDrop(const std::vector<std::wstring>& paths) {
    for (const auto& p : paths) {
        if (IsSoftwareOrShortcutDropPath(p)) return true;
    }
    return false;
}

}  // namespace dock_drop_logic

#ifdef _WIN32

// 非模态、鼠标穿透（WS_EX_TRANSPARENT | WS_EX_NOACTIVATE）液态玻璃悬浮提示胶囊：
// • 零弹窗确认、零抢焦点、点击完全穿透，3.8 秒平滑渐隐后自动释放全部位图内存（空闲 0 字节开销）。
class DockFloatingTipWindow {
public:
    DockFloatingTipWindow() = default;
    DockFloatingTipWindow(const DockFloatingTipWindow&) = delete;
    DockFloatingTipWindow& operator=(const DockFloatingTipWindow&) = delete;
    ~DockFloatingTipWindow() { Shutdown(); }

    void Initialize(HINSTANCE hInst, GraphicsDevice& gfx) {
        m_hInst = hInst;
        m_gfx = &gfx;
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.hInstance = hInst;
        wc.lpfnWndProc = &DockFloatingTipWindow::WndProc;
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc);
    }

    void Shutdown() {
        if (m_hwnd) {
            KillTimer(m_hwnd, kTimerTick);
            DestroyWindow(m_hwnd);
            m_hwnd = nullptr;
        }
        ReleaseDib();
        m_visible = false;
    }

    bool IsVisible() const { return m_visible && m_hwnd && IsWindowVisible(m_hwnd) != FALSE; }
    const std::wstring& CurrentText() const { return m_text; }
    uint32_t ShowCount() const { return m_showCount; }

    void ShowTip(const std::wstring& text, HMONITOR targetMonitor, const std::wstring& dockPos,
                 float dockIconSizeDip, float dockMarginDip, const Theme& theme, bool useAppleFont) {
        if (!m_hInst || !m_gfx || text.empty()) return;
        EnsureHwnd();
        if (!m_hwnd) return;

        HMONITOR mon = targetMonitor ? targetMonitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{sizeof(mi)};
        if (!GetMonitorInfoW(mon, &mi)) {
            mi.rcMonitor = {0, 0, 1920, 1080};
            mi.rcWork = mi.rcMonitor;
        }
        UINT dpiX = 96, dpiY = 96;
        if (FAILED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)) || dpiX == 0) {
            dpiX = 96;
        }
        const float s = static_cast<float>(dpiX) / 96.0f;

        m_text = text;
        if (!RenderPillBitmap(text, s, theme, useAppleFont)) return;

        const int monW = mi.rcMonitor.right - mi.rcMonitor.left;
        const int monH = mi.rcMonitor.bottom - mi.rcMonitor.top;
        const int dockSpanPx = static_cast<int>(std::lround((dockIconSizeDip + dockMarginDip + 36.0f) * s));

        int winX = mi.rcMonitor.left + (monW - m_bmpW) / 2;
        int winY = mi.rcMonitor.bottom - dockSpanPx - m_bmpH;
        if (dockPos == L"top") {
            winY = mi.rcMonitor.top + dockSpanPx + static_cast<int>(std::lround(28.0f * s));
        } else if (dockPos == L"left") {
            winX = mi.rcMonitor.left + dockSpanPx;
            winY = mi.rcMonitor.top + (monH - m_bmpH) / 2;
        } else if (dockPos == L"right") {
            winX = mi.rcMonitor.right - dockSpanPx - m_bmpW;
            winY = mi.rcMonitor.top + (monH - m_bmpH) / 2;
        }
        winX = std::clamp<int>(winX, mi.rcMonitor.left + 8, std::max<int>(mi.rcMonitor.left + 8, mi.rcMonitor.right - m_bmpW - 8));
        winY = std::clamp<int>(winY, mi.rcMonitor.top + 36, std::max<int>(mi.rcMonitor.top + 36, mi.rcMonitor.bottom - m_bmpH - 12));

        m_winPt = {winX, winY};
        m_startTickMs = GetTickCount64();
        m_visible = true;
        ++m_showCount;

        CommitLayeredAlpha(245);
        SetWindowPos(m_hwnd, HWND_TOPMOST, winX, winY, m_bmpW, m_bmpH,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SetTimer(m_hwnd, kTimerTick, 30, nullptr);
    }

private:
    static constexpr wchar_t kClassName[] = L"MacDockFloatingTipWnd";
    static constexpr UINT_PTR kTimerTick = 1;
    static constexpr uint64_t kHoldDurationMs = 3400;
    static constexpr uint64_t kFadeOutDurationMs = 420;

    void EnsureHwnd() {
        if (m_hwnd && IsWindow(m_hwnd)) return;
        m_hwnd = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            kClassName, L"MacDockFloatingTip", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, m_hInst, this);
    }

    void ReleaseDib() {
        if (m_memDc) {
            if (m_oldBmp) {
                SelectObject(m_memDc, m_oldBmp);
                m_oldBmp = nullptr;
            }
            DeleteDC(m_memDc);
            m_memDc = nullptr;
        }
        if (m_dib) {
            DeleteObject(m_dib);
            m_dib = nullptr;
        }
        m_bmpW = 0;
        m_bmpH = 0;
    }

    bool RenderPillBitmap(const std::wstring& text, float s, const Theme& theme, bool useAppleFont) {
        IDWriteFactory* dw = m_gfx->DWriteFactory();
        ID2D1Factory1* d2dFac = m_gfx->D2DFactory();
        if (!dw || !d2dFac) return false;

        winrt::com_ptr<IDWriteTextFormat> fmt =
            useAppleFont
                ? FontManager::CreateAppleTextFormat(dw, 13.5f * s, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                                     DWRITE_TEXT_ALIGNMENT_LEADING, false)
                : FontManager::CreateTextFormat(dw, 13.5f * s, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        if (!fmt) return false;
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

        winrt::com_ptr<IDWriteTextLayout> layout;
        if (FAILED(dw->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), fmt.get(),
                                        1600.0f * s, 48.0f * s, layout.put())) ||
            !layout) {
            return false;
        }
        DWRITE_TEXT_METRICS tm{};
        layout->GetMetrics(&tm);

        const float padShadow = std::ceil(8.0f * s);
        const float pillH = std::round(38.0f * s);
        const float iconAreaW = std::round(28.0f * s);
        const float pillW = std::ceil(tm.width + iconAreaW + 34.0f * s);
        const int totalW = std::max(120, static_cast<int>(pillW + padShadow * 2.0f));
        const int totalH = std::max(44, static_cast<int>(pillH + padShadow * 2.0f));

        winrt::com_ptr<IWICImagingFactory> wic;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(wic.put()))) ||
            !wic) {
            return false;
        }
        winrt::com_ptr<IWICBitmap> wicBmp;
        if (FAILED(wic->CreateBitmap(static_cast<UINT>(totalW), static_cast<UINT>(totalH),
                                     GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, wicBmp.put())) ||
            !wicBmp) {
            return false;
        }

        const D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        winrt::com_ptr<ID2D1RenderTarget> rt;
        if (FAILED(d2dFac->CreateWicBitmapRenderTarget(wicBmp.get(), rtProps, rt.put())) || !rt) {
            return false;
        }

        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0, 0, 0, 0.0f));
        const D2D1_RECT_F pillRc = D2D1::RectF(padShadow, padShadow, padShadow + pillW, padShadow + pillH);
        const float rad = pillH * 0.5f;

        // 柔和悬浮投影
        for (int i = 0; i < 3; ++i) {
            const float exp = (1.5f + i * 2.2f) * s;
            winrt::com_ptr<ID2D1SolidColorBrush> shB;
            rt->CreateSolidColorBrush(D2D1::ColorF(0.02f, 0.04f, 0.10f, 0.14f - i * 0.038f), shB.put());
            if (shB) {
                rt->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(pillRc.left - exp * 0.5f, pillRc.top + exp * 0.55f,
                                                  pillRc.right + exp * 0.5f, pillRc.bottom + exp * 0.85f),
                                      rad + exp * 0.4f, rad + exp * 0.4f),
                    shB.get());
            }
        }

        // 高对比温润液态玻璃胶囊底色 + 棱镜细边
        const bool dark = theme.dark;
        const D2D1_GRADIENT_STOP bgStops[2] = {
            {0.0f, dark ? D2D1::ColorF(0.11f, 0.14f, 0.21f, 0.92f) : D2D1::ColorF(0.97f, 0.98f, 1.0f, 0.94f)},
            {1.0f, dark ? D2D1::ColorF(0.07f, 0.09f, 0.15f, 0.95f) : D2D1::ColorF(0.91f, 0.94f, 0.99f, 0.96f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> bgCol;
        winrt::com_ptr<ID2D1LinearGradientBrush> bgBr;
        if (SUCCEEDED(rt->CreateGradientStopCollection(bgStops, 2, bgCol.put())) &&
            SUCCEEDED(rt->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(pillRc.left, pillRc.top),
                                                    D2D1::Point2F(pillRc.left, pillRc.bottom)),
                bgCol.get(), bgBr.put()))) {
            rt->FillRoundedRectangle(D2D1::RoundedRect(pillRc, rad, rad), bgBr.get());
        }
        LiquidGlass::DrawLumeLiquidGlassFrame(rt.get(), pillRc, rad, dark, s);

        // 左侧 SF Symbols 风格蓝色圆徽标 "i" 提示图标
        winrt::com_ptr<ID2D1SolidColorBrush> badgeB, whiteB, textB;
        rt->CreateSolidColorBrush(D2D1::ColorF(0.10f, 0.54f, 1.0f, 0.98f), badgeB.put());
        rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f), whiteB.put());
        rt->CreateSolidColorBrush(dark ? D2D1::ColorF(0.97f, 0.98f, 1.0f, 0.98f)
                                       : D2D1::ColorF(0.08f, 0.10f, 0.15f, 0.96f),
                                  textB.put());
        const float icx = pillRc.left + 21.0f * s;
        const float icy = (pillRc.top + pillRc.bottom) * 0.5f;
        const float ir = 8.8f * s;
        if (badgeB && whiteB) {
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(icx, icy), ir, ir), badgeB.get());
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(icx, icy - 3.6f * s), 1.25f * s, 1.25f * s), whiteB.get());
            rt->DrawLine(D2D1::Point2F(icx, icy - 0.8f * s), D2D1::Point2F(icx, icy + 4.4f * s),
                         whiteB.get(), std::max(1.4f, 1.85f * s));
        }
        if (textB) {
            const D2D1_RECT_F txtRc = D2D1::RectF(pillRc.left + 36.0f * s, pillRc.top,
                                                  pillRc.right - 16.0f * s, pillRc.bottom);
            rt->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), fmt.get(), txtRc, textB.get());
        }
        if (FAILED(rt->EndDraw())) return false;

        ReleaseDib();
        HDC screenDc = GetDC(nullptr);
        if (!screenDc) return false;
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = totalW;
        bmi.bmiHeader.biHeight = -totalH;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        m_dib = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!m_dib || !bits) {
            ReleaseDC(nullptr, screenDc);
            ReleaseDib();
            return false;
        }
        if (FAILED(wicBmp->CopyPixels(nullptr, static_cast<UINT>(totalW * 4),
                                      static_cast<UINT>(totalW * totalH * 4),
                                      reinterpret_cast<BYTE*>(bits)))) {
            ReleaseDC(nullptr, screenDc);
            ReleaseDib();
            return false;
        }
        m_memDc = CreateCompatibleDC(screenDc);
        m_oldBmp = SelectObject(m_memDc, m_dib);
        m_bmpW = totalW;
        m_bmpH = totalH;
        ReleaseDC(nullptr, screenDc);
        return true;
    }

    void CommitLayeredAlpha(BYTE alpha) {
        if (!m_hwnd || !m_memDc || m_bmpW <= 0 || m_bmpH <= 0) return;
        HDC screenDc = GetDC(nullptr);
        SIZE sz{m_bmpW, m_bmpH};
        POINT srcPt{0, 0};
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = alpha;
        bf.AlphaFormat = AC_SRC_ALPHA;
        UpdateLayeredWindow(m_hwnd, screenDc, &m_winPt, &sz, m_memDc, &srcPt, 0, &bf, ULW_ALPHA);
        if (screenDc) ReleaseDC(nullptr, screenDc);
    }

    void OnTick() {
        const uint64_t elapsed = GetTickCount64() - m_startTickMs;
        if (elapsed >= kHoldDurationMs + kFadeOutDurationMs) {
            KillTimer(m_hwnd, kTimerTick);
            ShowWindow(m_hwnd, SW_HIDE);
            ReleaseDib();
            m_visible = false;
            return;
        }
        if (elapsed > kHoldDurationMs) {
            const float t = static_cast<float>(elapsed - kHoldDurationMs) / static_cast<float>(kFadeOutDurationMs);
            const BYTE a = static_cast<BYTE>(std::clamp<int>(static_cast<int>(std::lround((1.0f - t) * 245.0f)), 0, 245));
            CommitLayeredAlpha(a);
        }
    }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return TRUE;
        }
        if (msg == WM_NCHITTEST) return HTTRANSPARENT;
        if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if (msg == WM_TIMER && wParam == kTimerTick) {
            if (auto* self = reinterpret_cast<DockFloatingTipWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA))) {
                self->OnTick();
            }
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    HINSTANCE m_hInst = nullptr;
    GraphicsDevice* m_gfx = nullptr;
    HWND m_hwnd = nullptr;
    HDC m_memDc = nullptr;
    HBITMAP m_dib = nullptr;
    HGDIOBJ m_oldBmp = nullptr;
    int m_bmpW = 0;
    int m_bmpH = 0;
    POINT m_winPt{};
    uint64_t m_startTickMs = 0;
    uint32_t m_showCount = 0;
    bool m_visible = false;
    std::wstring m_text;
};

#endif
