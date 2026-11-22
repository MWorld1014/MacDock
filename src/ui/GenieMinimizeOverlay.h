#pragma once

#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

#include "shell/IconExtractor.h"

class CompositionHost;
class GraphicsDevice;

// 1:1 macOS 神奇效果（Genie Effect）高性能硬件加速窗口收敛引擎（v3.2 极速重写）：
// • 桌面极速 BitBlt 捕获（< 1.5ms，仅在被遮挡时回退 PrintWindow）+ D2D1_ALPHA_MODE_IGNORE（零 CPU 像素遍历）
// • 紧凑包围盒动态裁剪画布 + 0.68× 渲染分辨率硬件上采样（填充带宽降低 6~12 倍，告别 4K 全屏重绘卡顿）
// • 彻底移除抖动的 WM_TIMER，由 DockWindow::Step()（DCompositionWaitForCompositorClock 60~240Hz VSync）原生驱动
// • 异步 ShowWindowAsync 最小化并后置计时起点，首帧零卡顿、全程顺滑不掉帧
class GenieMinimizeOverlay {
public:
    using WakeCallback = std::function<void()>;

    GenieMinimizeOverlay() = default;
    GenieMinimizeOverlay(const GenieMinimizeOverlay&) = delete;
    GenieMinimizeOverlay& operator=(const GenieMinimizeOverlay&) = delete;
    ~GenieMinimizeOverlay();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx, WakeCallback onWake = {});

    // 轻量级缓存当前前台可见窗口快照（采用 <1.5ms 快速 BitBlt，不阻塞主线程）。
    void CacheWindowSnapshot(HWND hwnd);

    // 捕获窗口画面（若已最小化则取最近缓存帧）并立即启动「咻」一下吸入目标屏幕坐标的神奇漏斗动画。
    bool MinimizeWindowWithGenie(HWND hwnd, int targetScreenX, int targetScreenY, HMONITOR monitor);

    // 当检测到外部已触发最小化事件时，使用缓存帧播放吸入目标 Dock 坐标的神奇动画。
    bool PlayGenieForMinimizedHwnd(HWND hwnd, int targetScreenX, int targetScreenY, HMONITOR monitor);

    // 由 DockWindow::Step() 在 VSync 时钟上每帧推进，返回是否仍在播放动画。
    bool Step();

    bool IsAnimating() const { return m_active; }
    float LastAvgFrameMs() const { return m_lastAvgFrameMs; }

private:
    struct CachedSnap {
        IconBitmap bmp;
        RECT lastRect{};
        ULONGLONG tickMs = 0;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    static IconBitmap CaptureHwndFast(HWND hwnd, RECT& outRect, bool allowPrintWindowFallback);
    void StartAnimation(IconBitmap bmp, const RECT& srcScreenRect, int targetScreenX, int targetScreenY,
                        HMONITOR monitor, HWND hwndToMinimizeAfterCapture);
    void RenderFrame(float t);
    void StopAnimation();

    HWND m_hwnd = nullptr;
    CompositionHost* m_host = nullptr;
    GraphicsDevice* m_gfx = nullptr;
    WakeCallback m_onWake;

    wuc::Desktop::DesktopWindowTarget m_target{nullptr};
    wuc::ContainerVisual m_root{nullptr};
    wuc::SpriteVisual m_canvasVisual{nullptr};
    wuc::CompositionDrawingSurface m_surface{nullptr};
    winrt::com_ptr<ID2D1Bitmap1> m_frameGpuBmp;

    std::unordered_map<HWND, CachedSnap> m_cache;

    bool m_active = false;
    int m_boxLeft = 0;
    int m_boxTop = 0;
    int m_boxW = 640;
    int m_boxH = 480;
    int m_surfW = 480;
    int m_surfH = 360;
    float m_scaleX = 1.0f;
    float m_scaleY = 1.0f;

    RECT m_srcLocal{};
    float m_dstLocalX = 320.0f;
    float m_dstLocalY = 440.0f;
    LARGE_INTEGER m_qpcFreq{};
    LARGE_INTEGER m_startQpc{};
    float m_durationSec = 0.30f;

    // 帧耗时统计（用于验证零卡顿）
    int m_frameCount = 0;
    double m_frameMsAccum = 0.0;
    float m_lastAvgFrameMs = 0.0f;
};
