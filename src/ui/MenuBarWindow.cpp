#include "pch.h"

#include <dbt.h>

#include "app/Config.h"
#include "core/MathUtil.h"
#include "core/PerfState.h"
#include "core/StringUtil.h"
#include "render/CompositionHost.h"
#include "render/FontManager.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"
#include "shell/AppResolver.h"
#include "shell/ImeHelper.h"
#include "shell/Launcher.h"
#include "shell/SystemControl.h"
#include "shell/TaskbarController.h"
#include "shell/WorkAreaLogic.h"
#include "ui/ContextMenuWindow.h"
#include "ui/LaunchpadLogic.h"
#include "ui/MacIcons.h"
#include "ui/MenuBarWindow.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif

namespace {

constexpr wchar_t kMenuBarClass[] = L"MacDockMenuBar";
constexpr float kBaseBarHeightDip = 28.0f;
constexpr float kBaseVerticalWidthDip = 38.0f;
constexpr UINT_PTR kTimerClock = 101;
constexpr UINT_PTR kTimerAutoHide = 102;
constexpr UINT_PTR kTimerTrayBlink = 103;
constexpr UINT_PTR kTimerIme = 104;
constexpr UINT_PTR kTimerNetSpeed = 105;
constexpr UINT kTopAppBarCallbackMsg = WM_APP + 31;
constexpr UINT kBgAppsReadyMsg = WM_APP + 32;
constexpr UINT kExternalDrivesReadyMsg = WM_APP + 33;

bool SampleHorizontalStripColor(int leftPx, int sampleYPx, int widthPx, uint8_t& outR, uint8_t& outG,
                                uint8_t& outB) {
    if (widthPx <= 48) return false;
    HDC screenDc = GetDC(nullptr);
    if (!screenDc) return false;

    constexpr int kSamplesPerZone = 8;
    constexpr int kZones = 3;
    constexpr int kTotalSamples = kSamplesPerZone * kZones;
    HDC memDc = CreateCompatibleDC(screenDc);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = kSamplesPerZone;
    bmi.bmiHeader.biHeight = -1;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    uint32_t* pixels = nullptr;
    HBITMAP dib = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0);
    bool ok = false;
    if (memDc && dib && pixels) {
        HGDIOBJ old = SelectObject(memDc, dib);
        SetStretchBltMode(memDc, COLORONCOLOR);
        struct SamplePx {
            uint8_t r, g, b;
            int lum;
        } arr[kTotalSamples]{};
        int collected = 0;
        const int zoneStarts[kZones] = {widthPx * 6 / 100, widthPx * 28 / 100, widthPx * 66 / 100};
        const int zoneWidths[kZones] = {std::max(12, widthPx * 20 / 100), std::max(12, widthPx * 11 / 100),
                                        std::max(12, widthPx * 26 / 100)};
        for (int z = 0; z < kZones; ++z) {
            if (StretchBlt(memDc, 0, 0, kSamplesPerZone, 1, screenDc, leftPx + zoneStarts[z], sampleYPx,
                           zoneWidths[z], 1, SRCCOPY)) {
                for (int i = 0; i < kSamplesPerZone; ++i) {
                    const uint32_t p = pixels[i];
                    const uint8_t b = static_cast<uint8_t>(p & 0xFFu);
                    const uint8_t g = static_cast<uint8_t>((p >> 8) & 0xFFu);
                    const uint8_t r = static_cast<uint8_t>((p >> 16) & 0xFFu);
                    arr[collected++] = {r, g, b,
                                        static_cast<int>(r) * 2 + static_cast<int>(g) * 5 + static_cast<int>(b)};
                }
            }
        }
        if (collected >= 6) {
            std::sort(arr, arr + collected,
                      [](const SamplePx& a, const SamplePx& b) { return a.lum < b.lum; });
            const int trim = collected / 5;
            int sumR = 0, sumG = 0, sumB = 0, kept = 0;
            for (int i = trim; i < collected - trim; ++i) {
                sumR += arr[i].r;
                sumG += arr[i].g;
                sumB += arr[i].b;
                ++kept;
            }
            if (kept > 0) {
                outR = static_cast<uint8_t>(sumR / kept);
                outG = static_cast<uint8_t>(sumG / kept);
                outB = static_cast<uint8_t>(sumB / kept);
                ok = true;
            }
        }
        SelectObject(memDc, old);
    }
    if (dib) DeleteObject(dib);
    if (memDc) DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);
    return ok;
}

bool SampleVerticalStripColor(int sampleXPx, int topPx, int heightPx, uint8_t& outR, uint8_t& outG,
                              uint8_t& outB) {
    if (heightPx <= 48) return false;
    HDC screenDc = GetDC(nullptr);
    if (!screenDc) return false;

    constexpr int kSamples = 16;
    HDC memDc = CreateCompatibleDC(screenDc);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = 1;
    bmi.bmiHeader.biHeight = -kSamples;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    uint32_t* pixels = nullptr;
    HBITMAP dib = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0);
    bool ok = false;
    if (memDc && dib && pixels) {
        HGDIOBJ old = SelectObject(memDc, dib);
        SetStretchBltMode(memDc, COLORONCOLOR);
        if (StretchBlt(memDc, 0, 0, 1, kSamples, screenDc, sampleXPx, topPx + heightPx / 10, 1,
                       heightPx * 8 / 10, SRCCOPY)) {
            int sumR = 0, sumG = 0, sumB = 0;
            for (int i = 0; i < kSamples; ++i) {
                const uint32_t p = pixels[i];
                sumB += static_cast<int>(p & 0xFFu);
                sumG += static_cast<int>((p >> 8) & 0xFFu);
                sumR += static_cast<int>((p >> 16) & 0xFFu);
            }
            outR = static_cast<uint8_t>(sumR / kSamples);
            outG = static_cast<uint8_t>(sumG / kSamples);
            outB = static_cast<uint8_t>(sumB / kSamples);
            ok = true;
        }
        SelectObject(memDc, old);
    }
    if (dib) DeleteObject(dib);
    if (memDc) DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);
    return ok;
}

bool FindTopMaximizedAppSampleY(HMONITOR mon, const MONITORINFO& mi, int barHeightPx, float dpiScale,
                                int& outSampleYPx) {
    const int monW = mi.rcMonitor.right - mi.rcMonitor.left;
    for (HWND h = GetTopWindow(nullptr); h != nullptr; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!IsWindowVisible(h) || IsIconic(h)) continue;
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
            continue;
        }
        const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        if ((ex & WS_EX_TRANSPARENT) != 0) continue;

        wchar_t cls[96]{};
        if (!GetClassNameW(h, cls, ARRAYSIZE(cls))) continue;
        if (wcsncmp(cls, L"MacDock", 7) == 0 || wcscmp(cls, L"Progman") == 0 ||
            wcscmp(cls, L"WorkerW") == 0 || wcscmp(cls, L"Shell_TrayWnd") == 0 ||
            wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 || wcscmp(cls, L"#32768") == 0 ||
            wcscmp(cls, L"tooltips_class32") == 0 || wcscmp(cls, L"SysShadow") == 0 ||
            workarea_logic::IsScreenshotWindowClass(cls)) {
            continue;
        }
        if (MonitorFromWindow(h, MONITOR_DEFAULTTONULL) != mon) continue;

        RECT wr{};
        if (!GetWindowRect(h, &wr)) continue;
        const int w = wr.right - wr.left;
        const int hPx = wr.bottom - wr.top;
        if (w < monW * 72 / 100 || hPx < 220) {
            if (wr.top <= mi.rcWork.top + 28 && w > 200) return false;
            continue;
        }
        const bool touchesTop = IsZoomed(h) || (wr.top <= mi.rcWork.top + 12);
        if (touchesTop) {
            const int headerTop = std::max<int>(wr.top, mi.rcMonitor.top + barHeightPx);
            outSampleYPx = std::clamp<int>(
                headerTop + static_cast<int>(std::lround(6.0f * dpiScale)),
                static_cast<int>(mi.rcMonitor.top) + barHeightPx + 2,
                static_cast<int>(mi.rcMonitor.bottom) - 10);
            return true;
        }
        return false;
    }
    return false;
}

std::wstring FormatMacClock(bool compactVertical = false) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[64]{};
    if (compactVertical) {
        swprintf_s(buf, L"%02u:%02u", st.wHour, st.wMinute);
        return buf;
    }
    static const wchar_t* kDays[] = {L"周日", L"周一", L"周二", L"周三", L"周四", L"周五", L"周六"};
    const wchar_t* day = kDays[std::clamp<int>(st.wDayOfWeek, 0, 6)];
    swprintf_s(buf, L"%u月%u日 %s %02u:%02u", st.wMonth, st.wDay, day, st.wHour, st.wMinute);
    return buf;
}

std::wstring NormalizeBarPos(const std::wstring& pos) {
    if (pos == L"left" || pos == L"right") return pos;
    return L"top";
}

}  // namespace

MenuBarWindow::~MenuBarWindow() {
    Shutdown();
}

void MenuBarWindow::Shutdown() {
    UnregisterTopAppBar();
    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerClock);
        KillTimer(m_hwnd, kTimerAutoHide);
        KillTimer(m_hwnd, kTimerTrayBlink);
        KillTimer(m_hwnd, kTimerIme);
        KillTimer(m_hwnd, kTimerNetSpeed);
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
}

void MenuBarWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                               ContextMenuWindow& contextMenu, Callbacks callbacks) {
    m_gfx = &gfx;
    m_contextMenu = &contextMenu;
    m_callbacks = std::move(callbacks);
    m_userProfile = UserProfile::LoadCurrentUser();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &MenuBarWindow::WndProc;
    wc.lpszClassName = kMenuBarClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kMenuBarClass, L"MacDockMenuBar", WS_POPUP, 0, 0, 1280, 28, nullptr, nullptr, hInst, this);
    if (!m_hwnd) return;
    // 解绑菜单栏 IME 上下文，避免菜单栏重绘/悬停干扰前台应用输入法候选窗定位
    ImmAssociateContext(m_hwnd, nullptr);

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(m_hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
    m_glass.Attach(m_hwnd, host, gfx, true);
}

void MenuBarWindow::Configure(bool enabled, bool reserveTop, HMONITOR monitor, float dpiScale,
                              const Theme& theme, bool trayCollapsed,
                              const std::vector<std::wstring>& pinnedTrayApps, float opacity, bool autoHide,
                              const std::wstring& barStyle,
                              const std::vector<std::wstring>& hiddenSystemItems,
                              float sizeScale, const std::wstring& barPosition) {
    const std::wstring nextPos = NormalizeBarPos(barPosition);
    const bool posChanged = (nextPos != m_position);
    m_enabled = enabled;
    m_reserveTop = reserveTop;
    m_autoHide = autoHide;
    m_barStyle = (barStyle == L"transparent" || barStyle == L"glass") ? barStyle : L"adaptive";
    m_position = nextPos;
    m_sizeScale = mathx::Clamp(sizeScale, 0.80f, 1.45f);
    m_monitor = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    m_dpiScale = std::max(1.0f, dpiScale);
    m_theme = theme;
    m_effectiveDark = theme.dark;
    m_trayCollapsed = trayCollapsed;
    m_pinnedTrayApps = pinnedTrayApps;
    m_hiddenSystemItems.clear();
    for (const auto& k : hiddenSystemItems) {
        if (!k.empty()) m_hiddenSystemItems.insert(AppResolver::NormalizeLower(k));
    }
    m_barOpacity = mathx::Clamp(opacity, 0.0f, 0.90f);

    if (!m_hwnd) return;

    if (!m_enabled) {
        KillTimer(m_hwnd, kTimerClock);
        KillTimer(m_hwnd, kTimerAutoHide);
        KillTimer(m_hwnd, kTimerIme);
        KillTimer(m_hwnd, kTimerNetSpeed);
        KillTimer(m_hwnd, kTimerTrayBlink);
        UnregisterTopAppBar();
        ShowWindow(m_hwnd, SW_HIDE);
        return;
    }

    if (posChanged && m_appBarRegistered) {
        UnregisterTopAppBar();
    }

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(m_monitor, &mi);
    m_monLeftPx = mi.rcMonitor.left;
    m_monTopPx = mi.rcMonitor.top;
    m_monRightPx = mi.rcMonitor.right;
    m_monBottomPx = mi.rcMonitor.bottom;

    if (IsVertical()) {
        const float barWidthDip = std::round(kBaseVerticalWidthDip * m_sizeScale);
        m_widthPx = std::max(30, static_cast<int>(std::lround(barWidthDip * m_dpiScale)));
        m_heightPx = std::max(320, m_monBottomPx - m_monTopPx);
        m_barLeftPx = (m_position == L"right") ? (m_monRightPx - m_widthPx) : m_monLeftPx;
        m_barTopPx = m_monTopPx;
    } else {
        const float barHeightDip = std::round(kBaseBarHeightDip * m_sizeScale);
        m_widthPx = std::max(320, m_monRightPx - m_monLeftPx);
        m_heightPx = std::max(22, static_cast<int>(std::lround(barHeightDip * m_dpiScale)));
        m_barLeftPx = m_monLeftPx;
        m_barTopPx = m_monTopPx;
    }
    m_widthDip = static_cast<float>(m_widthPx) / m_dpiScale;
    m_heightDip = static_cast<float>(m_heightPx) / m_dpiScale;

    m_avatarGpuBmp = nullptr;
    m_bgIconGpuCache.clear();
    m_glass.ConfigureMenuBar(m_widthPx, m_heightPx, m_dpiScale, m_theme, m_barOpacity);

    const float fs = m_sizeScale;
    m_boldFmt = m_glass.CreateTextFormat(12.5f * fs, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, true);
    // 顶部「窗口」「前往」菜单专用格式：采用与 macOS 原生菜单栏一致的 SemiBold 字重且关闭字符省略号，
    // 彻底消除 Microsoft YaHei UI 无 500 字重回落 400 导致的字体/粗细割裂与右端裁剪！
    m_menuItemFmt =
        m_glass.CreateTextFormat(12.5f * fs, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    m_regFmt = m_glass.CreateTextFormat(
        (IsVertical() ? 10.6f : 12.5f) * fs, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, true);
    m_batInsideFmt = m_glass.CreateTextFormat(
        9.2f * fs, DWRITE_FONT_WEIGHT_EXTRA_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    m_smallBadgeFmt = m_glass.CreateTextFormat(
        9.0f * fs, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    m_imeKeycapFmt = m_glass.CreateTextFormat(
        10.0f * fs, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    // 顶栏流量/网速模块强制采用苹果级排版栈（SF Pro + 苹方）保证字重与等宽数字视觉统一
    m_netSpeedFmt = FontManager::CreateAppleTextFormat(
        m_gfx->DWriteFactory(), (IsVertical() ? 7.8f : 8.8f) * fs * m_dpiScale, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        IsVertical() ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_TRAILING, false);

    if (EffectiveAutoHide()) {
        UnregisterTopAppBar();
        m_autoHideRevealed = false;
        m_autoHideSlide = 1.0f;
        m_autoHideLeaveMs = 0;
        ShowWindow(m_hwnd, SW_HIDE);
        SetTimer(m_hwnd, kTimerAutoHide, 65, nullptr);
    } else {
        KillTimer(m_hwnd, kTimerAutoHide);
        m_autoHideRevealed = true;
        m_autoHideSlide = 0.0f;
        if (!m_fullscreenHidden) {
            SetWindowPos(m_hwnd, HWND_TOPMOST, m_barLeftPx, m_barTopPx, m_widthPx, m_heightPx,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
        if (m_reserveTop && !m_fullscreenHidden) {
            m_lastAppBarRect = {};
            RegisterTopAppBar();
        } else {
            UnregisterTopAppBar();
        }
    }

    m_lastAppliedTint = {1, 2, 3, 4};
    m_lastAdaptiveSampleMs = 0;
    RefreshAdaptiveColor(false);
    m_bgRefreshCounter = 3;
    PollInputMethodFast();
    m_clockText.clear();
    RefreshStatus();
    // 顶部栏时钟精确到分钟，3000ms 刷新兼顾分钟准时切换与极低空载功耗（BUG-11）
    SetTimer(m_hwnd, kTimerClock, 3000, nullptr);
    SetTimer(m_hwnd, kTimerIme, 480, nullptr);
    if (!IsSystemItemHidden(L"net_speed")) {
        SystemAudio::SampleNetworkSpeed();  // 预热基线，1 秒后即可呈现真实瞬时吞吐
        SetTimer(m_hwnd, kTimerNetSpeed, 1000, nullptr);
    } else {
        KillTimer(m_hwnd, kTimerNetSpeed);
    }
    RefreshExternalDrivesAsync();
    if (!m_flashingPinKeys.empty()) {
        SetTimer(m_hwnd, kTimerTrayBlink, 300, nullptr);
    }
}

void MenuBarWindow::SetScale(float sizeScale) {
    const float clamped = mathx::Clamp(sizeScale, 0.80f, 1.45f);
    if (std::fabs(clamped - m_sizeScale) < 0.005f) return;
    std::vector<std::wstring> hiddenVec(m_hiddenSystemItems.begin(), m_hiddenSystemItems.end());
    Configure(m_enabled, m_reserveTop, m_monitor, m_dpiScale, m_theme, m_trayCollapsed, m_pinnedTrayApps,
              m_barOpacity, m_autoHide, m_barStyle, hiddenVec, clamped, m_position);
}

void MenuBarWindow::SetPosition(const std::wstring& barPosition) {
    const std::wstring norm = NormalizeBarPos(barPosition);
    if (norm == m_position) return;
    std::vector<std::wstring> hiddenVec(m_hiddenSystemItems.begin(), m_hiddenSystemItems.end());
    Configure(m_enabled, m_reserveTop, m_monitor, m_dpiScale, m_theme, m_trayCollapsed, m_pinnedTrayApps,
              m_barOpacity, m_autoHide, m_barStyle, hiddenVec, m_sizeScale, norm);
}

void MenuBarWindow::SetCenterExclusion(float halfWidthDip) {
    const float clamped = std::max(0.0f, halfWidthDip);
    if (std::fabs(clamped - m_centerExclusionHalfDip) < 1.5f) return;
    m_centerExclusionHalfDip = clamped;
    if (m_enabled && !IsVertical()) {
        RebuildLayout();
        Redraw();
    }
}

void MenuBarWindow::TickAutoHide() {
    if (!m_enabled || !EffectiveAutoHide() || !m_hwnd || m_fullscreenHidden) return;

    POINT pt{};
    GetCursorPos(&pt);

    const ULONGLONG now = GetTickCount64();
    bool touchEdge = false;
    bool insideBar = false;
    if (m_position == L"left") {
        const bool onMonY = (pt.y >= m_monTopPx && pt.y < m_monBottomPx);
        touchEdge = onMonY && (pt.x >= m_monLeftPx - 3 && pt.x <= m_monLeftPx + 4);
        insideBar = onMonY && (pt.x >= m_monLeftPx - 3 && pt.x <= m_monLeftPx + m_widthPx + 8);
    } else if (m_position == L"right") {
        const bool onMonY = (pt.y >= m_monTopPx && pt.y < m_monBottomPx);
        touchEdge = onMonY && (pt.x >= m_monRightPx - 5 && pt.x <= m_monRightPx + 3);
        insideBar = onMonY && (pt.x >= m_monRightPx - m_widthPx - 8 && pt.x <= m_monRightPx + 3);
    } else {
        const bool onMonX = (pt.x >= m_monLeftPx && pt.x < m_monRightPx);
        // Item 17：最大化自动隐藏模式下，豁免右上角窗口三按钮区域（最小化/最大化/关闭，宽 165 DIP），绝不弹下遮挡！
        const int rightButtonsGuardPx = static_cast<int>(std::lround(165.0f * m_dpiScale));
        const bool inRightWindowButtonsZone =
            m_maximizedAutoHide && (pt.x >= m_monRightPx - rightButtonsGuardPx);
        const bool atTopEdge = onMonX && !inRightWindowButtonsZone &&
                               (pt.y >= m_monTopPx - 3 && pt.y <= m_monTopPx + 3);
        // 若刚因最大化进入自动隐藏时鼠标正停在顶部区域，必须先移出顶部（y > barH + 14）再回到顶边才允许唤出，根治点最大化瞬间反弹！
        if (m_waitCursorLeaveTopBeforeReveal) {
            if (!onMonX || pt.y > m_monTopPx + m_heightPx + 14) {
                m_waitCursorLeaveTopBeforeReveal = false;
            }
        }
        if (atTopEdge && !m_waitCursorLeaveTopBeforeReveal) {
            if (m_maximizedAutoHide && !m_autoHideRevealed) {
                if (m_topEdgeHoverSinceMs == 0) m_topEdgeHoverSinceMs = now;
                touchEdge = (now - m_topEdgeHoverSinceMs >= 130ULL);
            } else {
                touchEdge = true;
            }
        } else {
            m_topEdgeHoverSinceMs = 0;
        }
        // UX-04：!inRightWindowButtonsZone 仅用于未展开时的顶边防误唤出；
        // 一旦菜单栏已展开（m_autoHideRevealed），鼠标滑向最右侧点击时钟/控制中心时必须完整保持展开，
        // 严禁 360ms 自动缩回导致用户穿透误点底下最大化窗口右上角的「×」关闭按钮！
        insideBar = onMonX && (pt.y >= m_monTopPx - 3 && pt.y <= m_monTopPx + m_heightPx + 6);
    }
    const HWND nativeMenuHwnd = FindWindowW(L"#32768", nullptr);
    const HWND trayPopupHwnd = FindWindowW(L"MacDockTrayPopup", nullptr);
    const bool nativeTrayMenuOpen =
        (nativeMenuHwnd && IsWindowVisible(nativeMenuHwnd)) ||
        (trayPopupHwnd && IsWindowVisible(trayPopupHwnd)) ||
        TrayBridge::IsWithinUserTrayClickSuppressionWindow(1800);
    const bool popupOpen =
        (m_contextMenu && m_contextMenu->IsVisibleFor(ContextMenuSource::MenuBar)) || nativeTrayMenuOpen;

    if (touchEdge || (m_autoHideRevealed && (insideBar || popupOpen))) {
        m_autoHideRevealed = true;
        m_autoHideLeaveMs = 0;
    } else if (m_autoHideRevealed) {
        if (m_autoHideLeaveMs == 0) {
            m_autoHideLeaveMs = now;
        } else if (now - m_autoHideLeaveMs >= (m_maximizedAutoHide ? 360ULL : 650ULL)) {
            m_autoHideRevealed = false;
            m_hoverIndex = -1;
        }
    }

    const float targetSlide = m_autoHideRevealed ? 0.0f : 1.0f;
    if (std::fabs(m_autoHideSlide - targetSlide) > 0.01f) {
        const float step = m_autoHideRevealed ? 0.24f : 0.26f;
        if (m_autoHideSlide < targetSlide) m_autoHideSlide = std::min(targetSlide, m_autoHideSlide + step);
        else m_autoHideSlide = std::max(targetSlide, m_autoHideSlide - step);

        if (m_autoHideSlide >= 0.99f) {
            m_autoHideSlide = 1.0f;
            ShowWindow(m_hwnd, SW_HIDE);
            SetTimer(m_hwnd, kTimerAutoHide, 65, nullptr);
        } else {
            int xPos = m_barLeftPx;
            int yPos = m_barTopPx;
            if (m_position == L"left") {
                xPos = m_monLeftPx - static_cast<int>(std::lround(m_autoHideSlide * m_widthPx));
            } else if (m_position == L"right") {
                xPos = m_monRightPx - m_widthPx + static_cast<int>(std::lround(m_autoHideSlide * m_widthPx));
            } else {
                yPos = m_monTopPx - static_cast<int>(std::lround(m_autoHideSlide * m_heightPx));
            }
            SetWindowPos(m_hwnd, HWND_TOPMOST, xPos, yPos, m_widthPx, m_heightPx,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);
            SetTimer(m_hwnd, kTimerAutoHide, 16, nullptr);
        }
    } else {
        SetTimer(m_hwnd, kTimerAutoHide, 65, nullptr);
    }
}

void MenuBarWindow::SetOpacity(float opacity) {
    m_barOpacity = mathx::Clamp(opacity, 0.0f, 0.90f);
    if (!m_enabled || !m_hwnd) return;
    RefreshAdaptiveColor(true);
}

void MenuBarWindow::SetBarStyle(const std::wstring& barStyle) {
    const std::wstring norm = (barStyle == L"transparent" || barStyle == L"glass") ? barStyle : L"adaptive";
    if (m_barStyle == norm) return;
    m_barStyle = norm;
    if (!m_enabled || !m_hwnd) return;
    m_lastAdaptiveSampleMs = 0;
    RefreshAdaptiveColor(true);
}

void MenuBarWindow::SyncHiddenSystemItems(const std::vector<std::wstring>& hiddenSystemItems) {
    std::unordered_set<std::wstring> next;
    for (const auto& k : hiddenSystemItems) {
        if (!k.empty()) next.insert(AppResolver::NormalizeLower(k));
    }
    if (next == m_hiddenSystemItems) return;
    m_hiddenSystemItems = std::move(next);
    if (m_enabled && m_hwnd) {
        if (!IsSystemItemHidden(L"net_speed")) {
            SystemAudio::SampleNetworkSpeed();
            SetTimer(m_hwnd, kTimerNetSpeed, 1000, nullptr);
        } else {
            KillTimer(m_hwnd, kTimerNetSpeed);
        }
        RebuildLayout();
        Redraw();
    }
}

bool MenuBarWindow::IsSystemItemHidden(const wchar_t* key) const {
    if (!key || !key[0]) return false;
    return m_hiddenSystemItems.count(AppResolver::NormalizeLower(key)) > 0;
}

void MenuBarWindow::EnsureTopmostAboveNormalWindows() {
    if (!m_enabled || !m_hwnd || m_fullscreenHidden || EffectiveAutoHide()) return;
    const RECT barRc{m_barLeftPx, m_barTopPx, m_barLeftPx + m_widthPx, m_barTopPx + m_heightPx};
    bool needRaise = false;
    for (HWND prev = GetWindow(m_hwnd, GW_HWNDPREV); prev != nullptr; prev = GetWindow(prev, GW_HWNDPREV)) {
        if (!IsWindowVisible(prev) || IsIconic(prev)) continue;
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(prev, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
            continue;
        }
        const LONG_PTR ex = GetWindowLongPtrW(prev, GWL_EXSTYLE);
        if ((ex & WS_EX_TRANSPARENT) != 0) continue;

        wchar_t cls[96]{};
        if (!GetClassNameW(prev, cls, ARRAYSIZE(cls))) continue;
        if (wcsncmp(cls, L"MacDock", 7) == 0 || wcscmp(cls, L"#32768") == 0 ||
            wcscmp(cls, L"tooltips_class32") == 0 || wcscmp(cls, L"SysShadow") == 0 ||
            wcscmp(cls, L"QWindowPopupSaveBits") == 0 || workarea_logic::IsScreenshotWindowClass(cls)) {
            continue;
        }
        RECT wr{}, inter{};
        if (GetWindowRect(prev, &wr) && IntersectRect(&inter, &wr, &barRc) &&
            MonitorFromWindow(prev, MONITOR_DEFAULTTONULL) == m_monitor) {
            needRaise = true;
            break;
        }
    }
    if (needRaise) {
        SetWindowPos(m_hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        if (HWND hIsland = FindWindowW(L"MacDockStandaloneIslandWindow", nullptr);
            hIsland && IsWindowVisible(hIsland)) {
            SetWindowPos(hIsland, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        }
        if (m_contextMenu && m_contextMenu->IsVisible() && m_contextMenu->Hwnd()) {
            SetWindowPos(m_contextMenu->Hwnd(), HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        }
    }
}

void MenuBarWindow::RefreshAdaptiveColor(bool forceRedraw) {
    if (!m_enabled || !m_hwnd || m_fullscreenHidden) return;
    HWND fg = GetForegroundWindow();
    if (fg && workarea_logic::IsLiveScreenshotOverlayWindow(fg)) return;

    const uint64_t nowMs = GetTickCount64();
    const uint64_t minSampleIntervalMs =
        (m_barStyle == L"transparent" || (m_barStyle == L"glass" && m_barOpacity >= 0.22f))
            ? 12000ULL
            : 4200ULL;
    if (!forceRedraw && fg == m_lastAdaptiveFgHwnd && m_lastAdaptiveSampleMs != 0 &&
        (nowMs - m_lastAdaptiveSampleMs) < minSampleIntervalMs) {
        return;
    }
    m_lastAdaptiveFgHwnd = fg;
    m_lastAdaptiveSampleMs = nowMs;

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi)) {
        return;
    }

    bool wantBlur = false;
    RgbaColor wantTint{0, 0, 0, 0};
    bool wantDark = m_theme.dark;
    bool hideScrim = true;

    // 关键修复（需求1）：消除 2% -> 4% 时切换分支 + DWM 暗底 + 12% 遮罩突变，
    // 仅在 0%（<= 0.002f）时作为完全无底模式，1%~90% 全程走同一条连续平滑 HostBackdrop 曲线！
    const bool pureTransRequested = (m_barStyle == L"transparent") ||
                                    (m_barStyle == L"glass" && m_barOpacity <= 0.002f);

    auto sampleWallpaperOrEdge = [&](uint8_t& sr, uint8_t& sg, uint8_t& sb) -> bool {
        if (IsVertical()) {
            const int sampleX = (m_position == L"right") ? (m_barLeftPx - 3) : (m_barLeftPx + m_widthPx + 3);
            return SampleVerticalStripColor(sampleX, m_monTopPx, m_heightPx, sr, sg, sb);
        }
        const int transparentSampleY = (!m_lastAppliedBlur && m_lastAppliedTint.a == 0)
                                           ? (static_cast<int>(mi.rcMonitor.top) + 1)
                                           : (static_cast<int>(mi.rcMonitor.top) + m_heightPx + 3);
        return SampleHorizontalStripColor(m_monLeftPx, transparentSampleY, m_widthPx, sr, sg, sb);
    };

    if (pureTransRequested) {
        wantBlur = false;
        wantTint = {0, 0, 0, 0};
        hideScrim = true;
        uint8_t sr = 0, sg = 0, sb = 0;
        if (sampleWallpaperOrEdge(sr, sg, sb)) {
            wantDark = launchpad_logic::ShouldUseWhiteMenuBarForeground(sr, sg, sb, true);
        }
    } else if (m_barStyle == L"adaptive") {
        int maxWinSampleY = 0;
        if (!IsVertical() && FindTopMaximizedAppSampleY(m_monitor, mi, m_heightPx, m_dpiScale, maxWinSampleY)) {
            uint8_t sr = 24, sg = 28, sb = 36;
            if (SampleHorizontalStripColor(m_monLeftPx, maxWinSampleY, m_widthPx, sr, sg, sb)) {
                wantBlur = false;
                wantTint = {sr, sg, sb, 248};
                wantDark = launchpad_logic::ShouldUseWhiteMenuBarForeground(sr, sg, sb, false);
                hideScrim = true;
            }
        } else {
            wantBlur = false;
            wantTint = {0, 0, 0, 0};
            hideScrim = true;
            uint8_t sr = 0, sg = 0, sb = 0;
            if (sampleWallpaperOrEdge(sr, sg, sb)) {
                wantDark = launchpad_logic::ShouldUseWhiteMenuBarForeground(sr, sg, sb, true);
            }
        }
    } else {
        wantBlur = true;
        const float effAlpha = mathx::Clamp(m_barOpacity, 0.0f, 0.90f);
        const auto a = static_cast<uint8_t>(std::lround(effAlpha * 255.0f));
        wantTint = m_theme.dark ? RgbaColor{22, 26, 36, a} : RgbaColor{250, 252, 255, a};
        if (effAlpha < 0.22f) {
            uint8_t sr = m_theme.dark ? 40 : 236;
            uint8_t sg = m_theme.dark ? 44 : 240;
            uint8_t sb = m_theme.dark ? 52 : 246;
            sampleWallpaperOrEdge(sr, sg, sb);
            uint8_t effR = sr, effG = sg, effB = sb;
            launchpad_logic::CompositeTintOverBackground(
                sr, sg, sb, wantTint.r, wantTint.g, wantTint.b, effAlpha, effR, effG, effB);
            wantDark = launchpad_logic::ShouldUseWhiteMenuBarForeground(effR, effG, effB, true);
        } else {
            wantDark = m_theme.dark;
        }
        hideScrim = false;
    }

    // 1% 级高精度响应：同时同步透明度、透明能力与强制刷新状态，避免 m_glass.m_tintAlphaOverride 停留在过期旧值
    const bool tintChanged = forceRedraw ||
                             (wantBlur != m_lastAppliedBlur) ||
                             (wantTint.r != m_lastAppliedTint.r) ||
                             (wantTint.g != m_lastAppliedTint.g) ||
                             (wantTint.b != m_lastAppliedTint.b) ||
                             (wantTint.a != m_lastAppliedTint.a) ||
                             (std::fabs(m_barOpacity - m_lastAppliedOpacity) > 0.002f) ||
                             (m_theme.transparency != m_lastAppliedTransparency);
    const bool fgChanged = (wantDark != m_effectiveDark) || (hideScrim != m_hideScrimAndSep);

    if (tintChanged) {
        m_lastAppliedBlur = wantBlur;
        m_lastAppliedTint = wantTint;
        m_lastAppliedOpacity = m_barOpacity;
        m_lastAppliedTransparency = m_theme.transparency;
        m_glass.SetMenuBarBackdropState(wantBlur, wantTint, m_barOpacity);
    }
    m_effectiveDark = wantDark;
    m_hideScrimAndSep = hideScrim;

    if (forceRedraw || fgChanged || tintChanged) {
        Redraw();
    }
}

void MenuBarWindow::SetFullscreenHidden(bool hidden) {
    if (m_fullscreenHidden == hidden) return;
    m_fullscreenHidden = hidden;
    if (!m_enabled || !m_hwnd) return;
    // UX-03：全屏视频/游戏本身覆盖物理屏 rcMonitor（不受 rcWork 限制），
    // 进出全屏仅隐藏/显示菜单栏窗口本身，严禁反复注销/重建 AppBar 或广播 SPI_SETWORKAREA 导致桌面图标重排！
    if (hidden) {
        ShowWindow(m_hwnd, SW_HIDE);
    } else if (EffectiveAutoHide()) {
        m_autoHideRevealed = false;
        m_autoHideSlide = 1.0f;
        ShowWindow(m_hwnd, SW_HIDE);
        SetTimer(m_hwnd, kTimerAutoHide, 65, nullptr);
    } else {
        SetWindowPos(m_hwnd, HWND_TOPMOST, m_barLeftPx, m_barTopPx, m_widthPx, m_heightPx,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        m_glass.ReapplyWindowBlurAccent();
        RefreshAdaptiveColor(true);
    }
}

void MenuBarWindow::SetMaximizedAutoHide(bool active) {
    if (m_maximizedAutoHide == active) return;
    const bool prevEffective = EffectiveAutoHide();
    m_maximizedAutoHide = active;
    const bool nextEffective = EffectiveAutoHide();
    if (prevEffective == nextEffective || !m_enabled || !m_hwnd || m_fullscreenHidden) return;

    // UX-03：切换最大化窗口自动隐藏时仅滑出/滑入菜单栏窗口，绝不注销/重建 AppBar 抖动工作区导致桌面图标重排！
    if (nextEffective) {
        m_autoHideRevealed = false;
        m_autoHideLeaveMs = 0;
        m_topEdgeHoverSinceMs = 0;
        // Item 17：若进入最大化自动隐藏瞬间鼠标正在顶部区域（如刚点完窗口右上角最大化按钮），锁死唤出直到移出顶部，且立刻隐藏防遮挡三按钮！
        POINT curPt{};
        if (GetCursorPos(&curPt) && m_position == L"top" &&
            curPt.x >= m_monLeftPx && curPt.x < m_monRightPx &&
            curPt.y <= m_monTopPx + m_heightPx + 14) {
            m_waitCursorLeaveTopBeforeReveal = true;
            m_autoHideSlide = 1.0f;
            ShowWindow(m_hwnd, SW_HIDE);
            SetTimer(m_hwnd, kTimerAutoHide, 65, nullptr);
        } else {
            m_waitCursorLeaveTopBeforeReveal = false;
            SetTimer(m_hwnd, kTimerAutoHide, 16, nullptr);
        }
    } else {
        KillTimer(m_hwnd, kTimerAutoHide);
        m_autoHideRevealed = true;
        m_waitCursorLeaveTopBeforeReveal = false;
        m_topEdgeHoverSinceMs = 0;
        m_autoHideSlide = 0.0f;
        m_autoHideLeaveMs = 0;
        SetWindowPos(m_hwnd, HWND_TOPMOST, m_barLeftPx, m_barTopPx, m_widthPx, m_heightPx,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        m_glass.ReapplyWindowBlurAccent();
        RefreshAdaptiveColor(true);
    }
}

void MenuBarWindow::SyncTrayPreferences(bool trayCollapsed, const std::vector<std::wstring>& pinnedTrayApps) {
    m_trayCollapsed = trayCollapsed;
    m_pinnedTrayApps = pinnedTrayApps;
    if (m_enabled) {
        RebuildLayout();
        Redraw();
    }
}

bool MenuBarWindow::IsTrayAppPinned(const std::wstring& pinKey) const {
    if (pinKey.empty()) return false;
    return std::find(m_pinnedTrayApps.begin(), m_pinnedTrayApps.end(), pinKey) != m_pinnedTrayApps.end();
}

namespace {

std::vector<std::wstring> ResolveMatchingTrayPinKeys(const std::vector<BackgroundTrayApp>& bgApps,
                                                     const std::wstring& appName,
                                                     const std::wstring& appId,
                                                     const std::wstring& exeLower,
                                                     DWORD pid) {
    std::vector<std::wstring> out;
    auto addUnique = [&](const std::wstring& key) {
        if (key.empty()) return;
        if (std::find(out.begin(), out.end(), key) == out.end()) out.push_back(key);
    };

    const std::wstring nameLow = AppResolver::NormalizeLower(appName);
    const std::wstring idLow = AppResolver::NormalizeLower(appId);
    const std::wstring exeLow = AppResolver::NormalizeLower(exeLower);
    const std::wstring exeStemLow =
        exeLow.empty() ? L"" : AppResolver::NormalizeLower(std::filesystem::path(exeLow).stem().wstring());

    const bool isWeChatReq =
        (nameLow.find(L"微信") != std::wstring::npos || idLow.find(L"wechat") != std::wstring::npos ||
         idLow.find(L"weixin") != std::wstring::npos || exeStemLow == L"weixin" || exeStemLow == L"wechat");
    if (isWeChatReq) {
        if (pid != 0) {
            addUnique(L"weixin#" + std::to_wstring(pid));
        }
        addUnique(L"weixin");
    } else if (nameLow.find(L"抖音") != std::wstring::npos || idLow.find(L"douyin") != std::wstring::npos ||
               exeStemLow == L"douyin" || exeStemLow == L"douyin_tray") {
        addUnique(L"douyin");
    } else if (!exeStemLow.empty()) {
        addUnique(exeStemLow);
    }

    auto scanList = [&](const std::vector<BackgroundTrayApp>& list) {
        bool matchedExactPid = false;
        if (pid != 0) {
            for (const auto& bg : list) {
                if (!bg.pinKey.empty() &&
                    (bg.pid == pid || std::find(bg.pids.begin(), bg.pids.end(), pid) != bg.pids.end())) {
                    addUnique(bg.pinKey);
                    matchedExactPid = true;
                }
            }
        }
        if (matchedExactPid && isWeChatReq) return;
        for (const auto& bg : list) {
            if (bg.pinKey.empty()) continue;
            if (pid != 0 && (bg.pid == pid || std::find(bg.pids.begin(), bg.pids.end(), pid) != bg.pids.end())) {
                addUnique(bg.pinKey);
                continue;
            }
            const std::wstring bgExeLow = AppResolver::NormalizeLower(bg.exePath);
            const std::wstring bgNameLow = AppResolver::NormalizeLower(bg.name);
            if ((!exeLow.empty() && !bgExeLow.empty() && bgExeLow == exeLow) ||
                (!exeStemLow.empty() && bg.pinKey == exeStemLow) ||
                (!idLow.empty() && bg.pinKey == idLow) ||
                (!nameLow.empty() && !bgNameLow.empty() &&
                 (bgNameLow == nameLow || nameLow.find(bgNameLow) != std::wstring::npos ||
                  bgNameLow.find(nameLow) != std::wstring::npos))) {
                addUnique(bg.pinKey);
                continue;
            }
            const auto ident = AppResolver::ResolveConfigTarget(bg.exePath, bg.name);
            if ((!exeLow.empty() && AppResolver::Matches(ident, exeLow, L"", appName)) ||
                ((!appName.empty() || !appId.empty()) &&
                 AppResolver::MatchesNotificationApp(ident, appName, appId))) {
                addUnique(bg.pinKey);
            }
        }
    };

    scanList(bgApps);
    if (out.empty()) {
        scanList(TrayBridge::GetCachedBackgroundApps());
    }
    return out;
}

}  // namespace

void MenuBarWindow::TriggerTrayAppAttention(const std::wstring& appName, const std::wstring& appId,
                                            const std::wstring& exeLower, DWORD pid) {
    if (m_bgApps.empty()) {
        m_bgApps = TrayBridge::GetCachedBackgroundApps();
    }
    const auto keys = ResolveMatchingTrayPinKeys(m_bgApps, appName, appId, exeLower, pid);
    if (keys.empty()) return;

    const uint64_t nowMs = GetTickCount64();
    bool added = false;
    for (const auto& k : keys) {
        if (m_flashingPinKeys.insert(k).second) {
            added = true;
        }
        // 连续收到新消息时必须刷新起始时间戳，避免长对话期间闪烁超时自动熄灭
        m_flashingSinceMs[k] = nowMs;
    }
    m_blinkPhaseOn = true;
    if (m_hwnd && m_enabled) {
        SetTimer(m_hwnd, kTimerTrayBlink, 300, nullptr);
        if (added) RebuildLayout();
        Redraw();
    }
}

void MenuBarWindow::ClearTrayAppAttention(const std::wstring& appName, const std::wstring& appId,
                                          const std::wstring& exeLower, DWORD pid) {
    if (m_flashingPinKeys.empty()) return;
    const auto keys = ResolveMatchingTrayPinKeys(m_bgApps, appName, appId, exeLower, pid);
    bool removed = false;
    for (const auto& k : keys) {
        m_flashingSinceMs.erase(k);
        if (m_flashingPinKeys.erase(k) > 0) removed = true;
    }
    if (removed && m_hwnd) {
        if (m_flashingPinKeys.empty()) {
            KillTimer(m_hwnd, kTimerTrayBlink);
            m_blinkPhaseOn = true;
        }
        if (m_enabled) {
            RebuildLayout();
            Redraw();
        }
    }
}

void MenuBarWindow::ClearTrayAppAttentionByPinKey(const std::wstring& pinKey) {
    m_flashingSinceMs.erase(pinKey);
    if (pinKey.empty() || m_flashingPinKeys.erase(pinKey) == 0) return;
    if (m_hwnd) {
        if (m_flashingPinKeys.empty()) {
            KillTimer(m_hwnd, kTimerTrayBlink);
            m_blinkPhaseOn = true;
        }
        if (m_enabled) {
            RebuildLayout();
            Redraw();
        }
    }
}

std::vector<std::pair<std::wstring, uint64_t>> MenuBarWindow::FlashingPinStates() const {
    std::vector<std::pair<std::wstring, uint64_t>> out;
    out.reserve(m_flashingPinKeys.size());
    const uint64_t fallbackNow = GetTickCount64();
    for (const auto& k : m_flashingPinKeys) {
        auto it = m_flashingSinceMs.find(k);
        out.emplace_back(k, it != m_flashingSinceMs.end() ? it->second : fallbackNow);
    }
    return out;
}

void MenuBarWindow::ApplyTheme(const Theme& theme) {
    m_theme = theme;
    if (!m_enabled || !m_hwnd) return;
    m_glass.ApplyTheme(theme, m_barOpacity);
    RefreshAdaptiveColor(true);
}

void MenuBarWindow::SetActiveAppName(const std::wstring& appName) {
    const std::wstring next = appName.empty() ? L"访达" : appName;
    const bool nameChanged = (next != m_activeAppName);
    m_activeAppName = next;
    if (m_enabled) {
        if (nameChanged) RebuildLayout();
        RefreshAdaptiveColor(nameChanged);
    }
}

void MenuBarWindow::RefreshStatus(bool forceNetRefresh) {
    if (!m_enabled || m_fullscreenHidden) return;
    RefreshAdaptiveColor(false);
    const std::wstring newClock = FormatMacClock(IsVertical());
    const NetworkStatusInfo newNet = SystemAudio::QueryNetworkStatus(forceNetRefresh);
    float newVol = m_volumeLevel;
    bool newMuted = m_volumeMuted;
    SystemAudio::GetVolume(newVol, newMuted);
    const BatteryInfo newBat = SystemAudio::QueryBattery();
    const size_t newUnread =
        m_callbacks.getUnreadNotificationCount ? m_callbacks.getUnreadNotificationCount() : 0;

    if (m_bgApps.empty()) {
        auto cached = TrayBridge::GetCachedBackgroundApps();
        if (!cached.empty()) {
            m_bgApps = std::move(cached);
        }
    }
    // 需求 7 优化：每 2 次 ≈ 6s 同步一次后台托盘图标，避免已退出软件残留滞后
    if (m_bgApps.empty() || (++m_bgRefreshCounter % 2 == 0)) {
        bool expected = false;
        if (m_asyncBgBusy->compare_exchange_strong(expected, true)) {
            HWND targetHwnd = m_hwnd;
            auto mtx = m_asyncBgMutex;
            auto outVec = m_asyncBgPending;
            auto busyFlag = m_asyncBgBusy;
            std::thread([targetHwnd, mtx, outVec, busyFlag]() {
                try {
                    struct ComInitGuard {
                        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                        ~ComInitGuard() {
                            if (SUCCEEDED(hr)) CoUninitialize();
                        }
                    } comGuard;
                    auto fresh = TrayBridge::EnumerateBackgroundApps(96);
                    {
                        std::lock_guard<std::mutex> lk(*mtx);
                        *outVec = std::move(fresh);
                    }
                } catch (...) {
                }
                busyFlag->store(false);
                if (targetHwnd && IsWindow(targetHwnd)) {
                    PostMessageW(targetHwnd, kBgAppsReadyMsg, 0, 0);
                }
            }).detach();
        }
    }

    const bool changed = (newClock != m_clockText) || (newNet.connected != m_netStatus.connected) ||
                         (newNet.hasWifiAdapter != m_netStatus.hasWifiAdapter) ||
                         (newNet.wifiConnected != m_netStatus.wifiConnected) ||
                         (newNet.ethernetConnected != m_netStatus.ethernetConnected) ||
                         (newNet.wifiSignal != m_netStatus.wifiSignal) ||
                         (std::fabs(newVol - m_volumeLevel) > 0.02f) || (newMuted != m_volumeMuted) ||
                         (newBat.hasBattery != m_battery.hasBattery) ||
                         (newBat.percent != m_battery.percent) || (newBat.charging != m_battery.charging) ||
                         (newBat.powerSaver != m_battery.powerSaver) ||
                         (newUnread != m_unreadNotifs);

    m_clockText = newClock;
    m_netStatus = newNet;
    m_volumeLevel = newVol;
    m_volumeMuted = newMuted;
    m_battery = newBat;
    m_unreadNotifs = newUnread;

    if (m_enabled && (changed || m_items.empty())) {
        RebuildLayout();
        Redraw();
    }
}

void MenuBarWindow::RegisterTopAppBar() {
    if (!m_hwnd || !m_monitor || m_inAppBarUpdate) return;
    HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (primary && IsHungAppWindow(primary)) return;

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(m_monitor, &mi)) return;

    m_inAppBarUpdate = true;
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = m_hwnd;
    abd.uCallbackMessage = kTopAppBarCallbackMsg;
    if (!m_appBarRegistered) {
        if (!SHAppBarMessage(ABM_NEW, &abd)) {
            m_inAppBarUpdate = false;
            return;
        }
        m_appBarRegistered = true;
    }

    const UINT edge = Edge();
    abd.uEdge = edge;
    abd.rc = mi.rcMonitor;
    if (edge == ABE_LEFT) {
        abd.rc.right = abd.rc.left + m_widthPx;
    } else if (edge == ABE_RIGHT) {
        abd.rc.left = abd.rc.right - m_widthPx;
    } else {
        abd.rc.bottom = abd.rc.top + m_heightPx;
    }

    // 关键自愈：不仅比对 m_lastAppBarRect，更要核查真实系统 mi.rcWork 是否已被 Explorer/隐藏任务栏/全屏退出刷回 0！
    bool workAreaLost = false;
    if (edge == ABE_TOP && mi.rcWork.top < mi.rcMonitor.top + m_heightPx - 1) {
        workAreaLost = true;
    } else if (edge == ABE_LEFT && mi.rcWork.left < mi.rcMonitor.left + m_widthPx - 1) {
        workAreaLost = true;
    } else if (edge == ABE_RIGHT && mi.rcWork.right > mi.rcMonitor.right - m_widthPx + 1) {
        workAreaLost = true;
    }

    if (!EqualRect(&abd.rc, &m_lastAppBarRect) || workAreaLost) {
        SHAppBarMessage(ABM_QUERYPOS, &abd);
        if (edge == ABE_LEFT) {
            abd.rc.right = abd.rc.left + m_widthPx;
        } else if (edge == ABE_RIGHT) {
            abd.rc.left = abd.rc.right - m_widthPx;
        } else {
            abd.rc.bottom = abd.rc.top + m_heightPx;
        }
        SHAppBarMessage(ABM_SETPOS, &abd);
        m_lastAppBarRect = abd.rc;

        // 二次核查：SPI_SETWORKAREA 在 Win32 中仅作用于主显示器！严禁对副屏调用（否则副屏 rcWork 永不匹配，
        // 会触发 650ms 自激循环广播 WM_SETTINGCHANGE + SetWindowPos 风暴，导致副屏浏览器指针冻结与闪烁！）
        MONITORINFO miAfter{sizeof(miAfter)};
        if (GetMonitorInfoW(m_monitor, &miAfter) && ((miAfter.dwFlags & MONITORINFOF_PRIMARY) != 0)) {
            RECT fixedWork = miAfter.rcWork;
            bool needForceWork = false;
            if (edge == ABE_TOP && fixedWork.top < miAfter.rcMonitor.top + m_heightPx) {
                fixedWork.top = miAfter.rcMonitor.top + m_heightPx;
                needForceWork = true;
            } else if (edge == ABE_LEFT && fixedWork.left < miAfter.rcMonitor.left + m_widthPx) {
                fixedWork.left = miAfter.rcMonitor.left + m_widthPx;
                needForceWork = true;
            } else if (edge == ABE_RIGHT && fixedWork.right > miAfter.rcMonitor.right - m_widthPx) {
                fixedWork.right = miAfter.rcMonitor.right - m_widthPx;
                needForceWork = true;
            }
            if (needForceWork) {
                SystemParametersInfoW(SPI_SETWORKAREA, 0, &fixedWork, 0);
                SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, SPI_SETWORKAREA, 0);
                m_manualWorkAreaApplied = true;
                m_manualWorkAreaEdge = edge;
            }
        }
        TaskbarController::RefitMaximizedWindowsToWorkArea(m_monitor);
    }
    m_inAppBarUpdate = false;
}

void MenuBarWindow::UnregisterTopAppBar() {
    if (!m_appBarRegistered || !m_hwnd) return;
    m_inAppBarUpdate = true;
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = m_hwnd;
    SHAppBarMessage(ABM_REMOVE, &abd);
    m_appBarRegistered = false;
    m_lastAppBarRect = {};

    const bool restoreManual = m_manualWorkAreaApplied;
    const UINT prevEdge = m_manualWorkAreaEdge;
    m_manualWorkAreaApplied = false;
    if (restoreManual && m_monitor) {
        MONITORINFO miAfter{sizeof(miAfter)};
        if (GetMonitorInfoW(m_monitor, &miAfter) && ((miAfter.dwFlags & MONITORINFOF_PRIMARY) != 0)) {
            RECT restored = miAfter.rcWork;
            bool needRestore = false;
            APPBARDATA tb{};
            tb.cbSize = sizeof(tb);
            const bool hasTaskbarPos = (SHAppBarMessage(ABM_GETTASKBARPOS, &tb) != 0);
            if (prevEdge == ABE_TOP && restored.top > miAfter.rcMonitor.top) {
                if (!hasTaskbarPos || tb.uEdge != ABE_TOP) {
                    restored.top = miAfter.rcMonitor.top;
                    needRestore = true;
                }
            } else if (prevEdge == ABE_LEFT && restored.left > miAfter.rcMonitor.left) {
                if (!hasTaskbarPos || tb.uEdge != ABE_LEFT) {
                    restored.left = miAfter.rcMonitor.left;
                    needRestore = true;
                }
            } else if (prevEdge == ABE_RIGHT && restored.right < miAfter.rcMonitor.right) {
                if (!hasTaskbarPos || tb.uEdge != ABE_RIGHT) {
                    restored.right = miAfter.rcMonitor.right;
                    needRestore = true;
                }
            }
            if (needRestore) {
                SystemParametersInfoW(SPI_SETWORKAREA, 0, &restored, 0);
                SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, SPI_SETWORKAREA, 0);
            }
        }
    }

    m_inAppBarUpdate = false;
    if (m_monitor) TaskbarController::RefitMaximizedWindowsToWorkArea(m_monitor);
}

void MenuBarWindow::RebuildLayout() {
    m_items.clear();
    const float sc = m_sizeScale;

    std::vector<int> pinnedIdx;
    std::vector<int> unpinnedIdx;
    for (size_t i = 0; i < m_bgApps.size(); ++i) {
        const bool isFlashing =
            !m_bgApps[i].pinKey.empty() && (m_flashingPinKeys.count(m_bgApps[i].pinKey) > 0);
        if (IsTrayAppPinned(m_bgApps[i].pinKey) || isFlashing) pinnedIdx.push_back(static_cast<int>(i));
        else unpinnedIdx.push_back(static_cast<int>(i));
    }

    if (IsVertical()) {
        // 竖向侧边栏布局（屏幕左侧 / 右侧自由停靠）：
        // 顶部放置账户头像、当前应用菜单、窗口菜单、前往菜单；底部向上依次排列时钟、控制中心、搜索、输入法、电池、音量、亮度、蓝牙、Wi-Fi 与后台托盘应用！
        const float itemW = std::max(24.0f, m_widthDip - 4.0f);
        const float itemX = (m_widthDip - itemW) * 0.5f;
        const float slotH = 28.0f * sc;
        const float gapY = 3.0f * sc;

        float y = 8.0f * sc;
        const std::wstring userLabel =
            m_userProfile.displayName.empty() ? L"Admin" : m_userProfile.displayName;
        m_items.push_back({BarItemId::Logo, -1, itemX, y, itemW, 30.0f * sc, userLabel});
        y += 30.0f * sc + gapY;

        m_items.push_back({BarItemId::ActiveApp, -1, itemX, y, itemW, slotH, L"访达"});
        y += slotH + gapY;

        m_items.push_back({BarItemId::WindowMenu, -1, itemX, y, itemW, slotH, L"窗口"});
        y += slotH + gapY;

        m_items.push_back({BarItemId::GoMenu, -1, itemX, y, itemW, slotH, L"前往"});
        y += slotH + 10.0f * sc;

        float by = m_heightDip - 8.0f * sc;
        auto pushBottom = [&](BarItemId id, int bgIdx, float hDip, const std::wstring& txt) -> bool {
            if (by - hDip < y + 8.0f * sc) return false;
            by -= hDip;
            m_items.push_back({id, bgIdx, itemX, by, itemW, hDip, txt});
            by -= gapY;
            return true;
        };

        if (!IsSystemItemHidden(L"clock")) {
            pushBottom(BarItemId::Clock, -1, 26.0f * sc, m_clockText);
        }
        if (!IsSystemItemHidden(L"control_center")) {
            pushBottom(BarItemId::ControlCenter, -1, slotH, L"");
        }
        if (!IsSystemItemHidden(L"search")) {
            pushBottom(BarItemId::Search, -1, slotH, L"");
        }
        if (!IsSystemItemHidden(L"ime")) {
            pushBottom(BarItemId::InputMethod, -1, slotH, m_imeGlyph);
        }
        if (m_battery.hasBattery && !IsSystemItemHidden(L"battery")) {
            pushBottom(BarItemId::Battery, -1, slotH, std::to_wstring(m_battery.percent));
        }
        if (!IsSystemItemHidden(L"volume")) {
            pushBottom(BarItemId::Volume, -1, slotH, L"");
        }
        if (!IsSystemItemHidden(L"display")) {
            pushBottom(BarItemId::Display, -1, slotH, L"");
        }
        if (!IsSystemItemHidden(L"bluetooth")) {
            pushBottom(BarItemId::Bluetooth, -1, slotH, L"");
        }
        if (!IsSystemItemHidden(L"wifi")) {
            pushBottom(BarItemId::Wifi, -1, slotH, L"");
        }
        if (!IsSystemItemHidden(L"net_speed")) {
            pushBottom(BarItemId::NetSpeed, -1, 24.0f * sc, L"实时网速");
        }
        if (!m_externalDrives.empty() && !IsSystemItemHidden(L"external_drive")) {
            pushBottom(BarItemId::ExternalDrive, -1, slotH, L"外接存储设备");
        }
        if (!IsSystemItemHidden(L"tray_quick")) {
            pushBottom(BarItemId::TrayQuick, -1, slotH, L"更多后台应用");
        }

        const float bgSlotH = 25.0f * sc;
        for (int idx : pinnedIdx) {
            if (!pushBottom(BarItemId::BgApp, idx, bgSlotH, m_bgApps[idx].name)) break;
        }
        m_hiddenBgCount = 0;
        if (!unpinnedIdx.empty()) {
            pushBottom(BarItemId::BgCollapse, -1, 22.0f * sc,
                       m_trayCollapsed ? L"展开后台图标" : L"收缩后台图标");
            if (m_trayCollapsed) {
                m_hiddenBgCount = unpinnedIdx.size();
            } else {
                for (int idx : unpinnedIdx) {
                    if (!pushBottom(BarItemId::BgApp, idx, bgSlotH, m_bgApps[idx].name)) {
                        ++m_hiddenBgCount;
                    }
                }
            }
        }
        return;
    }

    auto measureTextDip = [&](const std::wstring& txt, IDWriteTextFormat* fmt) -> float {
        if (!m_gfx || !fmt || txt.empty()) return 40.0f * sc;
        winrt::com_ptr<IDWriteTextLayout> layout;
        if (SUCCEEDED(m_gfx->DWriteFactory()->CreateTextLayout(
                txt.c_str(), static_cast<UINT32>(txt.size()), fmt, 360.0f * m_dpiScale * sc,
                m_heightDip * m_dpiScale, layout.put())) &&
            layout) {
            DWRITE_TEXT_METRICS tm{};
            layout->GetMetrics(&tm);
            return tm.width / m_dpiScale;
        }
        return static_cast<float>(txt.size()) * 11.0f * sc;
    };

    const float barH = m_heightDip;
    const float centerLimitLeft =
        (m_centerExclusionHalfDip > 1.0f) ? (m_widthDip * 0.5f - m_centerExclusionHalfDip - 8.0f)
                                          : (m_widthDip * 0.52f);
    float x = std::round(8.0f * sc);
    const std::wstring userLabel =
        m_userProfile.displayName.empty() ? L"Admin" : m_userProfile.displayName;
    const float userW = std::ceil(mathx::Clamp(measureTextDip(userLabel, m_boldFmt.get()) + 34.0f * sc,
                                               74.0f * sc, 168.0f * sc));
    m_items.push_back({BarItemId::Logo, -1, x, 0.0f, userW, barH, userLabel});
    x += userW + std::round(2.0f * sc);

    // 动态实测「窗口」「前往」宽度并整数像素对齐，绝不硬编码过窄矩形导致「前往」右侧被裁切！
    IDWriteTextFormat* menuFmt = m_menuItemFmt ? m_menuItemFmt.get() : m_regFmt.get();
    const float winMenuW = std::ceil(std::max(50.0f * sc, measureTextDip(L"窗口", menuFmt) + 20.0f * sc));
    const float goMenuW = std::ceil(std::max(50.0f * sc, measureTextDip(L"前往", menuFmt) + 20.0f * sc));
    const float reserveMenusW = winMenuW + goMenuW + std::round(8.0f * sc);

    const float maxAppW = std::max(54.0f * sc, std::min(176.0f * sc, centerLimitLeft - x - reserveMenusW));
    const float appW = std::ceil(mathx::Clamp(measureTextDip(m_activeAppName, m_boldFmt.get()) + 20.0f * sc,
                                              54.0f * sc, maxAppW));
    m_items.push_back({BarItemId::ActiveApp, -1, x, 0.0f, appW, barH, m_activeAppName});
    x += appW + std::round(2.0f * sc);

    if (x + winMenuW <= centerLimitLeft) {
        m_items.push_back({BarItemId::WindowMenu, -1, x, 0.0f, winMenuW, barH, L"窗口"});
        x += winMenuW + std::round(2.0f * sc);
    }
    if (x + goMenuW <= centerLimitLeft) {
        m_items.push_back({BarItemId::GoMenu, -1, x, 0.0f, goMenuW, barH, L"前往"});
        x += goMenuW + std::round(2.0f * sc);
    }

    float rx = m_widthDip - std::round(8.0f * sc);
    const float minRightX =
        (m_centerExclusionHalfDip > 1.0f)
            ? std::max(x + std::round(6.0f * sc), m_widthDip * 0.5f + m_centerExclusionHalfDip + 8.0f)
            : (x + std::round(6.0f * sc));
    auto pushRight = [&](BarItemId id, int bgIdx, float wDip, const std::wstring& txt, float padAfter = 2.0f) {
        if (rx - wDip < minRightX) return;
        rx -= wDip;
        m_items.push_back({id, bgIdx, rx, 0.0f, wDip, barH, txt});
        rx -= padAfter * sc;
    };

    if (!IsSystemItemHidden(L"clock")) {
        const float clockW = mathx::Clamp(measureTextDip(m_clockText, m_regFmt.get()) + 24.0f * sc,
                                          122.0f * sc, 210.0f * sc);
        pushRight(BarItemId::Clock, -1, clockW, m_clockText);
    }
    if (!IsSystemItemHidden(L"control_center")) {
        pushRight(BarItemId::ControlCenter, -1, 28.0f * sc, L"");
    }
    if (!IsSystemItemHidden(L"search")) {
        pushRight(BarItemId::Search, -1, 26.0f * sc, L"");
    }
    if (!IsSystemItemHidden(L"ime")) {
        pushRight(BarItemId::InputMethod, -1, 26.0f * sc, m_imeGlyph);
    }
    if (m_battery.hasBattery && !IsSystemItemHidden(L"battery")) {
        pushRight(BarItemId::Battery, -1, 38.0f * sc, L"");
    }
    if (!IsSystemItemHidden(L"volume")) {
        pushRight(BarItemId::Volume, -1, 26.0f * sc, L"");
    }
    if (!IsSystemItemHidden(L"display")) {
        pushRight(BarItemId::Display, -1, 25.0f * sc, L"");
    }
    if (!IsSystemItemHidden(L"bluetooth")) {
        pushRight(BarItemId::Bluetooth, -1, 25.0f * sc, L"");
    }
    if (!IsSystemItemHidden(L"wifi")) {
        pushRight(BarItemId::Wifi, -1, 26.0f * sc, L"");
    }
    if (!IsSystemItemHidden(L"net_speed")) {
        pushRight(BarItemId::NetSpeed, -1, 66.0f * sc, L"实时网速", 3.0f);
    }
    if (!m_externalDrives.empty() && !IsSystemItemHidden(L"external_drive")) {
        pushRight(BarItemId::ExternalDrive, -1, 26.0f * sc, L"外接存储设备", 2.0f);
    }
    if (!IsSystemItemHidden(L"tray_quick")) {
        pushRight(BarItemId::TrayQuick, -1, 28.0f * sc, L"更多后台应用", 3.0f);
    }

    const float leftStopX =
        (m_centerExclusionHalfDip > 1.0f)
            ? std::max(x + 12.0f * sc, m_widthDip * 0.5f + m_centerExclusionHalfDip + 6.0f)
            : (x + 14.0f * sc);
    const float bgItemW = 22.5f * sc;
    const float bgPadDip = 1.5f;
    // 当中间存在灵动岛避让区时，左侧「前往」与灵动岛左缘之间的宽敞空闲区 [leftZoneMinX, leftZoneMaxX] 可无缝承接右侧放不下的后台应用图标！
    const float leftZoneMinX = x + 12.0f * sc;
    float leftZoneRx = (m_centerExclusionHalfDip > 1.0f) ? (centerLimitLeft - 4.0f * sc) : leftZoneMinX;
    auto pushLeftOverflow = [&](int bgIdx) -> bool {
        if (leftZoneRx - bgItemW < leftZoneMinX) return false;
        leftZoneRx -= bgItemW;
        m_items.push_back({BarItemId::BgApp, bgIdx, leftZoneRx, 0.0f, bgItemW, barH, m_bgApps[bgIdx].name});
        leftZoneRx -= bgPadDip * sc;
        return true;
    };

    m_hiddenBgCount = 0;
    for (int idx : pinnedIdx) {
        if (rx - bgItemW - 1.0f >= leftStopX + 26.0f * sc) {
            pushRight(BarItemId::BgApp, idx, bgItemW, m_bgApps[idx].name, bgPadDip);
        } else if (!pushLeftOverflow(idx)) {
            ++m_hiddenBgCount;
        }
    }

    if (!unpinnedIdx.empty()) {
        // 先预估展开态在右侧+左侧双可用区能否全部放下；若仍有超出图标，为折叠/更多按钮预留 "+N" 徽章宽度
        float probeRx = rx - (22.0f * sc + 4.5f * sc);
        float probeLeftRx = leftZoneRx;
        size_t overflowCount = m_hiddenBgCount;
        if (!m_trayCollapsed) {
            for (size_t k = 0; k < unpinnedIdx.size(); ++k) {
                if (probeRx - bgItemW >= leftStopX) {
                    probeRx -= (bgItemW + bgPadDip * sc);
                } else if (probeLeftRx - bgItemW >= leftZoneMinX) {
                    probeLeftRx -= (bgItemW + bgPadDip * sc);
                } else {
                    ++overflowCount;
                }
            }
        }
        const bool showBadge = m_trayCollapsed || (overflowCount > 0);
        const float chevW = (showBadge ? 34.0f : 20.0f) * sc;
        if (rx - chevW - 2.0f * sc >= leftStopX) {
            rx -= (chevW + 1.5f * sc);
            m_items.push_back({BarItemId::BgCollapse, -1, rx, 0.0f, chevW, barH,
                               m_trayCollapsed ? L"展开后台图标" : (overflowCount > 0 ? L"查看全部后台应用（右键可收起）" : L"收缩后台图标")});
            rx -= 2.5f * sc;
        }

        if (m_trayCollapsed) {
            m_hiddenBgCount += unpinnedIdx.size();
        } else {
            for (int idx : unpinnedIdx) {
                if (rx - bgItemW >= leftStopX) {
                    pushRight(BarItemId::BgApp, idx, bgItemW, m_bgApps[idx].name, bgPadDip);
                } else if (!pushLeftOverflow(idx)) {
                    ++m_hiddenBgCount;
                }
            }
        }
    }
}

void MenuBarWindow::Redraw() {
    const float d = m_dpiScale;
    const float s = m_dpiScale * m_sizeScale;
    const float wPx = static_cast<float>(m_widthPx);
    const float hPx = static_cast<float>(m_heightPx);
    const float line = std::max(1.0f, std::round(1.0f * d));
    const bool vertical = IsVertical();

    m_glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        const bool darkFg = m_effectiveDark;

        winrt::com_ptr<ID2D1SolidColorBrush> textB, textShadowB, dimB, hoverB, sepB, accentB, greenB, redB,
            amberB, ringB, batNumDarkB, batNumLightB;
        ctx->CreateSolidColorBrush(
            darkFg ? D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.98f)
                   : D2D1::ColorF(0.08f, 0.09f, 0.12f, 0.96f),
            textB.put());
        ctx->CreateSolidColorBrush(
            darkFg ? D2D1::ColorF(0.0f, 0.0f, 0.0f, m_hideScrimAndSep ? 0.62f : 0.42f)
                   : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.42f),
            textShadowB.put());
        ctx->CreateSolidColorBrush(
            darkFg ? D2D1::ColorF(1, 1, 1, 0.54f) : D2D1::ColorF(0, 0, 0, 0.48f), dimB.put());
        ctx->CreateSolidColorBrush(
            darkFg ? D2D1::ColorF(1, 1, 1, 0.18f) : D2D1::ColorF(0, 0, 0, 0.09f), hoverB.put());

        const float sepAlpha = darkFg ? std::min(0.16f, m_barOpacity * 0.45f)
                                      : std::min(0.08f, m_barOpacity * 0.28f);
        ctx->CreateSolidColorBrush(
            darkFg ? D2D1::ColorF(1, 1, 1, sepAlpha) : D2D1::ColorF(0, 0, 0, sepAlpha), sepB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.95f), accentB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(48 / 255.0f, 209 / 255.0f, 88 / 255.0f, 0.96f), greenB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 69 / 255.0f, 58 / 255.0f, 0.96f), redB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 204 / 255.0f, 0.0f, 0.98f), amberB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.45f), ringB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.06f, 0.08f, 0.10f, 0.98f), batNumDarkB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f), batNumLightB.put());

        // 连续正比微渐晕：从 0% 起严格线性渐入，削减深色下多余黑渐晕避免把玻璃底托压黑
        if (!m_hideScrimAndSep && m_barOpacity > 0.003f) {
            const float topScrimA = mathx::Clamp(m_barOpacity * (darkFg ? 0.10f : 0.18f), 0.0f, darkFg ? 0.08f : 0.14f);
            const float btmScrimA = mathx::Clamp(m_barOpacity * 0.025f, 0.0f, 0.02f);
            const D2D1_GRADIENT_STOP scrimStops[2] = {
                {0.0f, darkFg ? D2D1::ColorF(0.04f, 0.05f, 0.08f, topScrimA)
                              : D2D1::ColorF(1.0f, 1.0f, 1.0f, topScrimA)},
                {1.0f, darkFg ? D2D1::ColorF(0.04f, 0.05f, 0.08f, btmScrimA)
                              : D2D1::ColorF(1.0f, 1.0f, 1.0f, btmScrimA)},
            };
            winrt::com_ptr<ID2D1GradientStopCollection> scCol;
            winrt::com_ptr<ID2D1LinearGradientBrush> scGrad;
            const D2D1_POINT_2F pStart = (m_position == L"right") ? D2D1::Point2F(wPx, 0) : D2D1::Point2F(0, 0);
            const D2D1_POINT_2F pEnd = vertical
                                           ? ((m_position == L"right") ? D2D1::Point2F(0, 0) : D2D1::Point2F(wPx, 0))
                                           : D2D1::Point2F(0, hPx);
            if (SUCCEEDED(ctx->CreateGradientStopCollection(scrimStops, 2, scCol.put())) &&
                SUCCEEDED(ctx->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(pStart, pEnd), scCol.get(), scGrad.put()))) {
                ctx->FillRectangle(D2D1::RectF(0.0f, 0.0f, wPx, hPx), scGrad.get());
            }
            if (sepAlpha > 0.004f) {
                if (m_position == L"left") {
                    ctx->DrawLine(D2D1::Point2F(wPx - line * 0.5f, 0.0f),
                                  D2D1::Point2F(wPx - line * 0.5f, hPx), sepB.get(), line);
                } else if (m_position == L"right") {
                    ctx->DrawLine(D2D1::Point2F(line * 0.5f, 0.0f),
                                  D2D1::Point2F(line * 0.5f, hPx), sepB.get(), line);
                } else {
                    ctx->DrawLine(D2D1::Point2F(0.0f, hPx - line * 0.5f),
                                  D2D1::Point2F(wPx, hPx - line * 0.5f), sepB.get(), line);
                }
            }
        }

        auto drawCrispText = [&](const std::wstring& txt, IDWriteTextFormat* fmt, D2D1_RECT_F rc,
                                 ID2D1Brush* fgBrush = nullptr) {
            if (!fmt || txt.empty()) return;
            const D2D1_RECT_F snapped{std::round(rc.left), std::round(rc.top), std::round(rc.right),
                                      std::round(rc.bottom)};
            const float shY = std::max(1.0f, std::round(0.9f * d));
            const D2D1_RECT_F shRc{snapped.left, snapped.top + shY, snapped.right, snapped.bottom + shY};
            ctx->DrawTextW(txt.c_str(), static_cast<UINT32>(txt.size()), fmt, shRc, textShadowB.get());
            ctx->DrawTextW(txt.c_str(), static_cast<UINT32>(txt.size()), fmt, snapped,
                           fgBrush ? fgBrush : textB.get());
        };

        const auto bmpProps = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

        for (size_t i = 0; i < m_items.size(); ++i) {
            const auto& it = m_items[i];
            const float x0 = std::round(it.xDip * d);
            const float x1 = std::round((it.xDip + it.wDip) * d);
            const float y0 = std::round(it.yDip * d);
            const float y1 = std::round((it.yDip + it.hDip) * d);
            const float cx = (x0 + x1) * 0.5f;
            const float cy = (y0 + y1) * 0.5f;

            if (static_cast<int>(i) == m_hoverIndex && it.id != BarItemId::BgCollapse) {
                LiquidGlass::DrawGlassPill(
                    ctx, D2D1::RectF(x0 + 1.0f * d, y0 + 2.5f * d, x1 - 1.0f * d, y1 - 2.5f * d), 6.5f * d, true,
                    false, D2D1::ColorF(0, 0, 0, 0), darkFg, d);
            }

            switch (it.id) {
                case BarItemId::Logo: {
                    const float avR = (vertical ? 9.5f : 8.5f) * s;
                    const float avCx = vertical ? cx : (x0 + 14.0f * s);
                    bool drewRealAvatar = false;
                    if (!m_userProfile.avatarBitmap.Empty()) {
                        if (!m_avatarGpuBmp) {
                            ctx->CreateBitmap(
                                D2D1::SizeU(static_cast<UINT32>(m_userProfile.avatarBitmap.width),
                                            static_cast<UINT32>(m_userProfile.avatarBitmap.height)),
                                m_userProfile.avatarBitmap.bgra.data(),
                                static_cast<UINT32>(m_userProfile.avatarBitmap.width) * 4, bmpProps,
                                m_avatarGpuBmp.put());
                        }
                        if (m_avatarGpuBmp) {
                            winrt::com_ptr<ID2D1BitmapBrush1> bb;
                            if (SUCCEEDED(ctx->CreateBitmapBrush(m_avatarGpuBmp.get(), bb.put())) && bb) {
                                const float dia = avR * 2.0f;
                                const float sx = dia / static_cast<float>(m_userProfile.avatarBitmap.width);
                                const float sy = dia / static_cast<float>(m_userProfile.avatarBitmap.height);
                                bb->SetTransform(D2D1::Matrix3x2F::Scale(sx, sy) *
                                                 D2D1::Matrix3x2F::Translation(avCx - avR, cy - avR));
                                bb->SetInterpolationMode1(D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(avCx, cy), avR, avR), bb.get());
                                ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(avCx, cy), avR, avR),
                                                 ringB.get(), 0.9f * d);
                                drewRealAvatar = true;
                            }
                        }
                    }
                    if (!drewRealAvatar) {
                        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(avCx, cy), avR, avR), accentB.get());
                    }
                    if (!vertical && m_boldFmt) {
                        drawCrispText(it.text, m_boldFmt.get(),
                                      D2D1::RectF(x0 + 25.0f * s, y0, x1 - 4.0f * s, y1));
                    }
                    break;
                }

                case BarItemId::ActiveApp:
                    if (vertical) {
                        if (m_smallBadgeFmt) {
                            drawCrispText(L"应用", m_smallBadgeFmt.get(), D2D1::RectF(x0, y0, x1, y1));
                        }
                    } else if (m_boldFmt) {
                        drawCrispText(it.text, m_boldFmt.get(),
                                      D2D1::RectF(x0 + 4.0f * s, y0, x1 - 4.0f * s, y1));
                    }
                    break;

                case BarItemId::WindowMenu:
                case BarItemId::GoMenu: {
                    IDWriteTextFormat* itemFmt =
                        vertical ? m_smallBadgeFmt.get() : (m_menuItemFmt ? m_menuItemFmt.get() : m_regFmt.get());
                    if (itemFmt) {
                        drawCrispText(it.text, itemFmt, D2D1::RectF(x0, y0, x1, y1));
                    }
                    break;
                }

                case BarItemId::BgApp: {
                    if (it.bgIndex >= 0 && static_cast<size_t>(it.bgIndex) < m_bgApps.size()) {
                        const auto& app = m_bgApps[it.bgIndex];
                        const bool isFlashing =
                            !app.pinKey.empty() && (m_flashingPinKeys.count(app.pinKey) > 0);
                        // 若菜单栏处于深色背景，且彩色图标本身是极暗单色轮廓（如开源小工具黑色矢量托盘图标），自动切换白底单色版防隐形！
                        auto isNearlyInvisibleDarkIcon = [](const IconBitmap& bmp) -> bool {
                            if (bmp.Empty()) return false;
                            double lumSum = 0.0;
                            size_t vis = 0;
                            for (size_t px = 0; px + 3 < bmp.bgra.size(); px += 4) {
                                const uint8_t a = bmp.bgra[px + 3];
                                if (a < 40) continue;
                                const double invA = 255.0 / static_cast<double>(a);
                                const double b = std::min(255.0, bmp.bgra[px] * invA);
                                const double g = std::min(255.0, bmp.bgra[px + 1] * invA);
                                const double r = std::min(255.0, bmp.bgra[px + 2] * invA);
                                lumSum += 0.2126 * r + 0.7152 * g + 0.0722 * b;
                                ++vis;
                            }
                            return vis > 8 && (lumSum / static_cast<double>(vis)) < 38.0;
                        };
                        const bool forceMonoWhite = darkFg && !app.colorIcon.Empty() && !app.monoWhiteIcon.Empty() &&
                                                    isNearlyInvisibleDarkIcon(app.colorIcon);
                        const wchar_t* icoVariant = L"|col";
                        const IconBitmap* icoPtr = nullptr;
                        if (forceMonoWhite) {
                            icoPtr = &app.monoWhiteIcon;
                            icoVariant = L"|mw";
                        } else if (!app.colorIcon.Empty()) {
                            icoPtr = &app.colorIcon;
                            icoVariant = L"|col";
                        } else if (darkFg) {
                            icoPtr = &app.monoWhiteIcon;
                            icoVariant = L"|mw";
                        } else {
                            icoPtr = &app.monoDarkIcon;
                            icoVariant = L"|md";
                        }
                        const auto& ico = *icoPtr;
                        if (!ico.Empty()) {
                            const std::wstring cacheKey =
                                app.pinKey + L"|" + app.exePath + L"|" + std::to_wstring(app.iconRevision) +
                                icoVariant;
                            auto& cachedBmp = m_bgIconGpuCache[cacheKey];
                            if (!cachedBmp) {
                                ctx->CreateBitmap(
                                    D2D1::SizeU(static_cast<UINT32>(ico.width),
                                                static_cast<UINT32>(ico.height)),
                                    ico.bgra.data(), static_cast<UINT32>(ico.width) * 4, bmpProps,
                                    cachedBmp.put());
                            }
                            if (cachedBmp) {
                                if (isFlashing && m_blinkPhaseOn) {
                                    winrt::com_ptr<ID2D1SolidColorBrush> flashPillB, flashRimB;
                                    ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.25f, 0.20f, 0.24f),
                                                               flashPillB.put());
                                    ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.34f, 0.26f, 0.62f),
                                                               flashRimB.put());
                                    const D2D1_ROUNDED_RECT flashRR = D2D1::RoundedRect(
                                        D2D1::RectF(x0 + 1.5f * d, y0 + 2.5f * d, x1 - 1.5f * d, y1 - 2.5f * d),
                                        6.0f * d, 6.0f * d);
                                    ctx->FillRoundedRectangle(flashRR, flashPillB.get());
                                    ctx->DrawRoundedRectangle(flashRR, flashRimB.get(), 1.0f * d);
                                }

                                const float sz = (isFlashing && m_blinkPhaseOn) ? (17.6f * s) : (16.5f * s);
                                const float alpha = isFlashing ? (m_blinkPhaseOn ? 1.0f : 0.12f) : 1.0f;
                                const D2D1_RECT_F dst =
                                    D2D1::RectF(cx - sz * 0.5f, cy - sz * 0.5f, cx + sz * 0.5f, cy + sz * 0.5f);
                                ctx->DrawBitmap(cachedBmp.get(), &dst, alpha,
                                                D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);

                                if (isFlashing && m_blinkPhaseOn) {
                                    const D2D1_POINT_2F dotPt = D2D1::Point2F(cx + 6.5f * s, cy - 5.8f * s);
                                    ctx->FillEllipse(D2D1::Ellipse(dotPt, 3.1f * s, 3.1f * s), redB.get());
                                    ctx->DrawEllipse(D2D1::Ellipse(dotPt, 3.1f * s, 3.1f * s),
                                                     batNumLightB.get(), 0.9f * d);
                                }
                            }
                        }
                    }
                    break;
                }

                case BarItemId::BgCollapse: {
                    const D2D1_RECT_F pillRc =
                        D2D1::RectF(x0 + 1.5f * d, y0 + 3.0f * d, x1 - 1.5f * d, y1 - 3.0f * d);
                    LiquidGlass::DrawGlassPill(ctx, pillRc, 6.0f * d, static_cast<int>(i) == m_hoverIndex,
                                               false, D2D1::ColorF(0, 0, 0, 0), darkFg, d);
                    const float chv = 3.2f * s;
                    if (vertical) {
                        const float dir = m_trayCollapsed ? -1.0f : 1.0f;
                        ctx->DrawLine(D2D1::Point2F(cx - chv, cy - dir * chv * 0.5f),
                                      D2D1::Point2F(cx, cy + dir * chv * 0.5f), textB.get(), 1.5f * d);
                        ctx->DrawLine(D2D1::Point2F(cx, cy + dir * chv * 0.5f),
                                      D2D1::Point2F(cx + chv, cy - dir * chv * 0.5f), textB.get(), 1.5f * d);
                    } else {
                        const bool showOverflowBadge = (m_hiddenBgCount > 0);
                        const float ax = showOverflowBadge ? (x0 + 8.0f * s) : cx;
                        const float dir = m_trayCollapsed ? -1.0f : 1.0f;
                        ctx->DrawLine(D2D1::Point2F(ax - dir * chv * 0.5f, cy - chv),
                                      D2D1::Point2F(ax + dir * chv * 0.5f, cy), textB.get(), 1.5f * d);
                        ctx->DrawLine(D2D1::Point2F(ax + dir * chv * 0.5f, cy),
                                      D2D1::Point2F(ax - dir * chv * 0.5f, cy + chv), textB.get(), 1.5f * d);
                        if (showOverflowBadge && m_smallBadgeFmt) {
                            const std::wstring cnt =
                                m_trayCollapsed ? std::to_wstring(m_hiddenBgCount)
                                                : (L"+" + std::to_wstring(m_hiddenBgCount));
                            ctx->DrawTextW(cnt.c_str(), static_cast<UINT32>(cnt.size()), m_smallBadgeFmt.get(),
                                           D2D1::RectF(x0 + 12.0f * s, y0 + 3.0f * d, x1 - 2.0f * d, y1 - 3.0f * d),
                                           textB.get());
                        }
                    }
                    break;
                }

                case BarItemId::Clock:
                    if (m_regFmt) {
                        drawCrispText(it.text, m_regFmt.get(),
                                      D2D1::RectF(x0 + 1.0f * d, y0,
                                                  x1 - (!vertical && m_unreadNotifs > 0 ? 10.0f * s : 1.0f * d), y1));
                    }
                    if (m_unreadNotifs > 0) {
                        const D2D1_POINT_2F dotPt =
                            vertical ? D2D1::Point2F(x1 - 4.5f * d, y0 + 5.0f * d)
                                     : D2D1::Point2F(x1 - 6.0f * s, cy);
                        ctx->FillEllipse(D2D1::Ellipse(dotPt, 3.0f * s, 3.0f * s), redB.get());
                    }
                    break;

                case BarItemId::TrayQuick: {
                    const float sq = 4.0f * s;
                    const float g = 1.6f * s;
                    const float bx = cx - sq - g * 0.5f;
                    const float by = cy - sq - g * 0.5f;
                    for (int r = 0; r < 2; ++r) {
                        for (int c = 0; c < 2; ++c) {
                            const float rx = bx + c * (sq + g);
                            const float ry = by + r * (sq + g);
                            ctx->FillRoundedRectangle(
                                D2D1::RoundedRect(D2D1::RectF(rx, ry, rx + sq, ry + sq), 1.2f * s, 1.2f * s),
                                textB.get());
                        }
                    }
                    break;
                }

                case BarItemId::ExternalDrive: {
                    MacIcons::DrawExternalDrive(ctx, cx, cy, 14.5f * s, textB.get(),
                                                darkFg ? batNumDarkB.get() : batNumLightB.get());
                    if (m_externalDrives.size() > 1 && m_smallBadgeFmt) {
                        const std::wstring cntStr = std::to_wstring(m_externalDrives.size());
                        const D2D1_RECT_F badgeRc =
                            D2D1::RectF(cx + 3.5f * s, cy - 9.2f * s, cx + 12.0f * s, cy - 1.2f * s);
                        ctx->FillRoundedRectangle(D2D1::RoundedRect(badgeRc, 3.6f * s, 3.6f * s), greenB.get());
                        ctx->DrawTextW(cntStr.c_str(), static_cast<UINT32>(cntStr.size()), m_smallBadgeFmt.get(),
                                       badgeRc, batNumLightB.get());
                    }
                    break;
                }

                case BarItemId::NetSpeed: {
                    // v4.0.0：强制苹果排版栈 + 等宽数字 tnum + 上下行统一高对比前景色（告别上传行发灰割裂）
                    IDWriteTextFormat* spdFmt = m_netSpeedFmt ? m_netSpeedFmt.get() : m_smallBadgeFmt.get();
                    if (spdFmt) {
                        const float padX = vertical ? 1.0f * d : 3.5f * s;
                        const std::wstring upStr = L"↑ " + m_netSpeedUpText;
                        const std::wstring dnStr = L"↓ " + m_netSpeedDownText;
                        const float midY = (y0 + y1) * 0.5f;
                        const D2D1_RECT_F upRc =
                            D2D1::RectF(x0 + padX, y0 + 1.5f * s, x1 - padX, midY + 0.5f * s);
                        const D2D1_RECT_F dnRc =
                            D2D1::RectF(x0 + padX, midY - 0.5f * s, x1 - padX, y1 - 1.5f * s);
                        auto drawTabularLine = [&](const std::wstring& txt, const D2D1_RECT_F& rc) {
                            winrt::com_ptr<IDWriteTextLayout> lay;
                            if (m_gfx && m_gfx->DWriteFactory() &&
                                SUCCEEDED(m_gfx->DWriteFactory()->CreateTextLayout(
                                    txt.c_str(), static_cast<UINT32>(txt.size()), spdFmt,
                                    std::max(1.0f, rc.right - rc.left), std::max(1.0f, rc.bottom - rc.top),
                                    lay.put())) &&
                                lay) {
                                winrt::com_ptr<IDWriteTypography> typo;
                                if (SUCCEEDED(m_gfx->DWriteFactory()->CreateTypography(typo.put())) && typo) {
                                    DWRITE_FONT_FEATURE feat{DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, 1};
                                    typo->AddFontFeature(feat);
                                    DWRITE_TEXT_RANGE range{0, static_cast<UINT32>(txt.size())};
                                    lay->SetTypography(typo.get(), range);
                                }
                                ctx->DrawTextLayout(D2D1::Point2F(rc.left, rc.top), lay.get(), textB.get(),
                                                    D2D1_DRAW_TEXT_OPTIONS_CLIP);
                            } else {
                                drawCrispText(txt, spdFmt, rc, textB.get());
                            }
                        };
                        drawTabularLine(upStr, upRc);
                        drawTabularLine(dnStr, dnRc);
                    }
                    break;
                }

                case BarItemId::Wifi: {
                    if (!m_netStatus.hasWifiAdapter ||
                        (!m_netStatus.wifiConnected && m_netStatus.ethernetConnected)) {
                        // 无 Wi-Fi 硬件模块或当前仅通过有线以太网联网：显示 macOS 风格联网地球标志而非 Wi-Fi 扇形图标
                        MacIcons::DrawEthernetNetwork(ctx, cx, cy, 15.0f * s, textB.get(), dimB.get(),
                                                      !m_netStatus.connected);
                    } else {
                        const int bars = m_netStatus.wifiConnected
                                             ? (m_netStatus.wifiSignal >= 70 ? 3 : (m_netStatus.wifiSignal >= 35 ? 2 : 1))
                                             : (m_netStatus.connected ? 3 : 0);
                        MacIcons::DrawWifi(ctx, cx, cy, 15.0f * s, textB.get(), dimB.get(), bars,
                                           !m_netStatus.connected);
                    }
                    break;
                }

                case BarItemId::Bluetooth:
                    MacIcons::DrawBluetooth(ctx, cx, cy, 14.5f * s, textB.get(), false);
                    break;

                case BarItemId::Display:
                    MacIcons::DrawSun(ctx, cx, cy, 14.5f * s, textB.get());
                    break;

                case BarItemId::Volume:
                    MacIcons::DrawSpeaker(ctx, cx, cy, 15.0f * s, textB.get(), dimB.get(), m_volumeLevel,
                                          m_volumeMuted);
                    break;

                case BarItemId::Battery: {
                    // 保持电量数字内嵌于电池图标内的经典布局，并通过左右双裁剪区高对比着色根治白底白字吞数字问题；
                    // 开启省电模式时电池填充色同步切换为 macOS 标志性琥珀黄（黄底深字高对比）！
                    const float bw = (vertical ? 23.0f : 27.0f) * s;
                    const float bh = 13.5f * s;
                    const float bx = cx - bw * 0.5f - 1.0f * s;
                    const float by = cy - bh * 0.5f;
                    ctx->DrawRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(bx, by, bx + bw, by + bh), 3.4f * s, 3.4f * s),
                        dimB.get(), 1.15f * d);
                    ctx->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(bx + bw + 1.0f * s, cy - 2.6f * s, bx + bw + 2.8f * s,
                                                      cy + 2.6f * s),
                                          1.0f * s, 1.0f * s),
                        dimB.get());

                    const float fillMaxW = bw - 3.0f * s;
                    const float fillW = std::max(2.0f * s, fillMaxW * (m_battery.percent / 100.0f));
                    ID2D1SolidColorBrush* barColor =
                        m_battery.powerSaver
                            ? amberB.get()
                            : (m_battery.charging ? greenB.get()
                                                  : (m_battery.percent <= 20 ? redB.get() : textB.get()));
                    ctx->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(bx + 1.5f * s, by + 1.5f * s, bx + 1.5f * s + fillW,
                                                      by + bh - 1.5f * s),
                                          2.2f * s, 2.2f * s),
                        barColor);

                    if (m_batInsideFmt) {
                        const std::wstring shortPct = std::to_wstring(m_battery.percent);
                        const D2D1_RECT_F txtRc = D2D1::RectF(bx, by - 0.5f * s, bx + bw, by + bh);
                        const float splitX = bx + 1.5f * s + fillW;
                        // 左侧已填充电量区用反色（省电黄底用深字，充电绿/低电红底用白字，浅底用深字），右侧未填充区用正常前景色！
                        ID2D1SolidColorBrush* onFillB =
                            m_battery.powerSaver
                                ? batNumDarkB.get()
                                : ((m_battery.charging || m_battery.percent <= 20)
                                       ? batNumLightB.get()
                                       : (darkFg ? batNumDarkB.get() : batNumLightB.get()));
                        ctx->PushAxisAlignedClip(D2D1::RectF(bx, by, splitX, by + bh), D2D1_ANTIALIAS_MODE_ALIASED);
                        ctx->DrawTextW(shortPct.c_str(), static_cast<UINT32>(shortPct.size()),
                                       m_batInsideFmt.get(), txtRc, onFillB);
                        ctx->PopAxisAlignedClip();
                        ctx->PushAxisAlignedClip(D2D1::RectF(splitX, by, bx + bw, by + bh), D2D1_ANTIALIAS_MODE_ALIASED);
                        ctx->DrawTextW(shortPct.c_str(), static_cast<UINT32>(shortPct.size()),
                                       m_batInsideFmt.get(), txtRc, textB.get());
                        ctx->PopAxisAlignedClip();
                    }
                    break;
                }

                case BarItemId::Search:
                    MacIcons::DrawSearch(ctx, cx, cy, 14.5f * s, textB.get());
                    break;

                case BarItemId::InputMethod: {
                    const float kw = 17.6f * s;
                    const float kh = 14.4f * s;
                    const float kx = cx - kw * 0.5f;
                    const float ky = cy - kh * 0.5f;
                    const D2D1_ROUNDED_RECT keyRR =
                        D2D1::RoundedRect(D2D1::RectF(kx, ky, kx + kw, ky + kh), 3.6f * s, 3.6f * s);
                    const std::wstring& glyph = it.text.empty() ? m_imeGlyph : it.text;
                    IDWriteTextFormat* fmt = m_imeKeycapFmt ? m_imeKeycapFmt.get() : m_smallBadgeFmt.get();

                    if (m_imeNativeMode) {
                        ctx->FillRoundedRectangle(keyRR, textB.get());
                        if (fmt) {
                            ID2D1SolidColorBrush* knockB = darkFg ? batNumDarkB.get() : batNumLightB.get();
                            ctx->DrawTextW(glyph.c_str(), static_cast<UINT32>(glyph.size()), fmt,
                                           D2D1::RectF(kx, ky - 0.6f * s, kx + kw, ky + kh), knockB);
                        }
                    } else {
                        ctx->DrawRoundedRectangle(keyRR, textB.get(), 1.25f * d);
                        if (fmt) {
                            const float textOffsetY = m_imeCapsLock ? -1.4f * s : -0.5f * s;
                            ctx->DrawTextW(glyph.c_str(), static_cast<UINT32>(glyph.size()), fmt,
                                           D2D1::RectF(kx, ky + textOffsetY, kx + kw, ky + kh + textOffsetY),
                                           textB.get());
                        }
                        if (m_imeCapsLock) {
                            ctx->DrawLine(D2D1::Point2F(cx - 3.6f * s, ky + kh - 2.3f * s),
                                          D2D1::Point2F(cx + 3.6f * s, ky + kh - 2.3f * s), textB.get(),
                                          1.2f * d);
                        }
                    }
                    break;
                }

                case BarItemId::ControlCenter:
                    MacIcons::DrawControlCenter(ctx, cx, cy, 16.5f * s, textB.get(), dimB.get());
                    break;

                default:
                    break;
            }
        }
    });
}

int MenuBarWindow::HitTest(float dipX, float dipY) const {
    for (size_t i = 0; i < m_items.size(); ++i) {
        const auto& it = m_items[i];
        if (dipX >= it.xDip && dipX <= it.xDip + it.wDip &&
            dipY >= it.yDip && dipY <= it.yDip + it.hDip) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void MenuBarWindow::ShowLogoMenu(int screenX, int screenY) {
    if (!m_contextMenu) return;
    const bool tbHidden = m_callbacks.isNativeTaskbarHidden && m_callbacks.isNativeTaskbarHidden();
    const bool deskIcons = SystemControl::AreDesktopIconsVisible();
    const std::wstring ver = kMacDockVersionW;
    const std::wstring acctTitle = L"关于 MacDock v" + ver + L" (" + m_userProfile.displayName + L")";
    std::vector<ContextMenuItem> menu = {
        {1, acctTitle, true, false, false, false},
        {2, L"偏好设置…", true, false, false, false},
        {21, L"超清壁纸中心与动态轮换…", true, false, false, false},
        {22, L"iPhone 屏幕镜像 (AirPlay / USB)…", true, false, false, false},
        {26, L"提交 Bug 反馈与建议…", true, false, false, false},
        {23, L"检查官网更新与开发者日志 (v" + ver + L")…", true, false, false, false},
        {24, L"赞助打赏支持作者…", true, false, false, false},
        ContextMenuItem::Separator(),
        {25, L"关闭 Finder 菜单栏（可在 Dock 右键恢复）", true, false, false, false},
        {9, deskIcons ? L"隐藏桌面图标（纯净壁纸模式）" : L"恢复显示桌面图标", true, !deskIcons, false, false},
        {5, tbHidden ? L"恢复显示 Windows 任务栏" : L"隐藏 Windows 任务栏（防底部唤起）", true, tbHidden, false,
         false},
        {3, L"Windows 系统设置", true, false, false, false},
        {4, L"活动监视器 (任务管理器)", true, false, false, false},
        ContextMenuItem::Separator(),
        {6, L"锁定屏幕", true, false, false, false},
        {7, L"睡眠", true, false, false, false},
        {10, L"注销当前账户", true, false, false, false},
        {11, L"重新启动…", true, false, true, false},
        {12, L"关机…", true, false, true, false},
        ContextMenuItem::Separator(),
        {8, L"退出 MacDock", true, false, true, false},
    };
    m_contextMenu->Show(screenX, screenY, menu, m_theme, m_dpiScale, [this](int id) {
        switch (id) {
            case 1: {
                const std::wstring cap = std::wstring(L"关于 MacDock v") + kMacDockVersionW;
                const std::wstring body =
                    std::wstring(L"MacDock v") + kMacDockVersionW +
                    L" 最终正式版 — 原生 C++20 / DirectComposition macOS 液态玻璃桌面套件\n"
                    L"开发者与署名：爱运动的Cc\n\n"
                    L"v" + kMacDockVersionW + L" 最终正式版旗舰升级：\n"
                    L"• 全新物理液态玻璃图标与 Apple 旗舰风图形安装/覆盖升级程序（自动保留用户设置）\n"
                    L"• 顶栏流量统一苹果字体/字色并新增各软件实时流量排行弹窗；Dock 新增可开关时钟与农历日历\n"
                    L"• 新增「航空仪表盘」桌面小组件（同步玻璃透明度）、专注计时提示音与启动台隐藏应用名称模式\n"
                    L"• 全面修复 TUN 模式 Wi-Fi、蓝牙真连接同步、QQ/拼多多唤起、台前调度联动与微信长周期通知";
                MessageBoxW(nullptr, body.c_str(), cap.c_str(),
                            MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND | MB_TOPMOST);
                break;
            }
            case 2:
                if (m_callbacks.onOpenPreferences) m_callbacks.onOpenPreferences();
                break;
            case 21:
                if (m_callbacks.onOpenPreferencesTab) m_callbacks.onOpenPreferencesTab(3);
                else if (m_callbacks.onOpenPreferences) m_callbacks.onOpenPreferences();
                break;
            case 22:
                if (m_callbacks.onOpenIPhoneMirror) m_callbacks.onOpenIPhoneMirror();
                break;
            case 26:
                if (m_callbacks.onOpenPreferencesTab) m_callbacks.onOpenPreferencesTab(9);
                else if (m_callbacks.onOpenPreferences) m_callbacks.onOpenPreferences();
                break;
            case 23:
                if (m_callbacks.onOpenPreferencesTab) m_callbacks.onOpenPreferencesTab(7);
                else if (m_callbacks.onOpenPreferences) m_callbacks.onOpenPreferences();
                break;
            case 24:
                if (m_callbacks.onOpenPreferencesTab) m_callbacks.onOpenPreferencesTab(8);
                else if (m_callbacks.onOpenPreferences) m_callbacks.onOpenPreferences();
                break;
            case 25:
                if (m_callbacks.onHideMenuBar) m_callbacks.onHideMenuBar();
                break;
            case 3:
                Launcher::Launch(L"ms-settings:");
                break;
            case 4:
                Launcher::Launch(L"%WINDIR%\\System32\\Taskmgr.exe");
                break;
            case 5:
                if (m_callbacks.onToggleNativeTaskbar) m_callbacks.onToggleNativeTaskbar();
                break;
            case 6: {
                std::wstring err;
                if (!SystemAudio::LockScreen(&err)) {
                    const std::wstring msg = L"无法锁定屏幕：\n" + err;
                    MessageBoxW(nullptr, msg.c_str(), L"MacDock 电源控制失败",
                                MB_OK | MB_ICONERROR | MB_SETFOREGROUND | MB_TOPMOST);
                }
                break;
            }
            case 7: {
                std::wstring err;
                if (!SystemAudio::SleepSystem(&err)) {
                    const std::wstring msg = L"无法使电脑进入睡眠：\n" + err;
                    MessageBoxW(nullptr, msg.c_str(), L"MacDock 电源控制失败",
                                MB_OK | MB_ICONERROR | MB_SETFOREGROUND | MB_TOPMOST);
                }
                break;
            }
            case 8:
                if (m_callbacks.onQuit) m_callbacks.onQuit();
                break;
            case 9:
                if (m_callbacks.onToggleDesktopIcons) m_callbacks.onToggleDesktopIcons();
                else SystemControl::ToggleDesktopIcons();
                break;
            case 10:
                if (MessageBoxW(nullptr, L"确定要注销当前 Windows 登录账户吗？", L"注销确认",
                                MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2 | MB_SETFOREGROUND | MB_TOPMOST) ==
                    IDYES) {
                    std::wstring err;
                    if (!SystemAudio::SignOutUser(&err)) {
                        const std::wstring msg = L"注销失败：\n" + err;
                        MessageBoxW(nullptr, msg.c_str(), L"MacDock 电源控制失败",
                                    MB_OK | MB_ICONERROR | MB_SETFOREGROUND | MB_TOPMOST);
                    }
                }
                break;
            case 11:
                if (MessageBoxW(nullptr, L"确定要立即重新启动电脑吗？未保存的工作可能会丢失。", L"重新启动",
                                MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND | MB_TOPMOST) ==
                    IDYES) {
                    std::wstring err;
                    if (!SystemAudio::RestartSystem(&err)) {
                        const std::wstring msg = L"重启失败（请检查权限或组策略）：\n" + err;
                        MessageBoxW(nullptr, msg.c_str(), L"MacDock 电源控制失败",
                                    MB_OK | MB_ICONERROR | MB_SETFOREGROUND | MB_TOPMOST);
                    }
                }
                break;
            case 12:
                if (MessageBoxW(nullptr, L"确定要立即关闭电脑吗？未保存的工作可能会丢失。", L"关机确认",
                                MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND | MB_TOPMOST) ==
                    IDYES) {
                    std::wstring err;
                    if (!SystemAudio::ShutdownSystem(&err)) {
                        const std::wstring msg = L"关机失败（请检查权限或组策略）：\n" + err;
                        MessageBoxW(nullptr, msg.c_str(), L"MacDock 电源控制失败",
                                    MB_OK | MB_ICONERROR | MB_SETFOREGROUND | MB_TOPMOST);
                    }
                }
                break;
        }
    }, ContextMenuSource::MenuBar);
}

void MenuBarWindow::ShowAppMenu(int screenX, int screenY) {
    if (!m_contextMenu) return;
    HWND fg = m_callbacks.getForegroundWindow ? m_callbacks.getForegroundWindow() : nullptr;
    const bool hasFg = (fg && IsWindow(fg) && !IsIconic(fg));
    const bool isMax = hasFg && (IsZoomed(fg) != FALSE);
    HWND restorable = m_callbacks.getRestorableWindow ? m_callbacks.getRestorableWindow() : nullptr;
    const bool hasRestorable = (restorable && IsWindow(restorable) && IsIconic(restorable));
    std::vector<ContextMenuItem> menu = {
        {5, L"恢复已最小化窗口", hasRestorable, false, false, false},
        {1, L"最小化当前窗口", hasFg, false, false, false},
        {4, isMax ? L"向下还原当前窗口" : L"最大化当前窗口", hasFg, false, false, false},
        {2, L"关闭当前窗口", hasFg, false, true, false},
        ContextMenuItem::Separator(),
        {3, L"MacDock 偏好设置…", true, false, false, false},
    };
    m_contextMenu->Show(screenX, screenY, menu, m_theme, m_dpiScale, [this, fg, restorable, isMax](int id) {
        if (id == 5 && restorable && IsWindow(restorable)) {
            if (m_callbacks.onRestoreWindow) m_callbacks.onRestoreWindow(restorable);
            else Launcher::ActivateWindow(restorable);
        } else if (id == 1 && fg && IsWindow(fg)) {
            Launcher::MinimizeWindow(fg);
        } else if (id == 4 && fg && IsWindow(fg)) {
            ShowWindowAsync(fg, isMax ? SW_RESTORE : SW_MAXIMIZE);
            Launcher::ActivateWindow(fg);
        } else if (id == 2 && fg && IsWindow(fg)) {
            Launcher::CloseWindowGracefully(fg);
        } else if (id == 3 && m_callbacks.onOpenPreferences) {
            m_callbacks.onOpenPreferences();
        }
    }, ContextMenuSource::MenuBar);
}

void MenuBarWindow::ShowWindowMenu(int screenX, int screenY) {
    if (!m_contextMenu) return;
    HWND fg = m_callbacks.getForegroundWindow ? m_callbacks.getForegroundWindow() : nullptr;
    const bool hasFg = (fg && IsWindow(fg) && !IsIconic(fg));
    HWND restorable = m_callbacks.getRestorableWindow ? m_callbacks.getRestorableWindow() : nullptr;
    const bool hasRestorable = (restorable && IsWindow(restorable) && IsIconic(restorable));
    const bool stageOn = m_callbacks.isStageManagerEnabled && m_callbacks.isStageManagerEnabled();
    const bool boxesOn = m_callbacks.isDesktopBoxesEnabled && m_callbacks.isDesktopBoxesEnabled();
    std::vector<ContextMenuItem> menu = {
        {9, L"恢复已最小化窗口", hasRestorable, false, false, false},
        {1, L"窗口居中", hasFg, false, false, false},
        {2, L"贴靠左半屏", hasFg, false, false, false},
        {3, L"贴靠右半屏", hasFg, false, false, false},
        {4, L"最大化", hasFg, false, false, false},
        {5, L"最小化", hasFg, false, false, false},
        {10, L"关闭当前窗口", hasFg, false, true, false},
        ContextMenuItem::Separator(),
        {8, L"桌面文件夹收纳框", true, boxesOn, false, false},
        {6, L"台前调度 (Stage Manager)", true, stageOn, false, false},
        {7, L"调度中心 (Mission Control)", true, false, false, false},
    };
    m_contextMenu->Show(screenX, screenY, menu, m_theme, m_dpiScale, [this, fg, restorable](int id) {
        if (id == 9 && restorable && IsWindow(restorable)) {
            if (m_callbacks.onRestoreWindow) m_callbacks.onRestoreWindow(restorable);
            else Launcher::ActivateWindow(restorable);
        }
        else if (id == 1 && fg && IsWindow(fg)) Launcher::TileWindow(fg, 0);
        else if (id == 2 && fg && IsWindow(fg)) Launcher::TileWindow(fg, 1);
        else if (id == 3 && fg && IsWindow(fg)) Launcher::TileWindow(fg, 2);
        else if (id == 4 && fg && IsWindow(fg)) Launcher::TileWindow(fg, 3);
        else if (id == 5 && fg && IsWindow(fg)) Launcher::MinimizeWindow(fg);
        else if (id == 10 && fg && IsWindow(fg)) Launcher::CloseWindowGracefully(fg);
        else if (id == 6 && m_callbacks.onToggleStageManager) m_callbacks.onToggleStageManager();
        else if (id == 7 && m_callbacks.onToggleMissionControl) m_callbacks.onToggleMissionControl();
        else if (id == 8 && m_callbacks.onToggleDesktopBoxes) m_callbacks.onToggleDesktopBoxes();
    }, ContextMenuSource::MenuBar);
}

void MenuBarWindow::ShowGoMenu(int screenX, int screenY) {
    if (!m_contextMenu) return;
    std::vector<ContextMenuItem> menu = {
        {1, L"启动台 (Launchpad)", true, false, false, false},
        {11, L"Spotlight 聚焦搜索 (Alt+Q)", true, false, false, false},
        ContextMenuItem::Separator(),
        {2, L"桌面", true, false, false, false},
        {3, L"文档", true, false, false, false},
        {4, L"下载", true, false, false, false},
        {5, L"访达 (此电脑)", true, false, false, false},
        {6, L"废纸篓 (回收站)", true, false, false, false},
    };
    const auto drivesSnap = m_externalDrives;
    if (!drivesSnap.empty()) {
        menu.push_back(ContextMenuItem::Separator());
        for (size_t i = 0; i < drivesSnap.size() && i < 8; ++i) {
            const auto& drv = drivesSnap[i];
            std::wstring label = L"💾 " + drv.volumeLabel + L" (" + std::wstring(1, drv.driveLetter) + L":) · 剩余 " +
                                 SystemAudio::FormatStorageSizeCompact(drv.freeBytes);
            menu.push_back({100 + static_cast<int>(i), label, true, false, false, false});
            menu.push_back({200 + static_cast<int>(i),
                            L"⏏ 安全弹出 " + drv.volumeLabel + L" (" + std::wstring(1, drv.driveLetter) + L":)",
                            true, false, true, false});
        }
    }
    m_contextMenu->Show(screenX, screenY, menu, m_theme, m_dpiScale, [this, drivesSnap](int id) {
        if (id >= 100 && id < 100 + static_cast<int>(drivesSnap.size())) {
            Launcher::Launch(drivesSnap[id - 100].rootPath);
            return;
        }
        if (id >= 200 && id < 200 + static_cast<int>(drivesSnap.size())) {
            const auto& drv = drivesSnap[id - 200];
            EjectExternalDriveAsync(drv.driveLetter, drv.volumeLabel);
            return;
        }
        switch (id) {
            case 1:
                if (m_callbacks.onToggleLaunchpad) m_callbacks.onToggleLaunchpad();
                break;
            case 11:
                if (m_callbacks.onToggleSpotlight) m_callbacks.onToggleSpotlight();
                break;
            case 2:
                Launcher::Launch(Str::KnownFolder(FOLDERID_Desktop));
                break;
            case 3:
                Launcher::Launch(Str::KnownFolder(FOLDERID_Documents));
                break;
            case 4:
                Launcher::Launch(Str::KnownFolder(FOLDERID_Downloads));
                break;
            case 5:
                Launcher::Launch(L"shell:MyComputerFolder");
                break;
            case 6:
                Launcher::Launch(L"shell:RecycleBinFolder");
                break;
        }
    }, ContextMenuSource::MenuBar);
}

void MenuBarWindow::RefreshExternalDrivesAsync() {
    bool expected = false;
    if (!m_asyncDriveBusy->compare_exchange_strong(expected, true)) return;
    HWND targetHwnd = m_hwnd;
    auto mtx = m_asyncDriveMutex;
    auto outVec = m_asyncDrivePending;
    auto busyFlag = m_asyncDriveBusy;
    std::thread([targetHwnd, mtx, outVec, busyFlag]() {
        try {
            auto drives = SystemAudio::EnumerateExternalDrives();
            {
                std::lock_guard<std::mutex> lk(*mtx);
                *outVec = std::move(drives);
            }
        } catch (...) {
        }
        busyFlag->store(false);
        if (targetHwnd && IsWindow(targetHwnd)) {
            PostMessageW(targetHwnd, kExternalDrivesReadyMsg, 0, 0);
        }
    }).detach();
}

void MenuBarWindow::EjectExternalDriveAsync(wchar_t driveLetter, const std::wstring& label) {
    HWND targetHwnd = m_hwnd;
    auto mtx = m_asyncDriveMutex;
    auto outVec = m_asyncDrivePending;
    std::thread([targetHwnd, mtx, outVec, driveLetter, label]() {
        std::wstring err;
        const bool ok = SystemAudio::EjectExternalDrive(driveLetter, &err);
        auto fresh = SystemAudio::EnumerateExternalDrives();
        {
            std::lock_guard<std::mutex> lk(*mtx);
            *outVec = std::move(fresh);
        }
        if (targetHwnd && IsWindow(targetHwnd)) {
            PostMessageW(targetHwnd, kExternalDrivesReadyMsg, 0, 0);
        }
        if (!ok) {
            const std::wstring msg = L"无法安全弹出 " + label + L" (" + std::wstring(1, driveLetter) + L":)\n" +
                                     (err.empty() ? L"请确认没有文件正在使用该设备。" : err);
            MessageBoxW(nullptr, msg.c_str(), L"MacDock · 安全弹出存储设备",
                        MB_OK | MB_ICONWARNING | MB_TOPMOST);
        }
    }).detach();
}

void MenuBarWindow::ShowExternalDriveMenu(int screenX, int screenY, bool includeManage) {
    if (!m_contextMenu) return;
    const auto drivesSnap = m_externalDrives;
    std::vector<ContextMenuItem> menu;
    if (drivesSnap.empty()) {
        menu.push_back({1, L"当前未检测到已接入的外接存储设备", false, false, false, false});
    } else {
        for (size_t i = 0; i < drivesSnap.size() && i < 10; ++i) {
            const auto& d = drivesSnap[i];
            const std::wstring cap =
                SystemAudio::FormatStorageSizeCompact(d.freeBytes) + L" 可用 / " +
                SystemAudio::FormatStorageSizeCompact(d.totalBytes);
            menu.push_back({100 + static_cast<int>(i),
                            L"📂 打开 " + d.volumeLabel + L" (" + std::wstring(1, d.driveLetter) + L":) · " + cap,
                            true, false, false, false});
            menu.push_back({200 + static_cast<int>(i),
                            L"⏏ 安全弹出 " + d.volumeLabel + L" (" + std::wstring(1, d.driveLetter) + L":)",
                            true, false, true, false});
            if (i + 1 < drivesSnap.size()) {
                menu.push_back(ContextMenuItem::Separator());
            }
        }
        if (drivesSnap.size() > 1) {
            menu.push_back(ContextMenuItem::Separator());
            menu.push_back({300, L"⏏ 安全弹出全部外接存储设备", true, false, true, false});
        }
    }
    menu.push_back(ContextMenuItem::Separator());
    menu.push_back({301, L"刷新外接存储设备列表", true, false, false, false});
    if (includeManage) {
        menu.push_back({302, L"在 Finder 栏中隐藏「外接存储图标」", true, false, false, false});
    }

    m_contextMenu->Show(screenX, screenY, menu, m_theme, m_dpiScale, [this, drivesSnap](int id) {
        if (id >= 100 && id < 100 + static_cast<int>(drivesSnap.size())) {
            Launcher::Launch(drivesSnap[id - 100].rootPath);
        } else if (id >= 200 && id < 200 + static_cast<int>(drivesSnap.size())) {
            const auto& d = drivesSnap[id - 200];
            EjectExternalDriveAsync(d.driveLetter, d.volumeLabel);
        } else if (id == 300) {
            for (const auto& d : drivesSnap) {
                EjectExternalDriveAsync(d.driveLetter, d.volumeLabel);
            }
        } else if (id == 301) {
            RefreshExternalDrivesAsync();
        } else if (id == 302) {
            if (m_callbacks.onToggleSystemItem) m_callbacks.onToggleSystemItem(L"external_drive");
        }
    }, ContextMenuSource::MenuBar);
}

void MenuBarWindow::PollNetworkSpeedFast() {
    if (!m_enabled || m_fullscreenHidden || IsSystemItemHidden(L"net_speed")) return;
    const auto sp = SystemAudio::SampleNetworkSpeed();
    if (!sp.valid) return;
    const std::wstring nextUp = SystemAudio::FormatNetworkSpeedCompact(sp.uploadBytesPerSec);
    const std::wstring nextDn = SystemAudio::FormatNetworkSpeedCompact(sp.downloadBytesPerSec);
    if (nextUp != m_netSpeedUpText || nextDn != m_netSpeedDownText) {
        m_netSpeedUpText = nextUp;
        m_netSpeedDownText = nextDn;
        Redraw();
    }
}

void MenuBarWindow::PollInputMethodFast() {
    if (!m_enabled || m_fullscreenHidden || IsSystemItemHidden(L"ime")) return;
    const auto snap = ime_helper::QueryLiveImeStatus(m_lastImeUserHwnd, m_imeNativeMode);
    const bool visualChanged = (snap.glyph != m_imeGlyph) || (snap.isNativeMode != m_imeNativeMode) ||
                               (snap.capsLock != m_imeCapsLock);
    m_imeGlyph = snap.glyph;
    m_imeNativeMode = snap.isNativeMode;
    m_imeCapsLock = snap.capsLock;
    m_imeHkl = snap.hkl;
    m_imeDescription = snap.description;

    if (visualChanged) {
        for (auto& it : m_items) {
            if (it.id == BarItemId::InputMethod) {
                it.text = m_imeGlyph;
            }
        }
        Redraw();
    }
}

void MenuBarWindow::ShowInputMethodMenu(int screenX, int screenY) {
    if (!m_contextMenu) return;
    PollInputMethodFast();
    const auto layouts = ime_helper::EnumerateInstalledInputLayouts();

    std::vector<ContextMenuItem> menu;
    menu.push_back({100, L"当前输入源：" + m_imeDescription, false, false, false, false});
    menu.push_back({1, m_imeNativeMode ? L"切换为英文输入模式 [A] (Shift)" : L"切换为中文输入模式 [中] (Shift)",
                    true, false, false, false});

    if (!layouts.empty()) {
        menu.push_back(ContextMenuItem::Separator());
        for (size_t i = 0; i < layouts.size() && i < 8; ++i) {
            const bool active = (layouts[i].hkl == m_imeHkl);
            menu.push_back({200 + static_cast<int>(i), L"键盘布局：" + layouts[i].displayName, true, active, false,
                            false});
        }
    }

    menu.push_back(ContextMenuItem::Separator());
    menu.push_back({2, L"打开 Windows 语言与输入法设置…", true, false, false, false});
    menu.push_back({3, L"在 Finder 栏中隐藏「输入法图标」", true, false, false, false});

    m_contextMenu->Show(screenX, screenY, menu, m_theme, m_dpiScale, [this, layouts](int id) {
        if (id == 1) {
            ime_helper::ToggleLiveImeMode(m_lastImeUserHwnd, m_imeNativeMode);
            PollInputMethodFast();
        } else if (id == 2) {
            Launcher::Launch(L"ms-settings:typing");
        } else if (id == 3) {
            if (m_callbacks.onToggleSystemItem) m_callbacks.onToggleSystemItem(L"ime");
        } else if (id >= 200 && static_cast<size_t>(id - 200) < layouts.size()) {
            ime_helper::ActivateInputLayoutOnWindow(m_lastImeUserHwnd, layouts[id - 200].hkl);
            PollInputMethodFast();
        }
    }, ContextMenuSource::MenuBar);
}

void MenuBarWindow::ShowSystemItemManageMenu(int screenX, int screenY, const wchar_t* focusKey,
                                             const wchar_t* focusTitle) {
    if (!m_contextMenu) return;
    struct SysIconDef {
        int id;
        const wchar_t* key;
        const wchar_t* label;
    };
    static constexpr SysIconDef kDefs[] = {
        {10, L"wifi", L"Wi-Fi 网络状态"},
        {11, L"bluetooth", L"蓝牙开关"},
        {12, L"display", L"显示器亮度"},
        {13, L"volume", L"音量与静音"},
        {14, L"battery", L"电池与续航百分比"},
        {15, L"ime", L"输入法中/英状态图标 ([中] / [A])"},
        {16, L"search", L"Spotlight 聚焦搜索"},
        {17, L"tray_quick", L"更多后台应用托盘按钮"},
        {18, L"control_center", L"控制中心开关"},
        {19, L"clock", L"日期、星期与时间（点击打开通知中心）"},
        {20, L"net_speed", L"实时上传/下载网速"},
        {21, L"external_drive", L"外接存储 / U 盘安全弹出"},
    };
    std::vector<ContextMenuItem> menu;
    if (focusKey && focusKey[0] && focusTitle && focusTitle[0]) {
        menu.push_back({1, std::wstring(L"在 Finder 栏中隐藏「") + focusTitle + L"」", true, false, false, false});
        menu.push_back(ContextMenuItem::Separator());
    }
    for (const auto& d : kDefs) {
        const bool visible = !IsSystemItemHidden(d.key);
        menu.push_back({d.id, std::wstring(L"显示「") + d.label + L"」", true, visible, false, false});
    }
    menu.push_back(ContextMenuItem::Separator());
    menu.push_back({99, L"恢复显示全部默认 Finder 系统图标", true, false, false, false});
    std::vector<AudioOutputDevice> audioDevs;
    if (focusKey && _wcsicmp(focusKey, L"volume") == 0) {
        audioDevs = SystemAudio::EnumerateOutputDevices();
        std::vector<ContextMenuItem> volPrefix;
        volPrefix.push_back({2, m_volumeMuted ? L"取消系统静音" : L"快速静音系统音频", true, m_volumeMuted, false,
                             false});
        if (!audioDevs.empty()) {
            volPrefix.push_back(ContextMenuItem::Separator());
            for (size_t i = 0; i < audioDevs.size() && i < 12; ++i) {
                const wchar_t* prefix = (audioDevs[i].deviceKind == 1)
                                            ? L"🎧 "
                                            : (audioDevs[i].deviceKind == 2 ? L"🖥 " : L"🔊 ");
                volPrefix.push_back({100 + static_cast<int>(i), std::wstring(prefix) + audioDevs[i].name, true,
                                     audioDevs[i].isDefault, false, false});
            }
            volPrefix.push_back(ContextMenuItem::Separator());
        }
        menu.insert(menu.begin(), volPrefix.begin(), volPrefix.end());
    } else if (focusKey && _wcsicmp(focusKey, L"tray_quick") == 0) {
        menu.insert(menu.begin(), {3, L"切换隐藏 / 恢复 Windows 原生任务栏", true, false, false, false});
    }

    const std::wstring focusKeyStr = focusKey ? focusKey : L"";
    m_contextMenu->Show(screenX, screenY, menu, m_theme, m_dpiScale, [this, focusKeyStr, audioDevs](int id) {
        if (id >= 100 && id < 100 + static_cast<int>(audioDevs.size())) {
            SystemAudio::SetDefaultOutputDevice(audioDevs[id - 100].id);
            RefreshStatus();
        } else if (id == 1 && !focusKeyStr.empty()) {
            if (m_callbacks.onToggleSystemItem) m_callbacks.onToggleSystemItem(focusKeyStr);
        } else if (id == 2) {
            SystemAudio::SetMute(!m_volumeMuted);
            RefreshStatus();
        } else if (id == 3) {
            if (m_callbacks.onToggleNativeTaskbar) m_callbacks.onToggleNativeTaskbar();
        } else if (id >= 10 && id <= 21) {
            if (m_callbacks.onToggleSystemItem) m_callbacks.onToggleSystemItem(kDefs[id - 10].key);
        } else if (id == 99) {
            if (m_callbacks.onResetSystemItems) m_callbacks.onResetSystemItems();
        }
    }, ContextMenuSource::MenuBar);
}

void MenuBarWindow::HandleItemClick(const BarHitItem& item, bool rightClick) {
    int anchorX = 0;
    int anchorY = 0;
    const int padPx = static_cast<int>(std::lround(4.0f * m_dpiScale));
    if (m_position == L"left") {
        anchorX = m_barLeftPx + m_widthPx + padPx;
        anchorY = m_barTopPx + static_cast<int>(std::lround((item.yDip + item.hDip * 0.5f) * m_dpiScale));
    } else if (m_position == L"right") {
        anchorX = m_barLeftPx - padPx;
        anchorY = m_barTopPx + static_cast<int>(std::lround((item.yDip + item.hDip * 0.5f) * m_dpiScale));
    } else {
        anchorX = m_barLeftPx + static_cast<int>(std::lround((item.xDip + item.wDip * 0.5f) * m_dpiScale));
        anchorY = m_barTopPx + m_heightPx + padPx;
    }

    switch (item.id) {
        case BarItemId::Logo:
            TrayBridge::DismissActiveNativeTrayPopup();
            ShowLogoMenu(anchorX, anchorY);
            break;
        case BarItemId::ActiveApp:
            TrayBridge::DismissActiveNativeTrayPopup();
            ShowAppMenu(anchorX, anchorY);
            break;
        case BarItemId::WindowMenu:
            TrayBridge::DismissActiveNativeTrayPopup();
            ShowWindowMenu(anchorX, anchorY);
            break;
        case BarItemId::GoMenu:
            TrayBridge::DismissActiveNativeTrayPopup();
            ShowGoMenu(anchorX, anchorY);
            break;
        case BarItemId::BgApp:
            if (item.bgIndex >= 0 && static_cast<size_t>(item.bgIndex) < m_bgApps.size()) {
                const auto bgCopy = m_bgApps[item.bgIndex];
                TrayBridge::RecordUserTrayInteraction();
                ClearTrayAppAttentionByPinKey(bgCopy.pinKey);
                if (rightClick) {
                    auto triggerImmediateBgRefresh = [this]() {
                        HWND targetHwnd = m_hwnd;
                        auto mtx = m_asyncBgMutex;
                        auto outVec = m_asyncBgPending;
                        std::thread([targetHwnd, mtx, outVec]() {
                            for (int delayMs : {360, 1200}) {
                                Sleep(delayMs);
                                try {
                                    struct ComInitGuard {
                                        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                                        ~ComInitGuard() {
                                            if (SUCCEEDED(hr)) CoUninitialize();
                                        }
                                    } comGuard;
                                    auto fresh = TrayBridge::EnumerateBackgroundApps(96, true);
                                    {
                                        std::lock_guard<std::mutex> lk(*mtx);
                                        *outVec = std::move(fresh);
                                    }
                                    if (targetHwnd && IsWindow(targetHwnd)) {
                                        PostMessageW(targetHwnd, kBgAppsReadyMsg, 0, 0);
                                    }
                                } catch (...) {
                                }
                            }
                        }).detach();
                    };

                    if (m_contextMenu && m_contextMenu->IsVisible()) {
                        m_contextMenu->Hide();
                    }
                    // UX-01：优先走安全校验后的 100% 原生 Windows 托盘右键菜单；
                    // 若未知协议软件被安全护栏放行失败（如网易云），立刻弹出 MacDock 风格安全兜底菜单（零误杀、100% 响应）！
                    if (!TrayBridge::TriggerNativeTrayContextMenuAt(bgCopy, anchorX, anchorY) && m_contextMenu) {
                        const bool pinnedNow = IsTrayAppPinned(bgCopy.pinKey);
                        std::vector<ContextMenuItem> fbItems;
                        fbItems.push_back({1, L"打开 " + (bgCopy.name.empty() ? L"应用窗口" : bgCopy.name), true,
                                           false, false, false});
                        if (!bgCopy.exePath.empty()) {
                            fbItems.push_back({2, L"打开程序所在文件夹", true, false, false, false});
                        }
                        if (!bgCopy.pinKey.empty()) {
                            fbItems.push_back({3, pinnedNow ? L"取消固定到顶部菜单栏" : L"固定到顶部菜单栏", true,
                                               pinnedNow, false, false});
                        }
                        fbItems.push_back(ContextMenuItem::Separator());
                        fbItems.push_back({4, L"退出 " + (bgCopy.name.empty() ? L"此应用" : bgCopy.name), true,
                                           false, true, false});
                        m_contextMenu->Show(
                            anchorX, anchorY, fbItems, m_theme, m_dpiScale,
                            [this, bgCopy, triggerImmediateBgRefresh](int cmdId) {
                                if (cmdId == 1) {
                                    if (!m_callbacks.onTryRestoreBackgroundApp ||
                                        !m_callbacks.onTryRestoreBackgroundApp(bgCopy)) {
                                        TrayBridge::ActivateOrLaunchBackgroundApp(bgCopy);
                                    }
                                } else if (cmdId == 2 && !bgCopy.exePath.empty()) {
                                    Launcher::OpenFileLocation(bgCopy.exePath);
                                } else if (cmdId == 3 && !bgCopy.pinKey.empty()) {
                                    if (m_callbacks.onTogglePinTrayApp) m_callbacks.onTogglePinTrayApp(bgCopy.pinKey);
                                } else if (cmdId == 4) {
                                    TrayBridge::QuitBackgroundApp(bgCopy, [triggerImmediateBgRefresh]() {
                                        triggerImmediateBgRefresh();
                                    });
                                }
                            },
                            ContextMenuSource::MenuBar);
                    }
                    triggerImmediateBgRefresh();
                    break;
                } else {
                    TrayBridge::DismissActiveNativeTrayPopup();
                    // 若该应用当前正最小化在程序坞中，直接走程序坞神奇沙漏恢复（先抑原生过渡再播单次沙漏，杜绝弹出两次动画窗口！）
                    if (!m_callbacks.onTryRestoreBackgroundApp || !m_callbacks.onTryRestoreBackgroundApp(bgCopy)) {
                        TrayBridge::ActivateOrLaunchBackgroundApp(bgCopy);
                    }
                }
            }
            break;
        case BarItemId::BgCollapse:
            if (!rightClick && !m_trayCollapsed && m_hiddenBgCount > 0 && m_callbacks.onOpenTrayDrawer) {
                m_callbacks.onOpenTrayDrawer(anchorX, anchorY);
                break;
            }
            m_trayCollapsed = !m_trayCollapsed;
            if (m_callbacks.onSetTrayCollapsed) m_callbacks.onSetTrayCollapsed(m_trayCollapsed);
            RebuildLayout();
            Redraw();
            break;
        case BarItemId::TrayQuick:
            if (rightClick) {
                ShowSystemItemManageMenu(anchorX, anchorY, L"tray_quick", L"更多后台应用按钮");
            } else if (m_callbacks.onOpenTrayDrawer) {
                m_callbacks.onOpenTrayDrawer(anchorX, anchorY);
            }
            break;
        case BarItemId::ExternalDrive:
            ShowExternalDriveMenu(anchorX, anchorY, rightClick);
            break;
        case BarItemId::NetSpeed:
            if (rightClick) {
                ShowSystemItemManageMenu(anchorX, anchorY, L"net_speed", L"实时网速");
            } else if (m_callbacks.onOpenControlPanel) {
                m_callbacks.onOpenControlPanel(ControlPanelMode::NetSpeed, anchorX);
            }
            break;
        case BarItemId::Wifi:
            if (rightClick) {
                ShowSystemItemManageMenu(anchorX, anchorY, L"wifi", L"Wi-Fi");
            } else if (m_callbacks.onOpenControlPanel) {
                m_callbacks.onOpenControlPanel(ControlPanelMode::Wifi, anchorX);
            }
            break;
        case BarItemId::Bluetooth:
            if (rightClick) {
                ShowSystemItemManageMenu(anchorX, anchorY, L"bluetooth", L"蓝牙");
            } else if (m_callbacks.onOpenControlPanel) {
                m_callbacks.onOpenControlPanel(ControlPanelMode::Bluetooth, anchorX);
            }
            break;
        case BarItemId::Display:
            if (rightClick) {
                ShowSystemItemManageMenu(anchorX, anchorY, L"display", L"显示器亮度");
            } else if (m_callbacks.onOpenControlPanel) {
                m_callbacks.onOpenControlPanel(ControlPanelMode::Display, anchorX);
            }
            break;
        case BarItemId::Volume:
            if (rightClick) {
                ShowSystemItemManageMenu(anchorX, anchorY, L"volume", L"音量与静音");
            } else if (m_callbacks.onOpenControlPanel) {
                m_callbacks.onOpenControlPanel(ControlPanelMode::Sound, anchorX);
            }
            break;
        case BarItemId::Battery:
            if (rightClick) {
                ShowSystemItemManageMenu(anchorX, anchorY, L"battery", L"电池电量");
            } else if (m_callbacks.onOpenControlPanel) {
                m_callbacks.onOpenControlPanel(ControlPanelMode::Battery, anchorX);
            }
            break;
        case BarItemId::Search:
            if (rightClick) {
                ShowSystemItemManageMenu(anchorX, anchorY, L"search", L"Spotlight 搜索");
            } else if (m_callbacks.onToggleSpotlight) {
                m_callbacks.onToggleSpotlight();
            } else if (m_callbacks.onToggleLaunchpad) {
                m_callbacks.onToggleLaunchpad();
            }
            break;
        case BarItemId::InputMethod:
            TrayBridge::DismissActiveNativeTrayPopup();
            if (rightClick) {
                ShowInputMethodMenu(anchorX, anchorY);
            } else {
                ime_helper::ToggleLiveImeMode(m_lastImeUserHwnd, m_imeNativeMode);
                HWND selfHwnd = m_hwnd;
                std::thread([selfHwnd]() {
                    Sleep(45);
                    if (selfHwnd && IsWindow(selfHwnd)) {
                        PostMessageW(selfHwnd, WM_TIMER, kTimerIme, 0);
                    }
                }).detach();
            }
            break;
        case BarItemId::ControlCenter:
            if (rightClick) {
                ShowSystemItemManageMenu(anchorX, anchorY, L"control_center", L"控制中心");
            } else if (m_callbacks.onOpenControlPanel) {
                m_callbacks.onOpenControlPanel(ControlPanelMode::Main, anchorX);
            }
            break;
        case BarItemId::Clock:
            if (rightClick) {
                ShowSystemItemManageMenu(anchorX, anchorY, L"clock", L"日期与时间");
            } else if (m_callbacks.onToggleNotificationCenter) {
                m_callbacks.onToggleNotificationCenter();
            }
            break;
        default:
            break;
    }
}

LRESULT CALLBACK MenuBarWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MenuBarWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<MenuBarWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<MenuBarWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT MenuBarWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_TIMER:
            if (wParam == kTimerClock) {
                if (!perf_state::ShouldSkipBackgroundTick()) {
                    RefreshStatus();
                }
            } else if (wParam == kTimerIme) {
                if (!perf_state::ShouldSkipBackgroundTick()) {
                    PollInputMethodFast();
                }
            } else if (wParam == kTimerNetSpeed) {
                if (!perf_state::ShouldSkipBackgroundTick()) {
                    PollNetworkSpeedFast();
                }
            } else if (wParam == kTimerAutoHide) {
                TickAutoHide();
            } else if (wParam == kTimerTrayBlink) {
                if (m_flashingPinKeys.empty()) {
                    KillTimer(hwnd, kTimerTrayBlink);
                    m_blinkPhaseOn = true;
                } else {
                    m_blinkPhaseOn = !m_blinkPhaseOn;
                    if (m_enabled && !m_fullscreenHidden) Redraw();
                }
            }
            return 0;

        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);

            if (m_pressedBgItemIdx >= 0 && (wParam & MK_LBUTTON) != 0) {
                POINT curPt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ClientToScreen(hwnd, &curPt);
                const float detachDistDip = IsVertical()
                    ? (std::fabs(static_cast<float>(curPt.x - m_pressStartPt.x)) / m_dpiScale)
                    : (static_cast<float>(curPt.y - m_pressStartPt.y) / m_dpiScale);
                const ULONGLONG holdMs = GetTickCount64() - m_pressStartMs;
                // UX-22：要求按住 >= 220ms 且明显拖出 > 44 DIP 才执行“拖出取消固定”，
                // 彻底杜绝点击顶栏图标后手顺势往下移 24px 就静默取消固定或误把整排未固定图标全折叠！
                if (holdMs >= 220ULL && detachDistDip > 44.0f && !m_bgDragDetached) {
                    const std::wstring pinKey = m_pressedBgPinKey;
                    if (!pinKey.empty() && IsTrayAppPinned(pinKey)) {
                        m_bgDragDetached = true;
                        if (GetCapture() == hwnd) ReleaseCapture();
                        m_pressedBgItemIdx = -1;
                        m_pressedBgPinKey.clear();
                        if (m_callbacks.onTogglePinTrayApp) m_callbacks.onTogglePinTrayApp(pinKey);
                        return 0;
                    }
                }
            }

            const float dipX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            const float dipY = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;
            const int hit = HitTest(dipX, dipY);
            if (hit != m_hoverIndex) {
                m_hoverIndex = hit;
                Redraw();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (m_hoverIndex != -1) {
                m_hoverIndex = -1;
                Redraw();
            }
            return 0;

        case WM_CAPTURECHANGED:
            m_bgDragDetached = false;
            m_pressedBgItemIdx = -1;
            m_pressedBgPinKey.clear();
            return 0;

        case WM_LBUTTONDOWN: {
            const float dipX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            const float dipY = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;
            const int hit = HitTest(dipX, dipY);
            m_bgDragDetached = false;
            m_pressedBgItemIdx = -1;
            m_pressedBgPinKey.clear();
            if (hit >= 0 && static_cast<size_t>(hit) < m_items.size() &&
                m_items[hit].id == BarItemId::BgApp && m_items[hit].bgIndex >= 0 &&
                static_cast<size_t>(m_items[hit].bgIndex) < m_bgApps.size()) {
                m_pressedBgItemIdx = hit;
                m_pressedBgPinKey = m_bgApps[m_items[hit].bgIndex].pinKey;
                m_pressStartPt = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ClientToScreen(hwnd, &m_pressStartPt);
                m_pressStartMs = GetTickCount64();
                SetCapture(hwnd);
            }
            return 0;
        }

        case WM_LBUTTONUP:
        case WM_RBUTTONUP: {
            if (GetCapture() == hwnd) ReleaseCapture();
            const bool wasDetached = m_bgDragDetached;
            m_bgDragDetached = false;
            m_pressedBgItemIdx = -1;
            m_pressedBgPinKey.clear();
            if (wasDetached && msg == WM_LBUTTONUP) return 0;

            const float dipX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            const float dipY = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;
            const int hit = HitTest(dipX, dipY);
            if (hit >= 0 && static_cast<size_t>(hit) < m_items.size()) {
                const BarHitItem itemCopy = m_items[hit];
                HandleItemClick(itemCopy, msg == WM_RBUTTONUP);
            } else if (msg == WM_RBUTTONUP && m_contextMenu) {
                const int padPx = static_cast<int>(std::lround(4.0f * m_dpiScale));
                const int ax = (m_position == L"left")
                                   ? (m_barLeftPx + m_widthPx + padPx)
                                   : ((m_position == L"right") ? (m_barLeftPx - padPx)
                                                               : (m_barLeftPx + GET_X_LPARAM(lParam)));
                const int ay = IsVertical()
                                   ? (m_barTopPx + GET_Y_LPARAM(lParam))
                                   : (m_barTopPx + m_heightPx + padPx);
                const bool hideOnMax = m_callbacks.isHideOnMaximized && m_callbacks.isHideOnMaximized();
                const bool dockHideOnMax =
                    m_callbacks.isDockHideOnMaximized && m_callbacks.isDockHideOnMaximized();
                std::vector<ContextMenuItem> barMenu = {
                    {10, L"外观：智能跟随全屏/最大化页面顶色（桌面全透）", true, m_barStyle == L"adaptive", false,
                     false},
                    {11, L"外观：始终完全透明（无底条）", true, m_barStyle == L"transparent", false, false},
                    {12, L"外观：经典可调毛玻璃底条（1% 级丝滑调节）", true, m_barStyle == L"glass", false, false},
                    ContextMenuItem::Separator(),
                    {30, L"停靠位置：固定在屏幕顶部", true, m_position == L"top", false, false},
                    {31, L"停靠位置：固定在屏幕左侧", true, m_position == L"left", false, false},
                    {32, L"停靠位置：固定在屏幕右侧", true, m_position == L"right", false, false},
                    ContextMenuItem::Separator(),
                    {40, L"栏体大小：紧凑 (85%)", true, std::fabs(m_sizeScale - 0.85f) < 0.04f, false, false},
                    {41, L"栏体大小：标准 (100%)", true, std::fabs(m_sizeScale - 1.00f) < 0.04f, false, false},
                    {42, L"栏体大小：舒适 (115%)", true, std::fabs(m_sizeScale - 1.15f) < 0.04f, false, false},
                    {43, L"栏体大小：大号 (130%)", true, std::fabs(m_sizeScale - 1.30f) < 0.04f, false, false},
                    ContextMenuItem::Separator(),
                    {5, L"菜单栏自动隐藏（触边滑出）", true, m_autoHide, false, false},
                    {8, L"窗口最大化时仅隐藏 Dock（保留顶部菜单栏）", true, dockHideOnMax, false, false},
                    {7, L"窗口最大化时同时隐藏菜单栏与 Dock", true, hideOnMax, false, false},
                    {2, m_trayCollapsed ? L"展开后台应用托盘图标" : L"折叠后台应用托盘图标", true, false,
                     false, false},
                    {6, L"自定义隐藏 / 恢复系统状态图标…", true, false, false, false},
                    {1, L"关闭 Finder 菜单栏（可在 Dock 右键恢复）", true, false, false, false},
                    ContextMenuItem::Separator(),
                    {3, L"菜单栏详细外观、大小与透明度设置…", true, false, false, false},
                    {4, L"MacDock 偏好设置…", true, false, false, false},
                };
                m_contextMenu->Show(ax, ay, barMenu, m_theme, m_dpiScale,
                                    [this, ax, ay, hideOnMax, dockHideOnMax](int id) {
                    if (id == 10 || id == 11 || id == 12) {
                        const std::wstring st =
                            (id == 11) ? L"transparent" : (id == 12 ? L"glass" : L"adaptive");
                        SetBarStyle(st);
                        if (m_callbacks.onSetBarStyle) m_callbacks.onSetBarStyle(st);
                    } else if (id == 30 || id == 31 || id == 32) {
                        const std::wstring pos = (id == 31) ? L"left" : (id == 32 ? L"right" : L"top");
                        SetPosition(pos);
                        if (m_callbacks.onSetPosition) m_callbacks.onSetPosition(pos);
                    } else if (id >= 40 && id <= 43) {
                        static constexpr float kScales[] = {0.85f, 1.00f, 1.15f, 1.30f};
                        const float sc = kScales[id - 40];
                        SetScale(sc);
                        if (m_callbacks.onSetScale) m_callbacks.onSetScale(sc);
                    } else if (id == 5) {
                        if (m_callbacks.onSetAutoHide) m_callbacks.onSetAutoHide(!m_autoHide);
                    } else if (id == 8) {
                        if (m_callbacks.onSetDockHideOnMaximized) {
                            m_callbacks.onSetDockHideOnMaximized(!dockHideOnMax);
                        }
                    } else if (id == 7) {
                        if (m_callbacks.onSetHideOnMaximized) m_callbacks.onSetHideOnMaximized(!hideOnMax);
                    } else if (id == 6) {
                        ShowSystemItemManageMenu(ax, ay);
                    } else if (id == 1 && m_callbacks.onHideMenuBar) m_callbacks.onHideMenuBar();
                    else if (id == 2) {
                        m_trayCollapsed = !m_trayCollapsed;
                        if (m_callbacks.onSetTrayCollapsed) m_callbacks.onSetTrayCollapsed(m_trayCollapsed);
                        RebuildLayout();
                        Redraw();
                    } else if (id == 3) {
                        if (m_callbacks.onOpenPreferencesTab) m_callbacks.onOpenPreferencesTab(2);
                        else if (m_callbacks.onOpenPreferences) m_callbacks.onOpenPreferences();
                    } else if (id == 4 && m_callbacks.onOpenPreferences) {
                        m_callbacks.onOpenPreferences();
                    }
                }, ContextMenuSource::MenuBar);
            }
            return 0;
        }

        case WM_MOUSEWHEEL: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(hwnd, &pt);
            const int hit = HitTest(static_cast<float>(pt.x) / m_dpiScale,
                                    static_cast<float>(pt.y) / m_dpiScale);
            if (hit >= 0 && static_cast<size_t>(hit) < m_items.size()) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                if (m_items[hit].id == BarItemId::Volume) {
                    SystemAudio::AdjustVolume(delta > 0 ? 0.05f : -0.05f);
                    RefreshStatus();
                } else if (m_items[hit].id == BarItemId::Display) {
                    float bri = 0.8f;
                    if (SystemControl::QueryHardwareBrightness(m_monitor, bri)) {
                        SystemControl::SetHardwareBrightness(m_monitor, bri + (delta > 0 ? 0.05f : -0.05f));
                    }
                }
            }
            return 0;
        }

        case WM_DEVICECHANGE:
            if (m_enabled && (wParam == DBT_DEVICEARRIVAL || wParam == DBT_DEVICEREMOVECOMPLETE ||
                              wParam == DBT_DEVNODES_CHANGED)) {
                RefreshExternalDrivesAsync();
            }
            return TRUE;

        case WM_DWMCOMPOSITIONCHANGED:
            if (m_enabled) {
                m_glass.ReapplyWindowBlurAccent();
                RefreshAdaptiveColor(true);
            }
            return 0;

        case WM_SETTINGCHANGE:
            if (m_enabled && workarea_logic::IsThemeSettingChange(wParam, lParam)) {
                m_glass.ReapplyWindowBlurAccent();
                RefreshAdaptiveColor(true);
            } else if (m_enabled && wParam == SPI_SETWORKAREA && m_reserveTop && !EffectiveAutoHide() &&
                       !m_fullscreenHidden) {
                const uint64_t nowMs = GetTickCount64();
                if (workarea_logic::ShouldProcessAppBarPosChanged(m_appBarRegistered, m_inAppBarUpdate,
                                                                   m_fullscreenHidden, nowMs,
                                                                   m_lastAppBarCallbackMs, 650)) {
                    m_lastAppBarCallbackMs = nowMs;
                    RegisterTopAppBar();
                }
            }
            return 0;

        default:
            if (msg == kExternalDrivesReadyMsg) {
                std::vector<ExternalDriveInfo> fresh;
                {
                    std::lock_guard<std::mutex> lk(*m_asyncDriveMutex);
                    fresh = *m_asyncDrivePending;
                }
                bool drvChanged = (fresh.size() != m_externalDrives.size());
                if (!drvChanged) {
                    for (size_t i = 0; i < fresh.size(); ++i) {
                        if (fresh[i].driveLetter != m_externalDrives[i].driveLetter ||
                            fresh[i].volumeLabel != m_externalDrives[i].volumeLabel ||
                            fresh[i].totalBytes != m_externalDrives[i].totalBytes) {
                            drvChanged = true;
                            break;
                        }
                    }
                }
                m_externalDrives = std::move(fresh);
                if (m_enabled && drvChanged) {
                    RebuildLayout();
                    Redraw();
                }
                return 0;
            }
            if (msg == kBgAppsReadyMsg) {
                std::vector<BackgroundTrayApp> fresh;
                {
                    std::lock_guard<std::mutex> lk(*m_asyncBgMutex);
                    fresh = *m_asyncBgPending;
                }
                bool bgChanged = (fresh.size() != m_bgApps.size());
                if (!bgChanged) {
                    for (size_t i = 0; i < fresh.size(); ++i) {
                        if (fresh[i].pinKey != m_bgApps[i].pinKey ||
                            fresh[i].name != m_bgApps[i].name ||
                            fresh[i].exePath != m_bgApps[i].exePath ||
                            fresh[i].mainHwnd != m_bgApps[i].mainHwnd ||
                            fresh[i].iconRevision != m_bgApps[i].iconRevision ||
                            fresh[i].proxyActive != m_bgApps[i].proxyActive) {
                            bgChanged = true;
                            break;
                        }
                    }
                }
                m_bgApps = std::move(fresh);
                if (m_enabled && bgChanged) {
                    m_bgIconGpuCache.clear();
                    RebuildLayout();
                    Redraw();
                }
                return 0;
            }
            if (msg == kTopAppBarCallbackMsg && wParam == ABN_POSCHANGED) {
                const uint64_t nowMs = GetTickCount64();
                if (workarea_logic::ShouldProcessAppBarPosChanged(m_appBarRegistered, m_inAppBarUpdate,
                                                                   m_fullscreenHidden, nowMs,
                                                                   m_lastAppBarCallbackMs)) {
                    m_lastAppBarCallbackMs = nowMs;
                    RegisterTopAppBar();
                }
                return 0;
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
