#include "pch.h"

#include "core/MathUtil.h"
#include "core/StringUtil.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"
#include "shell/AppResolver.h"
#include "shell/IconExtractor.h"
#include "ui/MacAppIcons.h"
#include "ui/LunarCalendarLogic.h"
#include "ui/NotificationCenterWindow.h"
#include "ui/NotificationLayout.h"
#include "ui/TextEditLogic.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kNotifClass[] = L"MacDockNotificationCenter";
constexpr wchar_t kBannerClass[] = L"MacDockNotificationBanner";
constexpr float kPanelW = 352.0f;
// macOS 通知中心形态：卡片从菜单栏下沿一直贴到屏幕底部，右缘贴屏幕右边（右侧圆角藏到屏幕外，
// 只保留左侧圆角）。卡片顶/底均不留缝，菜单栏高度由 DockWindow 在打开面板时传入。
constexpr float kPanelCornerDip = 14.0f;
constexpr float kShadowPad = 14.0f;
constexpr float kPanelSlideDip = 64.0f;
constexpr float kBannerW = 334.0f;
constexpr float kBannerH = 86.0f;
constexpr float kBannerPad = 12.0f;
constexpr float kBannerExitTrackDip = 260.0f;

// 实验开关：通知中心面板底图与描边完全透明（只保留内容）。改回 true 即恢复原整片磨砂底图。
constexpr bool kPanelShowGlassBackground = false;

// 面板底图透明时，通知卡片失去面板磨砂衬底会过度通透；用与面板着色同色的底垫在卡片下，
// 让卡片外观与原来一致（区别仅是背景不模糊）。alpha 由「通知卡片背景浓度」设置提供，RGB 与面板默认着色一致。
D2D1_COLOR_F CardFallbackTint(bool dark, float alpha) {
    return dark ? D2D1::ColorF(18 / 255.0f, 22 / 255.0f, 32 / 255.0f, alpha)
                : D2D1::ColorF(246 / 255.0f, 250 / 255.0f, 255 / 255.0f, alpha);
}

// 展开组末尾的常驻「收起」行（对应 macOS 的 Show less）：整行高度与居中胶囊尺寸。
constexpr float kShowLessRowDip = 34.0f;
constexpr float kShowLessPillWDip = 72.0f;
constexpr float kShowLessPillHDip = 24.0f;

constexpr UINT_PTR kTimerTick = 201;
constexpr UINT_PTR kTimerBannerAutoHide = 202;
constexpr UINT_PTR kTimerIdleGpuTrim = 203;
constexpr UINT kMsgNotifIconReady = WM_APP + 77;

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

void DrawRingGauge(ID2D1DeviceContext* ctx, float cx, float cy, float radius, float stroke, float pct,
                   ID2D1SolidColorBrush* trackBrush, ID2D1SolidColorBrush* fillBrush) {
    ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius), trackBrush, stroke);
    const int segs = 36;
    const float clamped = mathx::Clamp(pct / 100.0f, 0.0f, 1.0f);
    const int activeSegs = static_cast<int>(std::lround(segs * clamped));
    for (int i = 0; i < activeSegs; ++i) {
        const float a0 = -mathx::kPi * 0.5f + (2.0f * mathx::kPi * static_cast<float>(i)) / segs;
        const float a1 = -mathx::kPi * 0.5f + (2.0f * mathx::kPi * static_cast<float>(i + 1)) / segs;
        ctx->DrawLine(D2D1::Point2F(cx + std::cos(a0) * radius, cy + std::sin(a0) * radius),
                      D2D1::Point2F(cx + std::cos(a1) * radius, cy + std::sin(a1) * radius), fillBrush,
                      stroke);
    }
}

D2D1_COLOR_F FallbackAccentForApp(const std::wstring& appName) {
    static constexpr D2D1_COLOR_F kPalette[] = {
        {0.04f, 0.52f, 1.00f, 0.96f},  // Apple Blue
        {0.19f, 0.82f, 0.35f, 0.96f},  // Apple Green
        {1.00f, 0.58f, 0.00f, 0.96f},  // Apple Orange
        {0.69f, 0.32f, 0.87f, 0.96f},  // Apple Purple
        {0.35f, 0.78f, 0.98f, 0.96f},  // Apple Teal
        {1.00f, 0.22f, 0.37f, 0.96f},  // Apple Pink
    };
    const std::wstring low = AppResolver::NormalizeLower(appName);
    if (low.find(L"微信") != std::wstring::npos || low.find(L"wechat") != std::wstring::npos) return kPalette[1];
    if (low.find(L"邮箱") != std::wstring::npos || low.find(L"mail") != std::wstring::npos) return kPalette[0];
    size_t h = std::hash<std::wstring>{}(low);
    return kPalette[h % std::size(kPalette)];
}

void DrawNotificationAppIcon(ID2D1DeviceContext* ctx, const IconBitmap& iconBmp, const std::wstring& appName,
                             const D2D1_RECT_F& rc, float radiusPx, bool dark, float s,
                             IDWriteTextFormat* badgeFmt) {
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rc, radiusPx, radiusPx);
    if (!iconBmp.Empty()) {
        const auto props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        winrt::com_ptr<ID2D1Bitmap1> gpuBmp;
        if (SUCCEEDED(ctx->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(iconBmp.width),
                                                    static_cast<UINT32>(iconBmp.height)),
                                        iconBmp.bgra.data(), static_cast<UINT32>(iconBmp.width) * 4,
                                        props, gpuBmp.put())) &&
            gpuBmp) {
            // 柔和圆角底座 + 硬件圆角裁剪，保证透明边缘和异形应用图标在深浅玻璃上都清晰饱满
            winrt::com_ptr<ID2D1SolidColorBrush> plateB, rimB;
            ctx->CreateSolidColorBrush(
                dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.42f),
                plateB.put());
            ctx->CreateSolidColorBrush(
                dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.22f) : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.10f),
                rimB.put());
            if (plateB) ctx->FillRoundedRectangle(rr, plateB.get());

            winrt::com_ptr<ID2D1Factory> factory;
            ctx->GetFactory(factory.put());
            winrt::com_ptr<ID2D1RoundedRectangleGeometry> clipGeo;
            bool pushed = false;
            if (factory && SUCCEEDED(factory->CreateRoundedRectangleGeometry(rr, clipGeo.put())) && clipGeo) {
                ctx->PushLayer(D2D1::LayerParameters(rc, clipGeo.get()), nullptr);
                pushed = true;
            }
            const float pad = 1.5f * s;
            const D2D1_RECT_F dst{rc.left + pad, rc.top + pad, rc.right - pad, rc.bottom - pad};
            ctx->DrawBitmap(gpuBmp.get(), &dst, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
            if (pushed) ctx->PopLayer();
            if (rimB) ctx->DrawRoundedRectangle(rr, rimB.get(), std::max(0.8f, 0.85f * s));
            return;
        }
    }

    // 优雅兜底：按应用名哈希呈现苹果系统色圆角徽章 + 首字母（不再硬编码千篇一律的蓝色铃铛）
    winrt::com_ptr<ID2D1SolidColorBrush> bgB, whiteB, rimB;
    ctx->CreateSolidColorBrush(FallbackAccentForApp(appName), bgB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f), whiteB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.30f), rimB.put());
    if (bgB) ctx->FillRoundedRectangle(rr, bgB.get());
    if (rimB) ctx->DrawRoundedRectangle(rr, rimB.get(), std::max(0.8f, 0.85f * s));

    std::wstring glyph;
    for (wchar_t ch : appName) {
        if (ch != L' ' && ch != L'\t' && ch != L'[' && ch != L'【') {
            glyph.push_back(ch);
            break;
        }
    }
    if (glyph.empty()) glyph = L"通";
    if (badgeFmt && whiteB) {
        ctx->DrawTextW(glyph.c_str(), static_cast<UINT32>(glyph.size()), badgeFmt, rc, whiteB.get());
    }
}

std::wstring LookupAppPathsExe(const std::wstring& exeName) {
    if (exeName.empty()) return {};
    const std::wstring sub = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\" + exeName;
    for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        wchar_t buf[MAX_PATH * 2]{};
        DWORD bytes = sizeof(buf);
        if (RegGetValueW(root, sub.c_str(), nullptr, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, buf, &bytes) ==
                ERROR_SUCCESS &&
            buf[0] != L'\0') {
            std::wstring p = Str::ExpandEnv(buf);
            if (!p.empty() && p.front() == L'"' && p.back() == L'"' && p.size() >= 2) {
                p = p.substr(1, p.size() - 2);
            }
            if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
        }
    }
    return {};
}

IconBitmap ExtractIconOffThread(const SystemNotificationItem& item) {
    constexpr int kIconPx = 96;
    if (item.preloadedIcon && !item.preloadedIcon->Empty()) {
        return *item.preloadedIcon;
    }
    if (!item.iconPath.empty() && GetFileAttributesW(item.iconPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        IconBitmap b = IconExtractor::ExtractFileImage(item.iconPath, kIconPx);
        if (!b.Empty() && !IconExtractor::IsSuspiciousBlankWhiteIcon(b)) return b;
    }
    if (!item.exePath.empty()) {
        const std::wstring exp = Str::ExpandEnv(item.exePath);
        if (GetFileAttributesW(exp.c_str()) != INVALID_FILE_ATTRIBUTES) {
            IconBitmap b = IconExtractor::Extract(exp, kIconPx);
            if (!b.Empty() && !IconExtractor::IsSuspiciousBlankWhiteIcon(b)) return b;
        }
    }
    if (!item.appId.empty()) {
        if (item.appId.find(L":\\") != std::wstring::npos &&
            GetFileAttributesW(item.appId.c_str()) != INVALID_FILE_ATTRIBUTES) {
            IconBitmap b = IconExtractor::Extract(item.appId, kIconPx);
            if (!b.Empty() && !IconExtractor::IsSuspiciousBlankWhiteIcon(b)) return b;
        }
        const std::wstring target =
            (item.appId.rfind(L"shell:AppsFolder\\", 0) == 0 || item.appId.rfind(L"shell:appsfolder\\", 0) == 0)
                ? item.appId
                : (L"shell:AppsFolder\\" + item.appId);
        IconBitmap b = IconExtractor::Extract(target, kIconPx);
        if (!b.Empty() && !IconExtractor::IsSuspiciousBlankWhiteIcon(b)) return b;
    }

    // 常见浏览器/办公/系统通知经 App Paths 或 MacAppIcons 补齐
    const std::wstring canon = AppResolver::CanonicalAppKey(!item.appId.empty() ? item.appId : item.appName);
    if (canon == L"chrome") {
        const std::wstring p = LookupAppPathsExe(L"chrome.exe");
        if (!p.empty()) return IconExtractor::Extract(p, kIconPx);
    } else if (canon == L"msedge") {
        const std::wstring p = LookupAppPathsExe(L"msedge.exe");
        if (!p.empty()) return IconExtractor::Extract(p, kIconPx);
    } else if (canon == L"firefox") {
        const std::wstring p = LookupAppPathsExe(L"firefox.exe");
        if (!p.empty()) return IconExtractor::Extract(p, kIconPx);
    } else if (canon == L"macdock") {
        wchar_t selfPath[MAX_PATH * 2]{};
        if (GetModuleFileNameW(nullptr, selfPath, ARRAYSIZE(selfPath)) > 0) {
            IconBitmap b = IconExtractor::Extract(selfPath, kIconPx);
            if (!b.Empty()) return b;
        }
    }
    {
        IconBitmap macBmp = MacAppIcons::TryRenderForTarget(item.appId, item.appName, kIconPx);
        if (!macBmp.Empty()) return macBmp;
    }
    if (item.targetHwnd != 0) {
        HWND th = reinterpret_cast<HWND>(item.targetHwnd);
        if (IsWindow(th)) {
            // 仅读取类图标（零跨进程 SendMessage，杜绝微信/CEF 阻塞）
            HICON hIcon = reinterpret_cast<HICON>(GetClassLongPtrW(th, GCLP_HICON));
            if (!hIcon) hIcon = reinterpret_cast<HICON>(GetClassLongPtrW(th, GCLP_HICONSM));
            if (hIcon) {
                IconBitmap b = IconExtractor::FromHIcon(hIcon, kIconPx);
                if (!b.Empty()) return b;
            }
        }
    }
    return {};
}

}  // namespace

NotificationCenterWindow::~NotificationCenterWindow() {
    if (m_iconState) m_iconState->shuttingDown.store(true);
    if (m_bannerHwnd) {
        KillTimer(m_bannerHwnd, kTimerBannerAutoHide);
        DestroyWindow(m_bannerHwnd);
        m_bannerHwnd = nullptr;
    }
    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerTick);
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
}

void NotificationCenterWindow::SetSilenceCallbacks(MuteAppCallback onMuteApp) {
    m_onMuteApp = std::move(onMuteApp);
}

void NotificationCenterWindow::SetCardOpacity(float opacity) {
    const float clamped = mathx::Clamp(opacity, 0.0f, 1.0f);
    if (std::fabs(clamped - m_cardOpacity) < 0.001f) return;
    m_cardOpacity = clamped;
    if (m_visible && !m_panelClosing) {
        Redraw();
        for (auto& sl : m_cardSlots) {
            if (!sl.dismissing) RedrawSingleCardSlot(sl);
        }
    }
}

void NotificationCenterWindow::SetSilenceState(bool dndEnabled, bool quietHoursActive) {
    const bool changed = (m_dndEnabled != dndEnabled || m_quietHoursActive != quietHoursActive);
    m_dndEnabled = dndEnabled;
    m_quietHoursActive = quietHoursActive;
    if (changed && m_visible && !m_panelClosing) {
        Redraw();
    }
}

void NotificationCenterWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                          NotificationFeed& feed, NoteChangedCallback onNoteChanged,
                                          ItemActivateCallback onActivateItem, WakeCallback onWake,
                                          IconLookupCallback onLookupIcon) {
    m_host = &host;
    m_gfx = &gfx;
    m_feed = &feed;
    m_onNoteChanged = std::move(onNoteChanged);
    m_onActivateItem = std::move(onActivateItem);
    m_onWake = std::move(onWake);
    m_onLookupIcon = std::move(onLookupIcon);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &NotificationCenterWindow::WndProc;
    wc.lpszClassName = kNotifClass;
    RegisterClassExW(&wc);

    wc.lpfnWndProc = &NotificationCenterWindow::BannerWndProc;
    wc.lpszClassName = kBannerClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kNotifClass,
                             L"MacDockNotificationCenter", WS_POPUP, 0, 0, 380, 670, nullptr, nullptr, hInst,
                             this);
    if (m_hwnd) {
        const BOOL enableBackdrop = TRUE;
        DwmSetWindowAttribute(m_hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
        m_glass.Attach(m_hwnd, host, gfx, true);

        const auto& c = host.GetCompositor();
        m_cardsViewport = c.CreateContainerVisual();
        m_cardsViewport.RelativeSizeAdjustment({1.0f, 1.0f});
        m_cardsClip = c.CreateInsetClip();
        m_cardsViewport.Clip(m_cardsClip);
        m_cardsViewport.IsVisible(false);
        if (m_glass.CardVisual()) {
            m_glass.CardVisual().Children().InsertAtTop(m_cardsViewport);
        }
    }

    m_bannerHwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, kBannerClass,
        L"MacDockNotificationBanner", WS_POPUP, 0, 0, 360, 112, nullptr, nullptr, hInst, this);
    if (m_bannerHwnd) {
        // 彻底解绑通知横幅的 IME 上下文，确保横幅弹出时绝不干扰前台微信等应用的输入法候选框定位！
        ImmAssociateContext(m_bannerHwnd, nullptr);
        const BOOL enableBackdrop = TRUE;
        DwmSetWindowAttribute(m_bannerHwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop,
                              sizeof(enableBackdrop));
        m_bannerGlass.Attach(m_bannerHwnd, host, gfx, true);
    }
}

void NotificationCenterWindow::WakeAnimLoop() {
    if (m_onWake) m_onWake();
}

void NotificationCenterWindow::InvalidateGpuResources() {
    ClearCardSlotVisuals();
    m_glass.ReleaseSurfaces();
    m_bannerGlass.ReleaseSurfaces();
    m_panelConfigured = false;
    m_bannerConfigured = false;
    m_panelFormatsDpi = 0.0f;
    m_bannerFormatsDpi = 0.0f;
}

bool NotificationCenterWindow::IsAnimating() const {
    if (m_bannerVisible && (m_bannerPhase == BannerAnimPhase::Entering || m_bannerPhase == BannerAnimPhase::ExitingLeft)) {
        return true;
    }
    if (m_panelAnimating || m_panelClosing || m_scrollingAnim) return true;
    for (const auto& sl : m_cardSlots) {
        if (sl.dismissing) return true;
        if (std::fabs(sl.yDip.value - sl.yDip.target) > 0.25f || std::fabs(sl.yDip.velocity) > 0.5f) {
            return true;
        }
    }
    return false;
}

void NotificationCenterWindow::EnsurePanelFormats() {
    if (m_bigClockFmt && std::fabs(m_panelFormatsDpi - m_dpiScale) < 0.01f) return;
    m_bigClockFmt =
        m_glass.CreateTextFormat(28.0f, DWRITE_FONT_WEIGHT_LIGHT, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    m_titleFmt = m_glass.CreateTextFormat(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_bodyFmt = m_glass.CreateTextFormat(12.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    if (m_bodyFmt) {
        m_bodyFmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        m_bodyFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    }
    m_centerFmt = m_glass.CreateTextFormat(11.5f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    m_smallFmt = m_glass.CreateTextFormat(10.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    m_smallLeadFmt =
        m_glass.CreateTextFormat(10.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_clearGlyphFmt =
        m_glass.CreateTextFormat(13.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    // 月历格：公历数字 + 农历/节气/节日小字（与 Dock 日历、桌面小组件日历一致）
    m_calDayFmt = m_glass.CreateTextFormat(9.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    m_lunarFmt = m_glass.CreateTextFormat(7.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    m_badgeFmt = m_glass.CreateTextFormat(15.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    if (m_badgeFmt) m_badgeFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    m_panelFormatsDpi = m_dpiScale;
}

void NotificationCenterWindow::EnsureBannerFormats() {
    if (m_bannerTitleFmt && std::fabs(m_bannerFormatsDpi - m_dpiScale) < 0.01f) return;
    m_bannerTitleFmt =
        m_bannerGlass.CreateTextFormat(12.6f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_bannerBodyFmt =
        m_bannerGlass.CreateTextFormat(11.4f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_bannerBadgeFmt =
        m_bannerGlass.CreateTextFormat(16.5f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    if (m_bannerBadgeFmt) m_bannerBadgeFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    m_bannerFormatsDpi = m_dpiScale;
}

std::wstring NotificationCenterWindow::BuildIconCacheKey(const SystemNotificationItem& item) const {
    const std::wstring canon = AppResolver::CanonicalAppKey(
        !item.appId.empty() ? item.appId : (!item.exePath.empty() ? item.exePath : item.appName));
    if (!canon.empty()) return L"canon:" + canon;
    if (!item.iconPath.empty()) return L"ico:" + AppResolver::NormalizeLower(item.iconPath);
    if (!item.exePath.empty()) return L"exe:" + AppResolver::NormalizeLower(item.exePath);
    if (!item.appId.empty()) return L"aid:" + AppResolver::NormalizeLower(item.appId);
    return L"name:" + AppResolver::NormalizeLower(item.appName);
}

bool NotificationCenterWindow::ResolveNotificationIcon(const SystemNotificationItem& item, IconBitmap& outBmp) {
    if (item.preloadedIcon && !item.preloadedIcon->Empty()) {
        outBmp = *item.preloadedIcon;
        return true;
    }
    if (!m_iconState) return false;
    const std::wstring key = BuildIconCacheKey(item);
    {
        std::lock_guard<std::mutex> lk(m_iconState->iconMutex);
        auto it = m_iconState->iconCache.find(key);
        if (it != m_iconState->iconCache.end()) {
            if (!it->second.Empty()) {
                outBmp = it->second;
                return true;
            }
            return false;
        }
    }
    // L0：0 阻塞纯内存查找（Dock 槽位 + 后台托盘缓存 + Mac 系统内置图标）
    if (m_onLookupIcon) {
        IconBitmap fastBmp = m_onLookupIcon(item);
        if (!fastBmp.Empty()) {
            {
                std::lock_guard<std::mutex> lk(m_iconState->iconMutex);
                m_iconState->iconCache[key] = fastBmp;
            }
            outBmp = std::move(fastBmp);
            return true;
        }
    }
    RequestAsyncIconExtract(key, item);
    return false;
}

void NotificationCenterWindow::RequestAsyncIconExtract(const std::wstring& cacheKey,
                                                       const SystemNotificationItem& item) {
    auto state = m_iconState;
    if (!state || state->shuttingDown.load()) return;
    {
        std::lock_guard<std::mutex> lk(state->iconMutex);
        if (state->iconCache.count(cacheKey) > 0 || !state->iconPendingKeys.insert(cacheKey).second) {
            return;
        }
    }
    SystemNotificationItem copy = item;
    HWND panelHwnd = m_hwnd;
    HWND bannerHwnd = m_bannerHwnd;
    std::thread([state = std::move(state), cacheKey, copy = std::move(copy), panelHwnd, bannerHwnd]() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        struct ComInitGuard {
            HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            ~ComInitGuard() {
                if (SUCCEEDED(hr)) CoUninitialize();
            }
        } comGuard;
        IconBitmap bmp = ExtractIconOffThread(copy);
        if (!state->shuttingDown.load()) {
            {
                std::lock_guard<std::mutex> lk(state->iconMutex);
                state->iconCache[cacheKey] = bmp;
                state->iconPendingKeys.erase(cacheKey);
            }
            if (!bmp.Empty() && !state->shuttingDown.load()) {
                if (bannerHwnd && IsWindow(bannerHwnd)) PostMessageW(bannerHwnd, kMsgNotifIconReady, 0, 0);
                if (panelHwnd && IsWindow(panelHwnd)) PostMessageW(panelHwnd, kMsgNotifIconReady, 0, 0);
            }
        }
    }).detach();
}

void NotificationCenterWindow::RefreshNotifications(bool triggerAsyncFetch) {
    if (!m_feed) return;
    if (triggerAsyncFetch) {
        m_feed->RequestRefresh();
    }
    std::vector<SystemNotificationItem> fresh = m_feed->Items();
    const auto hist = m_feed->HistoryItems();
    for (const auto& h : hist) {
        bool exists = false;
        for (auto& cur : fresh) {
            if ((h.id != 0 && cur.id == h.id) ||
                (cur.title == h.title && cur.body == h.body && cur.appName == h.appName &&
                 cur.timeText == h.timeText)) {
                if (cur.targetHwnd == 0 && h.targetHwnd != 0) cur.targetHwnd = h.targetHwnd;
                if (cur.exePath.empty() && !h.exePath.empty()) cur.exePath = h.exePath;
                if (cur.iconPath.empty() && !h.iconPath.empty()) cur.iconPath = h.iconPath;
                if (h.arrivalFileTime > cur.arrivalFileTime) cur.arrivalFileTime = h.arrivalFileTime;
                exists = true;
                break;
            }
        }
        if (!exists) {
            fresh.push_back(h);
        }
    }
    // Item 2：全部合并去重后严格按到达时间降序排序（最新消息永远置顶），最后再截断上限 50 条
    notif_layout::SortNotificationsNewestFirst(fresh);
    if (fresh.size() > 50) {
        fresh.resize(50);
    }
    m_items = std::move(fresh);
}

float NotificationCenterWindow::MeasureBodyHeightDip(const std::wstring& body, float maxWidthDip) const {
    if (body.empty()) return 0.0f;
    if (m_gfx && m_gfx->DWriteFactory() && m_bodyFmt) {
        winrt::com_ptr<IDWriteTextLayout> layout;
        if (SUCCEEDED(m_gfx->DWriteFactory()->CreateTextLayout(
                body.c_str(), static_cast<UINT32>(body.size()), m_bodyFmt.get(),
                std::max(40.0f, maxWidthDip) * m_dpiScale, 400.0f * m_dpiScale, layout.put())) &&
            layout) {
            DWRITE_TEXT_METRICS tm{};
            if (SUCCEEDED(layout->GetMetrics(&tm))) {
                return tm.height / m_dpiScale;
            }
        }
    }
    const int estLines = std::max(1, static_cast<int>((body.size() + 18) / 19));
    return static_cast<float>(estLines) * notif_layout::kSingleLineBodyDip;
}

void NotificationCenterWindow::ClearCardSlotVisuals() {
    if (m_cardsViewport) {
        m_cardsViewport.Children().RemoveAll();
        m_cardsViewport.IsVisible(false);
    }
    m_cardSlots.clear();
}

void NotificationCenterWindow::SetPanelWidgetSource(PanelWidgetsHeightFn heightFn, PanelWidgetsDrawFn drawFn,
                                                    std::function<void()> refreshFn, PanelWidgetsClickFn clickFn) {
    m_panelWidgetsHeight = std::move(heightFn);
    m_panelWidgetsDraw = std::move(drawFn);
    m_panelWidgetsRefresh = std::move(refreshFn);
    m_panelWidgetsClick = std::move(clickFn);
}

void NotificationCenterWindow::SetPanelWidgetDragSource(PanelWidgetsHitFn hitFn, PanelWidgetsMoveFn moveFn,
                                                        PanelWidgetsCommitFn commitFn,
                                                        PanelWidgetsContextFn contextFn) {
    m_panelWidgetsHit = std::move(hitFn);
    m_panelWidgetsMove = std::move(moveFn);
    m_panelWidgetsCommit = std::move(commitFn);
    m_panelWidgetsContext = std::move(contextFn);
}

void NotificationCenterWindow::SetPanelWidgetTextSource(PanelWidgetsTextModeFn modeFn, PanelWidgetsTextCharFn charFn,
                                                        PanelWidgetsTextKeyFn keyFn, PanelWidgetsTextImeFn imeFn,
                                                        PanelWidgetsTextCommitFn commitFn) {
    m_panelWidgetsTextMode = std::move(modeFn);
    m_panelWidgetsTextChar = std::move(charFn);
    m_panelWidgetsTextKey = std::move(keyFn);
    m_panelWidgetsTextIme = std::move(imeFn);
    m_panelWidgetsTextCommit = std::move(commitFn);
}

bool NotificationCenterWindow::HasPanelWidgets() const {
    if (!m_panelWidgetsHeight) return false;
    return m_panelWidgetsHeight(kPanelW - 28.0f) > 0.5f;
}

float NotificationCenterWindow::NotifContentHeightDip() const {
    // 无通知时不再占用空态卡高度，组件直接顶到通知列表起点
    if (m_items.empty()) return 0.0f;
    return m_notifContentHeightDip;
}

float NotificationCenterWindow::WidgetsContentHeightDip() const {
    if (!HasPanelWidgets()) return 0.0f;
    return m_panelWidgetsHeight ? m_panelWidgetsHeight(kPanelW - 28.0f) : 0.0f;
}

// 组件内容紧接在通知内容之后（间隔 14 DIP，无通知时不留间隔直接顶到顶部）随通知增高整体下移；
// 滚动时与通知共用同一偏移。
float NotificationCenterWindow::WidgetsTopDip() const {
    if (!HasPanelWidgets()) return m_panelHDip;
    const float notifH = NotifContentHeightDip();
    const float gap = (notifH > 0.5f) ? 14.0f : 0.0f;
    return NotifTopDip() + notifH + gap - m_scrollSpring.value;
}

// 小组件区底边贴卡片底边（不留 14 DIP 内边距）：滚动到底时内容一直画到面板底，
// 避免底部出现一条空带（macOS 通知中心的组件列表也是滚到贴底）。
float NotificationCenterWindow::WidgetsBottomDip() const { return m_panelHDip; }

bool NotificationCenterWindow::InWidgetRegion(float ly) const {
    if (!HasPanelWidgets()) return false;
    const float top = WidgetsTopDip();
    const float bottom = std::min(WidgetsBottomDip(), top + WidgetsContentHeightDip());
    return ly >= top && ly <= bottom;
}

std::wstring NotificationCenterWindow::GroupKeyForItem(const SystemNotificationItem& item) {
    std::wstring raw = !item.appName.empty() ? item.appName
                                             : (!item.appId.empty() ? item.appId : item.exePath);
    if (raw.empty()) return L"__system__";
    std::wstring key;
    key.reserve(raw.size());
    for (wchar_t ch : raw) key.push_back(static_cast<wchar_t>(std::towlower(ch)));
    return key;
}

std::vector<size_t> NotificationCenterWindow::BuildDisplayItemIndices() const {
    std::vector<size_t> order;
    std::unordered_map<std::wstring, std::vector<size_t>> groups;
    order.reserve(m_items.size());
    for (size_t i = 0; i < m_items.size(); ++i) {
        const std::wstring key = GroupKeyForItem(m_items[i]);
        auto& bucket = groups[key];
        if (bucket.empty()) order.push_back(i);
        bucket.push_back(i);
    }

    std::vector<size_t> display;
    display.reserve(m_items.size());
    for (size_t first : order) {
        const std::wstring key = GroupKeyForItem(m_items[first]);
        const auto& bucket = groups[key];
        const bool expanded = bucket.size() > 1 && m_expandedGroups.count(key) > 0;
        if (expanded) {
            display.insert(display.end(), bucket.begin(), bucket.end());
        } else {
            display.push_back(bucket.front());  // 组内最新一条（m_items 已按到达时间倒序）
        }
    }
    return display;
}

void NotificationCenterWindow::ClearNotificationGroup(const std::wstring& groupKey) {
    if (groupKey.empty()) return;
    std::vector<uint64_t> ids;
    for (const auto& it : m_items) {
        if (GroupKeyForItem(it) == groupKey) ids.push_back(it.id);
    }
    if (ids.empty()) return;
    for (auto& sl : m_cardSlots) {
        if (sl.dismissing) continue;
        if (sl.groupKey != groupKey) continue;
        sl.dismissing = true;
        sl.dismissElapsedSec = 0.0f;
        sl.dismissDelaySec = 0.0f;
    }
    for (uint64_t id : ids) {
        if (m_feed) m_feed->Dismiss(id);
    }
    m_items.erase(std::remove_if(m_items.begin(), m_items.end(),
                                 [&](const SystemNotificationItem& it) {
                                     return GroupKeyForItem(it) == groupKey;
                                 }),
                  m_items.end());
    m_expandedGroups.erase(groupKey);
    SyncCardSlots(false);
    Redraw();
    WakeAnimLoop();
}

void NotificationCenterWindow::CollapseNotificationGroup(const std::wstring& groupKey) {
    if (groupKey.empty()) return;
    // 收起后整组缩回一张卡片，条目高度大幅减少；固定回到列表最上面，不再计算该组的位置。
    m_expandedGroups.erase(groupKey);
    SyncCardSlots(false);
    m_scrollSpring.target = 0.0f;
    // 只设 target 不会让动画循环推进滚动值，必须显式启动滚动动画。
    if (std::fabs(m_scrollSpring.value) > 0.5f) m_scrollingAnim = true;
    Redraw();
    WakeAnimLoop();
}

void NotificationCenterWindow::SyncCardSlots(bool snapPositions) {
    if (!m_host || !m_cardsViewport) return;
    const auto& c = m_host->GetCompositor();
    const float cardWDip = kPanelW - 28.0f;
    // 左侧为 36px 应用图标预留空间，正文右留 14px，确保 DirectWrite 精确测高不截断不重叠
    const float bodyMaxWDip = cardWDip - 70.0f;

    // 保留正在滑出动画中的卡片，复用已有未清除卡片的 Surface 和弹簧状态（零重复测高与重绘！）
    std::unordered_map<uint64_t, CardVisualSlot> prevAlive;
    std::vector<CardVisualSlot> dismissingKeep;
    prevAlive.reserve(m_cardSlots.size());
    for (auto& sl : m_cardSlots) {
        if (sl.dismissing) {
            dismissingKeep.push_back(std::move(sl));
        } else {
            prevAlive.emplace(sl.id, std::move(sl));
        }
    }
    m_cardSlots.clear();

    // 同应用分组：组内条数（组序与组内序均沿用 m_items 的到达时间倒序）
    std::unordered_map<std::wstring, size_t> groupCounts;
    for (const auto& it : m_items) ++groupCounts[GroupKeyForItem(it)];
    const std::vector<size_t> display = BuildDisplayItemIndices();

    std::vector<notif_layout::CardMeasureInput> inputs;
    inputs.reserve(display.size());
    std::vector<CardVisualSlot> nextAlive;
    nextAlive.reserve(display.size());
    std::wstring lastGroupKey;

    for (size_t di = 0; di < display.size(); ++di) {
        const size_t itemIndex = display[di];
        const auto& it = m_items[itemIndex];
        const std::wstring gkey = GroupKeyForItem(it);
        const int gcount = static_cast<int>(groupCounts[gkey]);
        const bool gTop = (di == 0 || gkey != lastGroupKey);
        const bool gExpanded = gcount > 1 && m_expandedGroups.count(gkey) > 0;
        // 组末判定：下一条不属于同组（或已是最后一条）。展开组末尾要留一行常驻「收起」。
        const bool gBottom =
            (di + 1 >= display.size() || GroupKeyForItem(m_items[display[di + 1]]) != gkey);
        lastGroupKey = gkey;

        CardVisualSlot slot;
        auto found = prevAlive.find(it.id);
        if (found != prevAlive.end()) {
            slot = std::move(found->second);
            const bool contentChanged = (slot.item.title != it.title || slot.item.body != it.body ||
                                         slot.item.timeText != it.timeText || slot.item.appName != it.appName ||
                                         (!slot.item.preloadedIcon && it.preloadedIcon) ||
                                         slot.groupKey != gkey || slot.groupCount != gcount ||
                                         slot.groupTop != gTop || slot.groupExpanded != gExpanded ||
                                         slot.groupBottom != gBottom);
            slot.item = it;
            if (contentChanged) {
                slot.cleanBody = notif_layout::NormalizePreviewBody(it.body, false);
                slot.rawMeasuredBodyHeightDip =
                    slot.cleanBody.empty() ? 0.0f : MeasureBodyHeightDip(slot.cleanBody, bodyMaxWDip);
                slot.surfaceDirty = true;
            }
        } else {
            slot.id = it.id;
            slot.item = it;
            slot.cleanBody = notif_layout::NormalizePreviewBody(it.body, false);
            slot.rawMeasuredBodyHeightDip =
                slot.cleanBody.empty() ? 0.0f : MeasureBodyHeightDip(slot.cleanBody, bodyMaxWDip);
            slot.surfaceDirty = true;
        }
        slot.groupKey = gkey;
        slot.groupCount = gcount;
        slot.groupTop = gTop;
        slot.groupExpanded = gExpanded;
        slot.groupBottom = gBottom;
        slot.stackChromeDip = (gTop && !gExpanded && gcount > 1) ? 8.0f : 0.0f;
        slot.showLessDip = (gExpanded && gBottom) ? kShowLessRowDip : 0.0f;
        inputs.push_back({it.id, itemIndex, !slot.cleanBody.empty(), slot.rawMeasuredBodyHeightDip,
                          slot.stackChromeDip + slot.showLessDip});
        nextAlive.push_back(std::move(slot));
    }

    // 流式布局：通知内容在上，组件紧跟其后共用同一滚动偏移；通知越多，组件被推得越低。
    float notifContentH = 0.0f;
    for (size_t i = 0; i < inputs.size(); ++i) {
        notifContentH += notif_layout::ComputeCardTotalHeightDip(inputs[i].hasBody, inputs[i].measuredBodyHeightDip) +
                         inputs[i].extraBottomDip;
        if (i + 1 < inputs.size()) notifContentH += notif_layout::kCardGapDip;
    }
    m_notifContentHeightDip = notifContentH;

    const float widgetContentH = WidgetsContentHeightDip();
    const float notifWidgetGap = (notifContentH > 0.5f && widgetContentH > 0.5f) ? 14.0f : 0.0f;
    const float stackedContentH = notifContentH + notifWidgetGap + (widgetContentH > 0.5f ? widgetContentH : 0.0f);
    const float viewportH = std::max(1.0f, m_panelHDip - NotifTopDip());
    m_maxScrollDip = std::max(0.0f, stackedContentH - viewportH + 4.0f);
    const float requestedScroll = snapPositions
                                      ? 0.0f
                                      : mathx::Clamp(m_scrollSpring.target, 0.0f, m_maxScrollDip);

    const auto layout = notif_layout::ComputeListLayout(inputs, 14.0f, cardWDip, NotifTopDip(), m_panelHDip,
                                                        requestedScroll);
    // 通知卡片只负责自身内容布局，滚动偏移统一由面板列控制（含紧跟其后的组件内容）
    if (snapPositions) {
        m_scrollSpring.Snap(requestedScroll);
    } else {
        m_scrollSpring.target = requestedScroll;
    }

    m_cardsViewport.Children().RemoveAll();
    const float s = m_dpiScale;
    const int targetSurfWPx = std::max(1, static_cast<int>(std::lround(cardWDip * s)));

    for (size_t i = 0; i < nextAlive.size() && i < layout.cards.size(); ++i) {
        auto& sl = nextAlive[i];
        const auto& box = layout.cards[i];
        sl.bodyTopOffsetDip = box.bodyTopOffsetDip;
        sl.layoutBodyHeightDip = box.bodyHeightDip;
        sl.cardHeightDip = box.hDip;
        const float targetY = box.yDip + layout.clampedScrollDip;  // 绝对列表坐标（渲染时统一减 m_scrollSpring.value）
        if (snapPositions || !sl.yInitialized) {
            sl.yDip.Snap(targetY);
            sl.yInitialized = true;
        } else {
            sl.yDip.target = targetY;
        }

        const int targetSurfHPx = std::max(1, static_cast<int>(std::lround(sl.cardHeightDip * s)));
        if (!sl.visual) {
            sl.visual = c.CreateSpriteVisual();
        }
        if (!sl.surface || sl.surfWPx != targetSurfWPx || sl.surfHPx != targetSurfHPx) {
            sl.surface = m_host->CreateDrawingSurface(targetSurfWPx, targetSurfHPx);
            auto brush = c.CreateSurfaceBrush(sl.surface);
            brush.Stretch(wuc::CompositionStretch::Fill);
            sl.visual.Brush(brush);
            sl.surfWPx = targetSurfWPx;
            sl.surfHPx = targetSurfHPx;
            sl.surfaceDirty = true;
        }
        sl.visual.Size({static_cast<float>(sl.surfWPx), static_cast<float>(sl.surfHPx)});
        if (sl.surfaceDirty) {
            RedrawSingleCardSlot(sl);
        }
        m_cardsViewport.Children().InsertAtTop(sl.visual);
        m_cardSlots.push_back(std::move(sl));
    }

    // 把仍在左滑清除动画中的卡片继续保留在最顶层渲染，直到滑出完成后自动回收
    for (auto& dsl : dismissingKeep) {
        if (dsl.visual) {
            m_cardsViewport.Children().InsertAtTop(dsl.visual);
            m_cardSlots.push_back(std::move(dsl));
        }
    }

    const bool showCards = (!m_hasDetail && !m_cardSlots.empty());
    m_cardsViewport.IsVisible(showCards);
    if (showCards) {
        ApplyCardSlotTransforms();
    }
}

void NotificationCenterWindow::RedrawSingleCardSlot(CardVisualSlot& slot) {
    if (!m_host || !slot.surface) return;
    slot.surfaceDirty = false;
    const float s = m_dpiScale;
    const float wDip = kPanelW - 28.0f;
    const float hDip = slot.cardHeightDip;
    const float wPx = static_cast<float>(slot.surfWPx);

    IconBitmap appIcon;
    ResolveNotificationIcon(slot.item, appIcon);

    m_host->Draw(slot.surface, slot.surfWPx, slot.surfHPx, [&](ID2D1DeviceContext* ctx) {
        ctx->Clear(D2D1::ColorF(0, 0, 0, 0));
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        winrt::com_ptr<ID2D1SolidColorBrush> textB, subB, redB, whiteB, sheetB, baseB;
        ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
        ctx->CreateSolidColorBrush(CardFallbackTint(m_theme.dark, m_cardOpacity), baseB.put());
        D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
        sc.a *= 0.64f;
        ctx->CreateSolidColorBrush(sc, subB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 69 / 255.0f, 58 / 255.0f, 0.95f), redB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), whiteB.put());
        // 叠层边缘透明度随背景浓度缩放：默认 60% 保持原观感，0% 时整叠完全透明
        const float stackA = std::clamp(m_cardOpacity / 0.60f, 0.0f, 1.0f);
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.10f * stackA)
                         : D2D1::ColorF(0, 0, 0, 0.06f * stackA),
            sheetB.put());

        // 同应用组收起时：主卡片下方露出 1~2 层卡片边缘，提示「这是一叠」
        const float chrome = slot.stackChromeDip;
        // 展开组末尾的「收起」行不铺卡片底，只在其上画一个居中胶囊，避免把最后一张卡片撑成空白大块。
        const float mainH = std::max(1.0f, hDip - chrome - slot.showLessDip);
        const bool hasCardBg = (m_cardOpacity > 0.001f);
        // 面板底图透明：卡片自带近似的面板着色衬底，保持与原来一致的卡片底（含同应用叠层区域）
        if (!kPanelShowGlassBackground && hasCardBg) {
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(0.0f, 0.0f, wPx, mainH * s), 13.0f * s, 13.0f * s),
                baseB.get());
        }
        if (chrome > 0.5f && hasCardBg) {
            const int layers = std::clamp(slot.groupCount - 1, 1, 2);
            for (int j = layers; j >= 1; --j) {
                const float inset = 6.0f * static_cast<float>(j);
                const D2D1_RECT_F sheet =
                    D2D1::RectF(inset * s, (mainH - 4.0f) * s, (wDip - inset) * s,
                                std::min(hDip, mainH + 4.0f * static_cast<float>(j)) * s);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(sheet, 13.0f * s, 13.0f * s), sheetB.get());
            }
        }

        const D2D1_RECT_F dr = D2D1::RectF(0.0f, 0.0f, wPx, mainH * s);
        if (hasCardBg) {
            LiquidGlass::DrawGlassCard(ctx, dr, 13.0f * s, slot.hovered && !slot.dismissing, m_theme.dark,
                                       s);
        }

        // 左侧 36×36 DIP 真实圆角应用图标（0 阻塞两级提取）
        const D2D1_RECT_F iconRc = D2D1::RectF(12.0f * s, 12.0f * s, 48.0f * s, 48.0f * s);
        DrawNotificationAppIcon(ctx, appIcon, slot.item.appName, iconRc, 9.0f * s, m_theme.dark, s, m_badgeFmt.get());

        const float textLeft = 56.0f;
        std::wstring appLbl = slot.item.appName.empty() ? L"系统通知" : slot.item.appName;
        const bool isGroupTop = slot.groupTop && slot.groupCount > 1;
        if (isGroupTop) {
            appLbl += L" · " + std::to_wstring(slot.groupCount) + L" 条";
        }
        const bool showGroupPill = slot.hovered && !slot.dismissing && isGroupTop;
        const bool showMutePill = slot.hovered && !slot.dismissing && !isGroupTop && !slot.item.appName.empty();
        const bool showPill = showGroupPill || showMutePill;
        if (m_smallLeadFmt) {
            const float appRight = showPill ? (wDip - 98.0f) : (wDip - 86.0f);
            ctx->DrawTextW(appLbl.c_str(), static_cast<UINT32>(appLbl.size()), m_smallLeadFmt.get(),
                           D2D1::RectF(textLeft * s, 8.0f * s, appRight * s, 26.0f * s), subB.get(),
                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        if (showGroupPill) {
            // 组顶悬停胶囊：收起和展开两种状态都提供「全部清除」（与 macOS 一致，展开后组顶仍是整组清除）。
            // 收起入口固定在展开组末尾的「收起」行，不再占用组顶位置。
            const D2D1_RECT_F groupRc = D2D1::RectF((wDip - 94.0f) * s, 8.0f * s, (wDip - 32.0f) * s, 26.0f * s);
            LiquidGlass::DrawGlassPill(ctx, groupRc, 7.0f * s, slot.hoverMute, slot.hoverMute,
                                       D2D1::ColorF(1.0f, 69 / 255.0f, 58 / 255.0f, 0.95f), m_theme.dark, s);
            if (m_smallFmt) {
                ctx->DrawTextW(L"全部清除", 4, m_smallFmt.get(), groupRc, whiteB.get(),
                               D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        } else if (showMutePill) {
            // 悬停卡片时在 × 左侧显示一键「静默应用」胶囊（点击直接加入黑名单，如坚果云等不再弹窗）
            const D2D1_RECT_F muteRc = D2D1::RectF((wDip - 94.0f) * s, 8.0f * s, (wDip - 32.0f) * s, 26.0f * s);
            LiquidGlass::DrawGlassPill(ctx, muteRc, 7.0f * s, slot.hoverMute, slot.hoverMute,
                                       D2D1::ColorF(94 / 255.0f, 92 / 255.0f, 230 / 255.0f, 0.94f), m_theme.dark, s);
            if (m_smallFmt) {
                const wchar_t* muteTxt = L"静默应用";
                ctx->DrawTextW(muteTxt, static_cast<UINT32>(wcslen(muteTxt)), m_smallFmt.get(), muteRc,
                               slot.hoverMute ? whiteB.get() : textB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        } else if (m_smallFmt && !slot.item.timeText.empty()) {
            ctx->DrawTextW(slot.item.timeText.c_str(), static_cast<UINT32>(slot.item.timeText.size()),
                           m_smallFmt.get(),
                           D2D1::RectF((wDip - 86.0f) * s, 8.0f * s, (wDip - 30.0f) * s, 26.0f * s), subB.get(),
                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        if (m_titleFmt && !slot.item.title.empty()) {
            const std::wstring cleanTitle = notif_layout::NormalizePreviewBody(slot.item.title, true);
            ctx->DrawTextW(cleanTitle.c_str(), static_cast<UINT32>(cleanTitle.size()), m_titleFmt.get(),
                           D2D1::RectF(textLeft * s, 26.0f * s, (wDip - 14.0f) * s, 46.0f * s), textB.get(),
                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        if (m_bodyFmt && slot.layoutBodyHeightDip > 0.5f && !slot.cleanBody.empty()) {
            ctx->DrawTextW(slot.cleanBody.c_str(), static_cast<UINT32>(slot.cleanBody.size()), m_bodyFmt.get(),
                           D2D1::RectF(textLeft * s, slot.bodyTopOffsetDip * s, (wDip - 14.0f) * s,
                                       std::min(mainH - 8.0f, slot.bodyTopOffsetDip + slot.layoutBodyHeightDip) * s),
                           subB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }

        // 右上角单条清除按钮 ×
        const float cx = (wDip - 18.0f) * s;
        const float cy = 18.0f * s;
        if (slot.hovered && slot.hoverClose && !slot.dismissing) {
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 9.0f * s, 9.0f * s), redB.get());
        }
        const float d = 3.2f * s;
        ID2D1SolidColorBrush* xb = (slot.hovered && slot.hoverClose && !slot.dismissing) ? whiteB.get() : subB.get();
        ctx->DrawLine(D2D1::Point2F(cx - d, cy - d), D2D1::Point2F(cx + d, cy + d), xb, 1.4f * s);
        ctx->DrawLine(D2D1::Point2F(cx + d, cy - d), D2D1::Point2F(cx - d, cy + d), xb, 1.4f * s);

        // 展开组末尾常驻「收起」行（对应 macOS 的 Show less）：不铺卡片底，只画居中胶囊。
        if (slot.showLessDip > 0.5f && !slot.dismissing) {
            const float pillW = kShowLessPillWDip;
            const float pillH = kShowLessPillHDip;
            const D2D1_RECT_F lessRc =
                D2D1::RectF((wDip - pillW) * 0.5f * s, (mainH + (slot.showLessDip - pillH) * 0.5f) * s,
                            (wDip + pillW) * 0.5f * s, (mainH + (slot.showLessDip + pillH) * 0.5f) * s);
            LiquidGlass::DrawGlassPill(ctx, lessRc, pillH * 0.5f * s, slot.hoverShowLess, slot.hoverShowLess,
                                       D2D1::ColorF(0, 0, 0, 0), m_theme.dark, s);
            if (m_smallFmt) {
                ctx->DrawTextW(L"收起", 2, m_smallFmt.get(), lessRc,
                               slot.hoverShowLess ? whiteB.get() : textB.get(),
                               D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        }
    });
}

void NotificationCenterWindow::ApplyCardSlotTransforms() {
    if (!m_cardsViewport) return;
    const float s = m_dpiScale;
    const float padPx = m_glass.ShadowPadPx();
    const float scrollDip = m_scrollSpring.value;

    for (auto& sl : m_cardSlots) {
        if (!sl.visual) continue;
        float shiftXDip = 0.0f;
        float alpha = 1.0f;
        float sc = 1.0f;
        if (sl.dismissing) {
            const float activeSec = std::max(0.0f, sl.dismissElapsedSec - sl.dismissDelaySec);
            const float t = mathx::Clamp(activeSec / 0.21f, 0.0f, 1.0f);
            const float inv = 1.0f - t;
            const float easeOutCubic = 1.0f - inv * inv * inv;
            shiftXDip = -360.0f * easeOutCubic;
            alpha = 1.0f - easeOutCubic;
            sc = 1.0f - 0.04f * easeOutCubic;
        }
        const float yDip = sl.yDip.value - scrollDip;
        const bool inView = (yDip + sl.cardHeightDip >= NotifTopDip() && yDip <= m_panelHDip + 20.0f);
        sl.visual.IsVisible(inView || sl.dismissing);
        if (inView || sl.dismissing) {
            sl.visual.CenterPoint({static_cast<float>(sl.surfWPx) * 0.5f,
                                   static_cast<float>(sl.surfHPx) * 0.5f, 0.0f});
            sl.visual.Scale({sc, sc, 1.0f});
            sl.visual.Offset({padPx + (14.0f + shiftXDip) * s, padPx + yDip * s, 0.0f});
            sl.visual.Opacity(mathx::Clamp(alpha, 0.0f, 1.0f));
        }
    }
}

void NotificationCenterWindow::Toggle(const std::wstring& quickNote, HMONITOR monitor, float dpiScale,
                                      const Theme& theme, float menuBarHeightDip) {
    if (m_visible && !m_panelClosing) {
        Hide(true);
        return;
    }
    Show(quickNote, monitor, dpiScale, theme, menuBarHeightDip);
}

void NotificationCenterWindow::Show(const std::wstring& quickNote, HMONITOR monitor, float dpiScale,
                                    const Theme& theme, float menuBarHeightDip) {
    if (!m_hwnd) return;
    KillTimer(m_hwnd, kTimerIdleGpuTrim);
    HideBannerImmediate();

    m_note = quickNote;
    m_theme = theme;
    m_dpiScale = std::max(1.0f, dpiScale);
    m_editingNote = false;
    m_hasDetail = false;
    m_clearAllExpanded = false;
    m_panelClosing = false;
    m_panelCloseSec = 0.0f;
    m_panelTextEdit = 0;
    m_panelPointerOver = false;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    m_calYear = st.wYear;
    m_calMonth = st.wMonth;
    m_metrics = m_metricsSampler.SampleMetrics();
    RefreshNotifications(true);

    HMONITOR mon = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        mi.rcMonitor = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        mi.rcWork = mi.rcMonitor;
    }

    const float monHDip = static_cast<float>(mi.rcMonitor.bottom - mi.rcMonitor.top) / m_dpiScale;
    // 整屏高：卡片顶紧贴菜单栏下沿（打开时传入当前菜单栏高度，竖向菜单栏则为 0），底边贴到屏幕底部
    const float topDip = std::max(0.0f, menuBarHeightDip);
    m_panelHDip = std::max(320.0f, monHDip - topDip);

    // 卡片宽度额外多出一个圆角半径，右缘贴屏幕右边后右侧圆角落在屏幕外，视觉上只剩左侧圆角
    m_glass.ConfigureCard(kPanelW + kPanelCornerDip, m_panelHDip, kShadowPad, kPanelCornerDip, m_dpiScale,
                          m_theme, 48.0f, m_theme.dark ? 0.56f : 0.62f);
    m_glass.SetCardBackgroundVisible(kPanelShowGlassBackground);
    m_panelConfigured = true;
    EnsurePanelFormats();

    const float padPx = m_glass.ShadowPadPx();
    if (m_cardsClip) {
        m_cardsClip.LeftInset(padPx + 12.0f * m_dpiScale);
        m_cardsClip.TopInset(padPx + NotifTopDip() * m_dpiScale);
        m_cardsClip.RightInset(padPx + 12.0f * m_dpiScale);
        m_cardsClip.BottomInset(padPx);  // 流式布局：通知卡片可一直滚到面板底（组件在其下方接续）
    }
    // 每次打开面板都从顶部开始展示；通知组默认全部收起
    m_expandedGroups.clear();
    m_scrollSpring.Snap(0.0f);
    m_scrollingAnim = false;
    m_widgetDragCandidate = false;
    m_widgetDragging = false;
    m_widgetDragIndex = -1;

    // macOS 形态：卡片右缘贴屏幕右边（右侧多出的圆角半径落在屏幕外），底边贴屏幕底部；
    // 窗口本身可以超出显示器右下边界。这里只夹住左/上边界，防止超低分辨率下整体跑出屏幕。
    const int minLeft = static_cast<int>(mi.rcMonitor.left);
    const int edgeClipPx = static_cast<int>(std::lround(kPanelCornerDip * m_dpiScale));
    int left = static_cast<int>(mi.rcMonitor.right) + edgeClipPx - m_glass.WindowWidthPx() +
               static_cast<int>(padPx);
    left = std::max(left, minLeft);

    const int minTop = static_cast<int>(mi.rcMonitor.top);
    int top = static_cast<int>(mi.rcMonitor.top) + static_cast<int>(std::lround(topDip * m_dpiScale)) -
              static_cast<int>(padPx);
    top = std::max(top, minTop);

    SyncCardSlots(true);
    Redraw();

    // 240Hz 纯 GPU 硬件弹性弹入（0 次 SetWindowPos 移动）
    m_panelSlide.Snap(0.0f);
    m_panelSlide.target = 1.0f;
    m_panelAnimating = true;
    m_glass.SetCardTransform(kPanelSlideDip * m_dpiScale, 0.0f, 0.97f, 0.0f);

    m_visible = true;
    SetWindowPos(m_hwnd, HWND_TOPMOST, left, top, m_glass.WindowWidthPx(), m_glass.WindowHeightPx(),
                 SWP_SHOWWINDOW);
    SetForegroundWindow(m_hwnd);
    SetTimer(m_hwnd, kTimerTick, 1000, nullptr);
    WakeAnimLoop();
}

void NotificationCenterWindow::FinishHideImmediate() {
    m_visible = false;
    m_panelClosing = false;
    m_panelAnimating = false;
    m_panelPointerOver = false;
    m_scrollingAnim = false;
    m_editingNote = false;
    if (m_panelTextEdit) {
        if (m_panelWidgetsTextCommit) m_panelWidgetsTextCommit(false);
        m_panelTextEdit = 0;
        if (m_hwnd) {
            const LONG_PTR ex = GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE);
            SetWindowLongPtrW(m_hwnd, GWL_EXSTYLE, ex | static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
        }
    }
    m_hasDetail = false;
    m_contextMenuOpen = false;
    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerTick);
        ShowWindow(m_hwnd, SW_HIDE);
        SetTimer(m_hwnd, kTimerIdleGpuTrim, 12000, nullptr);
    }
    m_glass.SetCardTransform(0.0f, 0.0f, 1.0f, 0.0f);
    // 常驻保留面板主 GPU Surface，下次弹开 <0.4ms 瞬出不重建！仅清理已滑出的临时卡片槽
    m_cardSlots.erase(
        std::remove_if(m_cardSlots.begin(), m_cardSlots.end(), [](const CardVisualSlot& s) { return s.dismissing; }),
        m_cardSlots.end());
}

void NotificationCenterWindow::SetContextMenuOpen(bool open) {
    m_contextMenuOpen = open;
    if (open || !m_hwnd || m_panelTextEdit != 0) return;
    // 菜单关闭后若不在文本编辑态，恢复面板「不抢焦点」属性（面板默认 WS_EX_NOACTIVATE）
    const LONG_PTR ex = GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(m_hwnd, GWL_EXSTYLE, ex | static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
    // 若菜单关闭时前台已不属于本进程，说明用户点击了面板外部：补一次「失焦即隐藏」，
    // 因为菜单开着期间面板的 WA_INACTIVE 被抑制，之后系统不会再补发。
    HWND fg = GetForegroundWindow();
    DWORD fgPid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fgPid);
    // 菜单关闭的瞬间焦点可能还没切回本进程，不能只看前台 PID：只要光标还落在面板上
    // （例如在另一张通知上再次右键打开新菜单），就保持面板打开；只有点在面板外才补隐藏。
    bool cursorOverPanel = false;
    POINT pt{};
    RECT wr{};
    if (GetCursorPos(&pt) && GetWindowRect(m_hwnd, &wr)) {
        cursorOverPanel = PtInRect(&wr, pt) != FALSE;
    }
    if (fgPid != GetCurrentProcessId() && !cursorOverPanel && m_visible && !m_panelClosing) Hide(true);
}

void NotificationCenterWindow::Hide(bool animate) {
    if (!m_visible) return;
    if (!animate || !m_hwnd) {
        FinishHideImmediate();
        return;
    }
    if (m_panelClosing) return;
    m_panelClosing = true;
    m_panelAnimating = true;
    m_panelCloseSec = 0.0f;
    m_editingNote = false;
    KillTimer(m_hwnd, kTimerTick);
    WakeAnimLoop();
}

void NotificationCenterWindow::SyncQuickNote(const std::wstring& quickNote) {
    m_note = quickNote;
    m_noteEdit.ResetToEnd(m_note.size());
    m_noteImeComp.clear();
    if (m_visible) Redraw();
}

void NotificationCenterWindow::ShowBanner(const SystemNotificationItem& item, HMONITOR monitor, float dpiScale,
                                          const Theme& theme) {
    if (!m_bannerHwnd || (m_visible && !m_panelClosing)) return;
    // UX-20：连续弹出多条实时横幅时自动排队（上限 4 条），避免后一条瞬间冲掉用户正在看的前一条通知
    if (m_bannerVisible) {
        if (m_bannerItem.id == item.id && m_bannerItem.title == item.title && m_bannerItem.body == item.body) {
            return;
        }
        for (const auto& q : m_bannerQueue) {
            if (q.item.id == item.id && q.item.title == item.title && q.item.body == item.body) return;
        }
        if (m_bannerQueue.size() >= 4) m_bannerQueue.pop_front();
        m_bannerQueue.push_back({item, monitor, dpiScale, theme});
        return;
    }
    ShowBannerInternal(item, monitor, dpiScale, theme);
}

void NotificationCenterWindow::ShowBannerInternal(const SystemNotificationItem& item, HMONITOR monitor, float dpiScale,
                                                  const Theme& theme) {
    if (!m_bannerHwnd || (m_visible && !m_panelClosing)) return;
    if (m_bannerExitExpanded) {
        LONG_PTR ex = GetWindowLongPtrW(m_bannerHwnd, GWL_EXSTYLE);
        if ((ex & WS_EX_TRANSPARENT) != 0) {
            SetWindowLongPtrW(m_bannerHwnd, GWL_EXSTYLE, ex & ~WS_EX_TRANSPARENT);
        }
        m_bannerExitExpanded = false;
    }

    m_bannerItem = item;
    m_theme = theme;
    m_dpiScale = std::max(1.0f, dpiScale);
    m_bannerHoverClose = false;
    m_bannerPointerOver = false;

    m_bannerGlass.ConfigureCard(kBannerW, kBannerH, kBannerPad, 20.0f, m_dpiScale, m_theme, 30.0f,
                                m_theme.dark ? 0.40f : 0.54f);
    m_bannerConfigured = true;
    EnsureBannerFormats();

    HMONITOR mon = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        mi.rcMonitor = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    }

    const int padPx = static_cast<int>(m_bannerGlass.ShadowPadPx());
    m_bannerTargetLeftPx =
        mi.rcMonitor.right - m_bannerGlass.WindowWidthPx() + padPx - static_cast<int>(12.0f * m_dpiScale);
    m_bannerTargetTopPx = mi.rcMonitor.top + static_cast<int>(34.0f * m_dpiScale) - padPx;

    m_bannerPhase = BannerAnimPhase::Entering;
    m_bannerExitSec = 0.0f;
    m_bannerSlide.Snap(0.0f);
    m_bannerSlide.target = 1.0f;

    RedrawBanner();

    // 窗口一次性定位到目标位置（向右扩到屏幕最右缘），后续 240Hz 弹出全程 0 次 SetWindowPos、0 次重绘！
    const int winW = std::max(m_bannerGlass.WindowWidthPx(), static_cast<int>(mi.rcMonitor.right - m_bannerTargetLeftPx));
    m_bannerGlass.SetCardTransform(210.0f * m_dpiScale, 0.0f, 0.94f, 0.0f);
    SetWindowPos(m_bannerHwnd, HWND_TOPMOST, m_bannerTargetLeftPx, m_bannerTargetTopPx,
                 winW, m_bannerGlass.WindowHeightPx(),
                 SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
    SetTimer(m_bannerHwnd, kTimerBannerAutoHide, 5200, nullptr);
    if (m_hwnd) KillTimer(m_hwnd, kTimerIdleGpuTrim);
    m_bannerVisible = true;
    WakeAnimLoop();
}

void NotificationCenterWindow::HideBannerImmediate() {
    if (!m_bannerVisible && m_bannerPhase == BannerAnimPhase::None) return;
    m_bannerVisible = false;
    m_bannerPointerOver = false;
    m_bannerPhase = BannerAnimPhase::None;
    m_bannerExitSec = 0.0f;
    if (m_bannerHwnd) {
        KillTimer(m_bannerHwnd, kTimerBannerAutoHide);
        if (m_bannerExitExpanded) {
            LONG_PTR ex = GetWindowLongPtrW(m_bannerHwnd, GWL_EXSTYLE);
            if ((ex & WS_EX_TRANSPARENT) != 0) {
                SetWindowLongPtrW(m_bannerHwnd, GWL_EXSTYLE, ex & ~WS_EX_TRANSPARENT);
            }
            m_bannerExitExpanded = false;
        }
        ShowWindow(m_bannerHwnd, SW_HIDE);
    }
    m_bannerGlass.SetCardTransform(0.0f, 0.0f, 1.0f, 0.0f);
    // 常驻保留横幅 GPU Surface（不调 ReleaseSurfaces），下条通知弹出首帧 0 掉帧！
}

void NotificationCenterWindow::HideBanner(bool animate) {
    if (!m_bannerVisible) return;
    if (!animate || !m_bannerHwnd) {
        HideBannerImmediate();
        return;
    }
    if (m_bannerPhase == BannerAnimPhase::ExitingLeft) return;
    m_bannerPointerOver = false;
    m_bannerPhase = BannerAnimPhase::ExitingLeft;
    m_bannerExitSec = 0.0f;
    KillTimer(m_bannerHwnd, kTimerBannerAutoHide);

    // 一次性左扩滑出轨道 + 加 WS_EX_TRANSPARENT 穿透点击，随后整个 240Hz 左滑清除 0 次 SetWindowPos！
    const int trackPx = static_cast<int>(std::lround(kBannerExitTrackDip * m_dpiScale));
    LONG_PTR ex = GetWindowLongPtrW(m_bannerHwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_TRANSPARENT) == 0) {
        SetWindowLongPtrW(m_bannerHwnd, GWL_EXSTYLE, ex | WS_EX_TRANSPARENT);
    }
    m_bannerExitExpanded = true;
    m_bannerGlass.SetCardTransform(static_cast<float>(trackPx), 0.0f, 1.0f, 1.0f);
    SetWindowPos(m_bannerHwnd, nullptr, m_bannerTargetLeftPx - trackPx, m_bannerTargetTopPx,
                 m_bannerGlass.WindowWidthPx() + trackPx, m_bannerGlass.WindowHeightPx(),
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    WakeAnimLoop();
}

bool NotificationCenterWindow::Step(float dt) {
    const float clampedDt = mathx::Clamp(dt, 0.0005f, 0.033f);
    bool active = false;

    // 1. 右上角实时通知横幅 240Hz 零重绘动画
    if (m_bannerVisible && m_bannerHwnd) {
        if (m_bannerPhase == BannerAnimPhase::Entering) {
            const SpringParams sp = SpringParams::FromResponse(0.22f, 0.86f);
            const bool moving = m_bannerSlide.Step(clampedDt, sp, 0.0008f);
            const float v = mathx::Clamp(m_bannerSlide.value, 0.0f, 1.0f);
            const float dxPx = 210.0f * (1.0f - m_bannerSlide.value) * m_dpiScale;
            m_bannerGlass.SetCardTransform(dxPx, 0.0f, 0.94f + 0.06f * v, v);
            if (!moving) {
                m_bannerPhase = BannerAnimPhase::Idle;
                m_bannerGlass.SetCardTransform(0.0f, 0.0f, 1.0f, 1.0f);
            } else {
                active = true;
            }
        } else if (m_bannerPhase == BannerAnimPhase::ExitingLeft) {
            m_bannerExitSec += clampedDt;
            const float t = mathx::Clamp(m_bannerExitSec / 0.22f, 0.0f, 1.0f);
            if (t >= 1.0f) {
                HideBannerImmediate();
                if (!m_bannerQueue.empty() && !(m_visible && !m_panelClosing)) {
                    PendingBanner next = std::move(m_bannerQueue.front());
                    m_bannerQueue.pop_front();
                    ShowBannerInternal(next.item, next.monitor, next.dpiScale, next.theme);
                    active = true;
                }
            } else {
                const float inv = 1.0f - t;
                const float ease = 1.0f - inv * inv * inv;
                const float trackPx = std::round(kBannerExitTrackDip * m_dpiScale);
                const float curX = trackPx * (1.0f - ease);
                m_bannerGlass.SetCardTransform(curX, 0.0f, 1.0f - 0.045f * ease, 1.0f - ease);
                active = true;
            }
        }
    }

    // 2. 通知中心面板弹出/收起 240Hz 零重绘动画
    if (m_visible && m_hwnd) {
        if (m_panelClosing) {
            m_panelCloseSec += clampedDt;
            const float t = mathx::Clamp(m_panelCloseSec / 0.16f, 0.0f, 1.0f);
            if (t >= 1.0f) {
                FinishHideImmediate();
                return active;
            }
            const float ease = t * t * (3.0f - 2.0f * t);
            m_glass.SetCardTransform(kPanelSlideDip * ease * m_dpiScale, 0.0f, 1.0f - 0.03f * ease, 1.0f - ease);
            active = true;
        } else if (m_panelAnimating) {
            const SpringParams sp = SpringParams::FromResponse(0.20f, 0.88f);
            const bool moving = m_panelSlide.Step(clampedDt, sp, 0.0008f);
            const float v = mathx::Clamp(m_panelSlide.value, 0.0f, 1.0f);
            m_glass.SetCardTransform(kPanelSlideDip * (1.0f - m_panelSlide.value) * m_dpiScale, 0.0f,
                                     0.97f + 0.03f * v, v);
            if (!moving) {
                m_panelAnimating = false;
                m_glass.SetCardTransform(0.0f, 0.0f, 1.0f, 1.0f);
            } else {
                active = true;
            }
        }

        // 3. 通知 + 组件共用一条滚动偏移（流式布局）：滚轮惯性统一推进；有组件时按帧重绘外壳层
        bool scrollMoving = false;
        if (m_scrollingAnim) {
            const SpringParams scrSp = SpringParams::FromResponse(0.14f, 0.92f);
            const bool sMov = m_scrollSpring.Step(clampedDt, scrSp, 0.25f);
            if (!sMov) {
                m_scrollSpring.Snap(m_scrollSpring.target);
                m_scrollingAnim = false;
                scrollMoving = true;  // 最后一帧仍在吸附，需要把卡片变换同步到最终位置
            } else {
                scrollMoving = true;
            }
            if (scrollMoving) {
                if (HasPanelWidgets() && !m_hasDetail) Redraw();
            }
            if (sMov) active = true;
        }

        // 4. 通知卡片 240Hz 零重绘动画（单条/瀑布流左滑清除 + 剩余卡片丝滑上移补位）
        if (!m_hasDetail && !m_cardSlots.empty()) {
            const SpringParams ySp = SpringParams::FromResponse(0.20f, 0.86f);
            bool cardsMoving = false;
            bool removedAny = false;
            for (auto it = m_cardSlots.begin(); it != m_cardSlots.end();) {
                if (it->dismissing) {
                    it->dismissElapsedSec += clampedDt;
                    if (it->dismissElapsedSec >= it->dismissDelaySec + 0.21f) {
                        if (m_cardsViewport && it->visual) {
                            m_cardsViewport.Children().Remove(it->visual);
                        }
                        it = m_cardSlots.erase(it);
                        removedAny = true;
                        continue;
                    }
                    cardsMoving = true;
                } else {
                    if (it->yDip.Step(clampedDt, ySp, 0.20f)) {
                        cardsMoving = true;
                    }
                }
                ++it;
            }

            if (cardsMoving || removedAny || scrollMoving) {
                ApplyCardSlotTransforms();
                if (removedAny && m_cardSlots.empty()) {
                    if (m_cardsViewport) m_cardsViewport.IsVisible(false);
                    Redraw();  // 仅在最后一张彻底滑出变空时画 1 次空态提示
                }
            }
            active |= cardsMoving;
        }
    }

    return active;
}

void NotificationCenterWindow::RedrawBanner() {
    const float s = m_dpiScale;
    const float wPx = m_bannerGlass.CardWidthPx();
    const float hPx = m_bannerGlass.CardHeightPx();
    const float rPx = std::round(20.0f * s);

    IconBitmap appIcon;
    ResolveNotificationIcon(m_bannerItem, appIcon);

    m_bannerGlass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        LiquidGlass::DrawGlassShell(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, m_theme.dark, s);

        winrt::com_ptr<ID2D1SolidColorBrush> textB, subB, closeBg;
        ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
        D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
        sc.a *= 0.68f;
        ctx->CreateSolidColorBrush(sc, subB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.22f) : D2D1::ColorF(0, 0, 0, 0.14f), closeBg.put());

        // 左侧 40×40 DIP 真实圆角应用图标（0 阻塞两级提取，替代旧版硬编码蓝色铃铛）
        const D2D1_RECT_F iconRc = D2D1::RectF(14.0f * s, 21.0f * s, 54.0f * s, 61.0f * s);
        DrawNotificationAppIcon(ctx, appIcon, m_bannerItem.appName, iconRc, 10.5f * s, m_theme.dark, s,
                                m_bannerBadgeFmt.get());

        // 应用名 + 标题 + 正文（单行清洗并强制裁剪，杜绝长邮件换行越界）
        const std::wstring appHdr =
            (m_bannerItem.appName.empty() ? L"系统通知" : m_bannerItem.appName) + L" · 刚刚";
        if (m_bannerBodyFmt) {
            ctx->DrawTextW(appHdr.c_str(), static_cast<UINT32>(appHdr.size()), m_bannerBodyFmt.get(),
                           D2D1::RectF(64.0f * s, 12.0f * s, (kBannerW - 36.0f) * s, 29.0f * s), subB.get(),
                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        const std::wstring title =
            m_bannerItem.title.empty() ? L"新消息" : notif_layout::NormalizePreviewBody(m_bannerItem.title, true);
        if (m_bannerTitleFmt) {
            ctx->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), m_bannerTitleFmt.get(),
                           D2D1::RectF(64.0f * s, 30.0f * s, (kBannerW - 22.0f) * s, 50.0f * s), textB.get(),
                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        if (m_bannerBodyFmt && !m_bannerItem.body.empty()) {
            const std::wstring cleanBody = notif_layout::NormalizePreviewBody(m_bannerItem.body, true);
            ctx->DrawTextW(cleanBody.c_str(), static_cast<UINT32>(cleanBody.size()),
                           m_bannerBodyFmt.get(),
                           D2D1::RectF(64.0f * s, 50.0f * s, (kBannerW - 18.0f) * s, 74.0f * s), subB.get(),
                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }

        // 右上角关闭按钮 ×
        const float cx = (kBannerW - 18.0f) * s;
        const float cy = 18.0f * s;
        if (m_bannerHoverClose) {
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 9.0f * s, 9.0f * s), closeBg.get());
        }
        const float d = 3.5f * s;
        ctx->DrawLine(D2D1::Point2F(cx - d, cy - d), D2D1::Point2F(cx + d, cy + d), subB.get(), 1.4f * s);
        ctx->DrawLine(D2D1::Point2F(cx + d, cy - d), D2D1::Point2F(cx - d, cy + d), subB.get(), 1.4f * s);
    });
}

void NotificationCenterWindow::Redraw() {
    const float s = m_dpiScale;
    const float wPx = m_glass.CardWidthPx();
    const float hPx = m_glass.CardHeightPx();
    const float rPx = std::round(kPanelCornerDip * s);

    const bool showCardsLayer = (!m_hasDetail && !m_cardSlots.empty());
    if (m_cardsViewport) {
        m_cardsViewport.IsVisible(showCardsLayer);
    }

    IconBitmap detailIcon;
    if (m_hasDetail) {
        ResolveNotificationIcon(m_detailItem, detailIcon);
    }

    // 组件区不再单独滚动：与通知共用面板列的统一滚动偏移（见 WidgetsTopDip）
    const float widgetContentH = WidgetsContentHeightDip();

    m_glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        winrt::com_ptr<ID2D1SolidColorBrush> outerB, innerB, cardBg, cardHover, textB, subB, accentB, redB,
            whiteB, baseBg;
        ctx->CreateSolidColorBrush(m_theme.outerBorder.ToD2D(), outerB.put());
        ctx->CreateSolidColorBrush(m_theme.innerTop.ToD2D(), innerB.put());
        ctx->CreateSolidColorBrush(CardFallbackTint(m_theme.dark, m_cardOpacity), baseBg.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.08f) : D2D1::ColorF(0, 0, 0, 0.055f), cardBg.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.095f), cardHover.put());
        ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
        D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
        sc.a *= 0.64f;
        ctx->CreateSolidColorBrush(sc, subB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.94f), accentB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 69 / 255.0f, 58 / 255.0f, 0.95f), redB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), whiteB.put());

        if (kPanelShowGlassBackground) {
            LiquidGlass::DrawGlassShell(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, m_theme.dark, s);
        }

        // 顶部只剩通知卡片列表：不再绘制标题行与右上角清除按钮，卡片直接从顶部 14 DIP 开始

        {
            if (m_hasDetail) {
                const D2D1_RECT_F backBtn = D2D1::RectF(14.0f * s, 134.0f * s, 108.0f * s, 162.0f * s);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(backBtn, 8.0f * s, 8.0f * s), cardHover.get());
                if (m_centerFmt) {
                    const wchar_t* bk = L"← 返回列表";
                    ctx->DrawTextW(bk, static_cast<UINT32>(wcslen(bk)), m_centerFmt.get(), backBtn, textB.get());
                }
                const D2D1_RECT_F jumpBtn =
                    D2D1::RectF(114.0f * s, 134.0f * s, (kPanelW - 116.0f) * s, 162.0f * s);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(jumpBtn, 8.0f * s, 8.0f * s), accentB.get());
                if (m_centerFmt) {
                    const wchar_t* jp = L"定位对应窗口 ↗";
                    ctx->DrawTextW(jp, static_cast<UINT32>(wcslen(jp)), m_centerFmt.get(), jumpBtn, whiteB.get());
                }
                const D2D1_RECT_F delBtn =
                    D2D1::RectF((kPanelW - 110.0f) * s, 134.0f * s, (kPanelW - 14.0f) * s, 162.0f * s);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(delBtn, 8.0f * s, 8.0f * s), redB.get());
                if (m_centerFmt) {
                    const wchar_t* dl = L"清除此通知";
                    ctx->DrawTextW(dl, static_cast<UINT32>(wcslen(dl)), m_centerFmt.get(), delBtn, whiteB.get());
                }

                const D2D1_RECT_F detailCard =
                    D2D1::RectF(14.0f * s, 172.0f * s, (kPanelW - 14.0f) * s, (m_panelHDip - 16.0f) * s);
                if (!kPanelShowGlassBackground && m_cardOpacity > 0.001f) {
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(detailCard, 12.0f * s, 12.0f * s),
                                              baseBg.get());
                }
                if (m_cardOpacity > 0.001f) {
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(detailCard, 12.0f * s, 12.0f * s),
                                              cardBg.get());
                }

                // 详情页顶部真实圆角应用图标 (28×28 DIP)
                const D2D1_RECT_F detIcoRc = D2D1::RectF(26.0f * s, 182.0f * s, 54.0f * s, 210.0f * s);
                DrawNotificationAppIcon(ctx, detailIcon, m_detailItem.appName, detIcoRc, 7.5f * s, m_theme.dark, s,
                                        m_badgeFmt.get());

                const std::wstring meta =
                    (m_detailItem.appName.empty() ? L"系统通知" : m_detailItem.appName) + L"  ·  " +
                    m_detailItem.timeText;
                if (m_smallLeadFmt) {
                    ctx->DrawTextW(meta.c_str(), static_cast<UINT32>(meta.size()), m_smallLeadFmt.get(),
                                   D2D1::RectF(62.0f * s, 186.0f * s, (kPanelW - 112.0f) * s, 206.0f * s),
                                   accentB.get());
                }
                if (!m_detailItem.appName.empty()) {
                    const D2D1_RECT_F detailMuteBtn =
                        D2D1::RectF((kPanelW - 106.0f) * s, 182.0f * s, (kPanelW - 24.0f) * s, 206.0f * s);
                    LiquidGlass::DrawGlassPill(ctx, detailMuteBtn, 7.0f * s, false, false,
                                               D2D1::ColorF(94 / 255.0f, 92 / 255.0f, 230 / 255.0f, 0.94f),
                                               m_theme.dark, s);
                    if (m_smallFmt) {
                        const wchar_t* dm = L"静默此应用";
                        ctx->DrawTextW(dm, static_cast<UINT32>(wcslen(dm)), m_smallFmt.get(), detailMuteBtn,
                                       textB.get());
                    }
                }
                if (m_titleFmt) {
                    ctx->DrawTextW(m_detailItem.title.c_str(), static_cast<UINT32>(m_detailItem.title.size()),
                                   m_titleFmt.get(),
                                   D2D1::RectF(26.0f * s, 218.0f * s, (kPanelW - 26.0f) * s, 244.0f * s),
                                   textB.get());
                }
                if (m_bodyFmt) {
                    const std::wstring body =
                        m_detailItem.body.empty() ? L"（该通知无附加正文）" : m_detailItem.body;
                    ctx->DrawTextW(body.c_str(), static_cast<UINT32>(body.size()), m_bodyFmt.get(),
                                   D2D1::RectF(26.0f * s, 250.0f * s, (kPanelW - 26.0f) * s,
                                               (m_panelHDip - 28.0f) * s),
                                   textB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
            } else if (m_cardSlots.empty()) {
                // 无通知时不画空态占位卡：面板内组件直接顶到列表起点；
                // 只有面板内也没有组件时，才用两行文字说明当前状态（不占布局高度）。
                if (!HasPanelWidgets()) {
                    const float emptyTop = NotifTopDip();
                    if (m_centerFmt) {
                        const wchar_t* e1 =
                            (m_dndEnabled || m_quietHoursActive) ? L"已开启通知免打扰 / 静默时段" : L"暂无未读系统通知";
                        ctx->DrawTextW(e1, static_cast<UINT32>(wcslen(e1)), m_centerFmt.get(),
                                       D2D1::RectF(24.0f * s, (emptyTop + 32.0f) * s, (kPanelW - 24.0f) * s,
                                                   (emptyTop + 58.0f) * s),
                                       textB.get());
                    }
                    if (m_smallFmt) {
                        const wchar_t* e2 =
                            (m_dndEnabled || m_quietHoursActive)
                                ? L"免打扰期间已暂停右上角横幅与图标弹跳提醒"
                                : L"MacDock 会实时接管并展示 Windows 系统通知";
                        ctx->DrawTextW(e2, static_cast<UINT32>(wcslen(e2)), m_smallFmt.get(),
                                       D2D1::RectF(28.0f * s, (emptyTop + 64.0f) * s, (kPanelW - 28.0f) * s,
                                                   (emptyTop + 124.0f) * s),
                                       subB.get());
                    }
                }
            }
            // 有通知卡片时全部交由独立 GPU 卡片层 m_cardsViewport 渲染，本外壳层 0 卡片重绘！
        }
        // 3. 面板内小组件网格（仅绘制被配置为「面板」的小组件；通知在上、组件紧跟其后，共用列滚动偏移）
        if (HasPanelWidgets() && !m_hasDetail) {
            const float availW = kPanelW - 28.0f;
            const float wx = 14.0f;
            const float wyTop = std::max(NotifTopDip(), WidgetsTopDip());
            const float wyBot = std::min(WidgetsBottomDip(), WidgetsTopDip() + widgetContentH);
            if (m_panelWidgetsDraw && wyBot > wyTop + 4.0f) {
                ctx->PushAxisAlignedClip(
                    D2D1::RectF(wx * s, wyTop * s, (wx + availW) * s, wyBot * s),
                    D2D1_ANTIALIAS_MODE_ALIASED);
                m_panelWidgetsDraw(ctx, wx, WidgetsTopDip(), availW, 0.0f);
                ctx->PopAxisAlignedClip();
            }
        }
    });
}

LRESULT CALLBACK NotificationCenterWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    NotificationCenterWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<NotificationCenterWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<NotificationCenterWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK NotificationCenterWindow::BannerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    NotificationCenterWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<NotificationCenterWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<NotificationCenterWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleBannerMessage(hwnd, msg, wParam, lParam)
                : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT NotificationCenterWindow::HandleBannerMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == kMsgNotifIconReady) {
        if (m_bannerVisible && m_bannerPhase != BannerAnimPhase::ExitingLeft) {
            RedrawBanner();
        }
        return 0;
    }

    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_IME_SETCONTEXT:
            return 0;

        case WM_TIMER:
            if (wParam == kTimerBannerAutoHide) {
                if (!m_bannerPointerOver) HideBanner(true);
            }
            return 0;

        case WM_MOUSEMOVE: {
            if (!m_bannerPointerOver) {
                m_bannerPointerOver = true;
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
            }
            const float padDip = m_bannerGlass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            const bool hc = (lx >= kBannerW - 30.0f && lx <= kBannerW - 6.0f && ly >= 6.0f && ly <= 30.0f);
            if (hc != m_bannerHoverClose) {
                m_bannerHoverClose = hc;
                RedrawBanner();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            // 无论动画处于何阶段都必须无条件清零 m_bannerPointerOver，防止指针状态泄漏永久卡死后续横幅排队与自动隐藏！
            m_bannerPointerOver = false;
            if (m_bannerHoverClose) {
                m_bannerHoverClose = false;
                if (m_bannerVisible) RedrawBanner();
            }
            if (m_bannerVisible && m_bannerPhase == BannerAnimPhase::Idle) {
                SetTimer(hwnd, kTimerBannerAutoHide, 2200, nullptr);
            }
            return 0;

        case WM_LBUTTONUP: {
            const float padDip = m_bannerGlass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            const bool hc = (lx >= kBannerW - 30.0f && lx <= kBannerW - 6.0f && ly >= 6.0f && ly <= 30.0f);
            const SystemNotificationItem clicked = m_bannerItem;
            HideBanner(true);
            if (!hc && m_onActivateItem) m_onActivateItem(clicked);
            return 0;
        }

        case WM_RBUTTONUP: {
            KillTimer(hwnd, kTimerBannerAutoHide);
            const SystemNotificationItem target = m_bannerItem;
            HMENU menu = CreatePopupMenu();
            if (menu) {
                if (!target.appName.empty()) {
                    const std::wstring muteLbl = L"静默「" + target.appName + L"」的所有通知";
                    AppendMenuW(menu, MF_STRING, 101, muteLbl.c_str());
                }
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(menu, MF_STRING, 103, L"关闭此条横幅");
                POINT pt{};
                GetCursorPos(&pt);
                SetForegroundWindow(hwnd);
                const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y,
                                                0, hwnd, nullptr);
                DestroyMenu(menu);
                if (cmd == 101 && !target.appName.empty()) {
                    HideBanner(true);
                    if (m_onMuteApp) m_onMuteApp(target.appName);
                } else if (cmd == 103) {
                    HideBanner(true);
                } else if (m_bannerVisible) {
                    SetTimer(hwnd, kTimerBannerAutoHide, 2800, nullptr);
                }
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT NotificationCenterWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == kMsgNotifIconReady) {
        if (m_visible && !m_panelClosing) {
            if (m_hasDetail) {
                Redraw();
            } else {
                for (auto& sl : m_cardSlots) {
                    if (!sl.dismissing) RedrawSingleCardSlot(sl);
                }
            }
        }
        return 0;
    }

    switch (msg) {
        case WM_ACTIVATE: {
            const bool menuVisible = m_contextMenuOpen || (m_contextMenuVisibleQuery && m_contextMenuVisibleQuery());
            if (LOWORD(wParam) == WA_INACTIVE && !menuVisible) Hide(true);
            return 0;
        }

        case WM_LBUTTONDOWN: {
            // 记录面板组件区按下点，供拖拽排序使用（未超过阈值则按普通点击在 WM_LBUTTONUP 处理）
            m_widgetDragCandidate = false;
            m_widgetDragging = false;
            m_widgetDragIndex = -1;
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            if (!m_hasDetail && m_panelWidgetsHit && InWidgetRegion(ly)) {
                const float wx = 14.0f;
                const float availW = kPanelW - 28.0f;
                const int idx = m_panelWidgetsHit(lx - wx, ly - WidgetsTopDip(), availW, 0.0f);
                if (idx >= 0 && m_panelWidgetsMove) {
                    m_widgetDragCandidate = true;
                    m_widgetDragIndex = idx;
                    m_widgetDragStartYDip = ly;
                    GetCursorPos(&m_widgetDragStartScreen);
                    SetCapture(hwnd);
                }
            }
            break;
        }

        case WM_TIMER:
            if (wParam == kTimerIdleGpuTrim) {
                KillTimer(hwnd, kTimerIdleGpuTrim);
                if (!m_visible && !m_bannerVisible && m_bannerPhase == BannerAnimPhase::None) {
                    InvalidateGpuResources();
                }
                return 0;
            }
            if (wParam == kTimerTick && m_visible && !m_panelClosing) {
                // 240Hz 卡片清除/补位动画进行中不打断帧率，等动画静止再刷新秒钟和列表
                if (IsAnimating()) return 0;
                m_metrics = m_metricsSampler.SampleMetrics();
                if (!m_hasDetail) {
                    const size_t prevCnt = m_items.size();
                    const uint64_t prevHeadId = m_items.empty() ? 0 : m_items.front().id;
                    RefreshNotifications(false);
                    const uint64_t nextHeadId = m_items.empty() ? 0 : m_items.front().id;
                    if (m_items.size() != prevCnt || nextHeadId != prevHeadId) {
                        SyncCardSlots(false);
                        WakeAnimLoop();
                    }
                }
                // 面板内组件实时数据：打开期间持续拉取（CPU/内存/电池/媒体/航空/日历等），不再停留打开瞬间的快照
                if (HasPanelWidgets() && m_panelWidgetsRefresh) {
                    m_panelWidgetsRefresh();
                }
                Redraw();
            }
            return 0;

        case WM_MOUSEWHEEL: {
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            if (!m_hasDetail && (!m_cardSlots.empty() || HasPanelWidgets())) {
                // 通知与组件在一条列里：滚轮统一推进同一个偏移，越过通知就滚到组件
                m_scrollSpring.target = mathx::Clamp(m_scrollSpring.target - (delta > 0 ? 54.0f : -54.0f), 0.0f,
                                                     std::max(0.0f, m_maxScrollDip));
                m_scrollingAnim = true;
                WakeAnimLoop();
            }
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (!m_panelPointerOver) {
                m_panelPointerOver = true;
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
            }
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            // 面板组件拖拽排序：超过阈值后按光标所在卡片实时就地移动
            if (m_widgetDragCandidate) {
                const float dyDip = ly - m_widgetDragStartYDip;
                if (!m_widgetDragging && (dyDip > 5.0f || dyDip < -5.0f)) {
                    m_widgetDragging = true;
                }
                if (m_widgetDragging && m_panelWidgetsHit && m_panelWidgetsMove) {
                    const float wx = 14.0f;
                    const float availW = kPanelW - 28.0f;
                    float hy = ly;
                    const float wTop = WidgetsTopDip();
                    const float wBot = std::min(WidgetsBottomDip(), wTop + WidgetsContentHeightDip());
                    if (hy < wTop + 1.0f) hy = wTop + 1.0f;
                    if (hy > wBot - 1.0f) hy = wBot - 1.0f;
                    const int target = m_panelWidgetsHit(lx - wx, hy - wTop, availW, 0.0f);
                    if (target >= 0 && target != m_widgetDragIndex &&
                        m_panelWidgetsMove(m_widgetDragIndex, target)) {
                        m_widgetDragIndex = target;
                        Redraw();
                    }
                    return 0;
                }
            }
            if (!m_hasDetail) {
                const float cardW = kPanelW - 28.0f;
                const float scrollDip = m_scrollSpring.value;
                for (auto& sl : m_cardSlots) {
                    if (sl.dismissing) continue;
                    const float topY = sl.yDip.value - scrollDip;
                    const bool insideClip = (ly >= NotifTopDip() && ly <= m_panelHDip);
                    const bool hov = insideClip && (lx >= 14.0f && lx <= 14.0f + cardW && ly >= topY &&
                                                    ly <= topY + sl.cardHeightDip);
                    const bool hcl = hov && (lx >= 14.0f + cardW - 28.0f && lx <= 14.0f + cardW - 8.0f &&
                                             ly >= topY + 8.0f && ly <= topY + 28.0f);
                    const bool pillable = (sl.groupTop && sl.groupCount > 1) || !sl.item.appName.empty();
                    const bool hmu = hov && pillable &&
                                     (lx >= 14.0f + cardW - 94.0f && lx <= 14.0f + cardW - 32.0f &&
                                      ly >= topY + 8.0f && ly <= topY + 26.0f);
                    const bool hml = hov && sl.showLessDip > 0.5f &&
                                     (ly >= topY + sl.cardHeightDip - sl.showLessDip &&
                                      ly <= topY + sl.cardHeightDip &&
                                      lx >= 14.0f + (cardW - kShowLessPillWDip) * 0.5f &&
                                      lx <= 14.0f + (cardW + kShowLessPillWDip) * 0.5f);
                    if (hov != sl.hovered || hcl != sl.hoverClose || hmu != sl.hoverMute ||
                        hml != sl.hoverShowLess) {
                        sl.hovered = hov;
                        sl.hoverClose = hcl;
                        sl.hoverMute = hmu;
                        sl.hoverShowLess = hml;
                        // 仅重绘状态改变的那 1 张独立小卡片 Surface（绝不重绘整张面板！）
                        RedrawSingleCardSlot(sl);
                    }
                }
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            m_panelPointerOver = false;
            if (!m_hasDetail) {
                for (auto& sl : m_cardSlots) {
                    if (!sl.dismissing && (sl.hovered || sl.hoverClose || sl.hoverMute || sl.hoverShowLess)) {
                        sl.hovered = false;
                        sl.hoverClose = false;
                        sl.hoverMute = false;
                        sl.hoverShowLess = false;
                        RedrawSingleCardSlot(sl);
                    }
                }
            }
            return 0;

        case WM_CAPTURECHANGED:
            // 捕获被抢走（切窗/右键菜单等）时放弃本次拖拽，避免状态卡死
            m_widgetDragCandidate = false;
            m_widgetDragging = false;
            m_widgetDragIndex = -1;
            return 0;

        case WM_RBUTTONUP: {
            if (!m_hasDetail) {
                const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
                const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
                const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
                // 面板组件区右键菜单（拖拽排序之外的类型快捷动作）
                if (m_panelWidgetsContext && InWidgetRegion(ly)) {
                    const float wx = 14.0f;
                    const float availW = kPanelW - 28.0f;
                    // 自绘菜单（ContextMenuWindow）需要前台激活才能稳定展开：先把面板临时切为可激活窗口，
                    // 否则面板的 WS_EX_NOACTIVATE 会让菜单刚弹出就收到 WA_INACTIVE 自查隐藏。
                    {
                        const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex & ~static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
                        SetForegroundWindow(hwnd);
                        SetActiveWindow(hwnd);
                        SetFocus(hwnd);
                    }
                    // 激活面板会让「已打开的旧菜单」先收到 WA_INACTIVE 而隐藏，因此必须在激活之后再置位，
                    // 否则旧菜单的关闭回调会把标记清掉，随后面板自身的 WA_INACTIVE 就把面板隐藏了。
                    m_contextMenuOpen = true;
                    // 自绘菜单为异步弹出：菜单真正关闭时由 Dock 的可见性回调 SetContextMenuOpen(false) 复位
                    const bool handled = m_panelWidgetsContext(lx - wx, ly - WidgetsTopDip(), availW, 0.0f, hwnd);
                    if (!handled) SetContextMenuOpen(false);
                    if (handled) {
                        if (m_panelWidgetsRefresh) m_panelWidgetsRefresh();
                        Redraw();
                        return 0;
                    }
                }
                if (ly >= NotifTopDip() && ly <= m_panelHDip) {
                    const float cardW = kPanelW - 28.0f;
                    const float scrollDip = m_scrollSpring.value;
                    for (auto& sl : m_cardSlots) {
                        if (sl.dismissing) continue;
                        const float topY = sl.yDip.value - scrollDip;
                        if (lx < 14.0f || lx > 14.0f + cardW || ly < topY || ly > topY + sl.cardHeightDip) continue;
                        const SystemNotificationItem target = sl.item;
                        if (m_notificationMenu) {
                            // 自绘菜单需要前台激活才能稳定展开：先把面板临时切为可激活窗口。
                            // 必须在激活之后再置位 m_contextMenuOpen，避免旧菜单关闭回调先把它清掉。
                            {
                                const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                                SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex & ~static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
                                SetForegroundWindow(hwnd);
                                SetActiveWindow(hwnd);
                                SetFocus(hwnd);
                            }
                            m_contextMenuOpen = true;
                            POINT pt{};
                            GetCursorPos(&pt);
                            const bool shown = m_notificationMenu(target, pt.x, pt.y, [this, target](int id) {
                                if (id == 201) {
                                    Hide(false);
                                    if (m_onActivateItem) m_onActivateItem(target);
                                } else if (id == 202 && !target.appName.empty()) {
                                    if (m_onMuteApp) m_onMuteApp(target.appName);
                                    RefreshNotifications(false);
                                    SyncCardSlots(false);
                                    Redraw();
                                    WakeAnimLoop();
                                } else if (id == 203) {
                                    if (m_feed) m_feed->Dismiss(target.id);
                                    RefreshNotifications(false);
                                    SyncCardSlots(false);
                                    Redraw();
                                    WakeAnimLoop();
                                }
                            });
                            if (!shown) SetContextMenuOpen(false);
                        }
                        return 0;
                    }
                }
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;

            // 面板组件拖拽结束：真正拖动则提交顺序并消费本此抬起；未拖动则继续走普通点击
            if (m_widgetDragCandidate || m_widgetDragging) {
                const bool wasDragging = m_widgetDragging;
                m_widgetDragCandidate = false;
                m_widgetDragging = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                if (wasDragging) {
                    if (m_panelWidgetsCommit) m_panelWidgetsCommit();
                    Redraw();
                    return 0;
                }
            }
            // 在组件区以外点击时结束面板内文本编辑（提交）
            if (m_panelTextEdit != 0 && !InWidgetRegion(ly)) {
                // 点击组件区以外：退出输入框，不确认（天气须回车才写回）
                if (m_panelWidgetsTextCommit) m_panelWidgetsTextCommit(false);
                m_panelTextEdit = 0;
                const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex | static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
            }

            // 顶部标题行与「全部清除」已移除：清除单条走卡片右上角 ×，避免不可见点击区覆盖首张卡片
            // 面板内小组件点击（日历翻月 / 番茄钟 / 音乐 / AI 翻页 / 航班 / 文档 / 剪贴板等）
            if (!m_hasDetail && m_panelWidgetsClick && InWidgetRegion(ly)) {
                const float wx = 14.0f;
                const float availW = kPanelW - 28.0f;
                const bool consumed =
                    m_panelWidgetsClick(lx - wx, ly - WidgetsTopDip(), availW, 0.0f, hwnd);
                if (m_panelWidgetsRefresh) m_panelWidgetsRefresh();
                const int mode = m_panelWidgetsTextMode ? m_panelWidgetsTextMode() : 0;
                if (mode != 0) {
                    // 便签 / 天气城市进入文本编辑态，激活面板以接收键盘与 IME
                    m_panelTextEdit = mode;
                    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex & ~static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
                    SetForegroundWindow(hwnd);
                    SetActiveWindow(hwnd);
                    SetFocus(hwnd);
                    ImmAssociateContextEx(hwnd, nullptr, IACE_DEFAULT);
                    Redraw();
                    return 0;
                }
                if (m_panelTextEdit != 0) {
                    // 点了其他组件 / 便签「完成」等：退出输入框，不确认（天气须回车才写回）
                    if (m_panelWidgetsTextCommit) m_panelWidgetsTextCommit(false);
                    m_panelTextEdit = 0;
                    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex | static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
                    Redraw();
                    return 0;
                }
                if (consumed) {
                    Redraw();
                    return 0;
                }
                return 0;
            }
            // 分段切换栏已移除：面板固定单列（通知在上、组件在下）
            {
                if (m_hasDetail) {
                    if (lx >= 14.0f && lx <= 108.0f && ly >= 134.0f && ly <= 162.0f) {
                        m_hasDetail = false;
                        SyncCardSlots(true);
                        Redraw();
                        return 0;
                    }
                    if (lx >= 114.0f && lx <= kPanelW - 116.0f && ly >= 134.0f && ly <= 162.0f) {
                        const SystemNotificationItem target = m_detailItem;
                        Hide(false);
                        if (m_onActivateItem) m_onActivateItem(target);
                        return 0;
                    }
                    if (lx >= kPanelW - 110.0f && lx <= kPanelW - 14.0f && ly >= 134.0f && ly <= 162.0f) {
                        if (m_feed) m_feed->Dismiss(m_detailItem.id);
                        m_hasDetail = false;
                        RefreshNotifications(false);
                        SyncCardSlots(true);
                        Redraw();
                        return 0;
                    }
                    if (!m_detailItem.appName.empty() && lx >= kPanelW - 106.0f && lx <= kPanelW - 24.0f &&
                        ly >= 182.0f && ly <= 206.0f) {
                        const std::wstring appToMute = m_detailItem.appName;
                        m_hasDetail = false;
                        if (m_onMuteApp) m_onMuteApp(appToMute);
                        RefreshNotifications(false);
                        SyncCardSlots(true);
                        Redraw();
                        return 0;
                    }
                } else if (ly >= NotifTopDip() && ly <= m_panelHDip) {
                    const float cardW = kPanelW - 28.0f;
                    const float scrollDip = m_scrollSpring.value;
                    for (auto& sl : m_cardSlots) {
                        if (sl.dismissing) continue;
                        const float topY = sl.yDip.value - scrollDip;
                        if (lx < 14.0f || lx > 14.0f + cardW || ly < topY || ly > topY + sl.cardHeightDip) continue;

                        // 展开组末尾的「收起」行：点击折回一叠（不删除通知）。必须拦下，否则会落到底部卡片的打开逻辑。
                        if (sl.showLessDip > 0.5f && ly >= topY + sl.cardHeightDip - sl.showLessDip &&
                            ly <= topY + sl.cardHeightDip &&
                            lx >= 14.0f + (cardW - kShowLessPillWDip) * 0.5f &&
                            lx <= 14.0f + (cardW + kShowLessPillWDip) * 0.5f) {
                            CollapseNotificationGroup(sl.groupKey);
                            return 0;
                        }

                        const bool hitPill = (((sl.groupTop && sl.groupCount > 1) || !sl.item.appName.empty()) &&
                                              (lx >= 14.0f + cardW - 94.0f && lx <= 14.0f + cardW - 32.0f &&
                                               ly >= topY + 8.0f && ly <= topY + 26.0f));
                        if (hitPill) {
                            if (sl.groupTop && sl.groupCount > 1) {
                                // 组顶「全部清除」：收起和展开两种状态都清掉该应用整组（与 macOS 一致）
                                ClearNotificationGroup(sl.groupKey);
                                return 0;
                            }
                            const std::wstring appToMute = sl.item.appName;
                            if (m_onMuteApp) m_onMuteApp(appToMute);
                            RefreshNotifications(false);
                            SyncCardSlots(false);
                            Redraw();
                            WakeAnimLoop();
                            return 0;
                        }

                        const bool hitClose = (lx >= 14.0f + cardW - 28.0f && lx <= 14.0f + cardW - 8.0f &&
                                               ly >= topY + 8.0f && ly <= topY + 28.0f);
                        if (hitClose) {
                            // 单条 240Hz 纯 GPU 左滑清除 + 其余卡片丝滑弹簧上移补位（支持连续狂点并发清除！）
                            const uint64_t dismissId = sl.id;
                            sl.dismissing = true;
                            sl.dismissElapsedSec = 0.0f;
                            sl.dismissDelaySec = 0.0f;
                            m_items.erase(std::remove_if(m_items.begin(), m_items.end(),
                                                         [dismissId](const SystemNotificationItem& it) {
                                                             return it.id == dismissId;
                                                         }),
                                          m_items.end());
                            if (m_feed) m_feed->Dismiss(dismissId);
                            SyncCardSlots(false);
                            Redraw();  // 仅更新顶部未读计数，卡片全部保留各自 GPU 表面平滑滑出与上移
                            WakeAnimLoop();
                            return 0;
                        }
                        // 收起组：点卡片任意位置展开整组；展开后组顶卡片恢复为普通通知，单击打开对应应用/详情。
                        // 收起只走组末「收起」行（macOS Show less 的位置）。
                        if (sl.groupTop && sl.groupCount > 1 && !sl.groupExpanded) {
                            m_expandedGroups.insert(sl.groupKey);
                            SyncCardSlots(false);
                            Redraw();
                            WakeAnimLoop();
                            return 0;
                        }
                        const SystemNotificationItem chosen = sl.item;
                        // UX-20：长正文或带截断通知点击直接进入详情页阅读全文（含「返回列表 / 定位对应窗口 / 清除此通知」），
                        // 激活原本不可达的详情页视图；短通知仍一键直达原应用！
                        if (chosen.body.size() > 54 || chosen.body.find(L'\n') != std::wstring::npos) {
                            m_detailItem = chosen;
                            m_hasDetail = true;
                            Redraw();
                            return 0;
                        }
                        Hide(false);
                        if (m_onActivateItem) m_onActivateItem(chosen);
                        return 0;
                    }
                }
                return 0;
            }
            return 0;
        }

        case WM_IME_STARTCOMPOSITION:
            if (m_editingNote || m_panelTextEdit) {
                if (HIMC himc = ImmGetContext(hwnd)) {
                    COMPOSITIONFORM cf{};
                    cf.dwStyle = CFS_POINT;
                    cf.ptCurrentPos = {static_cast<LONG>((kShadowPad + 28.0f) * m_dpiScale),
                                       static_cast<LONG>((kShadowPad + 534.0f) * m_dpiScale)};
                    ImmSetCompositionWindow(himc, &cf);
                    ImmReleaseContext(hwnd, himc);
                }
            }
            break;

        case WM_IME_COMPOSITION:
            if (m_panelTextEdit) {
                if ((lParam & GCS_RESULTSTR) != 0) {
                    if (HIMC himc = ImmGetContext(hwnd)) {
                        const LONG bytes = ImmGetCompositionStringW(himc, GCS_RESULTSTR, nullptr, 0);
                        if (bytes > 0) {
                            std::wstring res(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
                            ImmGetCompositionStringW(himc, GCS_RESULTSTR, res.data(), static_cast<DWORD>(bytes));
                            if (m_panelWidgetsTextIme) m_panelWidgetsTextIme(res);
                        }
                        ImmReleaseContext(hwnd, himc);
                    }
                    Redraw();
                }
                return 0;
            }
            if (m_editingNote) {
                if (HIMC himc = ImmGetContext(hwnd)) {
                    if ((lParam & GCS_COMPSTR) != 0) {
                        const LONG bytes = ImmGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0);
                        if (bytes > 0) {
                            std::wstring comp(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
                            ImmGetCompositionStringW(himc, GCS_COMPSTR, comp.data(), static_cast<DWORD>(bytes));
                            m_noteImeComp = std::move(comp);
                        } else {
                            m_noteImeComp.clear();
                        }
                        Redraw();
                    }
                    if ((lParam & GCS_RESULTSTR) != 0) {
                        const LONG bytes = ImmGetCompositionStringW(himc, GCS_RESULTSTR, nullptr, 0);
                        m_noteImeComp.clear();
                        if (bytes > 0) {
                            std::wstring res(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
                            ImmGetCompositionStringW(himc, GCS_RESULTSTR, res.data(), static_cast<DWORD>(bytes));
                            if (text_edit::InsertText(m_note, m_noteEdit, res, 4096)) {
                                if (m_onNoteChanged) m_onNoteChanged(m_note);
                                Redraw();
                            }
                        }
                        ImmReleaseContext(hwnd, himc);
                        return 0;
                    }
                    ImmReleaseContext(hwnd, himc);
                }
            }
            break;

        case WM_IME_ENDCOMPOSITION:
            if (m_panelTextEdit) return 0;
            if (!m_noteImeComp.empty()) {
                m_noteImeComp.clear();
                Redraw();
            }
            break;

        case WM_CHAR:
            if (m_panelTextEdit) {
                if (m_panelWidgetsTextChar) m_panelWidgetsTextChar(static_cast<wchar_t>(wParam));
                Redraw();
                return 0;
            }
            if (m_editingNote) {
                const wchar_t ch = static_cast<wchar_t>(wParam);
                bool changed = false;
                if (ch == L'\r') {
                    m_noteImeComp.clear();
                    changed = text_edit::InsertText(m_note, m_noteEdit, L"\n", 4096);
                } else if (ch == L'\b') {
                    m_noteImeComp.clear();
                    changed = text_edit::Backspace(m_note, m_noteEdit);
                } else if (ch >= 0x20 && ch != 127) {
                    m_noteImeComp.clear();
                    changed = text_edit::InsertText(m_note, m_noteEdit, std::wstring(1, ch), 4096);
                }
                if (changed) {
                    if (m_onNoteChanged) m_onNoteChanged(m_note);
                    Redraw();
                }
                return 0;
            }
            break;

        case WM_KEYDOWN:
            if (m_panelTextEdit) {
                const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                if (ctrl && wParam == 'V') {
                    if (OpenClipboard(hwnd)) {
                        if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
                            if (const wchar_t* ptr = static_cast<const wchar_t*>(GlobalLock(hData))) {
                                std::wstring clip;
                                for (const wchar_t* p = ptr; *p; ++p) {
                                    if (*p == L'\r') continue;
                                    if (*p == L'\n' || *p == L'\t' || *p >= 0x20) clip.push_back(*p);
                                }
                                GlobalUnlock(hData);
                                if (!clip.empty() && m_panelWidgetsTextIme) m_panelWidgetsTextIme(clip);
                            }
                        }
                        CloseClipboard();
                    }
                    Redraw();
                    return 0;
                }
                if (m_panelWidgetsTextKey) m_panelWidgetsTextKey(static_cast<int>(wParam), ctrl, shift);
                if (!m_panelWidgetsTextMode || m_panelWidgetsTextMode() == 0) {
                    m_panelTextEdit = 0;
                    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex | static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
                }
                Redraw();
                return 0;
            }
            if (wParam == VK_ESCAPE) {
                if (m_editingNote) {
                    m_editingNote = false;
                    m_noteImeComp.clear();
                    Redraw();
                } else if (m_hasDetail) {
                    m_hasDetail = false;
                    SyncCardSlots(true);
                    Redraw();
                } else {
                    Hide(true);
                }
                return 0;
            }
            if (m_editingNote) {
                const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                if (ctrl && wParam == 'V') {
                    if (OpenClipboard(hwnd)) {
                        if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
                            if (const wchar_t* ptr = static_cast<const wchar_t*>(GlobalLock(hData))) {
                                std::wstring clip;
                                for (const wchar_t* p = ptr; *p; ++p) {
                                    if (*p == L'\r') continue;
                                    if (*p == L'\n' || *p == L'\t' || *p >= 0x20) clip.push_back(*p);
                                }
                                GlobalUnlock(hData);
                                m_noteImeComp.clear();
                                if (!clip.empty() && text_edit::InsertText(m_note, m_noteEdit, clip, 4096)) {
                                    if (m_onNoteChanged) m_onNoteChanged(m_note);
                                    Redraw();
                                }
                            }
                        }
                        CloseClipboard();
                    }
                    return 0;
                }
                if (ctrl && wParam == 'A') {
                    text_edit::SelectAll(m_note, m_noteEdit);
                    Redraw();
                    return 0;
                }
                if (wParam == VK_LEFT) {
                    text_edit::MoveLeft(m_note, m_noteEdit, shift);
                    Redraw();
                    return 0;
                }
                if (wParam == VK_RIGHT) {
                    text_edit::MoveRight(m_note, m_noteEdit, shift);
                    Redraw();
                    return 0;
                }
                if (wParam == VK_HOME) {
                    text_edit::MoveHome(m_note, m_noteEdit, shift);
                    Redraw();
                    return 0;
                }
                if (wParam == VK_END) {
                    text_edit::MoveEnd(m_note, m_noteEdit, shift);
                    Redraw();
                    return 0;
                }
                if (wParam == VK_DELETE) {
                    if (text_edit::DeleteForward(m_note, m_noteEdit)) {
                        if (m_onNoteChanged) m_onNoteChanged(m_note);
                        Redraw();
                    }
                    return 0;
                }
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
