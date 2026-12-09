#include "pch.h"

#include "core/MathUtil.h"
#include "dock/DockTrayPopupWindow.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"
#include "shell/Launcher.h"
#include "ui/ContextMenuWindow.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kTrayPopupClass[] = L"MacDockTrayPopup";
constexpr float kPanelW = 368.0f;
constexpr float kPanelH = 440.0f;
constexpr float kShadowPad = 14.0f;
constexpr float kListTop = 48.0f;
constexpr float kListBottom = 330.0f;
constexpr float kRowH = 34.0f;
constexpr float kRowGap = 7.0f;
constexpr UINT_PTR kTimerTrayAnim = 612;
constexpr UINT_PTR kTimerTrayOutsideGuard = 613;
constexpr UINT kMsgTrayAsyncRefreshed = WM_APP + 62;

void DrawPinVectorGlyph(ID2D1DeviceContext* ctx, float cx, float cy, float s, bool pinned,
                        ID2D1Brush* brush) {
    // 简洁矢量图钉图标：固定态为实心竖直图钉，未固定态为轻斜线框图钉
    const float headR = 3.6f * s;
    const float headY = cy - 2.6f * s;
    if (pinned) {
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, headY), headR, headR), brush);
        ctx->DrawLine(D2D1::Point2F(cx - 4.2f * s, cy + 0.8f * s),
                      D2D1::Point2F(cx + 4.2f * s, cy + 0.8f * s), brush, 1.5f * s);
        ctx->DrawLine(D2D1::Point2F(cx, cy + 0.8f * s), D2D1::Point2F(cx, cy + 5.8f * s), brush, 1.5f * s);
    } else {
        ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, headY), headR * 0.9f, headR * 0.9f), brush,
                         1.25f * s);
        ctx->DrawLine(D2D1::Point2F(cx - 3.6f * s, cy + 0.9f * s),
                      D2D1::Point2F(cx + 3.6f * s, cy + 0.9f * s), brush, 1.25f * s);
        ctx->DrawLine(D2D1::Point2F(cx, cy + 0.9f * s), D2D1::Point2F(cx, cy + 5.4f * s), brush, 1.25f * s);
    }
}

}  // namespace

DockTrayPopupWindow::~DockTrayPopupWindow() {
    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerTrayAnim);
        KillTimer(m_hwnd, kTimerTrayOutsideGuard);
        DestroyWindow(m_hwnd);
    }
}

void DockTrayPopupWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                     Callbacks callbacks, ContextMenuWindow* contextMenu) {
    m_callbacks = std::move(callbacks);
    m_contextMenu = contextMenu;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &DockTrayPopupWindow::WndProc;
    wc.lpszClassName = kTrayPopupClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kTrayPopupClass,
                             L"MacDockTrayPopup", WS_POPUP, 0, 0, 396, 468, nullptr, nullptr, hInst, this);
    if (!m_hwnd) return;

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(m_hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
    m_glass.Attach(m_hwnd, host, gfx, true);

    m_rcCollapse = {kPanelW - 150.0f, 14.0f, 54.0f, 24.0f};
    m_rcRefresh = {kPanelW - 90.0f, 14.0f, 44.0f, 24.0f};
    m_rcClose = {kPanelW - 40.0f, 14.0f, 26.0f, 24.0f};
    m_rcListViewport = {14.0f, kListTop, kPanelW - 28.0f, kListBottom - kListTop};
    m_rcFooter = {14.0f, kPanelH - 46.0f, kPanelW - 28.0f, 32.0f};

    // 保留下来的三块磁贴：活动监视器、偏好设置、系统设置
    static const struct {
        int id;
        const wchar_t* name;
    } kTiles[] = {{5, L"活动监视器"}, {7, L"偏好设置"}, {6, L"系统设置"}};
    m_tiles.clear();
    const float gap = 8.0f;
    const float tileW = (kPanelW - 28.0f - gap * 2.0f) / 3.0f;
    const float tileH = 42.0f;
    const float startY = 340.0f;
    for (int i = 0; i < 3; ++i) {
        const float x = 14.0f + static_cast<float>(i) * (tileW + gap);
        m_tiles.push_back({kTiles[i].id, kTiles[i].name, {x, startY, tileW, tileH}});
    }
}

bool DockTrayPopupWindow::IsSystemApp(const std::wstring& pinKey) const {
    return !pinKey.empty() && m_callbacks.isTrayAppSystem && m_callbacks.isTrayAppSystem(pinKey);
}

float DockTrayPopupWindow::MaxListScrollDip() const {
    size_t userCount = 0;
    size_t sysCount = 0;
    for (const auto& a : m_bgApps) {
        if (IsSystemApp(a.pinKey)) ++sysCount;
        else ++userCount;
    }
    auto rowsOf = [](size_t n) { return (n + 1) / 2; };
    float content = 0.0f;
    if (userCount > 0) {
        content += 28.0f + static_cast<float>(rowsOf(userCount)) * (kRowH + kRowGap) - kRowGap + 8.0f;
    }
    if (sysCount > 0) {
        content += 28.0f;
        if (m_systemExpanded) {
            content += static_cast<float>(rowsOf(sysCount)) * (kRowH + kRowGap) - kRowGap + 8.0f;
        }
    }
    return std::max(0.0f, content - m_rcListViewport.h + 4.0f);
}

void DockTrayPopupWindow::RebuildVisibleTrayRects() {
    m_trayHits.clear();
    m_groupHits.clear();
    const float maxSc = MaxListScrollDip();
    m_scrollDip = mathx::Clamp(m_scrollDip, 0.0f, maxSc);

    const float gap = 7.0f;
    const float scrollReserve = (maxSc > 1.0f) ? 8.0f : 0.0f;
    const float colW = (m_rcListViewport.w - gap - scrollReserve) * 0.5f;

    std::vector<size_t> userIdx;
    std::vector<size_t> sysIdx;
    for (size_t i = 0; i < m_bgApps.size(); ++i) {
        if (IsSystemApp(m_bgApps[i].pinKey)) sysIdx.push_back(i);
        else userIdx.push_back(i);
    }

    float y = m_rcListViewport.y - m_scrollDip;
    auto visible = [this](float top, float h) {
        return top + h >= m_rcListViewport.y - 2.0f &&
               top <= m_rcListViewport.y + m_rcListViewport.h + 2.0f;
    };
    auto addGroup = [&](bool system, const std::vector<size_t>& idxs) {
        if (idxs.empty()) return;
        const RectF hr{m_rcListViewport.x, y, m_rcListViewport.w, 22.0f};
        if (visible(hr.y, hr.h)) m_groupHits.push_back({system, hr});
        y += 28.0f;
        if (system && !m_systemExpanded) return;
        const size_t rows = (idxs.size() + 1) / 2;
        for (size_t r = 0; r < rows; ++r) {
            const float ry = y + static_cast<float>(r) * (kRowH + kRowGap);
            for (size_t c = 0; c < 2; ++c) {
                const size_t k = r * 2 + c;
                if (k >= idxs.size()) break;
                const float rx = m_rcListViewport.x + static_cast<float>(c) * (colW + gap);
                if (!visible(ry, kRowH)) continue;
                const RectF cardRc{rx, ry, colW, kRowH};
                const RectF groupRc{rx + colW - 23.0f, ry + 4.0f, 20.0f, kRowH - 8.0f};
                const RectF pinRc{rx + colW - 44.0f, ry + 4.0f, 20.0f, kRowH - 8.0f};
                m_trayHits.push_back({idxs[k], cardRc, pinRc, groupRc});
            }
        }
        y += static_cast<float>(rows) * (kRowH + kRowGap);
    };
    addGroup(false, userIdx);
    addGroup(true, sysIdx);
}

void DockTrayPopupWindow::RefreshIcons(bool useCacheFirst) {
    auto sortApps = [this](std::vector<BackgroundTrayApp>& vec) {
        // 分组优先级：固定(📌)的永远排在最前，且只在固定组内互排；未固定的即使拖得再高也只能排在固定之后。
        // 组内顺序：trayAppOrder 手动拖拽顺序优先，未列入者按名称。
        std::stable_sort(vec.begin(), vec.end(),
                         [this](const BackgroundTrayApp& a, const BackgroundTrayApp& b) {
                             const bool ga = IsSystemApp(a.pinKey);
                             const bool gb = IsSystemApp(b.pinKey);
                             if (ga != gb) return !ga;  // 「我的应用」组始终排在「系统应用」之前
                             const bool pa = m_callbacks.isTrayAppPinned && m_callbacks.isTrayAppPinned(a.pinKey);
                             const bool pb = m_callbacks.isTrayAppPinned && m_callbacks.isTrayAppPinned(b.pinKey);
                             if (pa != pb) return pa;  // 固定组置顶
                             const int ra = m_callbacks.trayAppOrderIndex
                                                ? m_callbacks.trayAppOrderIndex(a.pinKey)
                                                : 0x7fffffff;
                             const int rb = m_callbacks.trayAppOrderIndex
                                                ? m_callbacks.trayAppOrderIndex(b.pinKey)
                                                : 0x7fffffff;
                             if (!pa) {
                                 const bool aNew = ra == 0x7fffffff;
                                 const bool bNew = rb == 0x7fffffff;
                                 if (aNew != bNew) return aNew;  // 新开 app 在自由区最前
                             }
                             if (ra != rb) return ra < rb;
                             return a.name < b.name;
                         });
    };

    if (useCacheFirst) {
        auto cached = TrayBridge::GetCachedBackgroundApps();
        if (!cached.empty()) {
            m_bgApps = std::move(cached);
            sortApps(m_bgApps);
            RebuildVisibleTrayRects();
        }
    }

    // 在独立 STA 线程执行实时全量四源枚举，既不阻塞弹窗展开动画，又确保 Shell 图标提取 100% 原色不泛白
    bool expected = false;
    const bool forceRefresh = !useCacheFirst;
    if (m_asyncBusy->compare_exchange_strong(expected, true)) {
        HWND targetHwnd = m_hwnd;
        auto busy = m_asyncBusy;
        std::thread([targetHwnd, busy, forceRefresh]() {
            try {
                const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                TrayBridge::EnumerateBackgroundApps(96, forceRefresh);
                if (SUCCEEDED(hr)) CoUninitialize();
            } catch (...) {
            }
            busy->store(false);
            if (targetHwnd && IsWindow(targetHwnd)) {
                PostMessageW(targetHwnd, kMsgTrayAsyncRefreshed, 0, 0);
            }
        }).detach();
    }

    if (m_bgApps.empty()) {
        m_bgApps = TrayBridge::GetCachedBackgroundApps();
        if (m_bgApps.empty()) {
            m_bgApps = TrayBridge::EnumerateBackgroundApps(96, forceRefresh);
        }
        sortApps(m_bgApps);
        RebuildVisibleTrayRects();
    }
}

bool DockTrayPopupWindow::ConsumeCollapseForSameTrigger(int anchorScreenX, int anchorScreenY,
                                                        AnchorSource anchorSource) {
    if (m_visible) return false;
    if (m_lastOutsideHideTick == 0) return false;
    if (m_lastOutsideHideSource != anchorSource) return false;
    // 只认同一次物理点击（按下 -> 松开）内触发的自动收起；超出该窗口视为别处的历史收起，直接弃用。
    if (GetTickCount64() - m_lastOutsideHideTick > 700) {
        m_lastOutsideHideTick = 0;
        return false;
    }
    const int tolX = static_cast<int>(std::lround(30.0f * m_dpiScale));
    const int tolY = static_cast<int>(std::lround(28.0f * m_dpiScale));
    if (!TrayBridge::IsSameTrayTriggerAnchor(anchorScreenX, anchorScreenY, m_lastOutsideHidePt.x,
                                             m_lastOutsideHidePt.y, tolX, tolY)) {
        return false;
    }
    m_lastOutsideHideTick = 0;  // 已消费，避免影响下一次打开
    return true;
}

void DockTrayPopupWindow::Toggle(int anchorScreenX, int anchorScreenY, bool dropFromTop, const Theme& theme,
                                 float dpiScale, AnchorSource anchorSource, int sideMode) {
    if (m_visible) {
        Hide();
        return;
    }
    // 二次点击同一托盘图标：本次按压的瞬间，面板已被「外部点击守卫 / 失焦」收起，
    // 这里识别为「再点同一图标 -> 收起」，不再重新展开，彻底消除「先关再开」的闪烁。
    if (ConsumeCollapseForSameTrigger(anchorScreenX, anchorScreenY, anchorSource)) {
        return;
    }
    if (!m_hwnd) return;

    m_theme = theme;
    m_dpiScale = std::max(1.0f, dpiScale);
    m_anchorSource = anchorSource;
    m_anchorScreenX = anchorScreenX;
    m_anchorScreenY = anchorScreenY;
    m_lastOutsideHideTick = 0;  // 全新打开：清掉历史自动收起记录
    m_scrollDip = 0.0f;
    m_hoverTray = -1;
    m_hoverPin = false;
    m_hoverGroup = false;
    m_hoverTile = -1;
    m_hoverFooter = false;
    m_hoverRefresh = false;
    m_hoverCollapse = false;
    m_dragOverGroup = -1;

    RefreshIcons(true);

    // iOS 26 液态玻璃：高饱和通透背景折射，降低深灰浊度
    m_glass.ConfigureCard(kPanelW, kPanelH, kShadowPad, 22.0f, m_dpiScale, m_theme, 30.0f,
                          m_theme.dark ? 0.36f : 0.48f);
    m_titleFmt = m_glass.CreateTextFormat(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_itemFmt = m_glass.CreateTextFormat(11.4f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_centerFmt = m_glass.CreateTextFormat(11.4f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, true);
    m_smallFmt = m_glass.CreateTextFormat(10.6f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, true);

    HMONITOR mon = MonitorFromPoint(POINT{anchorScreenX, anchorScreenY}, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        mi.rcMonitor = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    }

    const int winW = m_glass.WindowWidthPx();
    const int winH = m_glass.WindowHeightPx();
    const int padPx = static_cast<int>(m_glass.ShadowPadPx());
    const int gapPx = static_cast<int>(6.0f * m_dpiScale);
    int left = anchorScreenX - winW / 2;
    int top = 0;

    if (sideMode == 2) {  // Left dock -> pop to right
        m_popFromTop = false;
        left = anchorScreenX + gapPx - padPx;
        top = anchorScreenY - winH / 2;
    } else if (sideMode == 3) {  // Right dock -> pop to left
        m_popFromTop = false;
        left = anchorScreenX - winW + padPx - gapPx;
        top = anchorScreenY - winH / 2;
    } else if (dropFromTop || sideMode == 1) {
        // 顶部菜单栏 / 顶部 Dock 点击：精确贴靠在对应按钮正下方，向下弹性展开！
        m_popFromTop = true;
        top = anchorScreenY + static_cast<int>(4.0f * m_dpiScale) - padPx;
    } else {
        // 底部 Dock 点击：锚定在对应按钮正上方，向上弹性展开！
        m_popFromTop = false;
        top = anchorScreenY - winH + padPx - gapPx;
        if (top < mi.rcMonitor.top + 32 - padPx) {
            top = anchorScreenY + gapPx - padPx;
            m_popFromTop = true;
        }
    }

    const int minLeft = static_cast<int>(mi.rcMonitor.left) + 8 - padPx;
    const int maxLeft = std::max(minLeft, static_cast<int>(mi.rcMonitor.right) - winW + padPx - 8);
    const int minTop = static_cast<int>(mi.rcMonitor.top) + 28 - padPx;
    const int maxTop = std::max(minTop, static_cast<int>(mi.rcMonitor.bottom) - winH + padPx - 8);
    m_targetLeftPx = std::clamp(left, minLeft, maxLeft);
    m_targetTopPx = std::clamp(top, minTop, maxTop);

    m_animProgress.Snap(0.0f);
    m_animProgress.target = 1.0f;

    Redraw();
    m_visible = true;
    m_outsideGuardPrevDown = ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) ||
                             ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
    if (m_glass.Root()) {
        m_glass.Root().Opacity(0.0f);
    }
    const int slidePx = static_cast<int>(std::lround((m_popFromTop ? -16.0f : 16.0f) * m_dpiScale));
    SetWindowPos(m_hwnd, HWND_TOPMOST, m_targetLeftPx, m_targetTopPx + slidePx, winW, winH, SWP_SHOWWINDOW);
    SetForegroundWindow(m_hwnd);
    if (m_visible) {
        SetTimer(m_hwnd, kTimerTrayAnim, 16, nullptr);
        // 外部点击守卫：轮询鼠标按键，在面板外按下即收起（不依赖失焦一定能触发，兜底）
        SetTimer(m_hwnd, kTimerTrayOutsideGuard, 25, nullptr);
    }
}

void DockTrayPopupWindow::StepPopAnim() {
    if (!m_visible || !m_hwnd) return;
    const SpringParams sp = SpringParams::FromResponse(0.18f, 0.86f);
    const bool moving = m_animProgress.Step(0.016f, sp, 0.005f);
    const float rem = 1.0f - m_animProgress.value;
    const int slidePx = static_cast<int>(std::lround((m_popFromTop ? -16.0f : 16.0f) * rem * m_dpiScale));
    SetWindowPos(m_hwnd, HWND_TOPMOST, m_targetLeftPx, m_targetTopPx + slidePx, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE);
    m_glass.Root().Opacity(mathx::Clamp(m_animProgress.value, 0.0f, 1.0f));
    if (!moving) {
        m_glass.Root().Opacity(1.0f);
        KillTimer(m_hwnd, kTimerTrayAnim);
    }
}

void DockTrayPopupWindow::Hide() {
    if (!m_visible) return;
    m_visible = false;
    m_outsideGuardPrevDown = false;
    KillTimer(m_hwnd, kTimerTrayAnim);
    KillTimer(m_hwnd, kTimerTrayOutsideGuard);
    ShowWindow(m_hwnd, SW_HIDE);
    m_glass.ReleaseSurfaces();
}

void DockTrayPopupWindow::ShowAppContextMenu(const BackgroundTrayApp& app, int screenX, int screenY) {
    // 菜单窗口弹出会抢走激活并触发 WA_INACTIVE，此期间禁止面板自动收起
    m_autoHideSuppressUntil = GetTickCount64() + 1200;
    if (m_contextMenu && m_contextMenu->IsVisible()) {
        m_contextMenu->Hide();
    }
    // v4.0.0 约定：操作系统托盘或后台应用右键菜单时保持托盘面板打开，由用户手动点击关闭或再次点击图标关闭！
    if (TrayBridge::TriggerNativeTrayContextMenuAt(app, screenX, screenY)) {
        return;
    }
    if (!m_contextMenu) return;
    const BackgroundTrayApp appCopy = app;
    std::vector<ContextMenuItem> items;
    items.push_back({1, L"打开 " + (appCopy.name.empty() ? L"应用窗口" : appCopy.name), true, false, false, false});
    if (!appCopy.exePath.empty()) {
        items.push_back({2, L"打开程序所在文件夹", true, false, false, false});
    }
    items.push_back(ContextMenuItem::Separator());
    items.push_back({3, L"退出 " + (appCopy.name.empty() ? L"此应用" : appCopy.name), true, false, true, false});

    m_contextMenu->Show(
        screenX, screenY, items, m_theme, m_dpiScale,
        [this, appCopy](int cmdId) {
            if (cmdId == 1) {
                TrayBridge::ActivateOrLaunchBackgroundApp(appCopy);
            } else if (cmdId == 2 && !appCopy.exePath.empty()) {
                Launcher::OpenFileLocation(appCopy.exePath);
            } else if (cmdId == 3) {
                auto onDone = m_callbacks.onBgAppQuit;
                HWND popupHwnd = m_hwnd;
                TrayBridge::QuitBackgroundApp(appCopy, [onDone, popupHwnd]() {
                    if (onDone) onDone();
                    if (popupHwnd && IsWindow(popupHwnd)) {
                        PostMessageW(popupHwnd, kMsgTrayAsyncRefreshed, 1, 0);
                    }
                });
            }
        },
        ContextMenuSource::Dock);
}

void DockTrayPopupWindow::ShowGroupActionMenu(const BackgroundTrayApp& app, int screenX, int screenY) {
    if (!m_contextMenu || app.pinKey.empty()) return;
    // 点击卡片右侧「⋯」才弹出分组操作菜单（悬停不自动弹出）
    const ULONGLONG now = GetTickCount64();
    if (m_lastGroupMenuPin == app.pinKey && now - m_lastGroupMenuTick < 400) return;
    m_lastGroupMenuPin = app.pinKey;
    m_lastGroupMenuTick = now;
    m_autoHideSuppressUntil = now + 1200;
    if (m_contextMenu->IsVisible()) m_contextMenu->Hide();

    const bool isSystem = IsSystemApp(app.pinKey);
    std::vector<ContextMenuItem> items;
    items.push_back({1, L"移到系统应用分组", !isSystem, false, false, false});
    items.push_back({2, L"移回我的应用", isSystem, false, false, false});
    items.push_back(ContextMenuItem::Separator());
    items.push_back({3, L"退出应用", true, false, true, false});

    const BackgroundTrayApp appCopy = app;
    m_contextMenu->Show(
        screenX, screenY, items, m_theme, m_dpiScale,
        [this, appCopy](int cmdId) {
            if (cmdId == 1 || cmdId == 2) {
                if (m_callbacks.onSetTrayAppSystem) {
                    m_callbacks.onSetTrayAppSystem(appCopy.pinKey, cmdId == 1);
                }
                m_hoverTray = -1;
                m_hoverGroup = false;
                RefreshIcons(true);
                RebuildVisibleTrayRects();
                Redraw();
            } else if (cmdId == 3) {
                for (size_t i = 0; i < m_bgApps.size(); ++i) {
                    if (m_bgApps[i].pinKey == appCopy.pinKey) {
                        m_bgApps.erase(m_bgApps.begin() + static_cast<ptrdiff_t>(i));
                        break;
                    }
                }
                m_hoverTray = -1;
                m_hoverGroup = false;
                RebuildVisibleTrayRects();
                Redraw();
                HWND popupHwnd = m_hwnd;
                TrayBridge::QuitBackgroundApp(appCopy, [popupHwnd]() {
                    if (popupHwnd && IsWindow(popupHwnd)) {
                        PostMessageW(popupHwnd, kMsgTrayAsyncRefreshed, 1, 0);
                    }
                });
            }
        },
        ContextMenuSource::Dock);
}

void DockTrayPopupWindow::Redraw() {
    const float s = m_dpiScale;
    const float wPx = m_glass.CardWidthPx();
    const float hPx = m_glass.CardHeightPx();
    const float rPx = std::round(22.0f * s);
    const bool tbHidden = m_callbacks.isNativeTaskbarHidden && m_callbacks.isNativeTaskbarHidden();
    const bool collapsed = m_callbacks.isTrayCollapsed && m_callbacks.isTrayCollapsed();
    size_t userCount = 0;
    size_t sysCount = 0;
    for (const auto& a : m_bgApps) {
        if (IsSystemApp(a.pinKey)) ++sysCount;
        else ++userCount;
    }
    const D2D1_COLOR_F accentCol = D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f);
    const D2D1_COLOR_F dangerCol = D2D1::ColorF(1.0f, 0.27f, 0.23f, 0.94f);

    m_glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        // iOS 26 液态玻璃外壳（曲面高光 + 对角菲涅耳折射边，彻底告别生硬黑线框！）
        LiquidGlass::DrawGlassShell(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, m_theme.dark, s);

        winrt::com_ptr<ID2D1SolidColorBrush> textB, subB, accentB, whiteB, dotB, scrollB;
        D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
        sc.a *= 0.64f;
        if (FAILED(ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put())) || !textB ||
            FAILED(ctx->CreateSolidColorBrush(sc, subB.put())) || !subB ||
            FAILED(ctx->CreateSolidColorBrush(accentCol, accentB.put())) || !accentB ||
            FAILED(ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put())) || !whiteB ||
            FAILED(ctx->CreateSolidColorBrush(D2D1::ColorF(48 / 255.0f, 209 / 255.0f, 88 / 255.0f, 0.95f),
                                              dotB.put())) ||
            !dotB ||
            FAILED(ctx->CreateSolidColorBrush(
                m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.34f) : D2D1::ColorF(0, 0, 0, 0.24f), scrollB.put())) ||
            !scrollB) {
            return;
        }

        if (m_titleFmt) {
            const std::wstring hdr =
                L"全部后台应用 (" + std::to_wstring(m_bgApps.size()) + L")";
            ctx->DrawTextW(hdr.c_str(), static_cast<UINT32>(hdr.size()), m_titleFmt.get(),
                           D2D1::RectF(16.0f * s, 14.0f * s, (kPanelW - 156.0f) * s, 38.0f * s), textB.get());
        }

        // 顶栏收缩/展开按钮
        {
            const D2D1_RECT_F cr = D2D1::RectF(m_rcCollapse.x * s, m_rcCollapse.y * s,
                                               (m_rcCollapse.x + m_rcCollapse.w) * s,
                                               (m_rcCollapse.y + m_rcCollapse.h) * s);
            LiquidGlass::DrawGlassPill(ctx, cr, 9.0f * s, m_hoverCollapse, collapsed, accentCol,
                                       m_theme.dark, s);
            if (m_smallFmt) {
                const wchar_t* lbl = collapsed ? L"展开顶栏" : L"收缩顶栏";
                ctx->DrawTextW(lbl, static_cast<UINT32>(wcslen(lbl)), m_smallFmt.get(), cr,
                               collapsed ? whiteB.get() : textB.get());
            }
        }

        // 刷新按钮
        {
            const D2D1_RECT_F rr = D2D1::RectF(m_rcRefresh.x * s, m_rcRefresh.y * s,
                                               (m_rcRefresh.x + m_rcRefresh.w) * s,
                                               (m_rcRefresh.y + m_rcRefresh.h) * s);
            LiquidGlass::DrawGlassPill(ctx, rr, 9.0f * s, m_hoverRefresh, false, accentCol, m_theme.dark, s);
            if (m_smallFmt) {
                ctx->DrawTextW(L"刷新", 2, m_smallFmt.get(), rr, textB.get());
            }
        }

        // 手动关闭按钮 (×)
        {
            const D2D1_RECT_F xr = D2D1::RectF(m_rcClose.x * s, m_rcClose.y * s,
                                               (m_rcClose.x + m_rcClose.w) * s,
                                               (m_rcClose.y + m_rcClose.h) * s);
            LiquidGlass::DrawGlassPill(ctx, xr, 9.0f * s, m_hoverClose, m_hoverClose, dangerCol, m_theme.dark, s);
            const float xcx = (m_rcClose.x + m_rcClose.w * 0.5f) * s;
            const float xcy = (m_rcClose.y + m_rcClose.h * 0.5f) * s;
            const float xd = 4.0f * s;
            ID2D1Brush* xb = m_hoverClose ? whiteB.get() : textB.get();
            ctx->DrawLine(D2D1::Point2F(xcx - xd, xcy - xd), D2D1::Point2F(xcx + xd, xcy + xd), xb, 1.55f * s);
            ctx->DrawLine(D2D1::Point2F(xcx + xd, xcy - xd), D2D1::Point2F(xcx - xd, xcy + xd), xb, 1.55f * s);
        }

        const auto bmpProps = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

        if (m_bgApps.empty()) {
            const D2D1_RECT_F emptyRc =
                D2D1::RectF(m_rcListViewport.x * s, m_rcListViewport.y * s,
                            (m_rcListViewport.x + m_rcListViewport.w) * s,
                            (m_rcListViewport.y + m_rcListViewport.h) * s);
            LiquidGlass::DrawGlassCard(ctx, emptyRc, 14.0f * s, false, m_theme.dark, s);
            if (m_smallFmt) {
                const wchar_t* msg = L"当前没有检测到驻留系统托盘的第三方后台应用";
                ctx->DrawTextW(msg, static_cast<UINT32>(wcslen(msg)), m_smallFmt.get(), emptyRc, subB.get());
            }
        } else {
            const D2D1_RECT_F clipRc = D2D1::RectF(
                (m_rcListViewport.x - 2.0f) * s, m_rcListViewport.y * s,
                (m_rcListViewport.x + m_rcListViewport.w + 2.0f) * s,
                (m_rcListViewport.y + m_rcListViewport.h) * s);
            ctx->PushAxisAlignedClip(clipRc, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

            // 分组标题：我的应用 / 系统应用（系统组默认收起，可在标题上点击展开）
            for (const auto& gh : m_groupHits) {
                const bool hot = m_dragActive && m_dragOverGroup == (gh.system ? 1 : 0);
                const D2D1_RECT_F hr = D2D1::RectF(gh.rc.x * s, gh.rc.y * s, (gh.rc.x + gh.rc.w) * s,
                                                   (gh.rc.y + gh.rc.h) * s);
                if (hot) {
                    LiquidGlass::DrawGlassPill(ctx, hr, 8.0f * s, true, true, accentCol, m_theme.dark, s);
                }
                const wchar_t* title = gh.system ? L"系统应用" : L"我的应用";
                const std::wstring cnt = std::to_wstring(gh.system ? sysCount : userCount);
                if (m_itemFmt) {
                    const D2D1_RECT_F tr = D2D1::RectF((gh.rc.x + 4.0f) * s, gh.rc.y * s,
                                                       (gh.rc.x + 56.0f) * s,
                                                       (gh.rc.y + gh.rc.h) * s);
                    ctx->DrawTextW(title, static_cast<UINT32>(wcslen(title)), m_itemFmt.get(), tr,
                                   hot ? whiteB.get() : textB.get());
                    const D2D1_RECT_F cr = D2D1::RectF((gh.rc.x + 62.0f) * s, gh.rc.y * s,
                                                       (gh.rc.x + 110.0f) * s,
                                                       (gh.rc.y + gh.rc.h) * s);
                    ctx->DrawTextW(cnt.c_str(), static_cast<UINT32>(cnt.size()), m_itemFmt.get(), cr,
                                   hot ? whiteB.get() : subB.get());
                }
                if (gh.system && m_smallFmt) {
                    const wchar_t* chev = m_systemExpanded ? L"⌄" : L"›";
                    const D2D1_RECT_F vr = D2D1::RectF((gh.rc.x + gh.rc.w - 30.0f) * s, gh.rc.y * s,
                                                       (gh.rc.x + gh.rc.w - 4.0f) * s,
                                                       (gh.rc.y + gh.rc.h) * s);
                    ctx->DrawTextW(chev, static_cast<UINT32>(wcslen(chev)), m_smallFmt.get(), vr,
                                   hot ? whiteB.get() : subB.get());
                }
            }

            for (size_t i = 0; i < m_trayHits.size(); ++i) {
                const auto& hit = m_trayHits[i];
                if (hit.appIndex >= m_bgApps.size()) continue;
                const auto& app = m_bgApps[hit.appIndex];
                const auto& r = hit.cardRc;
                const bool dragItem = m_dragActive && static_cast<size_t>(hit.appIndex) == m_dragIndex;
                const bool hov = dragItem || (static_cast<int>(i) == m_hoverTray);
                const bool groupHov = hov && m_hoverGroup && static_cast<int>(i) == m_hoverTray;
                const bool pinned = m_callbacks.isTrayAppPinned && m_callbacks.isTrayAppPinned(app.pinKey);

                const D2D1_RECT_F dr = D2D1::RectF(r.x * s, r.y * s, (r.x + r.w) * s, (r.y + r.h) * s);
                LiquidGlass::DrawGlassPill(ctx, dr, 11.0f * s,
                                           (hov && !m_hoverPin && !groupHov) || dragItem, dragItem,
                                           accentCol, m_theme.dark, s);

                // 恢复后台应用原始彩色高清图标！
                const auto& ico = !app.colorIcon.Empty() ? app.colorIcon
                                                         : (m_theme.dark ? app.monoWhiteIcon : app.monoDarkIcon);
                if (!ico.Empty()) {
                    winrt::com_ptr<ID2D1Bitmap1> bmp;
                    if (SUCCEEDED(ctx->CreateBitmap(
                            D2D1::SizeU(static_cast<UINT32>(ico.width), static_cast<UINT32>(ico.height)),
                            ico.bgra.data(), static_cast<UINT32>(ico.width) * 4, bmpProps, bmp.put())) &&
                        bmp) {
                        const float icoSz = 18.0f * s;
                        const float ix = (r.x + 9.0f) * s;
                        const float iy = (r.y + r.h * 0.5f) * s - icoSz * 0.5f;
                        const D2D1_RECT_F dst = D2D1::RectF(ix, iy, ix + icoSz, iy + icoSz);
                        ctx->DrawBitmap(bmp.get(), &dst, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                    }
                } else {
                    ctx->FillEllipse(
                        D2D1::Ellipse(D2D1::Point2F((r.x + 16.0f) * s, (r.y + r.h * 0.5f) * s), 3.5f * s,
                                      3.5f * s),
                        dotB.get());
                }

                if (m_itemFmt) {
                    const float txtRight = hit.pinRc.x - 2;
                    const D2D1_RECT_F txtRc =
                        D2D1::RectF((r.x + 31.0f) * s, r.y * s, txtRight * s, (r.y + r.h) * s);
                    ctx->DrawTextW(app.name.c_str(), static_cast<UINT32>(app.name.size()), m_itemFmt.get(),
                                   txtRc, textB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }

                // 默认不显示「⋯」分组按钮；悬停该行时出现在图钉右侧，移上去自动弹出三个操作
                if (hov) {
                    const D2D1_RECT_F gr = D2D1::RectF(hit.groupRc.x * s, hit.groupRc.y * s,
                                                       (hit.groupRc.x + hit.groupRc.w) * s,
                                                       (hit.groupRc.y + hit.groupRc.h) * s);
                    if (groupHov) {
                        LiquidGlass::DrawGlassPill(ctx, gr, 7.0f * s, true, false, accentCol, m_theme.dark, s);
                    }
                    const float gcx = (hit.groupRc.x + hit.groupRc.w * 0.5f) * s;
                    const float gcy = (hit.groupRc.y + hit.groupRc.h * 0.5f) * s;
                    ID2D1Brush* gb = groupHov ? whiteB.get() : subB.get();
                    for (int d = -1; d <= 1; ++d) {
                        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(gcx + static_cast<float>(d) * 3.6f * s, gcy),
                                                       1.25f * s, 1.25f * s),
                                         gb);
                    }
                }

                // 右侧「固定到顶部菜单栏」图钉按钮
                const bool pinHov = (hov && m_hoverPin);
                const D2D1_RECT_F pr = D2D1::RectF(hit.pinRc.x * s, hit.pinRc.y * s,
                                                   (hit.pinRc.x + hit.pinRc.w) * s,
                                                   (hit.pinRc.y + hit.pinRc.h) * s);
                if (pinned || pinHov) {
                    LiquidGlass::DrawGlassPill(ctx, pr, 7.0f * s, pinHov, pinned, accentCol, m_theme.dark, s);
                }
                const float pcx = (hit.pinRc.x + hit.pinRc.w * 0.5f) * s;
                const float pcy = (hit.pinRc.y + hit.pinRc.h * 0.5f) * s;
                DrawPinVectorGlyph(ctx, pcx, pcy, s, pinned,
                                   pinned ? whiteB.get() : (pinHov ? textB.get() : subB.get()));
            }

            // 滚动条指示器（后台应用超出可视区时自动显示）
            const float maxSc = MaxListScrollDip();
            if (maxSc > 1.0f) {
                const float viewH = m_rcListViewport.h;
                const float thumbH = std::max(26.0f, viewH * (viewH / (viewH + maxSc)));
                const float thumbY =
                    m_rcListViewport.y + (viewH - thumbH) * (m_scrollDip / maxSc);
                const float sx = (m_rcListViewport.x + m_rcListViewport.w - 4.0f) * s;
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(sx, thumbY * s, sx + 3.5f * s, (thumbY + thumbH) * s),
                                      1.8f * s, 1.8f * s),
                    scrollB.get());
            }

            ctx->PopAxisAlignedClip();
        }

        for (size_t i = 0; i < m_tiles.size(); ++i) {
            const auto& t = m_tiles[i];
            const D2D1_RECT_F tr =
                D2D1::RectF(t.rc.x * s, t.rc.y * s, (t.rc.x + t.rc.w) * s, (t.rc.y + t.rc.h) * s);
            LiquidGlass::DrawGlassPill(ctx, tr, 13.0f * s, static_cast<int>(i) == m_hoverTile, false,
                                       accentCol, m_theme.dark, s);
            if (m_centerFmt) {
                ctx->DrawTextW(t.label.c_str(), static_cast<UINT32>(t.label.size()), m_centerFmt.get(), tr,
                               textB.get());
            }
        }

        const D2D1_RECT_F fr = D2D1::RectF(m_rcFooter.x * s, m_rcFooter.y * s,
                                           (m_rcFooter.x + m_rcFooter.w) * s,
                                           (m_rcFooter.y + m_rcFooter.h) * s);
        LiquidGlass::DrawGlassPill(ctx, fr, 12.0f * s, m_hoverFooter, tbHidden, accentCol, m_theme.dark, s);
        if (m_centerFmt) {
            const wchar_t* ftxt = tbHidden ? L"临时显示 Windows 原生任务栏 (Ctrl+Alt+T)"
                                           : L"隐藏 Windows 原生任务栏 (Ctrl+Alt+T)";
            ctx->DrawTextW(ftxt, static_cast<UINT32>(wcslen(ftxt)), m_centerFmt.get(), fr,
                           tbHidden ? whiteB.get() : textB.get());
        }
    });
}

LRESULT CALLBACK DockTrayPopupWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    DockTrayPopupWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<DockTrayPopupWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<DockTrayPopupWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT DockTrayPopupWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ACTIVATE: {
            // 点击面板以外（桌面 / 其他窗口 / 其他应用）即自动收起；面板内部操作与拖拽排序、右键菜单不收起。
            const bool rightButtonDown = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
            if (LOWORD(wParam) == WA_INACTIVE && m_visible && GetTickCount64() >= m_autoHideSuppressUntil && !rightButtonDown && !m_dragActive &&
                !m_dragCandidate && !(m_contextMenu && m_contextMenu->IsVisible())) {
                // 记录自动收起落点/来源，供「再点同一托盘图标」判定为收起而非重新打开。
                if (GetCursorPos(&m_lastOutsideHidePt)) {
                    m_lastOutsideHideTick = GetTickCount64();
                    m_lastOutsideHideSource = m_anchorSource;
                }
                Hide();
            }
            return 0;
        }

        case kMsgTrayAsyncRefreshed: {
            if (wParam == 1 && m_callbacks.onBgAppQuit) {
                m_callbacks.onBgAppQuit();
            }
            if (!m_visible) return 0;
            if (m_dragActive || m_dragCandidate) {
                // 拖拽排序进行中，忽略后台上报刷新，避免顺序被重置
                return 0;
            }
            auto fresh = TrayBridge::GetCachedBackgroundApps();
            std::stable_sort(fresh.begin(), fresh.end(),
                             [this](const BackgroundTrayApp& a, const BackgroundTrayApp& b) {
                                 const bool ga = IsSystemApp(a.pinKey);
                                 const bool gb = IsSystemApp(b.pinKey);
                                 if (ga != gb) return !ga;  // 「我的应用」组始终排在「系统应用」之前
                                 const bool pa = m_callbacks.isTrayAppPinned && m_callbacks.isTrayAppPinned(a.pinKey);
                                 const bool pb = m_callbacks.isTrayAppPinned && m_callbacks.isTrayAppPinned(b.pinKey);
                                 if (pa != pb) return pa;  // 固定组置顶
                                 const int ra = m_callbacks.trayAppOrderIndex
                                                    ? m_callbacks.trayAppOrderIndex(a.pinKey)
                                                    : 0x7fffffff;
                                 const int rb = m_callbacks.trayAppOrderIndex
                                                    ? m_callbacks.trayAppOrderIndex(b.pinKey)
                                                    : 0x7fffffff;
                                 if (!pa) {
                                     const bool aNew = ra == 0x7fffffff;
                                     const bool bNew = rb == 0x7fffffff;
                                     if (aNew != bNew) return aNew;  // 新开 app 在自由区最前
                                 }
                                 if (ra != rb) return ra < rb;
                                 return a.name < b.name;
                             });
            m_bgApps = std::move(fresh);
            RebuildVisibleTrayRects();
            Redraw();
            return 0;
        }

        case WM_TIMER:
            if (wParam == kTimerTrayAnim) {
                StepPopAnim();
            } else if (wParam == kTimerTrayOutsideGuard) {
                if (!m_visible) {
                    KillTimer(hwnd, kTimerTrayOutsideGuard);
                    return 0;
                }
                const bool down = ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) ||
                                  ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
                const bool rightButtonDown = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
                const bool newDown = down && !m_outsideGuardPrevDown;
                m_outsideGuardPrevDown = down;
                if (newDown && !rightButtonDown && GetTickCount64() >= m_autoHideSuppressUntil && !m_dragActive && !m_dragCandidate &&
                    !(m_contextMenu && m_contextMenu->IsVisible())) {
                    POINT pt{};
                    RECT rc{};
                    if (GetCursorPos(&pt) && GetWindowRect(hwnd, &rc) && !PtInRect(&rc, pt)) {
                        // 记录自动收起落点/来源，供「再点同一托盘图标」判定为收起而非重新打开。
                        m_lastOutsideHidePt = pt;
                        m_lastOutsideHideTick = GetTickCount64();
                        m_lastOutsideHideSource = m_anchorSource;
                        Hide();
                    }
                }
            }
            return 0;

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                m_lastOutsideHideTick = 0;  // 主动关闭：作废旧的外部收起记录
                Hide();
                return 0;
            }
            break;

        case WM_CAPTURECHANGED:
            if (m_dragActive || m_dragCandidate) {
                m_dragActive = false;
                m_dragCandidate = false;
                m_hoverTray = -1;
                Redraw();
            }
            return 0;

        case WM_LBUTTONDOWN: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            if (m_rcListViewport.Contains(lx, ly)) {
                for (const auto& hit : m_trayHits) {
                    if (!hit.cardRc.Contains(lx, ly) || hit.appIndex >= m_bgApps.size()) continue;
                    // 图钉/分组按钮上按下时不启动拖拽（交给 UP / 悬停菜单处理点击）
                    if (hit.pinRc.Contains(lx, ly) || hit.groupRc.Contains(lx, ly)) break;
                    m_dragCandidate = true;
                    m_dragActive = false;
                    m_dragIndex = hit.appIndex;
                    m_dragDownClient = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                    m_hoverTray = -1;
                    SetCapture(hwnd);
                    return 0;
                }
            }
            break;
        }

        case WM_MOUSEWHEEL: {
            const float maxSc = MaxListScrollDip();
            if (maxSc > 1.0f) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                m_scrollDip = mathx::Clamp(m_scrollDip - (delta > 0 ? 38.0f : -38.0f), 0.0f, maxSc);
                RebuildVisibleTrayRects();
                Redraw();
            }
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (m_dragCandidate) {
                const int px = GET_X_LPARAM(lParam);
                const int py = GET_Y_LPARAM(lParam);
                if (!m_dragActive) {
                    const int dx = px - m_dragDownClient.x;
                    const int dy = py - m_dragDownClient.y;
                    if (dx * dx + dy * dy >= static_cast<int>(25.0f * m_dpiScale * m_dpiScale)) {
                        m_dragActive = true;
                    }
                }
                if (m_dragActive) {
                    const float dPad = m_glass.ShadowPadPx() / m_dpiScale;
                    const float dlx = static_cast<float>(px) / m_dpiScale - dPad;
                    const float dly = static_cast<float>(py) / m_dpiScale - dPad;
                    int newOverGroup = -1;
                    for (const auto& gh : m_groupHits) {
                        if (gh.rc.Contains(dlx, dly)) {
                            newOverGroup = gh.system ? 1 : 0;
                            break;
                        }
                    }
                    if (newOverGroup != m_dragOverGroup) {
                        m_dragOverGroup = newOverGroup;
                        Redraw();
                    }
                    if (m_dragOverGroup >= 0) {
                        m_hoverTray = -1;
                        return 0;
                    }
                    int target = static_cast<int>(m_dragIndex);
                    if (dly <= m_rcListViewport.y) {
                        target = 0;
                    } else if (dly >= m_rcListViewport.y + m_rcListViewport.h) {
                        target = static_cast<int>(m_bgApps.size()) - 1;
                    } else {
                        float best = 1.0e18f;
                        for (const auto& h : m_trayHits) {
                            const float cx = h.cardRc.x + h.cardRc.w * 0.5f;
                            const float cy = h.cardRc.y + h.cardRc.h * 0.5f;
                            const float dd = (cx - dlx) * (cx - dlx) + (cy - dly) * (cy - dly);
                            if (dd < best) {
                                best = dd;
                                target = static_cast<int>(h.appIndex);
                            }
                        }
                    }
                    if (target != static_cast<int>(m_dragIndex) && !m_bgApps.empty() &&
                        m_dragIndex < m_bgApps.size()) {
                        BackgroundTrayApp moving = std::move(m_bgApps[m_dragIndex]);
                        m_bgApps.erase(m_bgApps.begin() + static_cast<ptrdiff_t>(m_dragIndex));
                        target = std::clamp(target, 0, static_cast<int>(m_bgApps.size()));
                        m_bgApps.insert(m_bgApps.begin() + target, std::move(moving));
                        m_dragIndex = static_cast<size_t>(target);
                    }
                    m_hoverTray = -1;
                    RebuildVisibleTrayRects();
                    Redraw();
                }
                return 0;
            }
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            int ht = -1, hq = -1;
            bool hp = false;
            bool hg = false;
            if (m_rcListViewport.Contains(lx, ly)) {
                for (size_t i = 0; i < m_trayHits.size(); ++i) {
                    if (m_trayHits[i].cardRc.Contains(lx, ly)) {
                        ht = static_cast<int>(i);
                        hp = m_trayHits[i].pinRc.Contains(lx, ly);
                        hg = !hp && m_trayHits[i].groupRc.Contains(lx, ly);
                        break;
                    }
                }
            }
            for (size_t i = 0; i < m_tiles.size(); ++i) {
                if (m_tiles[i].rc.Contains(lx, ly)) {
                    hq = static_cast<int>(i);
                    break;
                }
            }
            const bool hc = m_rcCollapse.Contains(lx, ly);
            const bool hr = m_rcRefresh.Contains(lx, ly);
            const bool hcl = m_rcClose.Contains(lx, ly);
            const bool hf = m_rcFooter.Contains(lx, ly);
            if (ht != m_hoverTray || hp != m_hoverPin || hg != m_hoverGroup || hq != m_hoverTile ||
                hc != m_hoverCollapse || hr != m_hoverRefresh || hcl != m_hoverClose || hf != m_hoverFooter) {
                m_hoverTray = ht;
                m_hoverPin = hp;
                m_hoverGroup = hg;
                m_hoverTile = hq;
                m_hoverCollapse = hc;
                m_hoverRefresh = hr;
                m_hoverClose = hcl;
                m_hoverFooter = hf;
                Redraw();
            }
            return 0;
        }

        case WM_RBUTTONUP: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            if (m_rcListViewport.Contains(lx, ly)) {
                for (const auto& hit : m_trayHits) {
                    if (!hit.cardRc.Contains(lx, ly) || hit.appIndex >= m_bgApps.size()) continue;
                    POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                    ClientToScreen(hwnd, &pt);
                    ShowAppContextMenu(m_bgApps[hit.appIndex], pt.x, pt.y);
                    return 0;
                }
            }
            return 0;
        }

        case WM_CONTEXTMENU: {
            // 键盘/合成右键也会走 WM_CONTEXTMENU：命中后台托盘应用卡片时，优先弹出该应用的原生托盘右键菜单
            // （复用 TrayBridge::TriggerNativeTrayContextMenuAt），绝不把它当成左键去激活/打开应用。
            POINT spt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (spt.x == -1 && spt.y == -1) {
                if (!GetCursorPos(&spt)) return 0;  // 键盘触发时 lParam 为 (-1,-1)，退化到当前光标
            }
            POINT cpt = spt;
            ScreenToClient(hwnd, &cpt);
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(cpt.x) / m_dpiScale - padDip;
            const float ly = static_cast<float>(cpt.y) / m_dpiScale - padDip;
            if (m_rcListViewport.Contains(lx, ly)) {
                for (const auto& hit : m_trayHits) {
                    if (!hit.cardRc.Contains(lx, ly) || hit.appIndex >= m_bgApps.size()) continue;
                    ShowAppContextMenu(m_bgApps[hit.appIndex], spt.x, spt.y);
                    return 0;
                }
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (m_dragActive) {
                bool groupChanged = false;
                if (m_dragOverGroup >= 0 && m_dragIndex < m_bgApps.size()) {
                    const BackgroundTrayApp moved = m_bgApps[m_dragIndex];
                    const bool wantSystem = (m_dragOverGroup == 1);
                    if (IsSystemApp(moved.pinKey) != wantSystem && m_callbacks.onSetTrayAppSystem) {
                        m_callbacks.onSetTrayAppSystem(moved.pinKey, wantSystem);
                        groupChanged = true;
                    }
                }
                if (!groupChanged) {
                    std::vector<std::wstring> order;
                    order.reserve(m_bgApps.size());
                    for (const auto& a : m_bgApps) {
                        if (!a.pinKey.empty()) order.push_back(a.pinKey);
                    }
                    if (m_callbacks.onReorderTrayApps) m_callbacks.onReorderTrayApps(order);
                }
                m_dragActive = false;
                m_dragCandidate = false;
                m_dragOverGroup = -1;
                m_hoverTray = -1;
                if (GetCapture() == hwnd) ReleaseCapture();
                // 立即按「分组 + 固定组置顶 + 新拖拽顺序」重排
                RefreshIcons(true);
                Redraw();
                return 0;
            }
            if (m_dragCandidate) {
                // 未超过拖拽阈值：视为普通点击，继续走下方激活逻辑
                m_dragCandidate = false;
                if (GetCapture() == hwnd) ReleaseCapture();
            }
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;

            if (m_rcClose.Contains(lx, ly)) {
                m_lastOutsideHideTick = 0;  // 主动关闭（×）：作废旧的外部收起记录
                Hide();
                return 0;
            }
            if (m_rcCollapse.Contains(lx, ly)) {
                if (m_callbacks.onToggleTrayCollapsed) m_callbacks.onToggleTrayCollapsed();
                Redraw();
                return 0;
            }
            if (m_rcRefresh.Contains(lx, ly)) {
                RefreshIcons(false);
                Redraw();
                return 0;
            }
            if (m_rcFooter.Contains(lx, ly)) {
                if (m_callbacks.onToggleNativeTaskbar) m_callbacks.onToggleNativeTaskbar();
                Redraw();
                return 0;
            }
            if (m_rcListViewport.Contains(lx, ly)) {
                for (const auto& hit : m_trayHits) {
                    if (!hit.cardRc.Contains(lx, ly) || hit.appIndex >= m_bgApps.size()) continue;
                    const BackgroundTrayApp chosen = m_bgApps[hit.appIndex];
                    if (hit.pinRc.Contains(lx, ly)) {
                        if (m_callbacks.onTogglePinTrayApp) m_callbacks.onTogglePinTrayApp(chosen.pinKey);
                        RefreshIcons(true);
                        Redraw();
                        return 0;
                    }
                    if (hit.groupRc.Contains(lx, ly)) {
                        if (!(m_contextMenu && m_contextMenu->IsVisible())) {
                            POINT sp{static_cast<LONG>(std::lround(
                                         (hit.groupRc.x + hit.groupRc.w + padDip) * m_dpiScale)),
                                     static_cast<LONG>(std::lround(
                                         (hit.groupRc.y + padDip) * m_dpiScale))};
                            ClientToScreen(hwnd, &sp);
                            ShowGroupActionMenu(chosen, sp.x, sp.y);
                        }
                        return 0;
                    }
                    // 托盘专用应用（无可见主窗口，如 Tailscale / OneNote）：左键 = 点击其 Windows 托盘图标，
                    // 先收起抽屉并弹出原生托盘菜单；触发不了才回退常规激活路径（OneNote 会在激活路径内启动主程序）。
                    const bool trayOnly = (!chosen.mainHwnd || !IsWindowVisible(chosen.mainHwnd));
                    if (trayOnly) {
                        POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                        ClientToScreen(hwnd, &pt);
                        Hide();
                        if (TrayBridge::TriggerNativeTrayContextMenuAt(chosen, pt.x, pt.y)) {
                            return 0;
                        }
                    }
                    // 操作后保持托盘抽屉打开，由用户手动关闭
                    TrayBridge::ActivateOrLaunchBackgroundApp(chosen);
                    return 0;
                }
            }
            for (const auto& gh : m_groupHits) {
                if (gh.rc.Contains(lx, ly)) {
                    if (gh.system) {
                        m_systemExpanded = !m_systemExpanded;
                        RebuildVisibleTrayRects();
                        Redraw();
                    }
                    return 0;
                }
            }
            for (const auto& t : m_tiles) {
                if (t.rc.Contains(lx, ly)) {
                    switch (t.id) {
                        case 7:
                            Hide();
                            if (m_callbacks.onOpenPreferences) m_callbacks.onOpenPreferences();
                            break;
                        case 5:
                            Launcher::Launch(L"%WINDIR%\\System32\\Taskmgr.exe");
                            break;
                        case 6:
                            Launcher::Launch(L"ms-settings:");
                            break;
                    }
                    return 0;
                }
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
