#include "pch.h"

#include "core/MathUtil.h"
#include "core/StringUtil.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"
#include "shell/AppResolver.h"
#include "shell/Launcher.h"
#include "shell/SystemAudio.h"
#include "shell/SystemControl.h"
#include "ui/LaunchpadWindow.h"
#include "ui/MacAppIcons.h"
#include "ui/MacIcons.h"
#include "ui/SearchMatchLogic.h"
#include "ui/SpotlightWindow.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kSpotlightClass[] = L"MacDockSpotlightWindow";
constexpr float kSpotW = 604.0f;
constexpr float kShadowPad = 18.0f;
constexpr UINT_PTR kTimerSpotCaret = 941;

// 轻量递归下降四则运算解析器（支持 +, -, *, /, %, 括号与小数）
struct MathParser {
    const std::wstring& s;
    size_t pos = 0;
    bool ok = true;
    bool hasOperator = false;

    void SkipWs() {
        while (pos < s.size() && (s[pos] == L' ' || s[pos] == L'\t')) ++pos;
    }

    double ParseExpr() {
        double v = ParseTerm();
        while (ok) {
            SkipWs();
            if (pos < s.size() && (s[pos] == L'+' || s[pos] == L'-')) {
                const wchar_t op = s[pos++];
                hasOperator = true;
                const double r = ParseTerm();
                v = (op == L'+') ? (v + r) : (v - r);
            } else {
                break;
            }
        }
        return v;
    }

    double ParseTerm() {
        double v = ParseFactor();
        while (ok) {
            SkipWs();
            if (pos < s.size() && (s[pos] == L'*' || s[pos] == L'/' || s[pos] == L'%' ||
                                   s[pos] == L'×' || s[pos] == L'÷')) {
                const wchar_t op = s[pos++];
                hasOperator = true;
                const double r = ParseFactor();
                if (op == L'*' || op == L'×') v *= r;
                else if (op == L'/' || op == L'÷') {
                    if (std::fabs(r) < 1e-12) {
                        ok = false;
                        return 0.0;
                    }
                    v /= r;
                } else {
                    if (std::fabs(r) < 1e-12) {
                        ok = false;
                        return 0.0;
                    }
                    v = std::fmod(v, r);
                }
            } else {
                break;
            }
        }
        return v;
    }

    double ParseFactor() {
        SkipWs();
        if (pos >= s.size()) {
            ok = false;
            return 0.0;
        }
        if (s[pos] == L'+') {
            ++pos;
            return ParseFactor();
        }
        if (s[pos] == L'-') {
            ++pos;
            hasOperator = true;
            return -ParseFactor();
        }
        if (s[pos] == L'(' || s[pos] == L'（') {
            ++pos;
            hasOperator = true;
            const double inner = ParseExpr();
            SkipWs();
            if (pos < s.size() && (s[pos] == L')' || s[pos] == L'）')) ++pos;
            else ok = false;
            return inner;
        }
        const size_t start = pos;
        bool dotSeen = false;
        while (pos < s.size() && ((s[pos] >= L'0' && s[pos] <= L'9') || (s[pos] == L'.' && !dotSeen))) {
            if (s[pos] == L'.') dotSeen = true;
            ++pos;
        }
        if (pos == start) {
            ok = false;
            return 0.0;
        }
        return _wtof(s.substr(start, pos - start).c_str());
    }
};

void CopyTextToClipboard(HWND owner, const std::wstring& text) {
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void* ptr = GlobalLock(hMem)) {
            std::memcpy(ptr, text.c_str(), bytes);
            GlobalUnlock(hMem);
            if (!SetClipboardData(CF_UNICODETEXT, hMem)) {
                GlobalFree(hMem);
            }
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
}

std::wstring UrlEncodeUtf8(const std::wstring& input) {
    const std::string utf8 = Str::ToUtf8(input);
    static constexpr wchar_t kHex[] = L"0123456789ABCDEF";
    std::wstring out;
    out.reserve(utf8.size() * 3);
    for (unsigned char c : utf8) {
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                                c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            out.push_back(static_cast<wchar_t>(c));
        } else {
            out.push_back(L'%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

void PopLastUtf16CodePoint(std::wstring& s) {
    if (s.empty()) return;
    if (s.size() >= 2 && s.back() >= 0xDC00 && s.back() <= 0xDFFF) {
        const wchar_t prev = s[s.size() - 2];
        if (prev >= 0xD800 && prev <= 0xDBFF) {
            s.pop_back();
        }
    }
    s.pop_back();
}

}  // namespace

int SpotlightWindow::ScoreAppMatch(const std::wstring& appName, const std::wstring& target,
                                   const std::wstring& queryLower) {
    return search_match::ScoreAppMatch(appName, target, queryLower);
}

bool SpotlightWindow::TryEvaluateMath(const std::wstring& expr, double& outValue) {
    outValue = 0.0;
    if (expr.size() < 2) return false;
    MathParser p{expr};
    const double val = p.ParseExpr();
    p.SkipWs();
    if (!p.ok || !p.hasOperator || p.pos != expr.size() || !std::isfinite(val)) return false;
    outValue = val;
    return true;
}

SpotlightWindow::~SpotlightWindow() {
    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerSpotCaret);
        DestroyWindow(m_hwnd);
    }
}

void SpotlightWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                 Callbacks callbacks) {
    m_host = &host;
    m_gfx = &gfx;
    m_callbacks = std::move(callbacks);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &SpotlightWindow::WndProc;
    wc.lpszClassName = kSpotlightClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kSpotlightClass,
                             L"MacDockSpotlight", WS_POPUP, 0, 0, 620, 120, nullptr, nullptr, hInst, this);
    if (!m_hwnd) return;

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(m_hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
    m_glass.Attach(m_hwnd, host, gfx, true);
}

void SpotlightWindow::EnsureAppsIndexed(const std::vector<DockItemConfig>& pinned,
                                        const std::vector<DockItemConfig>& customApps) {
    const ULONGLONG now = GetTickCount64();
    const bool needFullScan = !m_indexed || (now - m_lastFullIndexMs >= 60000ULL);
    if (!needFullScan) {
        // UX-15：即使仍在 60s 缓存期内，也每次即时并入最新固定项与自定义应用，避免刚添/改的软件搜不到
        std::unordered_set<std::wstring> seen;
        seen.reserve(m_appIndex.size() + pinned.size() + customApps.size());
        for (const auto& a : m_appIndex) seen.insert(AppResolver::NormalizeLower(a.name));
        auto mergeOne = [&](const std::wstring& name, const std::wstring& target, const std::wstring& args) {
            if (name.empty() || target.empty()) return;
            const std::wstring lower = AppResolver::NormalizeLower(name);
            if (lower.find(L"uninstall") != std::wstring::npos || lower.find(L"卸载") != std::wstring::npos) return;
            if (seen.insert(lower).second) {
                m_appIndex.push_back({name, target, args, L""});
            }
        };
        for (const auto& ca : customApps) {
            mergeOne(ca.name.empty() ? AppResolver::FriendlyNameForPath(ca.target) : ca.name, ca.target, ca.args);
        }
        for (const auto& p : pinned) {
            mergeOne(p.name, p.target, p.args);
        }
        return;
    }
    m_indexed = true;
    m_lastFullIndexMs = now;
    m_appIndex.clear();

    std::unordered_set<std::wstring> seen;
    auto pushUnique = [&](const std::wstring& name, const std::wstring& target, const std::wstring& args) {
        if (name.empty() || target.empty()) return;
        const std::wstring lower = AppResolver::NormalizeLower(name);
        if (lower.find(L"uninstall") != std::wstring::npos || lower.find(L"卸载") != std::wstring::npos) return;
        if (seen.insert(lower).second) {
            m_appIndex.push_back({name, target, args, L""});
        }
    };

    for (const auto& ca : customApps) {
        const std::wstring disp = ca.name.empty() ? AppResolver::FriendlyNameForPath(ca.target) : ca.name;
        pushUnique(disp, ca.target, ca.args);
    }
    for (const auto& p : pinned) {
        pushUnique(p.name, p.target, p.args);
    }

    {
        winrt::com_ptr<IShellItem> appsFolder;
        if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr,
                                           IID_PPV_ARGS(appsFolder.put()))) &&
            appsFolder) {
            winrt::com_ptr<IEnumShellItems> enumerator;
            if (SUCCEEDED(appsFolder->BindToHandler(nullptr, BHID_EnumItems,
                                                    IID_PPV_ARGS(enumerator.put()))) &&
                enumerator) {
                PROPERTYKEY pkAumid{};
                pkAumid.fmtid = {0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}};
                pkAumid.pid = 5;
                winrt::com_ptr<IShellItem> child;
                ULONG fetched = 0;
                while (enumerator->Next(1, child.put(), &fetched) == S_OK && fetched == 1) {
                    PWSTR dispName = nullptr;
                    std::wstring name;
                    if (SUCCEEDED(child->GetDisplayName(SIGDN_NORMALDISPLAY, &dispName)) && dispName) {
                        name = dispName;
                        CoTaskMemFree(dispName);
                    }
                    std::wstring target;
                    winrt::com_ptr<IShellItem2> item2;
                    if (SUCCEEDED(child->QueryInterface(IID_PPV_ARGS(item2.put()))) && item2) {
                        PWSTR aumid = nullptr;
                        if (SUCCEEDED(item2->GetString(pkAumid, &aumid)) && aumid && *aumid) {
                            target = std::wstring(L"shell:AppsFolder\\") + aumid;
                            CoTaskMemFree(aumid);
                        }
                    }
                    pushUnique(name, target, L"");
                    child = nullptr;
                    if (m_appIndex.size() >= 340) break;
                }
            }
        }
    }

    for (REFKNOWNFOLDERID fid : {FOLDERID_CommonPrograms, FOLDERID_Programs}) {
        const std::wstring dir = Str::KnownFolder(fid);
        if (dir.empty()) continue;
        try {
            std::error_code ec;
            auto it = std::filesystem::recursive_directory_iterator(
                std::filesystem::path(dir), std::filesystem::directory_options::skip_permission_denied, ec);
            const std::filesystem::recursive_directory_iterator end;
            for (; !ec && it != end; it.increment(ec)) {
                std::error_code entryEc;
                if (!it->is_regular_file(entryEc) || entryEc) continue;
                if (AppResolver::NormalizeLower(it->path().extension().wstring()) != L".lnk") continue;
                pushUnique(it->path().stem().wstring(), it->path().wstring(), L"");
                if (m_appIndex.size() >= 460) break;
            }
        } catch (...) {
        }
    }
}

void SpotlightWindow::Toggle(const std::vector<DockItemConfig>& pinned, HMONITOR monitor, float dpiScale,
                             const Theme& theme, bool useMacIcons,
                             const std::vector<DockItemConfig>& customApps) {
    if (m_visible) {
        Hide();
        return;
    }
    if (!m_hwnd) return;

    m_monitor = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    m_dpiScale = std::max(1.0f, dpiScale);
    m_theme = theme;
    m_useMacIcons = useMacIcons;
    m_query.clear();
    m_editState.ResetToEnd(0);
    m_selectingQuery = false;
    m_selectedIndex = 0;
    m_caretBlinkOn = true;

    EnsureAppsIndexed(pinned, customApps);
    RebuildResults();
    ReconfigureCardHeight();
    Redraw();

    SetForegroundWindow(m_hwnd);
    SetFocus(m_hwnd);
    SetTimer(m_hwnd, kTimerSpotCaret, 520, nullptr);
    m_visible = true;
}

void SpotlightWindow::Hide() {
    if (!m_visible) return;
    m_visible = false;
    m_selectingQuery = false;
    m_editState.imeComp.clear();
    if (m_hwnd && GetCapture() == m_hwnd) ReleaseCapture();
    KillTimer(m_hwnd, kTimerSpotCaret);
    ShowWindow(m_hwnd, SW_HIDE);
    m_glass.ReleaseSurfaces();
}

void SpotlightWindow::RebuildResults() {
    m_results.clear();
    const std::wstring q = AppResolver::NormalizeLower(m_query);

    // 1. 数学表达式实时计算结果
    double mathVal = 0.0;
    if (!m_query.empty() && TryEvaluateMath(m_query, mathVal)) {
        wchar_t valBuf[64]{};
        if (std::fabs(mathVal - std::round(mathVal)) < 1e-9) {
            swprintf_s(valBuf, L"%.0f", mathVal);
        } else {
            swprintf_s(valBuf, L"%.6g", mathVal);
        }
        ResultItem r;
        r.kind = 1;
        r.title = std::wstring(L"= ") + valBuf;
        r.subtitle = L"实时计算结果 · 按 Enter 复制到剪贴板";
        r.payload = valBuf;
        m_results.push_back(std::move(r));
    }

    // 2. 内置快捷桌面命令
    struct SysCmd {
        int id;
        const wchar_t* title;
        const wchar_t* keywords;
        const wchar_t* sub;
    };
    static const SysCmd kCmds[] = {
        {1, L"隐藏 / 显示桌面图标", L"桌面图标 desktop icons clean 纯净", L"一键切换纯净无图标 macOS 桌面"},
        {2, L"开启 / 关闭台前调度 (Stage Manager)", L"台前调度 stage manager 窗口", L"左侧 3D 透视实时窗口舞台切换"},
        {3, L"切换深色 / 浅色外观", L"深色 浅色 dark light theme 夜间", L"同步切换系统与 MacDock 液态玻璃主题"},
        {4, L"切换夜览护眼模式 (Night Shift)", L"夜览 护眼 色温 night shift", L"调节屏幕暖色温降低蓝光"},
        {5, L"打开全部应用启动台 (Launchpad)", L"启动台 launchpad 应用", L"全屏查看、搜索与管理所有应用"},
        {6, L"打开 MacDock 偏好设置", L"设置 偏好 preferences macdock", L"自定义 Dock 主题、菜单栏、音乐软件与小组件"},
        {7, L"立即锁定屏幕", L"锁屏 lock screen", L"锁定当前 Windows 工作站"},
        {8, L"清空废纸篓 (回收站)", L"清空回收站 废纸篓 trash recycle", L"安全清理系统回收站文件"},
    };

    if (q.empty()) {
        for (const auto& c : kCmds) {
            if (m_results.size() < 4) {
                m_results.push_back({2, c.title, c.sub, L"", L"", c.id, {}});
            }
        }
    } else {
        // UX-15：搜索态优先展示按相关度精准排序的应用程序（支持拼音首字母/全拼/前缀置顶，不匹配完整磁盘路径），
        // 再补充命中的系统指令，彻底消除搜“微信/网易云”被系统命令或路径噪音挤掉的问题！
        struct ScoredApp {
            size_t idx = 0;
            int score = 0;
            size_t nameLen = 0;
        };
        std::vector<ScoredApp> matchedApps;
        matchedApps.reserve(16);
        for (size_t i = 0; i < m_appIndex.size(); ++i) {
            const int sc = ScoreAppMatch(m_appIndex[i].name, m_appIndex[i].target, q);
            if (sc > 0) {
                matchedApps.push_back({i, sc, m_appIndex[i].name.size()});
            }
        }
        std::sort(matchedApps.begin(), matchedApps.end(), [](const ScoredApp& a, const ScoredApp& b) {
            if (a.score != b.score) return a.score > b.score;
            return a.nameLen < b.nameLen;
        });

        const int icoPx = std::clamp(static_cast<int>(std::lround(36.0f * m_dpiScale)), 36, 96);
        for (const auto& ma : matchedApps) {
            if (m_results.size() >= 5) break;
            const auto& app = m_appIndex[ma.idx];
            ResultItem r;
            r.kind = 0;
            r.title = app.name;
            r.subtitle = L"应用程序 · 按 Enter 立即打开";
            r.payload = app.target;
            r.args = app.args;
            if (m_useMacIcons) {
                r.icon = MacAppIcons::TryRenderForTarget(app.target, app.name, icoPx);
            }
            if (r.icon.Empty()) {
                r.icon = IconExtractor::Extract(app.target, icoPx);
            }
            m_results.push_back(std::move(r));
        }

        for (const auto& c : kCmds) {
            if (m_results.size() >= 6) break;
            if (AppResolver::NormalizeLower(c.title).find(q) != std::wstring::npos ||
                AppResolver::NormalizeLower(c.keywords).find(q) != std::wstring::npos) {
                m_results.push_back({2, c.title, c.sub, L"", L"", c.id, {}});
            }
        }

        // 4. 网页搜索兜底项
        if (m_results.size() < 6) {
            ResultItem web;
            web.kind = 3;
            web.title = L"在浏览器中搜索「" + m_query + L"」";
            web.subtitle = L"网页搜索 · 使用默认浏览器打开";
            web.payload = m_query;
            m_results.push_back(std::move(web));
        }
    }

    m_selectedIndex = std::clamp(m_selectedIndex, 0, std::max(0, static_cast<int>(m_results.size()) - 1));
}

void SpotlightWindow::ReconfigureCardHeight() {
    const float hDip = 60.0f + (m_results.empty() ? 0.0f : (10.0f + m_results.size() * 48.0f));
    m_glass.ConfigureCard(kSpotW, hDip, kShadowPad, 22.0f, m_dpiScale, m_theme, 32.0f,
                          m_theme.dark ? 0.44f : 0.62f, true);
    m_inputFmt = m_glass.CreateTextFormat(17.5f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_inputEditFmt = m_glass.CreateTextFormat(17.5f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    m_titleFmt = m_glass.CreateTextFormat(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_subFmt = m_glass.CreateTextFormat(11.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_badgeFmt = m_glass.CreateTextFormat(10.2f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false);

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(m_monitor, &mi);
    const int winW = m_glass.WindowWidthPx();
    const int winH = m_glass.WindowHeightPx();
    const int left = mi.rcMonitor.left + ((mi.rcMonitor.right - mi.rcMonitor.left) - winW) / 2;
    const int top = mi.rcMonitor.top + static_cast<int>((mi.rcMonitor.bottom - mi.rcMonitor.top) * 0.21f);
    SetWindowPos(m_hwnd, HWND_TOPMOST, left, top, winW, winH, SWP_SHOWWINDOW);
}

void SpotlightWindow::SyncImePos() {
    if (!m_hwnd) return;
    if (HIMC himc = ImmGetContext(m_hwnd)) {
        const float padPx = m_glass.ShadowPadPx();
        const LONG cx = static_cast<LONG>(std::lround(padPx + 52.0f * m_dpiScale + m_caretRes.caretRelX));
        const LONG cy = static_cast<LONG>(std::lround(padPx + 48.0f * m_dpiScale));
        COMPOSITIONFORM cf{};
        cf.dwStyle = CFS_POINT;
        cf.ptCurrentPos = {cx, cy};
        ImmSetCompositionWindow(himc, &cf);
        CANDIDATEFORM cand{};
        cand.dwIndex = 0;
        cand.dwStyle = CFS_CANDIDATEPOS;
        cand.ptCurrentPos = {cx, cy};
        ImmSetCandidateWindow(himc, &cand);
        ImmReleaseContext(m_hwnd, himc);
    }
}

void SpotlightWindow::Redraw() {
    const float s = m_dpiScale;
    const float wPx = m_glass.CardWidthPx();
    const float hPx = m_glass.CardHeightPx();
    const float rPx = std::round(22.0f * s);
    const float line = std::max(1.0f, std::round(1.0f * s));

    m_glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        LiquidGlass::DrawIos26LiquidGlassFrame(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, m_theme.dark, s);

        winrt::com_ptr<ID2D1SolidColorBrush> textB, subB, sepB, accentB, whiteB, badgeB, clearBgB;
        ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
        D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
        sc.a *= 0.60f;
        ctx->CreateSolidColorBrush(sc, subB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.09f), sepB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f), accentB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.99f), whiteB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.13f) : D2D1::ColorF(0, 0, 0, 0.07f), badgeB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.20f) : D2D1::ColorF(0, 0, 0, 0.14f), clearBgB.put());

        // 搜索放大镜与输入文本（全功能矢量闪烁光标 + 选区 + IME 组合态 + 清空圆钮 + ESC 键帽）
        MacIcons::DrawSearch(ctx, 29.0f * s, 30.0f * s, 20.0f * s,
                             m_query.empty() ? subB.get() : accentB.get());
        IDWriteTextFormat* editFmt = m_inputEditFmt ? m_inputEditFmt.get() : m_inputFmt.get();
        if (editFmt && m_gfx && m_gfx->DWriteFactory()) {
            const D2D1_RECT_F inpRc = D2D1::RectF(52.0f * s, 8.0f * s, (kSpotW - 92.0f) * s, 52.0f * s);
            m_caretRes = text_edit::DrawEditableText(
                ctx, m_gfx->DWriteFactory(), editFmt, inpRc, m_query,
                L"聚焦搜索应用、拼音首字母、算式 (128*45) 或系统指令…", m_editState, true, m_caretBlinkOn,
                false, m_theme.dark, s, textB.get(), subB.get());
        }
        if (!m_query.empty()) {
            const float cx = (kSpotW - 68.0f) * s;
            const float cy = 30.0f * s;
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 8.2f * s, 8.2f * s), clearBgB.get());
            const float d = 3.0f * s;
            ctx->DrawLine(D2D1::Point2F(cx - d, cy - d), D2D1::Point2F(cx + d, cy + d), textB.get(), 1.35f * s);
            ctx->DrawLine(D2D1::Point2F(cx + d, cy - d), D2D1::Point2F(cx - d, cy + d), textB.get(), 1.35f * s);
        }
        LiquidGlass::DrawKeycapBadge(
            ctx, D2D1::RectF((kSpotW - 50.0f) * s, 19.0f * s, (kSpotW - 16.0f) * s, 41.0f * s), L"ESC",
            m_badgeFmt.get(), m_theme.dark, false, s);

        if (m_results.empty()) return;

        ctx->DrawLine(D2D1::Point2F(16.0f * s, 59.0f * s), D2D1::Point2F((kSpotW - 16.0f) * s, 59.0f * s),
                      sepB.get(), line);

        const auto bmpProps = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

        for (size_t i = 0; i < m_results.size(); ++i) {
            const auto& r = m_results[i];
            const bool sel = (static_cast<int>(i) == m_selectedIndex);
            const float ry = (64.0f + i * 48.0f) * s;
            const D2D1_RECT_F rowRc = D2D1::RectF(10.0f * s, ry, (kSpotW - 10.0f) * s, ry + 44.0f * s);
            if (sel) {
                LiquidGlass::DrawVibrantSelectionRow(ctx, rowRc, 11.0f * s, false, s);
            }

            const float icoX = 20.0f * s;
            const float icoY = ry + 6.0f * s;
            const float icoSz = 32.0f * s;
            if (!r.icon.Empty()) {
                winrt::com_ptr<ID2D1Bitmap1> bmp;
                if (SUCCEEDED(ctx->CreateBitmap(
                        D2D1::SizeU(static_cast<UINT32>(r.icon.width), static_cast<UINT32>(r.icon.height)),
                        r.icon.bgra.data(), static_cast<UINT32>(r.icon.width) * 4, bmpProps, bmp.put())) &&
                    bmp) {
                    const D2D1_RECT_F dst = D2D1::RectF(icoX, icoY, icoX + icoSz, icoY + icoSz);
                    ctx->DrawBitmap(bmp.get(), &dst, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                }
            } else {
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(icoX, icoY, icoX + icoSz, icoY + icoSz), 8.5f * s,
                                      8.5f * s),
                    sel ? whiteB.get() : badgeB.get());
                MacIcons::DrawSearch(ctx, icoX + icoSz * 0.5f, icoY + icoSz * 0.5f, 15.0f * s,
                                     sel ? accentB.get() : textB.get());
            }

            if (m_titleFmt) {
                ctx->DrawTextW(r.title.c_str(), static_cast<UINT32>(r.title.size()), m_titleFmt.get(),
                               D2D1::RectF(62.0f * s, ry + 4.0f * s, (kSpotW - 86.0f) * s, ry + 24.0f * s),
                               sel ? whiteB.get() : textB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
            if (m_subFmt) {
                D2D1_COLOR_F selSubCol = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.84f);
                winrt::com_ptr<ID2D1SolidColorBrush> selSubB;
                if (sel) ctx->CreateSolidColorBrush(selSubCol, selSubB.put());
                ctx->DrawTextW(r.subtitle.c_str(), static_cast<UINT32>(r.subtitle.size()), m_subFmt.get(),
                               D2D1::RectF(62.0f * s, ry + 23.0f * s, (kSpotW - 86.0f) * s, ry + 41.0f * s),
                               sel ? selSubB.get() : subB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
            const wchar_t* tagLbl = (r.kind == 1) ? L"↵ 复制" : (r.kind == 2 ? L"↵ 执行" : L"↵ 打开");
            const wchar_t* idleKind =
                (r.kind == 0) ? L"应用" : (r.kind == 1 ? L"计算" : (r.kind == 2 ? L"指令" : L"网页"));
            LiquidGlass::DrawKeycapBadge(
                ctx, D2D1::RectF((kSpotW - 72.0f) * s, ry + 11.0f * s, (kSpotW - 18.0f) * s, ry + 33.0f * s),
                sel ? tagLbl : idleKind, m_badgeFmt.get(), m_theme.dark, sel, s);
        }
    });
}

void SpotlightWindow::ExecuteSelected(int index) {
    if (index < 0 || static_cast<size_t>(index) >= m_results.size()) return;
    const ResultItem item = m_results[index];
    Hide();

    if (item.kind == 0) {
        Launcher::Launch(item.payload, item.args);
    } else if (item.kind == 1) {
        CopyTextToClipboard(m_hwnd, item.payload);
    } else if (item.kind == 2) {
        switch (item.cmdId) {
            case 1:
                if (m_callbacks.onToggleDesktopIcons) m_callbacks.onToggleDesktopIcons();
                else SystemControl::ToggleDesktopIcons();
                break;
            case 2:
                if (m_callbacks.onToggleStageManager) m_callbacks.onToggleStageManager();
                break;
            case 3:
                if (m_callbacks.onToggleDarkTheme) m_callbacks.onToggleDarkTheme();
                break;
            case 4:
                SystemControl::SetNightShiftEnabled(!SystemControl::IsNightShiftEnabled());
                break;
            case 5:
                if (m_callbacks.onOpenLaunchpad) m_callbacks.onOpenLaunchpad();
                break;
            case 6:
                if (m_callbacks.onOpenPreferences) m_callbacks.onOpenPreferences();
                break;
            case 7:
                SystemAudio::LockScreen();
                break;
            case 8:
                Launcher::EmptyRecycleBin(nullptr);
                break;
        }
    } else if (item.kind == 3) {
        Launcher::Launch(L"https://www.bing.com/search?q=" + UrlEncodeUtf8(item.payload));
    }
}

LRESULT CALLBACK SpotlightWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    SpotlightWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<SpotlightWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<SpotlightWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT SpotlightWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) Hide();
            return 0;

        case WM_IME_STARTCOMPOSITION: {
            SyncImePos();
            break;
        }

        case WM_IME_COMPOSITION: {
            if (HIMC himc = ImmGetContext(hwnd)) {
                if (lParam & GCS_COMPSTR) {
                    const LONG bytes = ImmGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0);
                    if (bytes > 0) {
                        std::wstring comp(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
                        ImmGetCompositionStringW(himc, GCS_COMPSTR, comp.data(), static_cast<DWORD>(bytes));
                        while (!comp.empty() && comp.back() == L'\0') comp.pop_back();
                        m_editState.imeComp = std::move(comp);
                    } else {
                        m_editState.imeComp.clear();
                    }
                    m_caretBlinkOn = true;
                    Redraw();
                    SyncImePos();
                }
                if (lParam & GCS_RESULTSTR) {
                    m_editState.imeComp.clear();
                }
                ImmReleaseContext(hwnd, himc);
            }
            break;
        }

        case WM_IME_ENDCOMPOSITION: {
            if (!m_editState.imeComp.empty()) {
                m_editState.imeComp.clear();
                Redraw();
            }
            break;
        }

        case WM_TIMER:
            if (wParam == kTimerSpotCaret && m_visible) {
                m_caretBlinkOn = !m_caretBlinkOn;
                Redraw();
            }
            return 0;

        case WM_KEYDOWN: {
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            auto resetBlink = [&]() {
                m_caretBlinkOn = true;
                SetTimer(hwnd, kTimerSpotCaret, 520, nullptr);
            };
            auto applyQueryChange = [&]() {
                m_selectedIndex = 0;
                resetBlink();
                RebuildResults();
                ReconfigureCardHeight();
                Redraw();
                SyncImePos();
            };

            if (wParam == VK_ESCAPE) {
                if (!m_query.empty()) {
                    m_query.clear();
                    m_editState.ResetToEnd(0);
                    applyQueryChange();
                } else {
                    Hide();
                }
                return 0;
            }
            if (ctrl && wParam == 'A') {
                text_edit::SelectAll(m_query, m_editState);
                resetBlink();
                Redraw();
                return 0;
            }
            if (ctrl && (wParam == 'C' || wParam == 'X') && m_editState.HasSelection()) {
                const std::wstring sel = text_edit::GetSelectedText(m_query, m_editState);
                if (!sel.empty()) CopyTextToClipboard(hwnd, sel);
                if (wParam == 'X' && text_edit::DeleteSelection(m_query, m_editState)) {
                    applyQueryChange();
                }
                return 0;
            }
            if (wParam == 'V' && ctrl) {
                if (OpenClipboard(hwnd)) {
                    std::wstring piece;
                    if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
                        if (const auto* wtxt = static_cast<const wchar_t*>(GlobalLock(hData))) {
                            for (size_t i = 0; wtxt[i] && piece.size() < 64; ++i) {
                                if (wtxt[i] >= 32 && wtxt[i] != L'\r' && wtxt[i] != L'\n') {
                                    piece.push_back(wtxt[i]);
                                }
                            }
                            GlobalUnlock(hData);
                        }
                    }
                    CloseClipboard();
                    if (!piece.empty() && text_edit::InsertText(m_query, m_editState, piece, 64)) {
                        applyQueryChange();
                    }
                }
                return 0;
            }
            if (wParam == VK_LEFT) {
                text_edit::MoveLeft(m_query, m_editState, shift);
                resetBlink();
                Redraw();
                SyncImePos();
                return 0;
            }
            if (wParam == VK_RIGHT) {
                text_edit::MoveRight(m_query, m_editState, shift);
                resetBlink();
                Redraw();
                SyncImePos();
                return 0;
            }
            if (wParam == VK_HOME) {
                text_edit::MoveHome(m_query, m_editState, shift, false);
                resetBlink();
                Redraw();
                SyncImePos();
                return 0;
            }
            if (wParam == VK_END) {
                text_edit::MoveEnd(m_query, m_editState, shift, false);
                resetBlink();
                Redraw();
                SyncImePos();
                return 0;
            }
            if (wParam == VK_DELETE) {
                if (text_edit::DeleteForward(m_query, m_editState)) {
                    applyQueryChange();
                }
                return 0;
            }
            if (wParam == VK_DOWN && !m_results.empty()) {
                m_selectedIndex = (m_selectedIndex + 1) % static_cast<int>(m_results.size());
                Redraw();
                return 0;
            }
            if (wParam == VK_UP && !m_results.empty()) {
                m_selectedIndex =
                    (m_selectedIndex - 1 + static_cast<int>(m_results.size())) % static_cast<int>(m_results.size());
                Redraw();
                return 0;
            }
            if (wParam == VK_RETURN) {
                ExecuteSelected(m_selectedIndex);
                return 0;
            }
            if (wParam == VK_BACK && !m_query.empty()) {
                if (text_edit::Backspace(m_query, m_editState)) {
                    applyQueryChange();
                }
                return 0;
            }
            break;
        }

        case WM_CHAR: {
            const wchar_t ch = static_cast<wchar_t>(wParam);
            if (ch >= 32 && ch != 127) {
                m_editState.imeComp.clear();
                if (text_edit::InsertText(m_query, m_editState, std::wstring(1, ch), 64)) {
                    m_selectedIndex = 0;
                    m_caretBlinkOn = true;
                    SetTimer(hwnd, kTimerSpotCaret, 520, nullptr);
                    RebuildResults();
                    ReconfigureCardHeight();
                    Redraw();
                    SyncImePos();
                }
            }
            return 0;
        }

        case WM_LBUTTONDOWN: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            if (ly >= 8.0f && ly <= 52.0f && lx >= 48.0f && lx <= kSpotW - 84.0f) {
                IDWriteTextFormat* editFmt = m_inputEditFmt ? m_inputEditFmt.get() : m_inputFmt.get();
                if (editFmt && m_gfx && m_gfx->DWriteFactory()) {
                    const float relX = std::max(0.0f, (lx - 52.0f) * m_dpiScale + m_editState.scrollX);
                    const size_t idx = text_edit::HitTestCaretIndex(
                        m_gfx->DWriteFactory(), editFmt, m_query,
                        (kSpotW - 144.0f) * m_dpiScale, 44.0f * m_dpiScale, relX, 22.0f * m_dpiScale, false);
                    m_editState.caret = idx;
                    if ((GetKeyState(VK_SHIFT) & 0x8000) == 0) m_editState.anchor = idx;
                    m_selectingQuery = true;
                    m_caretBlinkOn = true;
                    SetTimer(hwnd, kTimerSpotCaret, 520, nullptr);
                    SetCapture(hwnd);
                    Redraw();
                    SyncImePos();
                }
                return 0;
            }
            break;
        }

        case WM_MOUSEMOVE: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            if (m_selectingQuery) {
                IDWriteTextFormat* editFmt = m_inputEditFmt ? m_inputEditFmt.get() : m_inputFmt.get();
                if (editFmt && m_gfx && m_gfx->DWriteFactory()) {
                    const float relX = std::max(0.0f, (lx - 52.0f) * m_dpiScale + m_editState.scrollX);
                    m_editState.caret = text_edit::HitTestCaretIndex(
                        m_gfx->DWriteFactory(), editFmt, m_query,
                        (kSpotW - 144.0f) * m_dpiScale, 44.0f * m_dpiScale, relX, 22.0f * m_dpiScale, false);
                    m_caretBlinkOn = true;
                    Redraw();
                }
                return 0;
            }
            if (ly >= 8.0f && ly <= 52.0f && lx >= 48.0f && lx <= kSpotW - 84.0f) {
                SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
            } else {
                SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            }
            if (ly >= 62.0f) {
                const int idx = static_cast<int>((ly - 62.0f) / 48.0f);
                if (idx >= 0 && static_cast<size_t>(idx) < m_results.size() && idx != m_selectedIndex) {
                    m_selectedIndex = idx;
                    Redraw();
                }
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (m_selectingQuery) {
                m_selectingQuery = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                return 0;
            }
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            if (!m_query.empty() && ly >= 16.0f && ly <= 44.0f && lx >= kSpotW - 80.0f && lx <= kSpotW - 54.0f) {
                m_query.clear();
                m_editState.ResetToEnd(0);
                m_selectedIndex = 0;
                m_caretBlinkOn = true;
                RebuildResults();
                ReconfigureCardHeight();
                Redraw();
                return 0;
            }
            if (ly >= 16.0f && ly <= 44.0f && lx >= kSpotW - 52.0f && lx <= kSpotW - 14.0f) {
                Hide();
                return 0;
            }
            if (ly >= 64.0f) {
                const int idx = static_cast<int>((ly - 64.0f) / 48.0f);
                if (idx >= 0 && static_cast<size_t>(idx) < m_results.size()) {
                    ExecuteSelected(idx);
                }
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
