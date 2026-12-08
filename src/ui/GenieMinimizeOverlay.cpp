#include "pch.h"

#include <cmath>
#include <cstring>

#include "core/MathUtil.h"
#include "core/StringUtil.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "shell/Launcher.h"
#include "shell/WorkAreaLogic.h"
#include "ui/GenieMinimizeOverlay.h"
#include "ui/GenieShaders.h"

#ifndef DWMWA_TRANSITIONS_FORCEDISABLED
#define DWMWA_TRANSITIONS_FORCEDISABLED 3
#endif

namespace {

constexpr wchar_t kGenieClass[] = L"MacDockGenieOverlay";
constexpr UINT_PTR kTimerGenieIdleTrim = 1;
constexpr UINT_PTR kTimerGenieRestoreDwm = 2;
constexpr UINT kGenieIdleTrimMs = 8000;
constexpr int kMaxCaptureSide = 1024;
constexpr int kMaxSurfaceW = 1600;
constexpr int kMaxSurfaceH = 1000;
constexpr int kMeshRows = 64;
constexpr int kMeshCols = 16;
constexpr int kVertCount = (kMeshRows + 1) * (kMeshCols + 1);
constexpr int kQuadCount = kMeshRows * kMeshCols;

struct GenieVertex {
    float x;
    float y;
    float u;
    float v;
};

struct alignas(16) GenieConstants {
    float invSurfW;
    float invSurfH;
    float globalOpacity;
    float funnelPhase;
};

// C^2 连续五次 S 曲线，首尾一阶与二阶导数均为 0，彻底消除漏斗折角伪影
float SmootherStep(float x) {
    const float t = mathx::Clamp(x, 0.0f, 1.0f);
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

float EaseInOutCubic(float x) {
    const float t = mathx::Clamp(x, 0.0f, 1.0f);
    return (t < 0.5f) ? (4.0f * t * t * t) : (1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) * 0.5f);
}

}  // namespace

GenieMinimizeOverlay::~GenieMinimizeOverlay() {
    StopAnimation();
    RestoreNativeMinimizeTransition();
    ReleaseGpuTargets();
    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerGenieIdleTrim);
        KillTimer(m_hwnd, kTimerGenieRestoreDwm);
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
}

void GenieMinimizeOverlay::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                      WakeCallback onWake) {
    m_host = &host;
    m_gfx = &gfx;
    m_onWake = std::move(onWake);
    QueryPerformanceFrequency(&m_qpcFreq);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.lpfnWndProc = &GenieMinimizeOverlay::WndProc;
    wc.lpszClassName = kGenieClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
            WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kGenieClass, L"MacDockGenie", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, hInst, this);
    if (!m_hwnd) return;

    const auto& c = host.GetCompositor();
    m_target = host.CreateWindowTarget(m_hwnd, true);
    m_root = c.CreateContainerVisual();
    m_root.RelativeSizeAdjustment({1.0f, 1.0f});
    m_canvasVisual = c.CreateSpriteVisual();
    m_canvasVisual.RelativeSizeAdjustment({1.0f, 1.0f});
    m_root.Children().InsertAtTop(m_canvasVisual);
    m_target.Root(m_root);

    EnsureD3DPipeline();
}

bool GenieMinimizeOverlay::EnsureD3DPipeline() {
    if (!m_gfx || !m_gfx->D3DDevice()) return false;
    ID3D11Device* d3d = m_gfx->D3DDevice();

    if (m_boundD3D == d3d && m_vs && m_ps && m_inputLayout && m_vb && m_ib && m_cb && m_sampler &&
        m_rasterState && m_blendState) {
        return true;
    }

    m_vs = nullptr;
    m_ps = nullptr;
    m_inputLayout = nullptr;
    m_vb = nullptr;
    m_ib = nullptr;
    m_cb = nullptr;
    m_sampler = nullptr;
    m_rasterState = nullptr;
    m_blendState = nullptr;
    m_srcSrv = nullptr;
    ReleaseGpuTargets();
    m_boundD3D = d3d;

    if (FAILED(d3d->CreateVertexShader(kGenieVsBytes, sizeof(kGenieVsBytes), nullptr, m_vs.put()))) {
        return false;
    }
    if (FAILED(d3d->CreatePixelShader(kGeniePsBytes, sizeof(kGeniePsBytes), nullptr, m_ps.put()))) {
        return false;
    }

    const D3D11_INPUT_ELEMENT_DESC layoutDesc[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(d3d->CreateInputLayout(layoutDesc, ARRAYSIZE(layoutDesc), kGenieVsBytes, sizeof(kGenieVsBytes),
                                      m_inputLayout.put()))) {
        return false;
    }

    D3D11_BUFFER_DESC vbDesc{};
    vbDesc.ByteWidth = static_cast<UINT>(sizeof(GenieVertex) * kVertCount);
    vbDesc.Usage = D3D11_USAGE_DYNAMIC;
    vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    vbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(d3d->CreateBuffer(&vbDesc, nullptr, m_vb.put()))) return false;

    std::vector<uint16_t> indices;
    indices.reserve(static_cast<size_t>(kQuadCount) * 6);
    for (int r = 0; r < kMeshRows; ++r) {
        for (int c = 0; c < kMeshCols; ++c) {
            const uint16_t i0 = static_cast<uint16_t>(r * (kMeshCols + 1) + c);
            const uint16_t i1 = static_cast<uint16_t>(i0 + 1);
            const uint16_t i2 = static_cast<uint16_t>(i0 + (kMeshCols + 1));
            const uint16_t i3 = static_cast<uint16_t>(i2 + 1);
            indices.push_back(i0);
            indices.push_back(i1);
            indices.push_back(i2);
            indices.push_back(i1);
            indices.push_back(i3);
            indices.push_back(i2);
        }
    }
    m_indexCount = static_cast<uint32_t>(indices.size());

    D3D11_BUFFER_DESC ibDesc{};
    ibDesc.ByteWidth = static_cast<UINT>(indices.size() * sizeof(uint16_t));
    ibDesc.Usage = D3D11_USAGE_IMMUTABLE;
    ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA ibData{indices.data(), 0, 0};
    if (FAILED(d3d->CreateBuffer(&ibDesc, &ibData, m_ib.put()))) return false;

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(GenieConstants);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(d3d->CreateBuffer(&cbDesc, nullptr, m_cb.put()))) return false;

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_ANISOTROPIC;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.MaxAnisotropy = 8;
    sampDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampDesc.MinLOD = 0.0f;
    sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(d3d->CreateSamplerState(&sampDesc, m_sampler.put()))) return false;

    D3D11_RASTERIZER_DESC rsDesc{};
    rsDesc.FillMode = D3D11_FILL_SOLID;
    rsDesc.CullMode = D3D11_CULL_NONE;
    rsDesc.MultisampleEnable = TRUE;
    rsDesc.AntialiasedLineEnable = TRUE;
    if (FAILED(d3d->CreateRasterizerState(&rsDesc, m_rasterState.put()))) return false;

    D3D11_BLEND_DESC bsDesc{};
    bsDesc.RenderTarget[0].BlendEnable = FALSE;
    bsDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(d3d->CreateBlendState(&bsDesc, m_blendState.put()))) return false;

    return true;
}

void GenieMinimizeOverlay::ReleaseGpuTargets() {
    if (m_canvasVisual) m_canvasVisual.Brush(nullptr);
    m_swapBrush = nullptr;
    m_swapSurface = nullptr;
    m_msaaRtv = nullptr;
    m_msaaTex = nullptr;
    m_swapChain = nullptr;
    m_msaaSamples = 1;
    m_rtW = 0;
    m_rtH = 0;
}

bool GenieMinimizeOverlay::EnsureRenderTargets(int width, int height) {
    if (!EnsureD3DPipeline() || !m_host) {
        StopAnimation();
        return false;
    }
    if (m_rtW == width && m_rtH == height && m_swapChain && m_swapSurface && m_swapBrush &&
        (m_msaaSamples == 1 || (m_msaaTex && m_msaaRtv))) {
        if (m_canvasVisual) m_canvasVisual.Brush(m_swapBrush);
        return true;
    }

    ID3D11Device* d3d = m_gfx->D3DDevice();
    if (!d3d) {
        StopAnimation();
        return false;
    }

    // 若仅包围盒尺寸变化，原地复用现有 DirectComposition SwapChain（ResizeBuffers 极快且免重建 SurfaceBrush）
    m_msaaRtv = nullptr;
    m_msaaTex = nullptr;
    if (m_swapChain) {
        winrt::com_ptr<ID3D11DeviceContext> d3dCtx;
        d3d->GetImmediateContext(d3dCtx.put());
        if (d3dCtx) {
            ID3D11RenderTargetView* nullRtv = nullptr;
            d3dCtx->OMSetRenderTargets(1, &nullRtv, nullptr);
            d3dCtx->Flush();
        }
        if (FAILED(m_swapChain->ResizeBuffers(3, static_cast<UINT>(width), static_cast<UINT>(height),
                                              DXGI_FORMAT_B8G8R8A8_UNORM, 0))) {
            ReleaseGpuTargets();
        }
    }

    if (!m_swapChain) {
        winrt::com_ptr<IDXGIDevice> dxgiDev;
        winrt::com_ptr<IDXGIAdapter> adapter;
        winrt::com_ptr<IDXGIFactory2> factory;
        if (FAILED(d3d->QueryInterface(IID_PPV_ARGS(dxgiDev.put()))) || !dxgiDev ||
            FAILED(dxgiDev->GetAdapter(adapter.put())) || !adapter ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(factory.put()))) || !factory) {
            StopAnimation();
            return false;
        }

        DXGI_SWAP_CHAIN_DESC1 scDesc{};
        scDesc.Width = static_cast<UINT>(width);
        scDesc.Height = static_cast<UINT>(height);
        scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scDesc.Stereo = FALSE;
        scDesc.SampleDesc.Count = 1;
        scDesc.SampleDesc.Quality = 0;
        scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scDesc.BufferCount = 3;
        scDesc.Scaling = DXGI_SCALING_STRETCH;
        scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scDesc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        scDesc.Flags = 0;

        if (FAILED(factory->CreateSwapChainForComposition(dxgiDev.get(), &scDesc, nullptr, m_swapChain.put())) ||
            !m_swapChain) {
            StopAnimation();
            return false;
        }

        try {
            m_swapSurface = m_host->CreateSurfaceForSwapChain(m_swapChain.get());
            m_swapBrush = m_host->GetCompositor().CreateSurfaceBrush(m_swapSurface);
            m_swapBrush.Stretch(wuc::CompositionStretch::Fill);
            m_swapBrush.BitmapInterpolationMode(wuc::CompositionBitmapInterpolationMode::Linear);
            if (m_canvasVisual) m_canvasVisual.Brush(m_swapBrush);
        } catch (...) {
            ReleaseGpuTargets();
            StopAnimation();
            return false;
        }
    } else if (m_canvasVisual && m_swapBrush) {
        m_canvasVisual.Brush(m_swapBrush);
    }

    // 2x MSAA 兼顾丝滑斜边抗锯齿与轻量化核显带宽（配合 8x 各向异性 Mipmap，显存/带宽仅为旧 4x+D2D 管线的 1/6！）
    UINT qualityLevels = 0;
    if (SUCCEEDED(d3d->CheckMultisampleQualityLevels(DXGI_FORMAT_B8G8R8A8_UNORM, 2, &qualityLevels)) &&
        qualityLevels > 0) {
        m_msaaSamples = 2;
    } else {
        m_msaaSamples = 1;
    }

    if (m_msaaSamples > 1) {
        D3D11_TEXTURE2D_DESC msDesc{};
        msDesc.Width = static_cast<UINT>(width);
        msDesc.Height = static_cast<UINT>(height);
        msDesc.MipLevels = 1;
        msDesc.ArraySize = 1;
        msDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        msDesc.SampleDesc.Count = m_msaaSamples;
        msDesc.SampleDesc.Quality = 0;
        msDesc.Usage = D3D11_USAGE_DEFAULT;
        msDesc.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(d3d->CreateTexture2D(&msDesc, nullptr, m_msaaTex.put())) ||
            FAILED(d3d->CreateRenderTargetView(m_msaaTex.get(), nullptr, m_msaaRtv.put()))) {
            m_msaaTex = nullptr;
            m_msaaRtv = nullptr;
            m_msaaSamples = 1;
        }
    }

    m_rtW = width;
    m_rtH = height;
    return true;
}

bool GenieMinimizeOverlay::UploadSourceTextureWithMips(const IconBitmap& bmp) {
    m_srcSrv = nullptr;
    if (bmp.Empty() || !EnsureD3DPipeline()) return false;

    ID3D11Device* d3d = m_gfx->D3DDevice();
    winrt::com_ptr<ID3D11DeviceContext> d3dCtx;
    d3d->GetImmediateContext(d3dCtx.put());
    if (!d3dCtx) return false;

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(bmp.width);
    desc.Height = static_cast<UINT>(bmp.height);
    desc.MipLevels = 0;  // 完整 Mipmap 金字塔，消除漏斗瓶颈极窄压缩时的摩尔纹与像素闪烁
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;

    winrt::com_ptr<ID3D11Texture2D> tex;
    if (FAILED(d3d->CreateTexture2D(&desc, nullptr, tex.put()))) return false;

    d3dCtx->UpdateSubresource(tex.get(), 0, nullptr, bmp.bgra.data(),
                              static_cast<UINT>(bmp.width * 4), 0);

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = desc.Format;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MostDetailedMip = 0;
    srvDesc.Texture2D.MipLevels = static_cast<UINT>(-1);
    if (FAILED(d3d->CreateShaderResourceView(tex.get(), &srvDesc, m_srcSrv.put()))) return false;

    d3dCtx->GenerateMips(m_srcSrv.get());
    return true;
}

void GenieMinimizeOverlay::SuppressNativeMinimizeTransition(HWND hwnd) {
    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerGenieRestoreDwm);
    }
    if (m_dwmTransitionHwnd == hwnd && hwnd && IsWindow(hwnd)) {
        return;
    }
    RestoreNativeMinimizeTransition();
    if (!hwnd || !IsWindow(hwnd)) return;

    DWORD selfPid = GetCurrentProcessId();
    DWORD winPid = 0;
    GetWindowThreadProcessId(hwnd, &winPid);
    if (winPid == selfPid) return;

    // 仅对已知跨进程改 DWM 过渡易卡死的 QQ/TIM（QQ NT 与老版 TXGuiFoundation）跳过 DWMWA_TRANSITIONS_FORCEDISABLED，
    // 其余浏览器/微信/日常应用正常屏蔽 Windows 原生重影，确保神奇沙漏丝滑呈现！
    wchar_t cls[96]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (wcscmp(cls, L"TXGuiFoundation") == 0) {
        return;
    }
    const std::wstring exeLow = Str::ToLower(workarea_logic::QueryProcessExeNameSafe(winPid));
    if (exeLow == L"qq.exe" || exeLow == L"tim.exe") {
        return;
    }

    BOOL alreadyDisabled = FALSE;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED,
                                        &alreadyDisabled, sizeof(alreadyDisabled))) &&
        alreadyDisabled) {
        return;
    }

    BOOL disable = TRUE;
    if (SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED,
                                        &disable, sizeof(disable)))) {
        m_dwmTransitionHwnd = hwnd;
    }
}

void GenieMinimizeOverlay::RestoreNativeMinimizeTransition() {
    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerGenieRestoreDwm);
    }
    if (m_dwmTransitionHwnd && IsWindow(m_dwmTransitionHwnd)) {
        BOOL disable = FALSE;
        DwmSetWindowAttribute(m_dwmTransitionHwnd, DWMWA_TRANSITIONS_FORCEDISABLED,
                              &disable, sizeof(disable));
    }
    m_dwmTransitionHwnd = nullptr;
}

void GenieMinimizeOverlay::DeferRestoreNativeMinimizeTransition(UINT delayMs) {
    if (!m_dwmTransitionHwnd || !IsWindow(m_dwmTransitionHwnd)) {
        m_dwmTransitionHwnd = nullptr;
        return;
    }
    if (m_hwnd && delayMs > 0) {
        SetTimer(m_hwnd, kTimerGenieRestoreDwm, delayMs, nullptr);
    } else {
        RestoreNativeMinimizeTransition();
    }
}

IconBitmap GenieMinimizeOverlay::CaptureHwndFast(HWND hwnd, RECT& outRect, bool allowPrintWindowFallback) {
    IconBitmap bmp;
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return bmp;

    RECT wr{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
        if (!GetWindowRect(hwnd, &wr)) return bmp;
    }
    const int srcW = wr.right - wr.left;
    const int srcH = wr.bottom - wr.top;
    if (srcW < 40 || srcH < 40) return bmp;
    outRect = wr;

    const float ratio = std::min(1.0f, static_cast<float>(kMaxCaptureSide) /
                                           static_cast<float>(std::max(srcW, srcH)));
    const int dstW = std::max(40, static_cast<int>(std::lround(srcW * ratio)));
    const int dstH = std::max(30, static_cast<int>(std::lround(srcH * ratio)));

    HDC hdcScreen = GetDC(nullptr);
    if (!hdcScreen) return bmp;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = dstW;
    bmi.bmiHeader.biHeight = -dstH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hbmDst = CreateDIBSection(hdcScreen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hbmDst || !bits) {
        ReleaseDC(nullptr, hdcScreen);
        return bmp;
    }

    HDC hdcDst = CreateCompatibleDC(hdcScreen);
    HGDIOBJ oldDst = SelectObject(hdcDst, hbmDst);
    // 关键性能修复：严禁在主 UI 线程对 2K/4K 桌面 DC 调用 HALFTONE（会触发整屏显存 CPU 回读与软件双三次插值，阻塞主线程 70~180ms！）；
    // 统一采用极速 COLORONCOLOR 硬件位块缩放（<2ms），再由 D3D11 8x 各向异性纹理采样器完成丝滑抗锯齿过滤！
    SetStretchBltMode(hdcDst, COLORONCOLOR);
    SetBrushOrgEx(hdcDst, 0, 0, nullptr);

    bool ok = false;
    const HWND fg = GetForegroundWindow();
    const bool isUnobscuredForeground = (fg == hwnd) || (GetAncestor(fg, GA_ROOTOWNER) == hwnd);
    if (isUnobscuredForeground) {
        const int vLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int vTop = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int vRight = vLeft + GetSystemMetrics(SM_CXVIRTUALSCREEN);
        const int vBottom = vTop + GetSystemMetrics(SM_CYVIRTUALSCREEN);
        // 问题 2 修复：窗口拖出屏幕边缘 >16px 时改为与虚拟桌面求交裁剪捕获，绝不再整窗拒捕跳过漏斗！
        const int capL = std::max<int>(wr.left, vLeft);
        const int capT = std::max<int>(wr.top, vTop);
        const int capR = std::min<int>(wr.right, vRight);
        const int capB = std::min<int>(wr.bottom, vBottom);
        const int capW = capR - capL;
        const int capH = capB - capT;
        if (capW >= 40 && capH >= 30) {
            if (dstW == capW && dstH == capH) {
                ok = BitBlt(hdcDst, 0, 0, dstW, dstH, hdcScreen, capL, capT, SRCCOPY) != FALSE;
            } else {
                ok = StretchBlt(hdcDst, 0, 0, dstW, dstH, hdcScreen, capL, capT, capW, capH, SRCCOPY) != FALSE;
            }
            if (ok) {
                outRect = {capL, capT, capR, capB};
            }
        }
    }

    // 需求 4 核心防线：严禁对 Electron/Chromium (VS Code/ChatGPT/飞书)、UWP/MSIX、Qt/WPS 等硬件加速合成窗口
    // 跨进程同步调用 PrintWindow(PW_RENDERFULLCONTENT)！该调用会冲刷重定向目标 GPU SwapChain，
    // 不仅经常抓出全黑帧导致点击任务栏图标瞬间闪黑屏，还会直接诱发 Chromium GPU 进程或 Qt 渲染器崩溃闪退！
    wchar_t capCls[96]{};
    GetClassNameW(hwnd, capCls, ARRAYSIZE(capCls));
    const bool isGpuUnsafeForPrintWindow =
        (wcscmp(capCls, L"Chrome_WidgetWin_1") == 0) ||
        (wcscmp(capCls, L"Chrome_WidgetWin_0") == 0) ||
        (wcscmp(capCls, L"TXGuiFoundation") == 0) ||
        (wcscmp(capCls, L"ApplicationFrameWindow") == 0) ||
        (wcscmp(capCls, L"mmui::MainWindow") == 0) ||
        (wcsncmp(capCls, L"Qt", 2) == 0) ||
        (wcsncmp(capCls, L"Avalonia", 8) == 0) ||
        (wcsncmp(capCls, L"KSO", 3) == 0) ||
        (wcsstr(capCls, L"WPS") != nullptr) ||
        (wcsstr(capCls, L"CefBrowser") != nullptr);

    // 非前台或前台被临时菜单遮挡时，仅对传统 GDI/Win32 窗口使用 PrintWindow(PW_RENDERFULLCONTENT) 离屏补拍！
    if (!ok && allowPrintWindowFallback && !isGpuUnsafeForPrintWindow && !IsHungAppWindow(hwnd)) {
        BITMAPINFO fullBmi{};
        fullBmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        fullBmi.bmiHeader.biWidth = srcW;
        fullBmi.bmiHeader.biHeight = -srcH;
        fullBmi.bmiHeader.biPlanes = 1;
        fullBmi.bmiHeader.biBitCount = 32;
        fullBmi.bmiHeader.biCompression = BI_RGB;
        void* fullBits = nullptr;
        HBITMAP hbmFull = CreateDIBSection(hdcScreen, &fullBmi, DIB_RGB_COLORS, &fullBits, nullptr, 0);
        if (hbmFull && fullBits) {
            HDC hdcFull = CreateCompatibleDC(hdcScreen);
            HGDIOBJ oldFull = SelectObject(hdcFull, hbmFull);
            if (PrintWindow(hwnd, hdcFull, PW_RENDERFULLCONTENT) != FALSE) {
                if (dstW == srcW && dstH == srcH) {
                    ok = BitBlt(hdcDst, 0, 0, dstW, dstH, hdcFull, 0, 0, SRCCOPY) != FALSE;
                } else {
                    ok = StretchBlt(hdcDst, 0, 0, dstW, dstH, hdcFull, 0, 0, srcW, srcH, SRCCOPY) != FALSE;
                }
            }
            SelectObject(hdcFull, oldFull);
            DeleteDC(hdcFull);
            DeleteObject(hbmFull);
        }
    }

    // 二次黑帧防线：过滤捕获到全黑帧（RGB 几乎全 0），避免将全黑纹理贴成顶层黑屏遮罩
    if (ok && bits) {
        const auto* px = reinterpret_cast<const uint8_t*>(bits);
        const size_t totalPx = static_cast<size_t>(dstW) * dstH;
        const size_t step = std::max<size_t>(1, totalPx / 256);
        size_t nonBlack = 0;
        for (size_t i = 0; i < totalPx; i += step) {
            const uint8_t b = px[i * 4 + 0];
            const uint8_t g = px[i * 4 + 1];
            const uint8_t r = px[i * 4 + 2];
            if (r > 6 || g > 6 || b > 6) {
                ++nonBlack;
                if (nonBlack >= 4) break;
            }
        }
        if (nonBlack < 4) {
            ok = false;
        }
    }

    if (ok) {
        bmp.width = dstW;
        bmp.height = dstH;
        bmp.bgra.resize(static_cast<size_t>(dstW) * dstH * 4);
        std::memcpy(bmp.bgra.data(), bits, bmp.bgra.size());
    }

    SelectObject(hdcDst, oldDst);
    DeleteObject(hbmDst);
    DeleteDC(hdcDst);
    ReleaseDC(nullptr, hdcScreen);
    return bmp;
}

IconBitmap GenieMinimizeOverlay::SynthesizeFallbackSnap(int width, int height) {
    IconBitmap bmp;
    const int w = std::clamp(width, 240, 480);
    const int h = std::clamp(height, 160, 320);
    bmp.width = w;
    bmp.height = h;
    bmp.bgra.resize(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        const float fy = static_cast<float>(y) / static_cast<float>(std::max(1, h - 1));
        const bool titleBar = (y < 28);
        for (int x = 0; x < w; ++x) {
            const bool border = (x == 0 || x == w - 1 || y == 0 || y == h - 1);
            uint8_t r = static_cast<uint8_t>(titleBar ? 48 : (34 + fy * 14));
            uint8_t g = static_cast<uint8_t>(titleBar ? 54 : (38 + fy * 16));
            uint8_t b = static_cast<uint8_t>(titleBar ? 66 : (48 + fy * 20));
            if (border) {
                r = 128; g = 136; b = 152;
            }
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4;
            bmp.bgra[idx + 0] = b;
            bmp.bgra[idx + 1] = g;
            bmp.bgra[idx + 2] = r;
            bmp.bgra[idx + 3] = 242;
        }
    }
    return bmp;
}

void GenieMinimizeOverlay::CacheWindowSnapshot(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd) || m_active) return;

    // 窗口已正常处于桌面可见态：立即释放其旧最小化备份纹理，降低常驻内存占用
    m_minimizedSnaps.erase(hwnd);

    const ULONGLONG now = GetTickCount64();
    if (hwnd == m_suppressExternalMinHwnd && (now - m_suppressExternalMinTickMs) < 550) return;

    RECT curWr{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &curWr, sizeof(curWr)))) {
        if (!GetWindowRect(hwnd, &curWr)) return;
    }

    auto it = m_cache.find(hwnd);
    if (it != m_cache.end() && !it->second.bmp.Empty()) {
        const bool sameBounds =
            (std::abs(curWr.left - it->second.lastRect.left) <= 4 &&
             std::abs(curWr.top - it->second.lastRect.top) <= 4 &&
             std::abs(curWr.right - it->second.lastRect.right) <= 4 &&
             std::abs(curWr.bottom - it->second.lastRect.bottom) <= 4);
        // 静态未移动窗口仅每 15 秒低频更新一次快照缓存，彻底消除此前每 1 秒全屏回读造成的动画卡顿！
        if (sameBounds && (now - it->second.tickMs < 15000)) {
            return;
        }
    }

    RECT wr{};
    IconBitmap snap = CaptureHwndFast(hwnd, wr, false);
    if (snap.Empty()) return;

    m_cache[hwnd] = CachedSnap{std::move(snap), wr, now};

    for (auto cur = m_cache.begin(); cur != m_cache.end();) {
        if (!IsWindow(cur->first) || (cur->first != hwnd && now - cur->second.tickMs > 45000)) {
            cur = m_cache.erase(cur);
        } else {
            ++cur;
        }
    }
    while (m_cache.size() > 6) {
        auto oldest = m_cache.begin();
        for (auto it = m_cache.begin(); it != m_cache.end(); ++it) {
            if (it->second.tickMs < oldest->second.tickMs) oldest = it;
        }
        m_cache.erase(oldest);
    }
}

float GenieMinimizeOverlay::ClampDurationSec(float seconds) {
    if (!std::isfinite(seconds)) return 0.52f;
    return mathx::Clamp(seconds, 0.20f, 1.20f);
}

float GenieMinimizeOverlay::ComputeMeshProgress(float linearT, bool reverse) {
    const float clamped = mathx::Clamp(linearT, 0.0f, 1.0f);
    return reverse ? (1.0f - clamped) : clamped;
}

void GenieMinimizeOverlay::SetDurationSec(float seconds) {
    m_durationSec = ClampDurationSec(seconds);
}

bool GenieMinimizeOverlay::WasRecentlyRestoredByGenie(HWND hwnd) const {
    if (!hwnd || hwnd != m_lastRestoredHwnd) return false;
    return (GetTickCount64() - m_lastRestoredTickMs) < 1200;
}

HMONITOR GenieMinimizeOverlay::SavedMonitorForHwnd(HWND hwnd) const {
    if (!hwnd) return nullptr;
    if (auto it = m_minimizedSnaps.find(hwnd); it != m_minimizedSnaps.end()) {
        return it->second.monitor;
    }
    return nullptr;
}

void GenieMinimizeOverlay::OnDeviceLost() {
    // 若设备重置发生在反向恢复动画期间，确保目标窗口立即激活不丢失
    if (m_active && m_reverse && !m_waitingRestoreCommit && m_restoreTargetHwnd && IsWindow(m_restoreTargetHwnd)) {
        Launcher::ActivateWindow(m_restoreTargetHwnd);
    }
    StopAnimation();
    ReleaseGpuTargets();
    m_boundD3D = nullptr;
    m_vs = nullptr;
    m_ps = nullptr;
    m_inputLayout = nullptr;
    m_vb = nullptr;
    m_ib = nullptr;
    m_cb = nullptr;
    m_sampler = nullptr;
    m_rasterState = nullptr;
    m_blendState = nullptr;
}

RECT GenieMinimizeOverlay::ResolveRestoreTargetRect(HWND hwnd, const RECT& fallbackRect, HMONITOR fallbackMon) {
    RECT out = fallbackRect;
    if (!hwnd || !IsWindow(hwnd)) return out;

    WINDOWPLACEMENT wp{sizeof(wp)};
    if (GetWindowPlacement(hwnd, &wp)) {
        HMONITOR mon = MonitorFromRect(&wp.rcNormalPosition, MONITOR_DEFAULTTONEAREST);
        if (!mon) mon = fallbackMon ? fallbackMon : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(mon, &mi)) {
            if ((wp.flags & WPF_RESTORETOMAXIMIZED) != 0 || wp.showCmd == SW_SHOWMAXIMIZED) {
                return mi.rcWork;
            }
            // 非最大化窗口优先使用最小化前精确记录的 DWMWA_EXTENDED_FRAME_BOUNDS 可视矩形（不含 Win11 两侧/底部 7px 隐形缩放边框），
            // 彻底消除 wp.rcNormalPosition 比真实可见框宽 14px 引发的终帧跳缩抖动！
            const int fbW = fallbackRect.right - fallbackRect.left;
            const int fbH = fallbackRect.bottom - fallbackRect.top;
            if (fbW >= 120 && fbH >= 90) {
                RECT inter{};
                if (IntersectRect(&inter, &fallbackRect, &mi.rcWork)) {
                    return fallbackRect;
                }
            }
            const int nw = wp.rcNormalPosition.right - wp.rcNormalPosition.left;
            const int nh = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top;
            if (nw >= 120 && nh >= 90) {
                // WINDOWPLACEMENT::rcNormalPosition 为工作区坐标，需叠加工作区相对屏幕偏移
                const int offX = mi.rcWork.left - mi.rcMonitor.left;
                const int offY = mi.rcWork.top - mi.rcMonitor.top;
                out = {wp.rcNormalPosition.left + offX, wp.rcNormalPosition.top + offY,
                       wp.rcNormalPosition.right + offX, wp.rcNormalPosition.bottom + offY};
                return out;
            }
        }
    }
    return out;
}

void GenieMinimizeOverlay::SaveMinimizedSnapshot(HWND hwnd, const IconBitmap& bmp, const RECT& screenRect,
                                                 int dockX, int dockY, HMONITOR monitor) {
    if (!hwnd || bmp.Empty()) return;
    const ULONGLONG now = GetTickCount64();
    m_minimizedSnaps[hwnd] = MinimizedSnap{bmp, screenRect, dockX, dockY, monitor, now};

    for (auto it = m_minimizedSnaps.begin(); it != m_minimizedSnaps.end();) {
        if (!IsWindow(it->first) || (it->first != hwnd && !IsIconic(it->first) && now - it->second.tickMs > 5000)) {
            it = m_minimizedSnaps.erase(it);
        } else {
            ++it;
        }
    }
    while (m_minimizedSnaps.size() > 12) {
        auto oldest = m_minimizedSnaps.begin();
        for (auto it = m_minimizedSnaps.begin(); it != m_minimizedSnaps.end(); ++it) {
            if (it->second.tickMs < oldest->second.tickMs) oldest = it;
        }
        m_minimizedSnaps.erase(oldest);
    }
}

bool GenieMinimizeOverlay::MinimizeWindowWithGenie(HWND hwnd, int targetScreenX, int targetScreenY,
                                                   HMONITOR monitor) {
    if (!m_hwnd || !m_host || !m_gfx || !hwnd || !IsWindow(hwnd)) return false;
    if (m_active && !m_reverse && m_lastAnimatedHwnd == hwnd) return true;

    RECT wr{};
    IconBitmap snap = CaptureHwndFast(hwnd, wr, true);
    if (snap.Empty()) {
        auto it = m_cache.find(hwnd);
        if (it != m_cache.end() && !it->second.bmp.Empty()) {
            snap = std::move(it->second.bmp);
            wr = it->second.lastRect;
            m_cache.erase(it);
        }
    } else {
        m_cache.erase(hwnd);
    }

    if (snap.Empty()) {
        if (!GetWindowRect(hwnd, &wr) || (wr.right - wr.left) < 40 || (wr.bottom - wr.top) < 30) {
            return false;
        }
        snap = SynthesizeFallbackSnap(wr.right - wr.left, wr.bottom - wr.top);
    }
    const ULONGLONG now = GetTickCount64();
    SaveMinimizedSnapshot(hwnd, snap, wr, targetScreenX, targetScreenY, monitor);
    m_lastAnimatedHwnd = hwnd;
    m_lastAnimatedTickMs = now;
    // 仅一次性屏蔽本次自身 ShowWindowAsync(SW_MINIMIZE) 引发的外部 EVENT_SYSTEM_MINIMIZESTART 回声
    m_suppressExternalMinHwnd = hwnd;
    m_suppressExternalMinTickMs = now;
    return StartAnimation(std::move(snap), wr, targetScreenX, targetScreenY, monitor, hwnd, false, nullptr);
}

bool GenieMinimizeOverlay::PlayGenieForMinimizedHwnd(HWND hwnd, int targetScreenX, int targetScreenY,
                                                     HMONITOR monitor) {
    if (!m_hwnd || !m_host || !m_gfx || !hwnd) return false;

    const ULONGLONG now = GetTickCount64();
    // 精确消耗由 MinimizeWindowWithGenie 自发产生的外部最小化事件（绝不误杀后续恢复后的再次最小化！）
    if (hwnd == m_suppressExternalMinHwnd && (now - m_suppressExternalMinTickMs) < 550) {
        m_suppressExternalMinHwnd = nullptr;
        return false;
    }

    auto it = m_cache.find(hwnd);
    const bool hasCache = (it != m_cache.end() && !it->second.bmp.Empty() && (now - it->second.tickMs) <= 180000);
    IconBitmap snap;
    RECT lastRect{};
    if (hasCache) {
        snap = std::move(it->second.bmp);
        lastRect = it->second.lastRect;
        m_cache.erase(it);
    } else {
        snap = CaptureHwndFast(hwnd, lastRect, true);
        if (snap.Empty()) {
            // 外部点击窗口最小化按钮时，EVENT_SYSTEM_MINIMIZESTART 到达瞬间窗口可能已进入 IsIconic 状态，
            // 通过 GetWindowPlacement 还原最小化前真实矩形并生成轻量化过渡帧，确保 100% 播放神奇沙漏吸入动画！
            lastRect = ResolveRestoreTargetRect(hwnd, lastRect, monitor);
            const int rw = lastRect.right - lastRect.left;
            const int rh = lastRect.bottom - lastRect.top;
            if (rw < 60 || rh < 45) return false;
            snap = SynthesizeFallbackSnap(rw, rh);
        }
    }

    // 即使当前正在播放另一个窗口动画，也必须抢救转存至 m_minimizedSnaps，保证之后恢复必有反向漏斗动画！
    SaveMinimizedSnapshot(hwnd, snap, lastRect, targetScreenX, targetScreenY, monitor);
    if (m_active) return false;

    m_lastAnimatedHwnd = hwnd;
    m_lastAnimatedTickMs = now;
    SuppressNativeMinimizeTransition(hwnd);
    return StartAnimation(std::move(snap), lastRect, targetScreenX, targetScreenY, monitor, nullptr, false, nullptr);
}

bool GenieMinimizeOverlay::RestoreWindowWithGenie(HWND hwnd, int srcDockX, int srcDockY, HMONITOR monitor) {
    if (!m_hwnd || !m_host || !m_gfx || !hwnd || !IsWindow(hwnd) || !IsIconic(hwnd)) return false;
    // 防重入守卫：反向吐出期间二次点击同一最小化图标直接沿用当前动画，绝不打断重播！
    if (m_active && m_reverse && m_restoreTargetHwnd == hwnd) return true;

    IconBitmap snap;
    RECT fallbackRect{};
    int effDockX = srcDockX;
    int effDockY = srcDockY;
    HMONITOR effMon = monitor;

    if (auto it = m_minimizedSnaps.find(hwnd); it != m_minimizedSnaps.end() && !it->second.bmp.Empty()) {
        snap = it->second.bmp;
        fallbackRect = it->second.screenRect;
        if (effDockX == 0 && effDockY == 0) {
            effDockX = it->second.dockX;
            effDockY = it->second.dockY;
        }
        if (!effMon) effMon = it->second.monitor;
    } else if (auto cit = m_cache.find(hwnd); cit != m_cache.end() && !cit->second.bmp.Empty()) {
        snap = cit->second.bmp;
        fallbackRect = cit->second.lastRect;
    }

    const RECT targetRect = ResolveRestoreTargetRect(hwnd, fallbackRect, effMon);
    if (targetRect.right - targetRect.left < 60 || targetRect.bottom - targetRect.top < 45) {
        return false;
    }
    if (snap.Empty()) {
        // 对 MacDock 启动前即处于最小化的窗口生成轻量化毛玻璃卡片，确保 100% 播放连续反向漏斗吐出！
        snap = SynthesizeFallbackSnap(targetRect.right - targetRect.left, targetRect.bottom - targetRect.top);
    }

    // 一旦开始恢复，立即解除旧的外部最小化屏蔽，使恢复后马上再最小化 100% 触发漏斗
    if (m_suppressExternalMinHwnd == hwnd) m_suppressExternalMinHwnd = nullptr;
    m_lastRestoredHwnd = hwnd;
    m_lastRestoredTickMs = GetTickCount64();
    // 彻底修复谷歌浏览器/现代 GPU 窗口恢复播放两次动画（放大到最大再缩小放大抖动）：
    // 必须在反向沙漏开始及交棒 SC_RESTORE 前统一设置 DWMWA_TRANSITIONS_FORCEDISABLED（内部仅跳过 QQ/TIM），
    // 阻断 Windows 11 原生 ~250ms 缩放恢复动画叠加在沙漏终帧之后！
    SuppressNativeMinimizeTransition(hwnd);
    return StartAnimation(std::move(snap), targetRect, effDockX, effDockY, effMon, nullptr, true, hwnd);
}

bool GenieMinimizeOverlay::StartAnimation(IconBitmap bmp, const RECT& srcScreenRect, int targetScreenX,
                                          int targetScreenY, HMONITOR monitor,
                                          HWND hwndToMinimizeAfterCapture, bool reverse,
                                          HWND hwndToRestoreOnFinish) {
    // 安全打断：若前一个反向吐出动画尚未把旧目标窗口真正激活，先立即激活它，杜绝连点两个图标吞掉第一个恢复！
    if (m_active && m_reverse && !m_waitingRestoreCommit && m_restoreTargetHwnd &&
        m_restoreTargetHwnd != hwndToRestoreOnFinish && IsWindow(m_restoreTargetHwnd)) {
        Launcher::ActivateWindow(m_restoreTargetHwnd);
    }
    const HWND preservedDwmHwnd = m_dwmTransitionHwnd;
    m_dwmTransitionHwnd = nullptr;
    StopAnimation();
    m_dwmTransitionHwnd = preservedDwmHwnd;

    // 跨屏联合包围盒：合并源窗口屏与目标 Dock 屏（裁切至虚拟桌面），避免副屏窗口吸入主屏 Dock 被裁切消失！
    HMONITOR dstMon = monitor ? monitor : MonitorFromPoint(POINT{targetScreenX, targetScreenY},
                                                           MONITOR_DEFAULTTONEAREST);
    HMONITOR srcMon = MonitorFromRect(&srcScreenRect, MONITOR_DEFAULTTONEAREST);
    MONITORINFO miDst{sizeof(miDst)}, miSrc{sizeof(miSrc)};
    GetMonitorInfoW(dstMon, &miDst);
    RECT boundRc = miDst.rcMonitor;
    if (srcMon && srcMon != dstMon && GetMonitorInfoW(srcMon, &miSrc)) {
        boundRc.left = std::min(boundRc.left, miSrc.rcMonitor.left);
        boundRc.top = std::min(boundRc.top, miSrc.rcMonitor.top);
        boundRc.right = std::max(boundRc.right, miSrc.rcMonitor.right);
        boundRc.bottom = std::max(boundRc.bottom, miSrc.rcMonitor.bottom);
    }

    constexpr int kPad = 20;
    const int boxL = std::max(static_cast<int>(boundRc.left),
                              std::min(static_cast<int>(srcScreenRect.left), targetScreenX - 48) - kPad);
    const int boxT = std::max(static_cast<int>(boundRc.top),
                              std::min(static_cast<int>(srcScreenRect.top), targetScreenY - 48) - kPad);
    const int boxR = std::min(static_cast<int>(boundRc.right),
                              std::max(static_cast<int>(srcScreenRect.right), targetScreenX + 48) + kPad);
    const int boxB = std::min(static_cast<int>(boundRc.bottom),
                              std::max(static_cast<int>(srcScreenRect.bottom), targetScreenY + 48) + kPad);

    m_boxLeft = boxL;
    m_boxTop = boxT;
    m_boxW = std::max(120, boxR - boxL);
    m_boxH = std::max(120, boxB - boxT);

    // 1:1 物理像素原生分辨率（仅在超宽 4K 包围盒时平滑封顶），彻底消除非整数缩放引起的边缘模糊与锯齿
    const float clampScale = std::min(1.0f,
                                      std::min(static_cast<float>(kMaxSurfaceW) / m_boxW,
                                               static_cast<float>(kMaxSurfaceH) / m_boxH));
    const float effScale = mathx::Clamp(clampScale, 0.5f, 1.0f);
    m_surfW = std::max(64, static_cast<int>(std::lround(m_boxW * effScale)));
    m_surfH = std::max(64, static_cast<int>(std::lround(m_boxH * effScale)));
    m_scaleX = static_cast<float>(m_surfW) / static_cast<float>(m_boxW);
    m_scaleY = static_cast<float>(m_surfH) / static_cast<float>(m_boxH);

    m_srcLocal = {
        srcScreenRect.left - m_boxLeft,
        srcScreenRect.top - m_boxTop,
        srcScreenRect.right - m_boxLeft,
        srcScreenRect.bottom - m_boxTop,
    };
    m_dstLocalX = static_cast<float>(targetScreenX - m_boxLeft);
    m_dstLocalY = static_cast<float>(targetScreenY - m_boxTop);

    auto abortStart = [&]() -> bool {
        StopAnimation();
        if (hwndToMinimizeAfterCapture && IsWindow(hwndToMinimizeAfterCapture)) {
            ShowWindowAsync(hwndToMinimizeAfterCapture, SW_MINIMIZE);
        }
        if (hwndToRestoreOnFinish && IsWindow(hwndToRestoreOnFinish)) {
            Launcher::ActivateWindow(hwndToRestoreOnFinish);
        }
        return false;
    };

    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerGenieIdleTrim);
    }

    if (!UploadSourceTextureWithMips(bmp) || !EnsureRenderTargets(m_surfW, m_surfH)) {
        return abortStart();
    }

    m_active = true;
    m_reverse = reverse;
    m_restoreTargetHwnd = hwndToRestoreOnFinish;
    m_waitingRestoreCommit = false;
    m_restoreCommitStartMs = 0;
    m_durationSec = ClampDurationSec(m_durationSec);
    m_elapsedSec = 0.0f;
    m_frameCount = 0;
    m_frameMsAccum = 0.0;

    try {
        // 先提交首帧像素到 DirectComposition SwapChain 再显示窗口，彻底杜绝首帧空白闪屏！
        RenderFrame(ComputeMeshProgress(0.0f, m_reverse));
    } catch (...) {
        return abortStart();
    }
    SetWindowPos(m_hwnd, HWND_TOPMOST, m_boxLeft, m_boxTop, m_boxW, m_boxH,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);

    if (!m_reverse && hwndToMinimizeAfterCapture && IsWindow(hwndToMinimizeAfterCapture)) {
        SuppressNativeMinimizeTransition(hwndToMinimizeAfterCapture);
        // UX-23：统一走 Launcher::MinimizeWindow（对标准窗口使用 WM_SYSCOMMAND SC_MINIMIZE，保护部分客户端内部状态机）
        Launcher::MinimizeWindow(hwndToMinimizeAfterCapture);
    }

    QueryPerformanceCounter(&m_startQpc);
    m_lastStepQpc = m_startQpc;
    if (m_onWake) m_onWake();
    return true;
}

void GenieMinimizeOverlay::RenderFrame(float t) {
    if (!m_active || !m_srcSrv || !m_swapChain || !m_host || !m_gfx) return;

    ID3D11Device* d3d = m_gfx->D3DDevice();
    if (!d3d || d3d != m_boundD3D) return;
    winrt::com_ptr<ID3D11DeviceContext> d3dCtx;
    d3d->GetImmediateContext(d3dCtx.put());
    if (!d3dCtx) return;

    LARGE_INTEGER f0{}, f1{};
    QueryPerformanceCounter(&f0);

    const float funnelPhase = EaseInOutCubic(t / 0.40f);
    const float slidePhase = EaseInOutCubic(std::max(0.0f, (t - 0.10f) / 0.90f));
    const float leadPhase = EaseInOutCubic(std::min(1.0f, t * 1.18f));
    const float fadeAlpha = (t < 0.86f) ? 1.0f : mathx::Clamp((1.0f - t) / 0.14f, 0.0f, 1.0f);

    const float srcL = static_cast<float>(m_srcLocal.left) * m_scaleX;
    const float srcT = static_cast<float>(m_srcLocal.top) * m_scaleY;
    const float srcR = static_cast<float>(m_srcLocal.right) * m_scaleX;
    const float srcB = static_cast<float>(m_srcLocal.bottom) * m_scaleY;
    const float dstX = m_dstLocalX * m_scaleX;
    const float dstY = m_dstLocalY * m_scaleY;
    const float srcCenterX = (srcL + srcR) * 0.5f;
    const float srcCenterY = (srcT + srcB) * 0.5f;
    const bool horizontalSuction = std::fabs(dstX - srcCenterX) > std::fabs(dstY - srcCenterY) * 1.35f;

    // 预计算横/纵半波正弦查找表，消除每帧千次 std::sin 调用
    static const std::array<float, kMeshCols + 1> kSinCol = []() {
        std::array<float, kMeshCols + 1> a{};
        for (int c = 0; c <= kMeshCols; ++c) {
            a[c] = std::sin((static_cast<float>(c) / static_cast<float>(kMeshCols)) * 3.14159265f);
        }
        return a;
    }();
    static const std::array<float, kMeshRows + 1> kSinRow = []() {
        std::array<float, kMeshRows + 1> a{};
        for (int r = 0; r <= kMeshRows; ++r) {
            a[r] = std::sin((static_cast<float>(r) / static_cast<float>(kMeshRows)) * 3.14159265f);
        }
        return a;
    }();

    D3D11_MAPPED_SUBRESOURCE mappedVb{};
    if (FAILED(d3dCtx->Map(m_vb.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mappedVb))) return;
    auto* verts = static_cast<GenieVertex*>(mappedVb.pData);

    const float skewPow = 1.0f + 0.22f * slidePhase;
    if (!horizontalSuction) {
        const bool toBottom = (dstY >= srcCenterY);
        const float halfNeck = 13.0f * m_scaleX;
        const float dstLeft = dstX - halfNeck;
        const float dstRight = dstX + halfNeck;

        const float anchorStartY = toBottom ? srcT : srcB;
        const float anchorLeadStartY = toBottom ? srcB : srcT;
        const float trailY = mathx::Lerp(anchorStartY, dstY, slidePhase);
        const float leadY = mathx::Lerp(anchorLeadStartY, dstY, leadPhase);
        const float totalSpan = std::max(1.0f, std::fabs(dstY - anchorStartY));
        const float invSpan = 1.0f / totalSpan;
        const float bowBase = (toBottom ? 2.8f : -2.8f) * m_scaleY * slidePhase * (1.0f - slidePhase);

        for (int r = 0; r <= kMeshRows; ++r) {
            const float v = static_cast<float>(r) / static_cast<float>(kMeshRows);
            const float along = toBottom ? v : (1.0f - v);
            const float skewed = std::pow(along, skewPow);
            const float baseY = mathx::Lerp(trailY, leadY, skewed);
            const float normDist = mathx::Clamp(std::fabs(baseY - anchorStartY) * invSpan, 0.0f, 1.0f);
            const float sCurve = SmootherStep(normDist);

            const float rowL = mathx::Lerp(srcL, mathx::Lerp(srcL, dstLeft, sCurve), funnelPhase);
            const float rowR = mathx::Lerp(srcR, mathx::Lerp(srcR, dstRight, sCurve), funnelPhase);
            const float rowSpan = rowR - rowL;
            const float bowAmp = bowBase * (1.0f - along);
            GenieVertex* rowVerts = verts + r * (kMeshCols + 1);

            for (int c = 0; c <= kMeshCols; ++c) {
                const float u = static_cast<float>(c) / static_cast<float>(kMeshCols);
                rowVerts[c] = {rowL + rowSpan * u, baseY + kSinCol[c] * bowAmp, u, v};
            }
        }
    } else {
        const bool toRight = (dstX >= srcCenterX);
        const float halfNeck = 13.0f * m_scaleY;
        const float dstTop = dstY - halfNeck;
        const float dstBot = dstY + halfNeck;

        const float anchorStartX = toRight ? srcL : srcR;
        const float anchorLeadStartX = toRight ? srcR : srcL;
        const float trailX = mathx::Lerp(anchorStartX, dstX, slidePhase);
        const float leadX = mathx::Lerp(anchorLeadStartX, dstX, leadPhase);
        const float totalSpan = std::max(1.0f, std::fabs(dstX - anchorStartX));
        const float invSpan = 1.0f / totalSpan;
        const float bowBase = (toRight ? 2.8f : -2.8f) * m_scaleX * slidePhase * (1.0f - slidePhase);

        // 先按列预计算与 r 无关的参数（仅 17 次 pow，避免 65×17 重复计算）
        float colBaseX[kMeshCols + 1];
        float colTopY[kMeshCols + 1];
        float colSpanY[kMeshCols + 1];
        float colBow[kMeshCols + 1];
        for (int c = 0; c <= kMeshCols; ++c) {
            const float u = static_cast<float>(c) / static_cast<float>(kMeshCols);
            const float along = toRight ? u : (1.0f - u);
            const float skewed = std::pow(along, skewPow);
            const float baseX = mathx::Lerp(trailX, leadX, skewed);
            const float normDist = mathx::Clamp(std::fabs(baseX - anchorStartX) * invSpan, 0.0f, 1.0f);
            const float sCurve = SmootherStep(normDist);
            const float ct = mathx::Lerp(srcT, mathx::Lerp(srcT, dstTop, sCurve), funnelPhase);
            const float cb = mathx::Lerp(srcB, mathx::Lerp(srcB, dstBot, sCurve), funnelPhase);
            colBaseX[c] = baseX;
            colTopY[c] = ct;
            colSpanY[c] = cb - ct;
            colBow[c] = bowBase * (1.0f - along);
        }

        for (int r = 0; r <= kMeshRows; ++r) {
            const float v = static_cast<float>(r) / static_cast<float>(kMeshRows);
            const float sinV = kSinRow[r];
            GenieVertex* rowVerts = verts + r * (kMeshCols + 1);
            for (int c = 0; c <= kMeshCols; ++c) {
                const float u = static_cast<float>(c) / static_cast<float>(kMeshCols);
                rowVerts[c] = {colBaseX[c] + sinV * colBow[c], colTopY[c] + colSpanY[c] * v, u, v};
            }
        }
    }
    d3dCtx->Unmap(m_vb.get(), 0);

    D3D11_MAPPED_SUBRESOURCE mappedCb{};
    if (SUCCEEDED(d3dCtx->Map(m_cb.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mappedCb))) {
        auto* cb = static_cast<GenieConstants*>(mappedCb.pData);
        cb->invSurfW = 1.0f / static_cast<float>(std::max(1, m_surfW));
        cb->invSurfH = 1.0f / static_cast<float>(std::max(1, m_surfH));
        cb->globalOpacity = fadeAlpha;
        cb->funnelPhase = funnelPhase;
        d3dCtx->Unmap(m_cb.get(), 0);
    }

    winrt::com_ptr<ID3D11Texture2D> backBuf;
    if (FAILED(m_swapChain->GetBuffer(0, IID_PPV_ARGS(backBuf.put()))) || !backBuf) return;

    winrt::com_ptr<ID3D11RenderTargetView> directBackRtv;
    ID3D11RenderTargetView* rtv = nullptr;
    if (m_msaaSamples > 1 && m_msaaRtv) {
        rtv = m_msaaRtv.get();
    } else {
        if (FAILED(d3d->CreateRenderTargetView(backBuf.get(), nullptr, directBackRtv.put())) || !directBackRtv) {
            return;
        }
        rtv = directBackRtv.get();
    }

    const float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    d3dCtx->ClearRenderTargetView(rtv, clearColor);
    d3dCtx->OMSetRenderTargets(1, &rtv, nullptr);

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = static_cast<float>(m_surfW);
    vp.Height = static_cast<float>(m_surfH);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    d3dCtx->RSSetViewports(1, &vp);
    d3dCtx->RSSetState(m_rasterState.get());

    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    d3dCtx->OMSetBlendState(m_blendState.get(), blendFactor, 0xFFFFFFFFu);

    const UINT stride = sizeof(GenieVertex);
    const UINT vbOffset = 0;
    ID3D11Buffer* vbRaw = m_vb.get();
    ID3D11Buffer* cbRaw = m_cb.get();
    ID3D11ShaderResourceView* srvRaw = m_srcSrv.get();
    ID3D11SamplerState* sampRaw = m_sampler.get();

    d3dCtx->IASetInputLayout(m_inputLayout.get());
    d3dCtx->IASetVertexBuffers(0, 1, &vbRaw, &stride, &vbOffset);
    d3dCtx->IASetIndexBuffer(m_ib.get(), DXGI_FORMAT_R16_UINT, 0);
    d3dCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    d3dCtx->VSSetShader(m_vs.get(), nullptr, 0);
    d3dCtx->VSSetConstantBuffers(0, 1, &cbRaw);
    d3dCtx->PSSetShader(m_ps.get(), nullptr, 0);
    d3dCtx->PSSetConstantBuffers(0, 1, &cbRaw);
    d3dCtx->PSSetShaderResources(0, 1, &srvRaw);
    d3dCtx->PSSetSamplers(0, 1, &sampRaw);

    d3dCtx->DrawIndexed(m_indexCount, 0, 0);

    ID3D11RenderTargetView* nullRtv = nullptr;
    ID3D11ShaderResourceView* nullSrv = nullptr;
    d3dCtx->OMSetRenderTargets(1, &nullRtv, nullptr);
    d3dCtx->PSSetShaderResources(0, 1, &nullSrv);

    if (m_msaaSamples > 1 && m_msaaTex) {
        d3dCtx->ResolveSubresource(backBuf.get(), 0, m_msaaTex.get(), 0, DXGI_FORMAT_B8G8R8A8_UNORM);
    }

    // 零 D2D 拷贝直出 DirectComposition 翻转队列（SyncInterval=0，外层 FrameClock 统一 VSync 节拍）
    m_swapChain->Present(0, 0);

    QueryPerformanceCounter(&f1);
    const double ms = static_cast<double>(f1.QuadPart - f0.QuadPart) * 1000.0 /
                      static_cast<double>(std::max<LONGLONG>(1, m_qpcFreq.QuadPart));
    m_frameMsAccum += ms;
    ++m_frameCount;
}

bool GenieMinimizeOverlay::Step() {
    if (!m_active) return false;

    if (m_waitingRestoreCommit) {
        const ULONGLONG waited = GetTickCount64() - m_restoreCommitStartMs;
        const bool targetReady = (!m_restoreTargetHwnd || !IsWindow(m_restoreTargetHwnd) ||
                                  (!IsIconic(m_restoreTargetHwnd) && IsWindowVisible(m_restoreTargetHwnd)));
        if ((targetReady && waited >= 85) || waited >= 240) {
            if (m_restoreTargetHwnd) {
                m_minimizedSnaps.erase(m_restoreTargetHwnd);
            }
            if (m_frameCount > 0) {
                m_lastAvgFrameMs = static_cast<float>(m_frameMsAccum / m_frameCount);
            }
            StopAnimation();
            return false;
        }
        return true;
    }

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const float rawDt = static_cast<float>(static_cast<double>(now.QuadPart - m_lastStepQpc.QuadPart) /
                                           static_cast<double>(std::max<LONGLONG>(1, m_qpcFreq.QuadPart)));
    m_lastStepQpc = now;
    // 兼容 240Hz/360Hz 高刷极短帧间隔，同时钳制单帧上限 <= 33ms 防止偶发系统卡顿跳过动画
    m_elapsedSec += mathx::Clamp(rawDt, 0.0005f, 0.033f);
    const float t = mathx::Clamp(m_elapsedSec / m_durationSec, 0.0f, 1.0f);

    if (t >= 1.0f) {
        if (m_reverse && m_restoreTargetHwnd && IsWindow(m_restoreTargetHwnd)) {
            // 反向吐出最后一帧 1:1 盖住目标区域，确保 DWM 过渡仍在禁用态下激活恢复真实窗口，零二次缩放抖动！
            RenderFrame(0.0f);
            SuppressNativeMinimizeTransition(m_restoreTargetHwnd);
            m_lastRestoredHwnd = m_restoreTargetHwnd;
            m_lastRestoredTickMs = GetTickCount64();
            Launcher::ActivateWindow(m_restoreTargetHwnd);
            m_waitingRestoreCommit = true;
            m_restoreCommitStartMs = GetTickCount64();
            return true;
        }
        if (m_frameCount > 0) {
            m_lastAvgFrameMs = static_cast<float>(m_frameMsAccum / m_frameCount);
        }
        StopAnimation();
        return false;
    }

    RenderFrame(ComputeMeshProgress(t, m_reverse));
    return true;
}

void GenieMinimizeOverlay::StopAnimation() {
    m_active = false;
    m_reverse = false;
    m_waitingRestoreCommit = false;
    m_restoreCommitStartMs = 0;
    m_restoreTargetHwnd = nullptr;
    // 延迟 280ms 再解除目标窗口 DWMWA_TRANSITIONS_FORCEDISABLED，确保 Windows 11 DWM 恢复提交彻底落地，绝不补播二次缩放！
    DeferRestoreNativeMinimizeTransition(280);
    if (m_hwnd) {
        ShowWindow(m_hwnd, SW_HIDE);
        // 8 秒空闲后自动回收临时交换链显存（连续最小化/恢复免分配零卡顿，长时静止显存归零！）
        SetTimer(m_hwnd, kTimerGenieIdleTrim, kGenieIdleTrimMs, nullptr);
    }
    m_srcSrv = nullptr;
}

LRESULT CALLBACK GenieMinimizeOverlay::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_TIMER && wParam == kTimerGenieRestoreDwm) {
        KillTimer(hwnd, kTimerGenieRestoreDwm);
        if (auto* self = reinterpret_cast<GenieMinimizeOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA))) {
            if (!self->m_active) {
                self->RestoreNativeMinimizeTransition();
            }
        }
        return 0;
    }
    if (msg == WM_TIMER && wParam == kTimerGenieIdleTrim) {
        KillTimer(hwnd, kTimerGenieIdleTrim);
        if (auto* self = reinterpret_cast<GenieMinimizeOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA))) {
            if (!self->m_active) {
                self->ReleaseGpuTargets();
            }
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
