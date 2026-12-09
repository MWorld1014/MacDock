#pragma once

#include <functional>
#include <string>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "app/Theme.h"

class GraphicsDevice;

// MacDock 5 步「新手引导」自绘卡片窗口。
// 复用现有 GraphicsDevice 的 D2D / DWrite 工厂 + 分层窗口（WIC 位图 + UpdateLayeredWindow）绘制，
// 不另起一套渲染框架；窗口类名 MacDockOnboardingWindow，标题「欢迎使用 MacDock」。
// 交互：右上角「跳过」、底部 5 个进度点、按钮「立即打开偏好设置 / 上一步 / 继续（最后一步为开始使用）」。
class OnboardingWindow {
public:
    struct Step {
        std::wstring subtitle;  // 步骤副标题（呈现为「步骤 N / 5 · <副标题>」）
        std::wstring heading;   // 主标题
        std::wstring body;      // 正文
    };

    struct Callbacks {
        std::function<void()> onOpenSettings;  // 「立即打开偏好设置 / 打开偏好设置」：打开偏好设置页（不关闭引导）
        std::function<void()> onFinished;      // 「跳过 / 开始使用 / 关闭」：写入已见版本并关闭
    };

    OnboardingWindow() = default;
    OnboardingWindow(const OnboardingWindow&) = delete;
    OnboardingWindow& operator=(const OnboardingWindow&) = delete;
    ~OnboardingWindow();

    void Initialize(HINSTANCE hInst, GraphicsDevice& gfx);
    void Show(HMONITOR monitor, const Theme& theme, float dpiScale, Callbacks callbacks);
    void Hide();
    bool IsVisible() const { return m_visible && m_hwnd && ::IsWindowVisible(m_hwnd) != FALSE; }

    // 5 步固定文案（严格沿用 4.0.5 实证文案）。
    static const std::vector<Step>& Steps();

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void EnsureHwnd();
    void RelayoutAndRender();
    bool RenderIntoBitmap();
    void CommitLayered();
    void ReleaseDib();
    void Finish();
    int HitTestButton(int px, int py) const;  // 0=跳过 1=上一步 2=继续/开始使用 3=打开偏好设置 -1=无

    HINSTANCE m_hInst = nullptr;
    GraphicsDevice* m_gfx = nullptr;
    HWND m_hwnd = nullptr;
    HMONITOR m_monitor = nullptr;
    Theme m_theme{};
    float m_dpiScale = 1.0f;
    Callbacks m_callbacks;
    int m_step = 0;
    int m_hoverBtn = -1;
    bool m_visible = false;
    bool m_finishedNotified = false;

    HDC m_memDc = nullptr;
    HBITMAP m_dib = nullptr;
    HGDIOBJ m_oldBmp = nullptr;
    int m_bmpW = 0;
    int m_bmpH = 0;
    POINT m_winPos{};
    // 按钮命中矩形（相对位图左上角，设备像素）
    RECT m_skipRect{};
    RECT m_prevRect{};
    RECT m_nextRect{};
    RECT m_openRect{};
};
