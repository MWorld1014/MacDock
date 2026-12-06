#include "pch.h"

#include "core/MathUtil.h"
#include "dock/SecondaryDockWindow.h"
#include "shell/FullscreenDetector.h"
#include "shell/TaskbarController.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kSecRenderClass[] = L"MacDockSecondaryRenderWnd";
constexpr wchar_t kSecInputClass[] = L"MacDockSecondaryInputWnd";
constexpr UINT kSecAppBarMsg = WM_APP + 39;

float ComputeSecContainerThicknessDip(const DockConfig& cfg) {
    const float maxIcon = cfg.iconSize * std::max(1.0f, cfg.magnification);
    return std::max(168.0f, maxIcon + cfg.paddingY * 2.0f + cfg.bottomMargin + 68.0f);
}

void EnableSecondaryHostBackdrop(HWND hwnd) {
    if (!hwnd) return;
    const MARGINS margins{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);
    const BOOL hostBackdrop = TRUE;
    if (SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &hostBackdrop, sizeof(hostBackdrop)))) {
        return;
    }

    struct AccentPolicy {
        int AccentState;
        int AccentFlags;
        uint32_t GradientColor;
        int AnimationId;
    };
    struct WinCompAttrData {
        int Attribute;
        PVOID Data;
        SIZE_T SizeOfData;
    };
    using SetWcaFn = BOOL(WINAPI*)(HWND, WinCompAttrData*);
    static SetWcaFn fn = []() -> SetWcaFn {
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        return u32 ? reinterpret_cast<SetWcaFn>(GetProcAddress(u32, "SetWindowCompositionAttribute")) : nullptr;
    }();
    if (fn) {
        AccentPolicy policy{5 /* ACCENT_ENABLE_HOSTBACKDROP */, 2, 0, 0};
        WinCompAttrData data{19 /* WCA_ACCENT_POLICY */, &policy, sizeof(policy)};
        fn(hwnd, &data);
    }
}

}  // namespace

static DWORD QuerySecTokenIntegrityRid(HANDLE hProc) {
    if (!hProc) return 0;
    HANDLE tok = nullptr;
    if (!OpenProcessToken(hProc, TOKEN_QUERY, &tok) || !tok) return 0;
    DWORD len = 0;
    GetTokenInformation(tok, TokenIntegrityLevel, nullptr, 0, &len);
    DWORD rid = 0;
    if (len > 0) {
        std::vector<uint8_t> buf(len);
        auto* til = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf.data());
        if (GetTokenInformation(tok, TokenIntegrityLevel, til, len, &len) && til->Label.Sid) {
            const DWORD subCnt = *GetSidSubAuthorityCount(til->Label.Sid);
            if (subCnt > 0) rid = *GetSidSubAuthority(til->Label.Sid, subCnt - 1);
        }
    }
    CloseHandle(tok);
    return rid;
}

static bool IsSecIntegrityHigherThanExplorer() {
    const DWORD selfRid = QuerySecTokenIntegrityRid(GetCurrentProcess());
    if (selfRid == 0) return false;
    HWND shellHwnd = GetShellWindow();
    DWORD shellPid = 0;
    if (shellHwnd) GetWindowThreadProcessId(shellHwnd, &shellPid);
    if (shellPid == 0) return false;
    DWORD shellRid = 0;
    if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, shellPid)) {
        shellRid = QuerySecTokenIntegrityRid(hp);
        CloseHandle(hp);
    }
    return (shellRid != 0) && (selfRid > shellRid);
}

SecondaryDockWindow::~SecondaryDockWindow() {
    Shutdown();
}

void SecondaryDockWindow::Shutdown() {
    UnregisterSecondaryAppBar();
    m_appBarFullscreenPaused = false;
    if (m_dropTarget) {
        if (m_inputHwnd) RevokeDragDrop(m_inputHwnd);
        m_dropTarget->Release();
        m_dropTarget = nullptr;
    }
    m_extDropActive = false;
    m_extDropStaleSec = 0.0f;
    m_slots.clear();
    m_target = nullptr;
    m_root = nullptr;
    m_dockStage = nullptr;
    m_reflectionsLayer = nullptr;
    m_reflectionClipGeo = nullptr;
    m_itemsLayer = nullptr;
    if (m_inputHwnd) {
        DestroyWindow(m_inputHwnd);
        m_inputHwnd = nullptr;
    }
    if (m_renderHwnd) {
        DestroyWindow(m_renderHwnd);
        m_renderHwnd = nullptr;
    }
}

void SecondaryDockWindow::Initialize(HINSTANCE hInst, CompositionHost& comp, GraphicsDevice& gfx,
                                     HMONITOR monitor, const DockConfig& config, const Theme& theme,
                                     Callbacks callbacks, int topMenuReservePx) {
    Shutdown();
    m_hInst = hInst;
    m_comp = &comp;
    m_gfx = &gfx;
    m_monitor = monitor;
    m_config = config;
    m_theme = theme;
    m_callbacks = std::move(callbacks);
    m_topMenuReservePx = topMenuReservePx;

    WNDCLASSEXW rwc{};
    rwc.cbSize = sizeof(rwc);
    rwc.hInstance = hInst;
    rwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    rwc.lpfnWndProc = &SecondaryDockWindow::RenderWndProc;
    rwc.lpszClassName = kSecRenderClass;
    RegisterClassExW(&rwc);

    WNDCLASSEXW iwc{};
    iwc.cbSize = sizeof(iwc);
    iwc.hInstance = hInst;
    iwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    iwc.lpfnWndProc = &SecondaryDockWindow::InputWndProc;
    iwc.lpszClassName = kSecInputClass;
    RegisterClassExW(&iwc);

    // 副屏渲染层严格对齐主屏：绝不对 WS_EX_NOREDIRECTIONBITMAP 窗口调用 SetLayeredWindowAttributes（会破坏副屏 DWM MPO / 硬件指针合成平面）
    m_renderHwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_TOPMOST |
            WS_EX_NOACTIVATE,
        kSecRenderClass, L"MacDockSecondaryRender", WS_POPUP, 0, 0, 400, 160, nullptr, nullptr, hInst, this);
    if (!m_renderHwnd) return;
    EnableSecondaryHostBackdrop(m_renderHwnd);

    m_inputHwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kSecInputClass, L"MacDockSecondaryInput", WS_POPUP, 0, 0, 200, 48, nullptr, nullptr, hInst, this);
    if (m_inputHwnd) {
        SetLayeredWindowAttributes(m_inputHwnd, 0, 1, LWA_ALPHA);
        // 放行 UIPI 跨权限拖放消息并允许从桌面/文件夹/磁盘直接拖入文件到副屏 Dock！
        ChangeWindowMessageFilterEx(m_inputHwnd, WM_DROPFILES, MSGFLT_ALLOW, nullptr);
        ChangeWindowMessageFilterEx(m_inputHwnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
        ChangeWindowMessageFilterEx(m_inputHwnd, 0x0049 /*WM_COPYGLOBALDATA*/, MSGFLT_ALLOW, nullptr);
        DragAcceptFiles(m_inputHwnd, TRUE);
        if (!IsSecIntegrityHigherThanExplorer()) {
            DropCallbacks cbs;
            cbs.onDragOver = [this](POINT pt, const std::vector<std::wstring>&) -> DWORD {
                m_pointerDipX = static_cast<float>(pt.x - m_winLeftPx) / m_dpiScale;
                m_pointerDipY = static_cast<float>(pt.y - m_winTopPx) / m_dpiScale;
                m_pointerInside = true;
                m_extDropActive = true;
                m_extDropStaleSec = 0.0f;
                m_revealState.revealActive = true;
                m_revealState.hideCooldownSec = 0.0f;
                if (m_callbacks.onWake) m_callbacks.onWake();
                return DROPEFFECT_COPY;
            };
            cbs.onDragLeave = [this]() {
                m_extDropActive = false;
                m_extDropStaleSec = 0.0f;
                m_pointerInside = false;
                if (m_callbacks.onWake) m_callbacks.onWake();
            };
            cbs.onDrop = [this](POINT pt, const std::vector<std::wstring>& paths) {
                m_extDropActive = false;
                m_extDropStaleSec = 0.0f;
                m_pointerInside = false;
                const float dipX = static_cast<float>(pt.x - m_winLeftPx) / m_dpiScale;
                const float dipY = static_cast<float>(pt.y - m_winTopPx) / m_dpiScale;
                int hit = DockLayout::HitTest(m_layout, dipX, dipY);
                if (hit < 0 && !m_layout.items.empty()) {
                    const bool vert = DockLayout::IsVertical(DockLayout::ParseOrientation(m_config.dockPosition));
                    float bestDist = std::max(34.0f, m_config.iconSize * 0.72f);
                    for (size_t i = 0; i < m_layout.items.size() && i < m_slots.size(); ++i) {
                        if (m_slots[i].kind == DockSlotKind::Separator) continue;
                        const auto& lay = m_layout.items[i];
                        const float dAxis = vert ? std::fabs(dipY - lay.centerY) : std::fabs(dipX - lay.centerX);
                        const float dCross = vert ? std::fabs(dipX - lay.centerX) : std::fabs(dipY - lay.centerY);
                        if (dAxis < bestDist && dCross <= std::max(lay.width, lay.height) * 0.95f + 22.0f) {
                            bestDist = dAxis;
                            hit = static_cast<int>(i);
                        }
                    }
                }
                if (m_callbacks.onFilesDropped) {
                    m_callbacks.onFilesDropped(pt, paths, hit, m_monitor);
                }
                if (m_callbacks.onWake) m_callbacks.onWake();
            };
            m_dropTarget = new DockDropTarget(std::move(cbs));
            if (FAILED(RegisterDragDrop(m_inputHwnd, m_dropTarget))) {
                m_dropTarget->Release();
                m_dropTarget = nullptr;
            }
        }
    }

    auto compositor = m_comp->GetCompositor();
    m_target = m_comp->CreateWindowTarget(m_renderHwnd, true);
    m_root = compositor.CreateContainerVisual();
    m_root.RelativeSizeAdjustment({1.0f, 1.0f});
    m_target.Root(m_root);

    m_dockStage = compositor.CreateContainerVisual();
    m_dockStage.RelativeSizeAdjustment({1.0f, 1.0f});
    m_root.Children().InsertAtTop(m_dockStage);

    m_plate.Initialize(*m_comp);
    m_dockStage.Children().InsertAtTop(m_plate.Root());

    m_reflectionsLayer = compositor.CreateContainerVisual();
    m_reflectionsLayer.RelativeSizeAdjustment({1.0f, 1.0f});
    m_reflectionClipGeo = compositor.CreateRoundedRectangleGeometry();
    m_reflectionsLayer.Clip(compositor.CreateGeometricClip(m_reflectionClipGeo));
    m_dockStage.Children().InsertAtTop(m_reflectionsLayer);

    m_itemsLayer = compositor.CreateContainerVisual();
    m_itemsLayer.RelativeSizeAdjustment({1.0f, 1.0f});
    m_dockStage.Children().InsertAtTop(m_itemsLayer);

    UpdateMonitorGeometry();
    m_effects.Initialize(*m_comp, m_dpiScale, m_theme);
    m_effects.SetIndicatorStyle(m_config.indicatorStyle);
    RebuildPlate();
    m_tooltip.Initialize(*m_comp, *m_gfx, m_plate.HostBackdrop(), m_plate.BackdropSupported());
    m_root.Children().InsertAtTop(m_tooltip.Root());
    ShowWindow(m_renderHwnd, SW_SHOWNOACTIVATE);
    if (m_inputHwnd) ShowWindow(m_inputHwnd, SW_SHOWNOACTIVATE);
    RegisterSecondaryAppBar();
}

void SecondaryDockWindow::UpdateMonitorGeometry() {
    if (!m_monitor || !m_renderHwnd) return;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(m_monitor, &mi)) return;

    UINT dpiX = 96, dpiY = 96;
    if (FAILED(GetDpiForMonitor(m_monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)) || dpiX == 0) {
        dpiX = 96;
    }
    m_dpiScale = static_cast<float>(dpiX) / 96.0f;

    m_monLeftPx = mi.rcMonitor.left;
    m_monTopPx = mi.rcMonitor.top;
    m_monRightPx = mi.rcMonitor.right;
    m_monBottomPx = mi.rcMonitor.bottom;
    const int monW = std::max(320, m_monRightPx - m_monLeftPx);
    const int monH = std::max(240, m_monBottomPx - m_monTopPx);

    const DockOrientation ori = DockLayout::ParseOrientation(m_config.dockPosition);
    const float thickDip = ComputeSecContainerThicknessDip(m_config);
    const int thickPx = std::max(120, static_cast<int>(std::ceil(thickDip * m_dpiScale)));

    if (ori == DockOrientation::Bottom) {
        m_winLeftPx = m_monLeftPx;
        m_winWidthPx = monW;
        m_winHeightPx = std::min(monH, thickPx);
        m_winTopPx = m_monBottomPx - m_winHeightPx;
    } else if (ori == DockOrientation::Top) {
        const int topOff = (m_config.menuBarEnabled && !m_config.menuBarAutoHide)
                               ? (m_topMenuReservePx > 0 ? m_topMenuReservePx
                                                         : static_cast<int>(std::ceil(28.0f * m_dpiScale)))
                               : 0;
        m_winLeftPx = m_monLeftPx;
        m_winWidthPx = monW;
        m_winHeightPx = std::min(monH, thickPx);
        m_winTopPx = m_monTopPx + topOff;
    } else if (ori == DockOrientation::Left) {
        m_winLeftPx = m_monLeftPx;
        m_winTopPx = m_monTopPx;
        m_winWidthPx = std::min(monW, thickPx);
        m_winHeightPx = monH;
    } else {
        m_winWidthPx = std::min(monW, thickPx);
        m_winLeftPx = m_monRightPx - m_winWidthPx;
        m_winTopPx = m_monTopPx;
        m_winHeightPx = monH;
    }

    m_containerDipW = static_cast<float>(m_winWidthPx) / m_dpiScale;
    m_containerDipH = static_cast<float>(m_winHeightPx) / m_dpiScale;
    SetWindowPos(m_renderHwnd, HWND_TOPMOST, m_winLeftPx, m_winTopPx, m_winWidthPx, m_winHeightPx,
                 SWP_NOACTIVATE);
    m_lastInputRectPx = {};
    m_forceLayoutPass = true;
    // 立即计算并提交首帧布局与副屏输入窗位置，确保即使主消息循环处于低功耗休眠态，副屏程序坞与点击热区也 100% 即刻可见可点！
    if (!m_slots.empty() && m_containerDipW > 32.0f && m_containerDipH > 32.0f) {
        m_stepInputs.assign(m_slots.size(), DockSlotInput{});
        for (size_t i = 0; i < m_slots.size(); ++i) {
            m_stepInputs[i].kind = m_slots[i].kind;
            m_stepInputs[i].scale = std::max(0.5f, m_slots[i].scale.value);
            m_stepInputs[i].appearance = 1.0f;
            m_stepInputs[i].customWidth = m_slots[i].customWidthDip;
            m_slots[i].indicatorOpacity.Snap(m_slots[i].running ? 1.0f : 0.0f);
            m_slots[i].badgeOpacity.Snap(m_slots[i].needsAttention ? 1.0f : 0.0f);
        }
        m_layout = DockLayout::Compute(m_stepInputs, m_containerDipW, m_containerDipH, m_config);
        ApplyLayout(m_layout);
        SyncInputBounds(m_layout);
    }
    if (m_callbacks.onWake) m_callbacks.onWake();
}

void SecondaryDockWindow::RebuildPlate() {
    if (!m_comp || !m_gfx) return;
    const DockOrientation ori = DockLayout::ParseOrientation(m_config.dockPosition);
    PlateMetrics pm;
    pm.vertical = DockLayout::IsVertical(ori);
    pm.thickness = static_cast<int>(std::lround((m_config.iconSize + m_config.paddingY * 2.0f) * m_dpiScale));
    pm.radius = std::round(m_config.cornerRadius * m_dpiScale);
    pm.blurSigma = m_config.blurRadius * m_dpiScale;
    pm.shadowSigma = std::max(3.0f, 7.2f * m_dpiScale);
    pm.shadowOffsetY = std::round(3.0f * m_dpiScale);
    pm.hairline = std::max(1, static_cast<int>(std::lround(1.0f * m_dpiScale)));
    pm.maxLength = pm.vertical ? m_winHeightPx : m_winWidthPx;
    pm.glassEnabled = m_config.dockGlassEnabled;
    pm.tintStyle = m_config.dockTintStyle;
    pm.stylePreset = m_config.dockTheme;
    m_plate.Rebuild(pm, m_theme.WithGlassOpacity(m_config.glassOpacity));
    m_effects.RebuildResources(m_dpiScale, m_theme);
    m_effects.SetIndicatorStyle(m_config.indicatorStyle);
    m_tooltip.RebuildResources(m_dpiScale, m_theme, m_plate.HostBackdrop(), m_plate.BackdropSupported());
    m_forceLayoutPass = true;
    // 立即计算并提交首帧布局与副屏输入窗位置，确保即使主消息循环处于低功耗休眠态，副屏程序坞与点击热区也 100% 即刻可见可点！
    if (!m_slots.empty() && m_containerDipW > 32.0f && m_containerDipH > 32.0f) {
        m_stepInputs.assign(m_slots.size(), DockSlotInput{});
        for (size_t i = 0; i < m_slots.size(); ++i) {
            m_stepInputs[i].kind = m_slots[i].kind;
            m_stepInputs[i].scale = std::max(0.5f, m_slots[i].scale.value);
            m_stepInputs[i].appearance = 1.0f;
            m_stepInputs[i].customWidth = m_slots[i].customWidthDip;
            m_slots[i].indicatorOpacity.Snap(m_slots[i].running ? 1.0f : 0.0f);
            m_slots[i].badgeOpacity.Snap(m_slots[i].needsAttention ? 1.0f : 0.0f);
        }
        m_layout = DockLayout::Compute(m_stepInputs, m_containerDipW, m_containerDipH, m_config);
        ApplyLayout(m_layout);
        SyncInputBounds(m_layout);
    }
    if (m_callbacks.onWake) m_callbacks.onWake();
}

void SecondaryDockWindow::UpdateConfigAndTheme(const DockConfig& config, const Theme& theme,
                                               int topMenuReservePx) {
    m_config = config;
    m_theme = theme;
    m_topMenuReservePx = topMenuReservePx;
    UpdateMonitorGeometry();
    RebuildPlate();
    for (auto& s : m_slots) {
        if (s.kind == DockSlotKind::Separator && s.separatorBrush) {
            s.separatorBrush.Color(m_theme.separator.ToWinRT());
        }
    }
    RegisterSecondaryAppBar();
}

void SecondaryDockWindow::RegisterSecondaryAppBar() {
    if (!m_renderHwnd || !m_monitor || m_inAppBarUpdate) return;
    const bool effDockHideMax = dock_hide_logic::EffectiveDockHideOnMaximized(
        m_config.hideOnMaximized, m_config.dockHideOnMaximized);
    const bool wantReserve =
        ((m_config.taskbarMode == L"appbar") || m_config.dockReserveWorkArea) && !m_config.alwaysAutoHide &&
        !effDockHideMax && !m_fullscreenActive && !m_appBarFullscreenPaused;
    if (!wantReserve) {
        UnregisterSecondaryAppBar();
        return;
    }

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(m_monitor, &mi)) return;

    m_inAppBarUpdate = true;
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = m_renderHwnd;
    abd.uCallbackMessage = kSecAppBarMsg;
    if (!m_appBarRegistered) {
        if (!SHAppBarMessage(ABM_NEW, &abd)) {
            m_inAppBarUpdate = false;
            return;
        }
        m_appBarRegistered = true;
    }

    const int reservePx = static_cast<int>(
        std::ceil((m_config.iconSize + m_config.paddingY * 2.0f + m_config.bottomMargin + 4.0f) * m_dpiScale));
    const DockOrientation ori = DockLayout::ParseOrientation(m_config.dockPosition);
    RECT rc = mi.rcMonitor;
    if (ori == DockOrientation::Bottom) {
        abd.uEdge = ABE_BOTTOM;
        rc.top = rc.bottom - reservePx;
    } else if (ori == DockOrientation::Top) {
        abd.uEdge = ABE_TOP;
        rc.top = mi.rcMonitor.top + m_topMenuReservePx;
        rc.bottom = rc.top + reservePx;
    } else if (ori == DockOrientation::Left) {
        abd.uEdge = ABE_LEFT;
        rc.right = rc.left + reservePx;
    } else {
        abd.uEdge = ABE_RIGHT;
        rc.left = rc.right - reservePx;
    }
    abd.rc = rc;
    if (!EqualRect(&abd.rc, &m_lastAppBarRect)) {
        SHAppBarMessage(ABM_QUERYPOS, &abd);
        if (abd.uEdge == ABE_BOTTOM) abd.rc.top = abd.rc.bottom - reservePx;
        else if (abd.uEdge == ABE_TOP) abd.rc.bottom = abd.rc.top + reservePx;
        else if (abd.uEdge == ABE_LEFT) abd.rc.right = abd.rc.left + reservePx;
        else abd.rc.left = abd.rc.right - reservePx;
        SHAppBarMessage(ABM_SETPOS, &abd);
        m_lastAppBarRect = abd.rc;
        TaskbarController::RefitMaximizedWindowsToWorkArea(m_monitor);
    }
    m_inAppBarUpdate = false;
}

void SecondaryDockWindow::UnregisterSecondaryAppBar() {
    if (!m_appBarRegistered || !m_renderHwnd) return;
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = m_renderHwnd;
    SHAppBarMessage(ABM_REMOVE, &abd);
    m_appBarRegistered = false;
    m_lastAppBarRect = {};
}

void SecondaryDockWindow::SyncSlots(const std::vector<SecondaryDockSlotView>& slots) {
    if (!m_comp || !m_itemsLayer || !m_reflectionsLayer) return;
    auto compositor = m_comp->GetCompositor();

    const bool countChanged = (m_slots.size() != slots.size());
    bool kindMismatch = countChanged;
    if (!kindMismatch) {
        for (size_t i = 0; i < slots.size(); ++i) {
            if (m_slots[i].kind != slots[i].kind) {
                kindMismatch = true;
                break;
            }
        }
    }

    if (kindMismatch) {
        m_itemsLayer.Children().RemoveAll();
        m_reflectionsLayer.Children().RemoveAll();
        m_slots.clear();
        m_slots.resize(slots.size());
        for (size_t i = 0; i < slots.size(); ++i) {
            auto& dst = m_slots[i];
            dst.kind = slots[i].kind;
            dst.visual = compositor.CreateSpriteVisual();
            if (dst.kind == DockSlotKind::Separator) {
                dst.separatorBrush = compositor.CreateColorBrush(m_theme.separator.ToWinRT());
                dst.visual.Brush(dst.separatorBrush);
                m_itemsLayer.Children().InsertAtTop(dst.visual);
            } else {
                dst.brush = compositor.CreateSurfaceBrush();
                dst.brush.Stretch(wuc::CompositionStretch::Fill);
                dst.brush.BitmapInterpolationMode(wuc::CompositionBitmapInterpolationMode::Linear);
                dst.visual.Brush(dst.brush);

                dst.reflectionVisual = compositor.CreateSpriteVisual();
                dst.reflectionVisual.Brush(dst.brush);
                dst.reflectionVisual.IsVisible(false);
                m_reflectionsLayer.Children().InsertAtTop(dst.reflectionVisual);

                dst.indicatorVisual = compositor.CreateSpriteVisual();
                dst.indicatorVisual.Brush(m_effects.IndicatorBrush());
                dst.indicatorVisual.IsVisible(false);
                dst.badgeVisual = compositor.CreateSpriteVisual();
                dst.badgeVisual.Brush(m_effects.AttentionBadgeBrush());
                dst.badgeVisual.IsVisible(false);

                m_itemsLayer.Children().InsertAtTop(dst.visual);
                m_itemsLayer.Children().InsertAtTop(dst.indicatorVisual);
                m_itemsLayer.Children().InsertAtTop(dst.badgeVisual);
            }
        }
    }

    for (size_t i = 0; i < slots.size(); ++i) {
        auto& dst = m_slots[i];
        const auto& src = slots[i];
        dst.name = src.name;
        dst.running = src.running;
        dst.needsAttention = src.needsAttention;
        dst.unreadCount = src.unreadCount;
        dst.badgeWidthDip = src.badgeWidthDip;
        dst.badgeHeightDip = src.badgeHeightDip;
        dst.customWidthDip = src.customWidthDip;

        if (dst.kind != DockSlotKind::Separator) {
            if (dst.srcSurface != src.iconSurface) {
                dst.srcSurface = src.iconSurface;
                dst.brush.Surface(dst.srcSurface);
            }
            if (src.badgeSurface && src.unreadCount > 0) {
                if (!dst.badgeBrush) {
                    dst.badgeBrush = compositor.CreateSurfaceBrush(src.badgeSurface);
                    dst.badgeBrush.Stretch(wuc::CompositionStretch::Fill);
                    dst.badgeBrush.BitmapInterpolationMode(wuc::CompositionBitmapInterpolationMode::Linear);
                } else if (dst.srcBadgeSurface != src.badgeSurface) {
                    dst.badgeBrush.Surface(src.badgeSurface);
                }
                dst.srcBadgeSurface = src.badgeSurface;
                dst.badgeVisual.Brush(dst.badgeBrush);
            } else if (dst.badgeVisual) {
                dst.badgeVisual.Brush(m_effects.AttentionBadgeBrush());
            }
        }
    }
    m_forceLayoutPass = true;
    // 立即计算并提交首帧布局与副屏输入窗位置，确保即使主消息循环处于低功耗休眠态，副屏程序坞与点击热区也 100% 即刻可见可点！
    if (!m_slots.empty() && m_containerDipW > 32.0f && m_containerDipH > 32.0f) {
        m_stepInputs.assign(m_slots.size(), DockSlotInput{});
        for (size_t i = 0; i < m_slots.size(); ++i) {
            m_stepInputs[i].kind = m_slots[i].kind;
            m_stepInputs[i].scale = std::max(0.5f, m_slots[i].scale.value);
            m_stepInputs[i].appearance = 1.0f;
            m_stepInputs[i].customWidth = m_slots[i].customWidthDip;
            m_slots[i].indicatorOpacity.Snap(m_slots[i].running ? 1.0f : 0.0f);
            m_slots[i].badgeOpacity.Snap(m_slots[i].needsAttention ? 1.0f : 0.0f);
        }
        m_layout = DockLayout::Compute(m_stepInputs, m_containerDipW, m_containerDipH, m_config);
        ApplyLayout(m_layout);
        SyncInputBounds(m_layout);
    }
    if (m_callbacks.onWake) m_callbacks.onWake();
}

void SecondaryDockWindow::CheckOcclusion(bool globalGameMode) {
    if (!m_monitor) return;
    const int plateThick =
        static_cast<int>(std::ceil((m_config.iconSize + m_config.paddingY * 2.0f) * m_dpiScale));
    const int margin = static_cast<int>(std::ceil(m_config.bottomMargin * m_dpiScale));
    const int proximityPx = std::max(14, static_cast<int>(std::lround(20.0f * m_dpiScale)));
    const int sidePadPx = std::max(8, static_cast<int>(std::lround(12.0f * m_dpiScale)));
    const DockOrientation ori = DockLayout::ParseOrientation(m_config.dockPosition);
    const bool hasPlate = (m_layout.plateWidth >= 16.0f && m_layout.plateHeight >= 16.0f);
    RECT dockRect{};
    if (ori == DockOrientation::Bottom) {
        const int l = hasPlate ? (m_winLeftPx + static_cast<int>(std::floor(m_layout.plateX * m_dpiScale))) : m_monLeftPx;
        const int r = hasPlate ? (m_winLeftPx + static_cast<int>(std::ceil((m_layout.plateX + m_layout.plateWidth) * m_dpiScale))) : m_monRightPx;
        dockRect = {std::max<LONG>(m_monLeftPx, l - sidePadPx),
                    std::max<LONG>(m_monTopPx, m_monBottomPx - margin - plateThick - proximityPx),
                    std::min<LONG>(m_monRightPx, r + sidePadPx), m_monBottomPx};
    } else if (ori == DockOrientation::Top) {
        const int l = hasPlate ? (m_winLeftPx + static_cast<int>(std::floor(m_layout.plateX * m_dpiScale))) : m_monLeftPx;
        const int r = hasPlate ? (m_winLeftPx + static_cast<int>(std::ceil((m_layout.plateX + m_layout.plateWidth) * m_dpiScale))) : m_monRightPx;
        dockRect = {std::max<LONG>(m_monLeftPx, l - sidePadPx), m_winTopPx,
                    std::min<LONG>(m_monRightPx, r + sidePadPx),
                    std::min<LONG>(m_monBottomPx, m_winTopPx + margin + plateThick + proximityPx)};
    } else if (ori == DockOrientation::Left) {
        const int t = hasPlate ? (m_winTopPx + static_cast<int>(std::floor(m_layout.plateY * m_dpiScale))) : m_monTopPx;
        const int b = hasPlate ? (m_winTopPx + static_cast<int>(std::ceil((m_layout.plateY + m_layout.plateHeight) * m_dpiScale))) : m_monBottomPx;
        dockRect = {m_monLeftPx, std::max<LONG>(m_monTopPx, t - sidePadPx),
                    std::min<LONG>(m_monRightPx, m_monLeftPx + margin + plateThick + proximityPx),
                    std::min<LONG>(m_monBottomPx, b + sidePadPx)};
    } else {
        const int t = hasPlate ? (m_winTopPx + static_cast<int>(std::floor(m_layout.plateY * m_dpiScale))) : m_monTopPx;
        const int b = hasPlate ? (m_winTopPx + static_cast<int>(std::ceil((m_layout.plateY + m_layout.plateHeight) * m_dpiScale))) : m_monBottomPx;
        dockRect = {std::max<LONG>(m_monLeftPx, m_monRightPx - margin - plateThick - proximityPx),
                    std::max<LONG>(m_monTopPx, t - sidePadPx), m_monRightPx,
                    std::min<LONG>(m_monBottomPx, b + sidePadPx)};
    }

    const bool effDockHideMax = dock_hide_logic::EffectiveDockHideOnMaximized(
        m_config.hideOnMaximized, m_config.dockHideOnMaximized);
    const OcclusionState st =
        FullscreenDetector::Detect(m_monitor, dockRect, m_config.smartHide, effDockHideMax);
    const bool effFull = st.fullscreen || (globalGameMode && st.gameMode);
    // Item 4：仅在全屏游戏模式下禁用副屏 Dock 边缘唤出；普通全屏应用仍允许底边唤出切换应用或退出全屏
    const bool suppressEdge = (globalGameMode && st.gameMode);
    const bool wantHide = dock_hide_logic::ShouldHideDockForState(
        m_config.alwaysAutoHide, m_config.hideOnFullscreen, effDockHideMax, m_config.smartHide,
        globalGameMode, effFull, st.hasMaximized, st.occluded);

    if (suppressEdge != m_fullscreenActive) {
        m_fullscreenActive = suppressEdge;
        if (m_fullscreenActive) {
            // UX-03：进出全屏/游戏模式仅隐藏副屏输入与渲染窗，严禁注销/重建副屏 AppBar 触发桌面图标重排！
            m_revealState = {};
            m_pointerInside = false;
            if (m_inputHwnd) ShowWindow(m_inputHwnd, SW_HIDE);
        } else {
            if (m_inputHwnd) {
                SetWindowPos(m_inputHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                m_lastInputRectPx = {};
                m_forceLayoutPass = true;
            }
            if (m_callbacks.onWake) m_callbacks.onWake();
        }
    }
    const bool wantReserveBase =
        ((m_config.taskbarMode == L"appbar") || m_config.dockReserveWorkArea) && !m_config.alwaysAutoHide &&
        !effDockHideMax;
    if (!effFull && !m_appBarRegistered && wantReserveBase && !m_fullscreenActive) {
        m_appBarFullscreenPaused = false;
        RegisterSecondaryAppBar();
    }
    if (m_fullscreenActive) {
        m_revealState = {};
        m_pointerInside = false;
    }
    // 副屏隐藏态 GetCursorPos 触边唤醒兜底（免受任何 Z-Order / 透明输入窗丢失影响）
    if (wantHide && !m_fullscreenActive && !m_revealState.revealActive && m_hideProgress.value > 0.50f) {
        POINT curPt{};
        if (GetCursorPos(&curPt)) {
            const dock_hide_logic::DockScreenMetrics sm{
                ori, m_dpiScale, m_monLeftPx, m_monTopPx, m_monRightPx, m_monBottomPx, m_winLeftPx, m_winTopPx};
            if (dock_hide_logic::IsPointAtDockWakeEdge(curPt, sm)) {
                m_pointerDipX = static_cast<float>(curPt.x - m_winLeftPx) / m_dpiScale;
                m_pointerDipY = static_cast<float>(curPt.y - m_winTopPx) / m_dpiScale;
                m_pointerInside = true;
                m_revealState.revealPending = true;
                if (m_renderHwnd) {
                    SetWindowPos(m_renderHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                }
                if (m_inputHwnd) {
                    SetWindowPos(m_inputHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                }
                if (m_callbacks.onWake) m_callbacks.onWake();
            }
        }
    }
    // 副屏 Z 序自愈：防止 Windows 副屏原生任务栏 (Shell_SecondaryTrayWnd) 在焦点切换后压到副屏程序坞上方导致看不见或点不到！
    if (!m_fullscreenActive && m_renderHwnd && m_hideProgress.value < 0.95f) {
        bool buriedBySecondaryTray = false;
        for (HWND prev = GetWindow(m_renderHwnd, GW_HWNDPREV); prev != nullptr; prev = GetWindow(prev, GW_HWNDPREV)) {
            if (!IsWindowVisible(prev)) continue;
            wchar_t cls[64]{};
            if (GetClassNameW(prev, cls, ARRAYSIZE(cls)) > 0 && wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0) {
                buriedBySecondaryTray = true;
                break;
            }
        }
        if (buriedBySecondaryTray || !IsWindowVisible(m_renderHwnd)) {
            SetWindowPos(m_renderHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            if (m_inputHwnd) {
                SetWindowPos(m_inputHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            }
        }
    }
    if (wantHide != m_occludedHide) {
        m_occludedHide = wantHide;
        if (!wantHide) m_revealState = {};
        if (m_callbacks.onWake) m_callbacks.onWake();
    }
}

bool SecondaryDockWindow::Step(float dt, bool anyPopupVisible) {
    if (!m_renderHwnd || m_slots.empty()) return false;
    bool anim = false;

    const int primaryVk = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    const bool primaryDown = (GetAsyncKeyState(primaryVk) & 0x8000) != 0;
    const bool hasCapture = (m_inputHwnd && GetCapture() == m_inputHwnd);
    if (m_pressedIndex >= 0 && !primaryDown) {
        m_pressStaleSec += dt;
        // 严禁在首帧用瞬时 GetAsyncKeyState 抢先清零 m_pressedIndex 吞掉队列中的 WM_LBUTTONUP！
        if (!hasCapture && m_pressStaleSec >= 0.25f) {
            m_pressedIndex = -1;
            m_pressStaleSec = 0.0f;
            m_forceLayoutPass = true;
        }
    } else {
        m_pressStaleSec = 0.0f;
    }

    if (m_extDropActive) {
        const bool anyMouseDown = ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) ||
                                  ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
        if (!anyMouseDown) {
            m_extDropStaleSec += dt;
            if (m_extDropStaleSec >= 0.30f) {
                m_extDropActive = false;
                m_pointerInside = false;
                m_extDropStaleSec = 0.0f;
                m_forceLayoutPass = true;
            }
        } else {
            m_extDropStaleSec = 0.0f;
        }
    } else {
        m_extDropStaleSec = 0.0f;
    }

    const DockOrientation ori = DockLayout::ParseOrientation(m_config.dockPosition);
    const bool vertical = DockLayout::IsVertical(ori);
    const dock_hide_logic::DockScreenMetrics sm{
        ori, m_dpiScale, m_monLeftPx, m_monTopPx, m_monRightPx, m_monBottomPx, m_winLeftPx, m_winTopPx};

    // 副屏实时光标离场兜底：彻底防止 WM_MOUSELEAVE 漏发导致副屏 Dock 图标持续保持放大态
    POINT liveCurPt{};
    const bool hasLiveCur = (GetCursorPos(&liveCurPt) != FALSE);
    if (hasLiveCur && m_pointerInside) {
        const float liveDipX = static_cast<float>(liveCurPt.x - m_winLeftPx) / m_dpiScale;
        const float liveDipY = static_cast<float>(liveCurPt.y - m_winTopPx) / m_dpiScale;
        RECT inputRc{};
        const bool inInputHwnd =
            m_inputHwnd && IsWindowVisible(m_inputHwnd) && GetWindowRect(m_inputHwnd, &inputRc) &&
            PtInRect(&inputRc, liveCurPt);
        const bool inHoverZone =
            (m_layout.interactiveRight > m_layout.interactiveLeft) &&
            liveDipX >= m_layout.interactiveLeft - 20.0f && liveDipX <= m_layout.interactiveRight + 20.0f &&
            liveDipY >= m_layout.interactiveTop - 20.0f && liveDipY <= m_layout.interactiveBottom + 20.0f;
        const bool atWakeEdge =
            m_occludedHide && m_revealState.revealPending &&
            dock_hide_logic::IsPointAtDockWakeEdge(liveCurPt, sm);
        if (!inInputHwnd && !inHoverZone && !atWakeEdge) {
            m_pointerInside = false;
            m_trackingLeave = false;
            m_revealState.revealPending = false;
            m_revealState.revealHoldSec = 0.0f;
            if (!hasCapture) m_pressedIndex = -1;
        } else {
            m_pointerDipX = liveDipX;
            m_pointerDipY = liveDipY;
        }
    }

    bool inComfort = m_pointerInside;
    if (m_occludedHide && (m_revealState.revealActive || m_hideProgress.value < 0.85f) && hasLiveCur) {
        if (dock_hide_logic::IsPointInDockComfortZone(liveCurPt, m_layout, sm)) {
            inComfort = true;
        }
    }

    anim |= dock_hide_logic::StepDockRevealTimers(
        m_revealState, dt, m_occludedHide, std::max(0.0f, m_config.hideRevealDelayMs * 0.001f),
        inComfort, anyPopupVisible, m_hideProgress.value);

    const bool keepVisible = !m_occludedHide || m_revealState.revealActive || anyPopupVisible || m_extDropActive;
    m_hideProgress.target = keepVisible ? 0.0f : 1.0f;
    anim |= m_hideProgress.Step(dt, SpringParams::FromResponse(0.24f, 0.90f), 0.002f);

    const size_t n = m_slots.size();
    const float halfAxis = (vertical ? m_containerDipH : m_containerDipW) * 0.5f;
    m_stepKinds.resize(n);
    m_stepCustomWidths.assign(n, 0.0f);
    m_stepCenters.assign(n, 0.0f);
    for (size_t i = 0; i < n; ++i) {
        m_stepKinds[i] = m_slots[i].kind;
        if (!vertical && m_slots[i].customWidthDip > 0.0f) {
            m_stepCustomWidths[i] = m_slots[i].customWidthDip;
        }
        if (m_layout.items.size() == n) {
            m_stepCenters[i] = (vertical ? m_layout.items[i].centerY : m_layout.items[i].centerX) - halfAxis;
        }
    }
    if (m_layout.items.size() != n) {
        m_stepCenters = DockLayout::ComputeRestCenters(m_stepKinds, m_config, m_stepCustomWidths);
    }

    const bool dockVisibleForHover = m_hideProgress.value < 0.25f;
    const bool insideIcons =
        dockVisibleForHover && !anyPopupVisible && m_pointerInside &&
        m_pointerDipY >= m_layout.interactiveTop - 16.0f &&
        m_pointerDipY <= m_layout.interactiveBottom + 16.0f &&
        m_pointerDipX >= m_layout.interactiveLeft - 16.0f &&
        m_pointerDipX <= m_layout.interactiveRight + 16.0f;

    const float pointerAxis = (vertical ? m_pointerDipY : m_pointerDipX) - halfAxis;
    auto targets = DockLayout::ComputeTargetScales(m_stepKinds, m_stepCenters, pointerAxis, insideIcons, m_config);

    const SpringParams scaleParams = SpringParams::FromResponse(m_config.springResponse, m_config.springDamping);
    const SpringParams pressParams = SpringParams::FromResponse(0.10f, 1.0f);
    const SpringParams fadeParams = SpringParams::FromResponse(0.16f, 0.95f);

    m_stepInputs.assign(n, DockSlotInput{});
    for (size_t i = 0; i < n; ++i) {
        auto& s = m_slots[i];
        if (s.kind == DockSlotKind::Separator) {
            m_stepInputs[i].kind = DockSlotKind::Separator;
            continue;
        }
        s.scale.target = targets[i];
        anim |= s.scale.Step(dt, scaleParams, 0.0005f);
        s.pressDim.target = (static_cast<int>(i) == m_pressedIndex) ? 0.68f : 1.0f;
        anim |= s.pressDim.Step(dt, pressParams, 0.002f);
        s.indicatorOpacity.target = s.running ? 1.0f : 0.0f;
        anim |= s.indicatorOpacity.Step(dt, fadeParams, 0.003f);
        s.badgeOpacity.target = s.needsAttention ? 1.0f : 0.0f;
        anim |= s.badgeOpacity.Step(dt, fadeParams, 0.003f);

        m_stepInputs[i].kind = s.kind;
        m_stepInputs[i].scale = std::max(0.5f, s.scale.value);
        m_stepInputs[i].appearance = 1.0f;
        m_stepInputs[i].customWidth = m_stepCustomWidths[i];
    }

    if (anim || m_forceLayoutPass || insideIcons || m_wasInsideIcons || m_layout.items.size() != n) {
        m_layout = DockLayout::Compute(m_stepInputs, m_containerDipW, m_containerDipH, m_config);
        ApplyLayout(m_layout);
        SyncInputBounds(m_layout);
        m_forceLayoutPass = anim;
        m_wasInsideIcons = insideIcons;
    }

    int hoverIdx = -1;
    if (insideIcons) hoverIdx = DockLayout::HitTest(m_layout, m_pointerDipX, m_pointerDipY);
    const bool isMusicHover =
        (hoverIdx >= 0 && static_cast<size_t>(hoverIdx) < m_slots.size() && m_slots[hoverIdx].kind == DockSlotKind::Music);
    const bool isTopDock = (ori == DockOrientation::Top);
    if (m_config.enableTooltip && hoverIdx >= 0 && !isMusicHover &&
        static_cast<size_t>(hoverIdx) < m_slots.size() && static_cast<size_t>(hoverIdx) < m_layout.items.size()) {
        const auto& lay = m_layout.items[hoverIdx];
        const float anchorDipY = isTopDock ? (lay.y + lay.height) : lay.y;
        m_tooltip.SetTarget(true, m_slots[hoverIdx].name, lay.centerX, anchorDipY, m_containerDipW,
                            m_config.tooltipDelayMs, isTopDock);
    } else {
        m_tooltip.SetTarget(false, L"", 0.0f, 0.0f, m_containerDipW, m_config.tooltipDelayMs, isTopDock);
    }
    anim |= m_tooltip.Step(dt);
    anim |= m_effects.Step(dt);
    return anim;
}

void SecondaryDockWindow::ApplyLayout(const DockLayoutResult& layout) {
    m_dockStage.IsVisible(m_hideProgress.value < 0.995f);
    m_plate.Root().IsVisible(m_config.dockTheme != L"minimal_float");
    const float hideDistPx =
        (m_config.iconSize + m_config.paddingY * 2.0f + m_config.bottomMargin + 22.0f) * m_dpiScale;
    const float hideVal = m_hideProgress.value * hideDistPx;
    if (layout.orientation == DockOrientation::Bottom) m_dockStage.Offset({0.0f, hideVal, 0.0f});
    else if (layout.orientation == DockOrientation::Top) m_dockStage.Offset({0.0f, -hideVal, 0.0f});
    else if (layout.orientation == DockOrientation::Left) m_dockStage.Offset({-hideVal, 0.0f, 0.0f});
    else m_dockStage.Offset({hideVal, 0.0f, 0.0f});

    const float pxLeft = std::round(layout.plateX * m_dpiScale);
    const float pxTop = std::round(layout.plateY * m_dpiScale);
    const float pxRight = std::round((layout.plateX + layout.plateWidth) * m_dpiScale);
    const float pxBottom = std::round((layout.plateY + layout.plateHeight) * m_dpiScale);
    const float plateW = std::max(1.0f, pxRight - pxLeft);
    const float plateH = std::max(1.0f, pxBottom - pxTop);
    m_plate.SetBounds(pxLeft, pxTop, plateW, plateH);

    if (m_reflectionClipGeo) {
        const float clipRad = std::min(std::round(m_config.cornerRadius * m_dpiScale), plateH * 0.48f);
        m_reflectionClipGeo.Offset({pxLeft, pxTop});
        m_reflectionClipGeo.Size({plateW, plateH});
        m_reflectionClipGeo.CornerRadius({clipRad, clipRad});
    }

    const float indHalfWPx = 0.5f * m_effects.IndicatorWidthDip() * m_dpiScale;
    const float indHalfHPx = 0.5f * m_effects.IndicatorHeightDip() * m_dpiScale;
    const float badgeSzPx = m_effects.AttentionBadgeSizeDip() * m_dpiScale;
    const bool indHidden = m_effects.IsIndicatorHidden();
    const bool showRefl = m_config.enableIconReflections && (layout.orientation == DockOrientation::Bottom) &&
                          (m_config.dockTheme != L"minimal_float");

    for (size_t i = 0; i < m_slots.size() && i < layout.items.size(); ++i) {
        auto& s = m_slots[i];
        const auto& l = layout.items[i];
        const float iconWPx = std::max(1.0f, l.width * m_dpiScale);
        const float iconHPx = std::max(1.0f, l.height * m_dpiScale);
        s.visual.Offset({l.x * m_dpiScale, l.y * m_dpiScale, 0.0f});
        s.visual.Size({iconWPx, iconHPx});
        if (s.kind == DockSlotKind::Separator) {
            s.visual.Opacity(1.0f);
            continue;
        }
        s.visual.Opacity(s.pressDim.value);
        const bool isWideMusic =
            ((s.kind == DockSlotKind::Music && m_config.musicSkin != L"minimal_icon") ||
             s.kind == DockSlotKind::Clock) &&
            !DockLayout::IsVertical(layout.orientation);
        if (s.reflectionVisual) {
            if (showRefl && !isWideMusic && l.height > 4.0f) {
                constexpr float kReflScaleY = 0.44f;
                const float iconBottomPx = (l.y + l.height) * m_dpiScale;
                s.reflectionVisual.IsVisible(true);
                s.reflectionVisual.Size({iconWPx, iconHPx});
                s.reflectionVisual.Scale({1.0f, -kReflScaleY, 1.0f});
                s.reflectionVisual.Offset(
                    {l.x * m_dpiScale, iconBottomPx + 1.5f * m_dpiScale + iconHPx * kReflScaleY, 0.0f});
                s.reflectionVisual.Opacity(mathx::Clamp(0.28f * s.pressDim.value, 0.0f, 0.45f));
            } else {
                s.reflectionVisual.IsVisible(false);
            }
        }
        const bool showInd = !indHidden && !isWideMusic && (s.indicatorOpacity.value > 0.01f);
        s.indicatorVisual.IsVisible(showInd);
        if (showInd) {
            s.indicatorVisual.Size({indHalfWPx * 2.0f, indHalfHPx * 2.0f});
            s.indicatorVisual.Opacity(mathx::Clamp(s.indicatorOpacity.value, 0.0f, 1.0f));
            s.indicatorVisual.Offset(
                {l.indicatorX * m_dpiScale - indHalfWPx, l.indicatorY * m_dpiScale - indHalfHPx, 0.0f});
        }
        if (s.badgeVisual) {
            const bool showBadge = (s.badgeOpacity.value > 0.01f);
            s.badgeVisual.IsVisible(showBadge);
            if (showBadge) {
                if (s.badgeBrush && s.unreadCount > 0 && s.badgeWidthDip > 1.0f) {
                    const float magRatio =
                        mathx::Clamp(l.height / std::max(24.0f, m_config.iconSize), 0.78f, 1.42f);
                    const float bwPx = s.badgeWidthDip * magRatio * m_dpiScale;
                    const float bhPx = s.badgeHeightDip * magRatio * m_dpiScale;
                    s.badgeVisual.Size({bwPx, bhPx});
                    s.badgeVisual.Opacity(mathx::Clamp(s.badgeOpacity.value, 0.0f, 1.0f));
                    const float rightEdgePx = (l.x + l.width) * m_dpiScale + bhPx * 0.16f;
                    const float topEdgePx = l.y * m_dpiScale - bhPx * 0.15f;
                    s.badgeVisual.Offset({rightEdgePx - bwPx, topEdgePx, 0.0f});
                } else {
                    s.badgeVisual.Size({badgeSzPx, badgeSzPx});
                    s.badgeVisual.Opacity(mathx::Clamp(s.badgeOpacity.value, 0.0f, 1.0f));
                    s.badgeVisual.Offset({(l.x + l.width) * m_dpiScale - badgeSzPx * 0.68f,
                                          l.y * m_dpiScale - badgeSzPx * 0.22f, 0.0f});
                }
            }
        }
    }
}

void SecondaryDockWindow::SyncInputBounds(const DockLayoutResult& layout) {
    if (!m_inputHwnd) return;
    const dock_hide_logic::DockScreenMetrics sm{layout.orientation, m_dpiScale, m_monLeftPx, m_monTopPx,
                                                m_monRightPx,       m_monBottomPx, m_winLeftPx, m_winTopPx};
    const bool collapsed = (m_hideProgress.value > 0.80f && !m_revealState.revealActive);
    RECT rc = dock_hide_logic::ComputeDockInputBoundsPx(layout, sm, collapsed);
    const bool activeHoverOrPress = (m_pressedIndex >= 0) || m_pointerInside || m_forceLayoutPass;
    if (!collapsed && activeHoverOrPress) {
        const LONG hystPx = std::max<LONG>(24, static_cast<LONG>(std::lround(28.0f * m_dpiScale)));
        const LONG perpPadPx = std::max<LONG>(6, static_cast<LONG>(std::lround(8.0f * m_dpiScale)));
        const bool wasStrip =
            (m_lastInputRectPx.right <= m_lastInputRectPx.left) ||
            ((m_lastInputRectPx.bottom - m_lastInputRectPx.top) <= std::max<LONG>(16, hystPx / 2)) ||
            ((m_lastInputRectPx.right - m_lastInputRectPx.left) <= std::max<LONG>(16, hystPx / 2));
        if (!wasStrip && rc.left >= m_lastInputRectPx.left && rc.top >= m_lastInputRectPx.top &&
            rc.right <= m_lastInputRectPx.right && rc.bottom <= m_lastInputRectPx.bottom) {
            return;
        }
        if (layout.orientation == DockOrientation::Bottom) {
            rc.left = std::max(sm.monLeftPx, rc.left - hystPx);
            rc.right = std::min(sm.monRightPx, rc.right + hystPx);
            rc.top = std::max(sm.monTopPx, rc.top - perpPadPx);
        } else if (layout.orientation == DockOrientation::Top) {
            rc.left = std::max(sm.monLeftPx, rc.left - hystPx);
            rc.right = std::min(sm.monRightPx, rc.right + hystPx);
            rc.bottom = std::min(sm.monBottomPx, rc.bottom + perpPadPx);
        } else if (layout.orientation == DockOrientation::Left) {
            rc.top = std::max(sm.monTopPx, rc.top - hystPx);
            rc.bottom = std::min(sm.monBottomPx, rc.bottom + hystPx);
            rc.right = std::min(sm.monRightPx, rc.right + perpPadPx);
        } else {
            rc.top = std::max(sm.monTopPx, rc.top - hystPx);
            rc.bottom = std::min(sm.monBottomPx, rc.bottom + hystPx);
            rc.left = std::max(sm.monLeftPx, rc.left - perpPadPx);
        }
    }
    if (EqualRect(&rc, &m_lastInputRectPx)) return;
    m_lastInputRectPx = rc;
    SetWindowPos(m_inputHwnd, HWND_TOPMOST, rc.left, rc.top, std::max<LONG>(1, rc.right - rc.left),
                 std::max<LONG>(1, rc.bottom - rc.top), SWP_NOACTIVATE | SWP_NOSENDCHANGING);
}

LRESULT CALLBACK SecondaryDockWindow::RenderWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    if (msg == WM_NCHITTEST) {
        return HTTRANSPARENT;
    }
    auto* self = reinterpret_cast<SecondaryDockWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self && msg == kSecAppBarMsg && wParam == ABN_POSCHANGED) {
        const ULONGLONG now = GetTickCount64();
        if (!self->m_inAppBarUpdate && (now - self->m_lastAppBarCallbackMs >= 350ULL)) {
            self->m_lastAppBarCallbackMs = now;
            self->RegisterSecondaryAppBar();
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK SecondaryDockWindow::InputWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    auto* self = reinterpret_cast<SecondaryDockWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    return self ? self->HandleInputMessage(hwnd, msg, wParam, lParam)
                : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT SecondaryDockWindow::HandleInputMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_NCHITTEST: {
            if (!m_extDropActive && m_pressedIndex < 0) {
                if (m_hideProgress.value > 0.72f && !m_revealState.revealActive) {
                    return HTTRANSPARENT;
                }
                const int sx = GET_X_LPARAM(lParam);
                const int sy = GET_Y_LPARAM(lParam);
                const float dipX = static_cast<float>(sx - m_winLeftPx) / m_dpiScale;
                const float dipY = static_cast<float>(sy - m_winTopPx) / m_dpiScale;
                if (m_layout.interactiveRight > m_layout.interactiveLeft &&
                    m_layout.interactiveBottom > m_layout.interactiveTop) {
                    const float pad = 8.0f;
                    const DockOrientation ori = DockLayout::ParseOrientation(m_config.dockPosition);
                    const float minX = (ori == DockOrientation::Left) ? 0.0f : (m_layout.interactiveLeft - pad);
                    const float maxX =
                        (ori == DockOrientation::Right) ? m_containerDipW : (m_layout.interactiveRight + pad);
                    const float minY = (ori == DockOrientation::Top) ? 0.0f : (m_layout.interactiveTop - pad);
                    const float maxY =
                        (ori == DockOrientation::Bottom) ? m_containerDipH : (m_layout.interactiveBottom + pad);
                    if (dipX < minX || dipX > maxX || dipY < minY || dipY > maxY) {
                        return HTTRANSPARENT;
                    }
                }
            }
            return HTCLIENT;
        }
        case WM_DROPFILES: {
            HDROP hDrop = reinterpret_cast<HDROP>(wParam);
            POINT pt{};
            if (DragQueryPoint(hDrop, &pt)) {
                ClientToScreen(hwnd, &pt);
            } else {
                GetCursorPos(&pt);
            }
            const UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
            std::vector<std::wstring> paths;
            paths.reserve(count);
            for (UINT i = 0; i < count; ++i) {
                const UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
                if (len == 0) continue;
                std::wstring buf(len + 1, L'\0');
                if (DragQueryFileW(hDrop, i, buf.data(), len + 1) > 0) {
                    buf.resize(wcslen(buf.c_str()));
                    if (!buf.empty()) paths.push_back(std::move(buf));
                }
            }
            DragFinish(hDrop);
            if (!paths.empty() && m_callbacks.onFilesDropped) {
                const float dipX = static_cast<float>(pt.x - m_winLeftPx) / m_dpiScale;
                const float dipY = static_cast<float>(pt.y - m_winTopPx) / m_dpiScale;
                const int hitIdx = DockLayout::HitTest(m_layout, dipX, dipY);
                m_callbacks.onFilesDropped(pt, paths, hitIdx, m_monitor);
            }
            return 0;
        }
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_MOUSEMOVE: {
            if (!m_trackingLeave) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                m_trackingLeave = true;
            }
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ClientToScreen(hwnd, &pt);
            m_pointerDipX = static_cast<float>(pt.x - m_winLeftPx) / m_dpiScale;
            m_pointerDipY = static_cast<float>(pt.y - m_winTopPx) / m_dpiScale;
            m_pointerInside = true;
            if (m_occludedHide && !m_revealState.revealActive && !m_fullscreenActive) {
                m_revealState.revealPending = true;
            }
            if (m_callbacks.onWake) m_callbacks.onWake();
            return 0;
        }
        case WM_MOUSELEAVE:
            m_trackingLeave = false;
            m_revealState.revealPending = false;
            m_revealState.revealHoldSec = 0.0f;
            m_pointerInside = false;
            if (GetCapture() != hwnd) m_pressedIndex = -1;
            if (m_callbacks.onWake) m_callbacks.onWake();
            return 0;
        case WM_LBUTTONDOWN: {
            SetCapture(hwnd);
            const DWORD msgPos = GetMessagePos();
            POINT pt{GET_X_LPARAM(msgPos), GET_Y_LPARAM(msgPos)};
            const float dipX = static_cast<float>(pt.x - m_winLeftPx) / m_dpiScale;
            const float dipY = static_cast<float>(pt.y - m_winTopPx) / m_dpiScale;
            m_pointerDipX = dipX;
            m_pointerDipY = dipY;
            m_pointerInside = true;
            m_pressedIndex = DockLayout::HitTest(m_layout, dipX, dipY);
            m_pressStaleSec = 0.0f;
            if (m_callbacks.onWake) m_callbacks.onWake();
            return 0;
        }
        case WM_LBUTTONUP: {
            const int pressed = m_pressedIndex;
            m_pressedIndex = -1;
            m_pressStaleSec = 0.0f;
            if (GetCapture() == hwnd) ReleaseCapture();
            const DWORD msgPos = GetMessagePos();
            POINT pt{GET_X_LPARAM(msgPos), GET_Y_LPARAM(msgPos)};
            const float dipX = static_cast<float>(pt.x - m_winLeftPx) / m_dpiScale;
            const float dipY = static_cast<float>(pt.y - m_winTopPx) / m_dpiScale;
            const int hit = DockLayout::HitTest(m_layout, dipX, dipY);
            int targetIdx = -1;
            if (pressed >= 0 && pressed == hit) {
                targetIdx = hit;
            } else if (pressed >= 0 && static_cast<size_t>(pressed) < m_layout.items.size()) {
                const auto& pl = m_layout.items[pressed];
                if (dipX >= pl.x - 10.0f && dipX <= pl.x + pl.width + 10.0f &&
                    dipY >= pl.y - 12.0f && dipY <= pl.y + pl.height + 24.0f) {
                    targetIdx = pressed;
                }
            } else if (hit >= 0 && pressed < 0) {
                targetIdx = hit;
            }
            if (targetIdx >= 0 && static_cast<size_t>(targetIdx) < m_layout.items.size() &&
                m_callbacks.onLeftClick) {
                const DockOrientation ori = DockLayout::ParseOrientation(m_config.dockPosition);
                const auto& l = m_layout.items[targetIdx];
                const float axDip = (ori == DockOrientation::Left) ? (l.x + l.width)
                                  : (ori == DockOrientation::Right) ? l.x : l.centerX;
                const float ayDip = (ori == DockOrientation::Top) ? (l.y + l.height)
                                  : (ori == DockOrientation::Bottom) ? l.y : l.centerY;
                const int cx = m_winLeftPx + static_cast<int>(std::lround(axDip * m_dpiScale));
                const int ay = m_winTopPx + static_cast<int>(std::lround(ayDip * m_dpiScale));
                m_callbacks.onLeftClick(static_cast<size_t>(targetIdx), cx, ay, m_monitor);
            }
            POINT curPt{};
            if (GetCursorPos(&curPt)) {
                const float cDipX = static_cast<float>(curPt.x - m_winLeftPx) / m_dpiScale;
                const float cDipY = static_cast<float>(curPt.y - m_winTopPx) / m_dpiScale;
                m_pointerDipX = cDipX;
                m_pointerDipY = cDipY;
                m_pointerInside =
                    (cDipX >= m_layout.interactiveLeft - 14.0f && cDipX <= m_layout.interactiveRight + 14.0f &&
                     cDipY >= m_layout.interactiveTop - 14.0f && cDipY <= m_layout.interactiveBottom + 14.0f);
            } else {
                m_pointerInside = false;
            }
            m_trackingLeave = false;
            if (m_callbacks.onWake) m_callbacks.onWake();
            return 0;
        }
        case WM_CAPTURECHANGED: {
            m_pressedIndex = -1;
            POINT curPt{};
            if (GetCursorPos(&curPt)) {
                const float cDipX = static_cast<float>(curPt.x - m_winLeftPx) / m_dpiScale;
                const float cDipY = static_cast<float>(curPt.y - m_winTopPx) / m_dpiScale;
                m_pointerInside =
                    (cDipX >= m_layout.interactiveLeft - 14.0f && cDipX <= m_layout.interactiveRight + 14.0f &&
                     cDipY >= m_layout.interactiveTop - 14.0f && cDipY <= m_layout.interactiveBottom + 14.0f);
            } else {
                m_pointerInside = false;
            }
            m_trackingLeave = false;
            if (m_callbacks.onWake) m_callbacks.onWake();
            return 0;
        }
        case WM_MBUTTONUP: {
            // UX-21：副屏 Dock 图标中键点击直接新开应用实例
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ClientToScreen(hwnd, &pt);
            const float dipX = static_cast<float>(pt.x - m_winLeftPx) / m_dpiScale;
            const float dipY = static_cast<float>(pt.y - m_winTopPx) / m_dpiScale;
            const int hit = DockLayout::HitTest(m_layout, dipX, dipY);
            if (hit >= 0 && static_cast<size_t>(hit) < m_layout.items.size() && m_callbacks.onMiddleClick) {
                m_callbacks.onMiddleClick(static_cast<size_t>(hit), m_monitor);
            }
            return 0;
        }
        case WM_RBUTTONUP: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ClientToScreen(hwnd, &pt);
            const float dipX = static_cast<float>(pt.x - m_winLeftPx) / m_dpiScale;
            const float dipY = static_cast<float>(pt.y - m_winTopPx) / m_dpiScale;
            const int hit = DockLayout::HitTest(m_layout, dipX, dipY);
            if (hit >= 0 && static_cast<size_t>(hit) < m_layout.items.size() && m_callbacks.onRightClick) {
                const bool isTop = (DockLayout::ParseOrientation(m_config.dockPosition) == DockOrientation::Top);
                const auto& l = m_layout.items[hit];
                const int ax = m_winLeftPx + static_cast<int>(std::lround(l.centerX * m_dpiScale));
                const int ay =
                    m_winTopPx + static_cast<int>(std::lround((isTop ? (l.y + l.height) : l.y) * m_dpiScale));
                m_callbacks.onRightClick(static_cast<size_t>(hit), ax, ay);
            } else if (m_callbacks.onGlobalRightClick) {
                m_callbacks.onGlobalRightClick(pt.x, pt.y);
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
