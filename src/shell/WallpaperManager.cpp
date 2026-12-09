#include "pch.h"

#include <dcomp.h>
#include <fstream>
#include <unordered_set>

#include "core/Log.h"
#include "core/StringUtil.h"
#include "shell/SolarWallpaper.h"
#include "shell/WallpaperManager.h"

namespace {

constexpr wchar_t kCloudBaseUrl[] = L"https://macdock-win.pages.dev/wallpapers/";

struct OfficialCloudDef {
    const wchar_t* id;
    const wchar_t* title;
    bool isDynamic;
};

constexpr OfficialCloudDef kOfficialCloudCatalog[] = {
    {L"01_tahoe_lake", L"太浩湖光 · Tahoe", false},
    {L"02_sequoia_dawn", L"红杉晨曦 · Sequoia", false},
    {L"03_liquid_glass", L"液态流光 · iOS 26", false},
    {L"04_bigsur_dusk", L"海岸暮色 · Big Sur", false},
    {L"05_aurora_night", L"极光星夜 · Aurora", false},
    {L"06_sonoma_horizon", L"索诺玛天际 · Sonoma", false},
    {L"07_ventura_bloom", L"文图拉流霞 · Ventura", false},
    {L"08_monterey_canyon", L"蒙特雷峡谷 · Monterey", false},
    {L"09_catalina_island", L"卡塔利娜岛 · Catalina", false},
    {L"10_mojave_dunes", L"莫哈韦沙丘 · Mojave", false},
    {L"11_dyn_sequoia_solar", L"✦ 动态 · 红杉昼夜流光", true},
    {L"12_dyn_aurora_flow", L"✦ 动态 · 极光星河律动", true},
    {L"13_dyn_liquid_prism", L"✦ 动态 · iOS 26 液态棱镜", true},
    {L"14_dyn_pacific_tide", L"✦ 动态 · 太平洋潮汐光影", true},
    {L"15_dyn_cosmic_nebula", L"✦ 动态 · 深空星云呼吸", true},
    // v3.4.8 新增 10 款可在线下载真 4K 动漫、人物及自然风景壁纸
    {L"16_anime_starlight_train", L"动漫 · 星铁银河列车", false},
    {L"17_anime_sakura_harbor", L"动漫 · 樱花海港晴空", false},
    {L"18_anime_cyber_rain", L"动漫 · 霓虹雨夜天台", false},
    {L"19_anime_cloud_sanctuary", L"动漫 · 云端浮空圣殿", false},
    {L"20_portrait_golden_breeze", L"人物 · 落日金风剪影", false},
    {L"21_portrait_neon_silhouette", L"人物 · 赛博都市霓虹", false},
    {L"22_portrait_snow_lantern", L"人物 · 冬夜雪灯微光", false},
    {L"23_landscape_dolomites_alpenglow", L"风景 · 多洛米蒂日照金山", false},
    {L"24_landscape_iceland_aurora", L"风景 · 冰岛极光冰河", false},
    {L"25_landscape_turquoise_fjord", L"风景 · 翡翠峡湾晨雾", false},
    // v3.5.4 新增 7 款 8K 源无损重采样真 4K (3840×2160) 极致风光在线壁纸
    {L"26_landscape_nyc_bridge_night", L"风景 · 纽约大桥霓虹夜", false},
    {L"27_landscape_alpine_snow_peak", L"风景 · 阿尔卑斯雪峰", false},
    {L"28_landscape_snow_panorama", L"风景 · 雪域群峰全景", false},
    {L"29_landscape_milky_way_dunes", L"风景 · 沙海银河星穹", false},
    {L"30_landscape_antarctica_ice", L"风景 · 南极冰原极境", false},
    {L"31_landscape_storm_lake", L"风景 · 风暴云海静湖", false},
    {L"32_landscape_polar_glacier", L"风景 · 极地蓝冰冰川", false},
    // v3.6.2 新增 10 款涵盖风景、建筑、自然与抽象光影的真 4K (3840×2160) 精选壁纸
    {L"33_landscape_kyoto_autumn", L"风景 · 京都红叶古寺", false},
    {L"34_landscape_amalfi_sunset", L"风景 · 阿马尔菲海岸暮色", false},
    {L"35_arch_minimal_concrete", L"建筑 · 极简光影清水建筑", false},
    {L"36_arch_marina_bay_glass", L"建筑 · 滨海湾未来天际线", false},
    {L"37_arch_nordic_opera", L"建筑 · 北欧奥斯陆纯白歌剧院", false},
    {L"38_nature_pine_mist", L"自然 · 苍翠冷杉晨雾山峦", false},
    {L"39_nature_basalt_waterfall", L"自然 · 冰岛玄武岩秘境飞瀑", false},
    {L"40_nature_bamboo_mist", L"自然 · 幽谷翠竹云海晨光", false},
    {L"41_abstract_liquid_silk", L"抽象 · 液态钛金丝绸波纹", false},
    {L"42_abstract_obsidian_prism", L"抽象 · 黑曜石光学折射棱镜", false},
    // v3.6.3 新增 2 款真 4K (3840×2160) 贝壳海滩精选壁纸（共 44 款官方 4K 壁纸）
    {L"43_beach_shell_shore", L"海滩 · 翡翠阳光贝壳海滩", false},
    {L"44_beach_sunset_shells", L"海滩 · 落日鎏金贝壳海滩", false},
};

// 原生 Win10 / Win11 (含 24H2 / 25H2 Build 26200 Raised Desktop) 桌面底层 30fps Direct3D 11 + Direct2D 1.1 + DirectComposition 动态壁纸引擎：
// • 彻底抛弃旧版 GDI/WS_EX_LAYERED + ID2D1HwndRenderTarget（在 Win11 24H2/25H2 Progman WS_EX_NOREDIRECTIONBITMAP 下黑屏/不可见）
// • 采用 WS_CHILD + WS_EX_NOREDIRECTIONBITMAP + DXGI CreateSwapChainForComposition + IDCompositionDevice::CreateTargetForHwnd
// • 仅在缺少宿主时发送一次 0x052C，绝不每 3 秒重复发消息导致 Explorer 把静态 WorkerW 抬回前景
// • 线程代次令牌（m_generation）彻底杜绝重载竞态，且任何 GPU TDR/设备重置/Explorer 重启均全自动重建与重挂
class LiveDynamicWallpaperEngine {
public:
    static constexpr UINT kMsgStartOrUpdate = WM_APP + 1;
    static constexpr UINT kMsgStop = WM_APP + 2;
    static constexpr UINT kMsgReattach = WM_APP + 3;
    static constexpr UINT kMsgResetDevice = WM_APP + 4;

    static LiveDynamicWallpaperEngine& Instance() {
        static LiveDynamicWallpaperEngine inst;
        return inst;
    }

    void StartOrUpdate(const std::wstring& imagePath, const std::wstring& entryId, bool forceReload = false) {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        uint64_t fTime = 0, fSize = 0;
        if (!imagePath.empty() && GetFileAttributesExW(imagePath.c_str(), GetFileExInfoStandard, &fad)) {
            fTime = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                    fad.ftLastWriteTime.dwLowDateTime;
            fSize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
        }

        bool needPost = forceReload;
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            if (!m_wantActive) needPost = true;
            m_wantActive = true;
            if (forceReload || m_imagePath != imagePath || m_entryId != entryId ||
                m_fileWriteTime != fTime || m_fileSize != fSize) {
                m_imagePath = imagePath;
                m_entryId = entryId;
                m_fileWriteTime = fTime;
                m_fileSize = fSize;
                m_imageDirty = true;
                m_brushesDirty = true;
                needPost = true;
            }
        }
        EnsureWorkerThread();
        HWND hw = m_hwnd.load();
        if (hw && IsWindow(hw)) {
            if (needPost || !IsWindowVisible(hw)) {
                PostMessageW(hw, kMsgStartOrUpdate, forceReload ? 1 : 0, 0);
            }
        } else if (hw != nullptr) {
            // 窗口句柄已失效（如 Explorer 重启销毁子窗口），优雅回收旧线程后干净拉起新线程
            Shutdown();
            {
                std::lock_guard<std::mutex> lk(m_mtx);
                m_wantActive = true;
                m_imageDirty = true;
                m_brushesDirty = true;
            }
            EnsureWorkerThread();
        }
    }

    void RequestReattach() {
        HWND hw = m_hwnd.load();
        if (hw && IsWindow(hw)) {
            PostMessageW(hw, kMsgReattach, 0, 0);
        }
    }

    void RequestDeviceReset() {
        HWND hw = m_hwnd.load();
        if (hw && IsWindow(hw)) {
            PostMessageW(hw, kMsgResetDevice, 0, 0);
        } else {
            bool want = false;
            {
                std::lock_guard<std::mutex> lk(m_mtx);
                want = m_wantActive;
            }
            if (want) {
                Shutdown();
                {
                    std::lock_guard<std::mutex> lk(m_mtx);
                    m_wantActive = true;
                    m_imageDirty = true;
                    m_brushesDirty = true;
                }
                EnsureWorkerThread();
            }
        }
    }

    void Stop() {
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            m_wantActive = false;
        }
        HWND hw = m_hwnd.load();
        if (hw && IsWindow(hw)) {
            PostMessageW(hw, kMsgStop, 0, 0);
        }
    }

    void Shutdown() {
        m_shuttingDown.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            m_wantActive = false;
        }
        std::thread toJoin;
        {
            std::lock_guard<std::mutex> tlk(m_threadMtx);
            HWND hw = m_hwnd.load();
            if (hw && IsWindow(hw)) {
                PostMessageW(hw, WM_CLOSE, 0, 0);
            } else if (const DWORD tid = m_workerTid.load(); tid != 0) {
                PostThreadMessageW(tid, WM_QUIT, 0, 0);
            }
            if (m_workerThread.joinable() && m_workerThread.get_id() != std::this_thread::get_id()) {
                toJoin = std::move(m_workerThread);
            }
        }
        if (toJoin.joinable()) {
            toJoin.join();
        }
        m_hwnd.store(nullptr);
        m_started.store(false);
        m_shuttingDown.store(false, std::memory_order_release);
    }

private:
    LiveDynamicWallpaperEngine() = default;
    ~LiveDynamicWallpaperEngine() { Shutdown(); }

    void EnsureWorkerThread() {
        std::lock_guard<std::mutex> tlk(m_threadMtx);
        if (m_started.load()) return;
        if (m_workerThread.joinable()) {
            if (m_workerThread.get_id() != std::this_thread::get_id()) {
                m_workerThread.join();
            } else {
                m_workerThread.detach();
            }
        }
        m_shuttingDown.store(false, std::memory_order_release);
        m_started.store(true);
        const uint64_t gen = m_generation.fetch_add(1) + 1;
        m_workerThread = std::thread([this, gen]() { ThreadMain(gen); });
    }

    static HWND FindDesktopWallpaperHost(HWND& outSiblingDefView, bool& outRaisedDesktop, bool sendSpawnMsg) {
        outSiblingDefView = nullptr;
        outRaisedDesktop = false;
        HWND progman = FindWindowW(L"Progman", nullptr);
        if (!progman) return nullptr;

        // 1. 先检查 Win11 24H2 / 25H2 Raised Desktop 特征（Progman 带 WS_EX_NOREDIRECTIONBITMAP 或直接拥有 SHELLDLL_DefView）
        HWND directDef = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr);
        const bool progmanNoRedir =
            (GetWindowLongPtrW(progman, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP) != 0;
        if (directDef) {
            outSiblingDefView = directDef;
            outRaisedDesktop = progmanNoRedir || (FindWindowExW(progman, directDef, L"WorkerW", nullptr) != nullptr);
            if (!outRaisedDesktop && sendSpawnMsg) {
                DWORD_PTR res = 0;
                SendMessageTimeoutW(progman, 0x052C, 0xD, 0x1, SMTO_NORMAL, 400, &res);
                // 再次检查是否升级为 Raised Desktop 或拆出独立背景 WorkerW
                directDef = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr);
                if (directDef) {
                    outSiblingDefView = directDef;
                    outRaisedDesktop = true;
                    return progman;
                }
            } else {
                return progman;
            }
        }

        // 2. 检查 Win10 / Win11 21H2~23H2 传统 WorkerW 拓扑
        auto findLegacyWorker = []() -> HWND {
            HWND wallpaperWorker = nullptr;
            EnumWindows(
                [](HWND topHwnd, LPARAM lp) -> BOOL {
                    if (FindWindowExW(topHwnd, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
                        HWND worker = FindWindowExW(nullptr, topHwnd, L"WorkerW", nullptr);
                        if (worker) {
                            *reinterpret_cast<HWND*>(lp) = worker;
                            return FALSE;
                        }
                    }
                    return TRUE;
                },
                reinterpret_cast<LPARAM>(&wallpaperWorker));
            return wallpaperWorker;
        };

        HWND legacyWorker = findLegacyWorker();
        if (!legacyWorker && sendSpawnMsg) {
            DWORD_PTR res = 0;
            SendMessageTimeoutW(progman, 0x052C, 0xD, 0x1, SMTO_NORMAL, 400, &res);
            SendMessageTimeoutW(progman, 0x052C, 0, 0, SMTO_NORMAL, 400, &res);
            directDef = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr);
            if (directDef) {
                outSiblingDefView = directDef;
                outRaisedDesktop = true;
                return progman;
            }
            legacyWorker = findLegacyWorker();
        }
        return legacyWorker ? legacyWorker : progman;
    }

    struct MonitorOcclusionInfo {
        HMONITOR hmon = nullptr;
        RECT rcMon{};
        bool occluded = false;
    };

    static std::vector<MonitorOcclusionInfo> QueryMonitorsAndOcclusion() {
        std::vector<MonitorOcclusionInfo> mons;
        EnumDisplayMonitors(
            nullptr, nullptr,
            [](HMONITOR hMon, HDC, LPRECT lprc, LPARAM lp) -> BOOL {
                auto* vec = reinterpret_cast<std::vector<MonitorOcclusionInfo>*>(lp);
                if (lprc && (lprc->right - lprc->left) > 0 && (lprc->bottom - lprc->top) > 0) {
                    vec->push_back({hMon, *lprc, false});
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&mons));
        if (mons.empty()) return mons;

        QUERY_USER_NOTIFICATION_STATE quns{};
        const bool d3dGlobalFs =
            SUCCEEDED(SHQueryUserNotificationState(&quns)) &&
            (quns == QUNS_PRESENTATION_MODE || quns == QUNS_RUNNING_D3D_FULL_SCREEN);
        if (d3dGlobalFs) {
            for (auto& m : mons) m.occluded = true;
            return mons;
        }

        struct OcclusionCtx {
            std::vector<MonitorOcclusionInfo>* mons;
        } ctx{&mons};

        EnumWindows(
            [](HWND hwnd, LPARAM lp) -> BOOL {
                if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
                const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                if ((ex & (WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) != 0) return TRUE;
                if ((ex & WS_EX_LAYERED) != 0) {
                    BYTE alpha = 255;
                    DWORD flags = 0;
                    if (GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &flags) &&
                        (flags & LWA_ALPHA) != 0 && alpha < 235) {
                        return TRUE;
                    }
                }
                BOOL cloaked = FALSE;
                if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) {
                    return TRUE;
                }
                wchar_t cls[96]{};
                GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
                if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
                    wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
                    wcsncmp(cls, L"MacDock", 7) == 0 || wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0 ||
                    wcscmp(cls, L"CEF-OSC-WIDGET") == 0 || wcscmp(cls, L"ForegroundStaging") == 0 ||
                    wcscmp(cls, L"DummyDWMListenerWindow") == 0 || wcscmp(cls, L"EdgeUiInputTopWndClass") == 0 ||
                    wcscmp(cls, L"Shell_InputSwitchTopLevelWindow") == 0) {
                    return TRUE;
                }
                RECT wr{};
                if (!GetWindowRect(hwnd, &wr)) return TRUE;
                const LONG ww = wr.right - wr.left;
                const LONG wh = wr.bottom - wr.top;
                if (ww < 400 || wh < 300) return TRUE;

                auto* c = reinterpret_cast<OcclusionCtx*>(lp);
                for (auto& m : *c->mons) {
                    if (m.occluded) continue;
                    const LONG mw = m.rcMon.right - m.rcMon.left;
                    const LONG mh = m.rcMon.bottom - m.rcMon.top;
                    const LONG ix0 = std::max(wr.left, m.rcMon.left);
                    const LONG iy0 = std::max(wr.top, m.rcMon.top);
                    const LONG ix1 = std::min(wr.right, m.rcMon.right);
                    const LONG iy1 = std::min(wr.bottom, m.rcMon.bottom);
                    if (ix1 > ix0 && iy1 > iy0) {
                        const double cov = (static_cast<double>(ix1 - ix0) * static_cast<double>(iy1 - iy0)) /
                                           (static_cast<double>(mw) * static_cast<double>(mh));
                        if (cov >= 0.96 && (IsZoomed(hwnd) || cov >= 0.995)) {
                            m.occluded = true;
                        }
                    }
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&ctx));
        return mons;
    }

    struct ThreadRenderContext {
        LiveDynamicWallpaperEngine* engine = nullptr;
        bool raisedDesktop = false;
        bool forceFirstFrame = true;
        uint64_t startTickMs = 0;
        uint64_t frameCounter = 0;
        uint64_t lastOcclusionCheckMs = 0;
        std::vector<MonitorOcclusionInfo> cachedMons;
        int vOriginX = 0;
        int vOriginY = 0;
        UINT swapW = 0;
        UINT swapH = 0;
        float bmpAspect = 16.0f / 9.0f;
        UINT msgTaskbarCreated = 0;
        winrt::com_ptr<ID2D1Factory1> d2dFactory;
        winrt::com_ptr<ID3D11Device> d3dDevice;
        winrt::com_ptr<ID3D11DeviceContext> d3dCtx;
        winrt::com_ptr<ID2D1Device> d2dDevice;
        winrt::com_ptr<ID2D1DeviceContext> d2dCtx;
        winrt::com_ptr<IDXGISwapChain1> swapChain;
        winrt::com_ptr<IDCompositionDevice> dcompDevice;
        winrt::com_ptr<IDCompositionTarget> dcompTarget;
        winrt::com_ptr<IDCompositionVisual> dcompVisual;
        winrt::com_ptr<ID2D1Bitmap1> targetBmp;
        winrt::com_ptr<ID2D1Bitmap> baseBmp;
        // 苹果太阳壁纸（.heic）的各帧。非空时按太阳高度角在相邻两帧间混合，不再叠极光。
        std::vector<winrt::com_ptr<ID2D1Bitmap>> solarFrames;
        solar_wallpaper::Keyframe solarKeys[8]{};
        size_t solarKeyCount = 0;
        uint64_t solarComputedMs = 0;
        int solarFrameA = 0;
        int solarFrameB = 0;
        float solarBlend = 0.0f;
        winrt::com_ptr<ID2D1RadialGradientBrush> orbBrushes[3];
        winrt::com_ptr<ID2D1SolidColorBrush> sparkBrush;
        winrt::com_ptr<IWICImagingFactory> wic;
    };

    bool EnsureAttachedAndZOrder(ThreadRenderContext& ctx, HWND hwnd, bool showWindow, bool allowSpawnMsg) {
        if (!hwnd || !IsWindow(hwnd)) return false;
        const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int vw = std::max(640, GetSystemMetrics(SM_CXVIRTUALSCREEN));
        const int vh = std::max(480, GetSystemMetrics(SM_CYVIRTUALSCREEN));

        HWND siblingDefView = nullptr;
        bool raisedDesktop = false;
        HWND hostHwnd = FindDesktopWallpaperHost(siblingDefView, raisedDesktop, allowSpawnMsg);
        if (!hostHwnd || !IsWindow(hostHwnd)) return false;

        const bool parentChanged = (GetParent(hwnd) != hostHwnd);
        if (parentChanged) {
            SetParent(hwnd, hostHwnd);
            LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
            style = (style & ~static_cast<LONG_PTR>(WS_POPUP)) | WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
            SetWindowLongPtrW(hwnd, GWL_STYLE, style);
            LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            ex = (ex & ~static_cast<LONG_PTR>(WS_EX_LAYERED)) |
                 WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW;
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex);
        }

        POINT cliOrigin{vx, vy};
        ScreenToClient(hostHwnd, &cliOrigin);

        UINT flags = SWP_NOACTIVATE | SWP_FRAMECHANGED;
        if (showWindow) flags |= SWP_SHOWWINDOW;
        // 关键 Z-order：在 Win11 24H2/25H2 Raised Desktop 中紧贴 SHELLDLL_DefView（桌面图标层）正下方，
        // 严格位于 Progman 内静态壁纸 WorkerW 之上；在传统 Win10/23H2 中置顶于背景 WorkerW 内部。
        HWND insertAfter = siblingDefView ? siblingDefView : HWND_TOP;
        SetWindowPos(hwnd, insertAfter, cliOrigin.x, cliOrigin.y, vw, vh, flags);

        if (siblingDefView) {
            HWND nextAfterDef = GetWindow(siblingDefView, GW_HWNDNEXT);
            if (nextAfterDef && nextAfterDef != hwnd) {
                SetWindowPos(hwnd, siblingDefView, cliOrigin.x, cliOrigin.y, vw, vh,
                             SWP_NOACTIVATE | (showWindow ? SWP_SHOWWINDOW : 0));
            }
        }
        ctx.vOriginX = vx;
        ctx.vOriginY = vy;
        ctx.raisedDesktop = raisedDesktop;
        if (parentChanged) {
            LOG(L"LiveDynamicWallpaperEngine: attached hwnd=%p to host=%p (raisedDesktop=%d, defView=%p, %dx%d)",
                hwnd, hostHwnd, raisedDesktop ? 1 : 0, siblingDefView, vw, vh);
        }
        return true;
    }

    void ReleaseSwapChainTarget(ThreadRenderContext& ctx) {
        if (ctx.d2dCtx) ctx.d2dCtx->SetTarget(nullptr);
        ctx.targetBmp = nullptr;
    }

    void ReleaseRenderResources(ThreadRenderContext& ctx) {
        ReleaseSwapChainTarget(ctx);
        ctx.sparkBrush = nullptr;
        for (auto& b : ctx.orbBrushes) b = nullptr;
        ctx.baseBmp = nullptr;
        if (ctx.dcompVisual) ctx.dcompVisual->SetContent(nullptr);
        if (ctx.dcompTarget) ctx.dcompTarget->SetRoot(nullptr);
        if (ctx.dcompDevice) ctx.dcompDevice->Commit();
        ctx.dcompVisual = nullptr;
        ctx.dcompTarget = nullptr;
        ctx.dcompDevice = nullptr;
        ctx.swapChain = nullptr;
        ctx.d2dCtx = nullptr;
        ctx.d2dDevice = nullptr;
        ctx.d3dCtx = nullptr;
        ctx.d3dDevice = nullptr;
        ctx.swapW = 0;
        ctx.swapH = 0;
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            m_brushesDirty = true;
        }
    }

    bool BindSwapChainBackBuffer(ThreadRenderContext& ctx) {
        if (!ctx.swapChain || !ctx.d2dCtx) return false;
        ReleaseSwapChainTarget(ctx);
        winrt::com_ptr<IDXGISurface> backBuf;
        HRESULT hr = ctx.swapChain->GetBuffer(0, IID_PPV_ARGS(backBuf.put()));
        if (FAILED(hr) || !backBuf) {
            LOG(L"LiveDynamicWallpaperEngine: GetBuffer failed hr=0x%08X", static_cast<unsigned>(hr));
            return false;
        }
        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        hr = ctx.d2dCtx->CreateBitmapFromDxgiSurface(backBuf.get(), &bp, ctx.targetBmp.put());
        if (FAILED(hr) || !ctx.targetBmp) {
            LOG(L"LiveDynamicWallpaperEngine: CreateBitmapFromDxgiSurface failed hr=0x%08X",
                static_cast<unsigned>(hr));
            return false;
        }
        ctx.d2dCtx->SetTarget(ctx.targetBmp.get());
        ctx.d2dCtx->SetDpi(96.0f, 96.0f);
        return true;
    }

    bool EnsureGraphicsPipeline(ThreadRenderContext& ctx, HWND hwnd, UINT w, UINT h) {
        if (w == 0 || h == 0 || !ctx.d2dFactory) return false;
        if (ctx.d3dDevice && ctx.d2dCtx && ctx.swapChain && ctx.dcompDevice && ctx.dcompTarget && ctx.dcompVisual) {
            if (ctx.swapW == w && ctx.swapH == h && ctx.targetBmp) return true;
            ReleaseSwapChainTarget(ctx);
            HRESULT hr = ctx.swapChain->ResizeBuffers(2, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
            if (SUCCEEDED(hr) && BindSwapChainBackBuffer(ctx)) {
                ctx.swapW = w;
                ctx.swapH = h;
                ctx.dcompDevice->Commit();
                return true;
            }
            LOG(L"LiveDynamicWallpaperEngine: ResizeBuffers(%ux%u) failed hr=0x%08X, rebuilding pipeline", w, h,
                static_cast<unsigned>(hr));
            ReleaseRenderResources(ctx);
        }

        const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        static constexpr D3D_FEATURE_LEVEL kLevels[] = {
            D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, kLevels,
                                       ARRAYSIZE(kLevels), D3D11_SDK_VERSION, ctx.d3dDevice.put(), nullptr,
                                       ctx.d3dCtx.put());
        if (FAILED(hr) || !ctx.d3dDevice) {
            LOG(L"LiveDynamicWallpaperEngine: D3D11 hardware device failed hr=0x%08X, falling back to WARP",
                static_cast<unsigned>(hr));
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, kLevels, ARRAYSIZE(kLevels),
                                   D3D11_SDK_VERSION, ctx.d3dDevice.put(), nullptr, ctx.d3dCtx.put());
            if (FAILED(hr) || !ctx.d3dDevice) {
                LOG(L"LiveDynamicWallpaperEngine: D3D11 WARP failed hr=0x%08X", static_cast<unsigned>(hr));
                ReleaseRenderResources(ctx);
                return false;
            }
        }

        winrt::com_ptr<IDXGIDevice> dxgiDev;
        hr = ctx.d3dDevice->QueryInterface(IID_PPV_ARGS(dxgiDev.put()));
        if (FAILED(hr) || !dxgiDev) {
            ReleaseRenderResources(ctx);
            return false;
        }

        hr = ctx.d2dFactory->CreateDevice(dxgiDev.get(), ctx.d2dDevice.put());
        if (FAILED(hr) || !ctx.d2dDevice) {
            LOG(L"LiveDynamicWallpaperEngine: D2D1 CreateDevice failed hr=0x%08X", static_cast<unsigned>(hr));
            ReleaseRenderResources(ctx);
            return false;
        }
        hr = ctx.d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, ctx.d2dCtx.put());
        if (FAILED(hr) || !ctx.d2dCtx) {
            LOG(L"LiveDynamicWallpaperEngine: D2D1 CreateDeviceContext failed hr=0x%08X",
                static_cast<unsigned>(hr));
            ReleaseRenderResources(ctx);
            return false;
        }

        winrt::com_ptr<IDXGIAdapter> adapter;
        winrt::com_ptr<IDXGIFactory2> factory;
        if (FAILED(dxgiDev->GetAdapter(adapter.put())) || !adapter ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(factory.put()))) || !factory) {
            ReleaseRenderResources(ctx);
            return false;
        }

        DXGI_SWAP_CHAIN_DESC1 scd{};
        scd.Width = w;
        scd.Height = h;
        scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scd.Stereo = FALSE;
        scd.SampleDesc.Count = 1;
        scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scd.BufferCount = 2;
        scd.Scaling = DXGI_SCALING_STRETCH;
        scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        scd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        hr = factory->CreateSwapChainForComposition(dxgiDev.get(), &scd, nullptr, ctx.swapChain.put());
        if (FAILED(hr) || !ctx.swapChain) {
            LOG(L"LiveDynamicWallpaperEngine: CreateSwapChainForComposition failed hr=0x%08X",
                static_cast<unsigned>(hr));
            ReleaseRenderResources(ctx);
            return false;
        }

        hr = DCompositionCreateDevice(dxgiDev.get(), IID_PPV_ARGS(ctx.dcompDevice.put()));
        if (FAILED(hr) || !ctx.dcompDevice) {
            LOG(L"LiveDynamicWallpaperEngine: DCompositionCreateDevice failed hr=0x%08X",
                static_cast<unsigned>(hr));
            ReleaseRenderResources(ctx);
            return false;
        }
        hr = ctx.dcompDevice->CreateTargetForHwnd(hwnd, FALSE, ctx.dcompTarget.put());
        if (FAILED(hr) || !ctx.dcompTarget) {
            LOG(L"LiveDynamicWallpaperEngine: CreateTargetForHwnd failed hr=0x%08X",
                static_cast<unsigned>(hr));
            ReleaseRenderResources(ctx);
            return false;
        }
        hr = ctx.dcompDevice->CreateVisual(ctx.dcompVisual.put());
        if (FAILED(hr) || !ctx.dcompVisual) {
            ReleaseRenderResources(ctx);
            return false;
        }
        hr = ctx.dcompVisual->SetContent(ctx.swapChain.get());
        if (FAILED(hr) || FAILED(ctx.dcompTarget->SetRoot(ctx.dcompVisual.get())) ||
            FAILED(ctx.dcompDevice->Commit())) {
            LOG(L"LiveDynamicWallpaperEngine: DComp bind/commit failed hr=0x%08X", static_cast<unsigned>(hr));
            ReleaseRenderResources(ctx);
            return false;
        }

        if (!BindSwapChainBackBuffer(ctx)) {
            ReleaseRenderResources(ctx);
            return false;
        }
        ctx.swapW = w;
        ctx.swapH = h;
        ctx.baseBmp = nullptr;
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            m_brushesDirty = true;
        }
        LOG(L"LiveDynamicWallpaperEngine: D3D11 + D2D1.1 + DirectComposition pipeline ready (%ux%u, raisedDesktop=%d)",
            w, h, ctx.raisedDesktop ? 1 : 0);
        return true;
    }

    void ThreadMain(uint64_t gen) {
        m_workerTid.store(GetCurrentThreadId());
        const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        {
            ThreadRenderContext ctx;
            ctx.engine = this;
            D2D1_FACTORY_OPTIONS fo{};
            D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo,
                              reinterpret_cast<void**>(ctx.d2dFactory.put()));
            CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                             IID_PPV_ARGS(ctx.wic.put()));

            ctx.msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

            WNDCLASSEXW wc{sizeof(wc)};
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpfnWndProc = &LiveDynamicWallpaperEngine::WndProc;
            wc.lpszClassName = L"MacDockLiveWallpaperCanvas";
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            RegisterClassExW(&wc);

            const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
            const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
            const int vw = std::max(640, GetSystemMetrics(SM_CXVIRTUALSCREEN));
            const int vh = std::max(480, GetSystemMetrics(SM_CYVIRTUALSCREEN));

            HWND siblingDefView = nullptr;
            bool raisedDesktop = false;
            HWND initialHost = FindDesktopWallpaperHost(siblingDefView, raisedDesktop, true);

            HWND hwnd = nullptr;
            if (!m_shuttingDown.load(std::memory_order_acquire)) {
                if (initialHost && IsWindow(initialHost)) {
                    POINT cliOrigin{vx, vy};
                    ScreenToClient(initialHost, &cliOrigin);
                    hwnd = CreateWindowExW(
                        WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW,
                        L"MacDockLiveWallpaperCanvas", L"",
                        WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                        cliOrigin.x, cliOrigin.y, vw, vh, initialHost, nullptr, wc.hInstance, &ctx);
                }
                if (!hwnd) {
                    hwnd = CreateWindowExW(
                        WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW,
                        L"MacDockLiveWallpaperCanvas", L"", WS_POPUP,
                        vx, vy, vw, vh, nullptr, nullptr, wc.hInstance, &ctx);
                }
            }

            if (m_generation.load() == gen) {
                m_hwnd.store(hwnd);
            }
            if (hwnd) {
                if (m_shuttingDown.load(std::memory_order_acquire)) {
                    DestroyWindow(hwnd);
                } else {
                    EnsureAttachedAndZOrder(ctx, hwnd, false, true);
                    ctx.startTickMs = GetTickCount64();

                    bool want = false;
                    {
                        std::lock_guard<std::mutex> lk(m_mtx);
                        want = m_wantActive;
                    }
                    if (want) {
                        PostMessageW(hwnd, kMsgStartOrUpdate, 1, 0);
                    }

                    MSG msg{};
                    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                        TranslateMessage(&msg);
                        DispatchMessage(&msg);
                    }
                }
            }
            ReleaseRenderResources(ctx);
            ctx.wic = nullptr;
            ctx.d2dFactory = nullptr;
        }
        m_workerTid.store(0);
        if (m_generation.load() == gen) {
            m_hwnd.store(nullptr);
            m_started.store(false);
        }
        if (SUCCEEDED(hrCo)) CoUninitialize();
    }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        ThreadRenderContext* ctx = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            ctx = static_cast<ThreadRenderContext*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(ctx));
        } else {
            ctx = reinterpret_cast<ThreadRenderContext*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        return (ctx && ctx->engine) ? ctx->engine->HandleWndMsg(*ctx, hwnd, msg, wParam, lParam)
                                    : DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    void EnsureCachedBrushes(ThreadRenderContext& ctx) {
        if (!ctx.d2dCtx) return;
        if (!ctx.sparkBrush) {
            ctx.d2dCtx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.35f), ctx.sparkBrush.put());
        }
        std::wstring entryId;
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            if (!m_brushesDirty && ctx.orbBrushes[0] && ctx.orbBrushes[1] && ctx.orbBrushes[2]) return;
            entryId = m_entryId;
            m_brushesDirty = false;
        }
        D2D1_COLOR_F orbCols[3] = {
            D2D1::ColorF(0.16f, 0.88f, 0.72f, 0.24f),
            D2D1::ColorF(0.36f, 0.54f, 1.00f, 0.21f),
            D2D1::ColorF(0.84f, 0.32f, 0.98f, 0.19f),
        };
        if (entryId.find(L"solar") != std::wstring::npos) {
            orbCols[0] = D2D1::ColorF(1.00f, 0.62f, 0.18f, 0.26f);
            orbCols[1] = D2D1::ColorF(1.00f, 0.38f, 0.44f, 0.20f);
            orbCols[2] = D2D1::ColorF(0.32f, 0.68f, 1.00f, 0.18f);
        } else if (entryId.find(L"tide") != std::wstring::npos) {
            orbCols[0] = D2D1::ColorF(0.10f, 0.82f, 0.96f, 0.24f);
            orbCols[1] = D2D1::ColorF(0.22f, 0.52f, 1.00f, 0.21f);
            orbCols[2] = D2D1::ColorF(0.45f, 0.95f, 0.82f, 0.18f);
        } else if (entryId.find(L"prism") != std::wstring::npos) {
            orbCols[0] = D2D1::ColorF(0.28f, 0.76f, 1.00f, 0.24f);
            orbCols[1] = D2D1::ColorF(0.96f, 0.42f, 0.82f, 0.20f);
            orbCols[2] = D2D1::ColorF(0.46f, 0.92f, 0.78f, 0.19f);
        }

        for (int i = 0; i < 3; ++i) {
            ctx.orbBrushes[i] = nullptr;
            D2D1_GRADIENT_STOP stops[2] = {
                {0.0f, orbCols[i]},
                {1.0f, D2D1::ColorF(orbCols[i].r, orbCols[i].g, orbCols[i].b, 0.0f)},
            };
            winrt::com_ptr<ID2D1GradientStopCollection> gsc;
            if (SUCCEEDED(ctx.d2dCtx->CreateGradientStopCollection(stops, 2, gsc.put()))) {
                ctx.d2dCtx->CreateRadialGradientBrush(
                    D2D1::RadialGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, 0), 100.0f, 100.0f),
                    gsc.get(), ctx.orbBrushes[i].put());
            }
        }
    }

    void ReloadBaseBitmapIfNeeded(ThreadRenderContext& ctx) {
        std::wstring path;
        bool needLoad = false;
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            if (m_imageDirty || (!ctx.baseBmp && !m_imagePath.empty())) {
                path = m_imagePath;
                m_imageDirty = false;
                needLoad = true;
            }
        }
        if (!needLoad || path.empty() || !ctx.d2dCtx || !ctx.wic) return;

        winrt::com_ptr<IWICBitmapDecoder> dec;
        winrt::com_ptr<IWICBitmapFrameDecode> frame;
        if (FAILED(ctx.wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                      WICDecodeMetadataCacheOnDemand, dec.put())) ||
            !dec || FAILED(dec->GetFrame(0, frame.put())) || !frame) {
            std::lock_guard<std::mutex> lk(m_mtx);
            m_imageDirty = true;
            return;
        }
        UINT frameCount = 1;
        dec->GetFrameCount(&frameCount);
        UINT w = 0, h = 0;
        frame->GetSize(&w, &h);
        if (w == 0 || h == 0) return;

        const double scale = std::min(1.0, std::min(2560.0 / static_cast<double>(w), 1440.0 / static_cast<double>(h)));
        const UINT dstW = std::max<UINT>(320, static_cast<UINT>(std::lround(w * scale)));
        const UINT dstH = std::max<UINT>(180, static_cast<UINT>(std::lround(h * scale)));

        auto decodeScaled = [&](IWICBitmapSource* src, winrt::com_ptr<ID2D1Bitmap>& dst) -> bool {
            winrt::com_ptr<IWICBitmapScaler> scaler;
            winrt::com_ptr<IWICFormatConverter> conv;
            if (FAILED(ctx.wic->CreateBitmapScaler(scaler.put())) ||
                FAILED(scaler->Initialize(src, dstW, dstH, WICBitmapInterpolationModeFant)) ||
                FAILED(ctx.wic->CreateFormatConverter(conv.put())) ||
                FAILED(conv->Initialize(scaler.get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                        nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
                return false;
            }
            dst = nullptr;
            return SUCCEEDED(ctx.d2dCtx->CreateBitmapFromWicBitmap(conv.get(), nullptr, dst.put())) && dst;
        };

        ctx.baseBmp = nullptr;
        ctx.solarFrames.clear();
        ctx.solarKeyCount = 0;
        ctx.solarComputedMs = 0;
        if (decodeScaled(frame.get(), ctx.baseBmp)) {
            ctx.bmpAspect = static_cast<float>(dstW) / static_cast<float>(std::max<UINT>(1, dstH));
            ctx.forceFirstFrame = true;
        }

        // .heic 多帧即苹果太阳壁纸。WIC 按帧序解码，时间表取自文件内的 apple_desktop:solar。
        // 解不出来时间表时退回单帧，不影响普通图片。
        if (frameCount > 1 && ctx.baseBmp) {
            const solar_wallpaper::Keyframe* sched = nullptr;
            size_t schedCount = 0;
            if (SolarScheduleForPath(path, sched, schedCount) && schedCount > 0 &&
                schedCount <= frameCount) {
                ctx.solarFrames.reserve(schedCount);
                bool allDecoded = true;
                for (size_t fi = 0; fi < schedCount; ++fi) {
                    winrt::com_ptr<IWICBitmapFrameDecode> fr;
                    winrt::com_ptr<ID2D1Bitmap> bmp;
                    if (FAILED(dec->GetFrame(static_cast<UINT>(fi), fr.put())) || !fr ||
                        !decodeScaled(fr.get(), bmp)) {
                        allDecoded = false;
                        break;
                    }
                    ctx.solarFrames.push_back(std::move(bmp));
                }
                if (allDecoded && ctx.solarFrames.size() == schedCount) {
                    ctx.solarKeyCount = schedCount;
                    for (size_t fi = 0; fi < schedCount; ++fi) ctx.solarKeys[fi] = sched[fi];
                } else {
                    ctx.solarFrames.clear();
                }
            }
        }
    }

    // 按文件名匹配已内置时间表的苹果太阳壁纸。未识别的多帧文件返回 false，调用方退回单帧。
    static bool SolarScheduleForPath(const std::wstring& path, const solar_wallpaper::Keyframe*& outSched,
                                     size_t& outCount) {
        std::wstring stem = std::filesystem::path(path).stem().wstring();
        if (!stem.empty()) CharLowerBuffW(stem.data(), static_cast<DWORD>(stem.size()));
        // Catalina.heic：从文件内 apple_desktop:solar 解出，方位角区分上午与下午。
        static const solar_wallpaper::Keyframe kCatalina[] = {
            {-25.0, 70.0, 0}, {-9.0, 80.0, 1}, {0.0, 90.0, 2},   {10.0, 100.0, 3},
            {25.0, 110.0, 4}, {25.0, 250.0, 5}, {10.0, 260.0, 6}, {0.0, 280.0, 7},
        };
        if (stem == L"catalina") {
            outSched = kCatalina;
            outCount = 8;
            return true;
        }
        outSched = nullptr;
        outCount = 0;
        return false;
    }

    void UpdateSolarBlend(ThreadRenderContext& ctx) {
        if (ctx.solarKeyCount == 0) return;
        const uint64_t nowMs = GetTickCount64();
        if (ctx.solarComputedMs != 0 && nowMs - ctx.solarComputedMs < 60000ULL) return;
        ctx.solarComputedMs = nowMs;

        FILETIME ft{};
        GetSystemTimeAsFileTime(&ft);
        const uint64_t ticks = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
        const double unixSec = static_cast<double>(ticks) / 10000000.0 - 11644473600.0;
        const solar_wallpaper::SunPosition sun = solar_wallpaper::SunPositionAt(
            unixSec, solar_wallpaper::kTaiyuanLatDeg, solar_wallpaper::kTaiyuanLonDeg);
        const solar_wallpaper::FrameBlend blend =
            solar_wallpaper::BlendForSun(sun, ctx.solarKeys, ctx.solarKeyCount);
        if (!blend.valid) return;
        ctx.solarFrameA = std::clamp(blend.frameA, 0, static_cast<int>(ctx.solarFrames.size()) - 1);
        ctx.solarFrameB = std::clamp(blend.frameB, 0, static_cast<int>(ctx.solarFrames.size()) - 1);
        ctx.solarBlend = blend.blend;
    }

    void RenderDynamicFrame(ThreadRenderContext& ctx, HWND hwnd) {
        if (!ctx.d2dFactory || !IsWindow(hwnd)) return;

        // 每 120 帧（约 4 秒）轻量校验一次桌面父级与 Z-order（绝不重发 0x052C！），防止 Explorer 刷新压层
        if (++ctx.frameCounter % 120 == 0 || !IsWindowVisible(hwnd)) {
            HWND siblingDefView = nullptr;
            bool raisedDesktop = false;
            HWND expectedHost = FindDesktopWallpaperHost(siblingDefView, raisedDesktop, false);
            const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
            const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
            const int vw = std::max(640, GetSystemMetrics(SM_CXVIRTUALSCREEN));
            const int vh = std::max(480, GetSystemMetrics(SM_CYVIRTUALSCREEN));
            RECT curCli{};
            GetClientRect(hwnd, &curCli);
            const bool sizeChanged = ((curCli.right - curCli.left) != vw || (curCli.bottom - curCli.top) != vh ||
                                      vx != ctx.vOriginX || vy != ctx.vOriginY);
            const bool zOrderLost =
                (expectedHost && GetParent(hwnd) != expectedHost) ||
                (siblingDefView && GetWindow(siblingDefView, GW_HWNDNEXT) != hwnd);
            if (sizeChanged || zOrderLost || !IsWindowVisible(hwnd)) {
                EnsureAttachedAndZOrder(ctx, hwnd, true, expectedHost == nullptr);
            }
        }

        // 每 600ms 缓存一次屏幕遮挡枚举，严禁 30fps 每帧全量 EnumWindows 造成掉帧！
        const uint64_t nowMs = GetTickCount64();
        if (ctx.cachedMons.empty() || ctx.forceFirstFrame || (nowMs - ctx.lastOcclusionCheckMs >= 600ULL)) {
            ctx.cachedMons = QueryMonitorsAndOcclusion();
            ctx.lastOcclusionCheckMs = nowMs;
        }
        const auto& mons = ctx.cachedMons;
        bool anyVisibleMon = false;
        for (const auto& m : mons) {
            if (!m.occluded) {
                anyVisibleMon = true;
                break;
            }
        }
        if (!anyVisibleMon && !ctx.forceFirstFrame) return;

        RECT rc{};
        GetClientRect(hwnd, &rc);
        const UINT w = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
        const UINT h = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));

        if (!EnsureGraphicsPipeline(ctx, hwnd, w, h)) return;

        ReloadBaseBitmapIfNeeded(ctx);
        if (!ctx.baseBmp) return;
        UpdateSolarBlend(ctx);
        EnsureCachedBrushes(ctx);

        const double tSec = static_cast<double>(GetTickCount64() - ctx.startTickMs) * 0.001;
        const float t = static_cast<float>(tSec);

        ctx.d2dCtx->BeginDraw();
        ctx.d2dCtx->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f));

        for (const auto& m : mons) {
            if (m.occluded && !ctx.forceFirstFrame) continue;
            const float mx = static_cast<float>(m.rcMon.left - ctx.vOriginX);
            const float my = static_cast<float>(m.rcMon.top - ctx.vOriginY);
            const float mw = static_cast<float>(std::max<LONG>(1, m.rcMon.right - m.rcMon.left));
            const float mh = static_cast<float>(std::max<LONG>(1, m.rcMon.bottom - m.rcMon.top));
            const D2D1_RECT_F monClip = D2D1::RectF(mx, my, mx + mw, my + mh);

            ctx.d2dCtx->PushAxisAlignedClip(monClip, D2D1_ANTIALIAS_MODE_ALIASED);

            // 1. 电影级呼吸推拉运镜 (Ken-Burns Pan & Zoom) + Cover 等比裁切（多屏绝不拉伸变形）
            const float zoom = 1.075f + 0.042f * std::sin(t * 0.46f);
            const float monAspect = mw / mh;
            float baseW = mw;
            float baseH = mh;
            if (monAspect > ctx.bmpAspect) {
                baseW = mw;
                baseH = mw / std::max(0.25f, ctx.bmpAspect);
            } else {
                baseH = mh;
                baseW = mh * std::max(0.25f, ctx.bmpAspect);
            }
            const float drawW = baseW * zoom;
            const float drawH = baseH * zoom;
            const float panX = std::cos(t * 0.34f) * (mw * 0.025f);
            const float panY = std::sin(t * 0.27f) * (mh * 0.021f);
            const D2D1_RECT_F dstRc{
                mx + (mw - drawW) * 0.5f + panX,
                my + (mh - drawH) * 0.5f + panY,
                mx + (mw + drawW) * 0.5f + panX,
                my + (mh + drawH) * 0.5f + panY,
            };
            if (!ctx.solarFrames.empty() && ctx.solarKeyCount > 0) {
                // 苹果太阳壁纸：按当前太阳高度角在相邻两帧间混合，几分钟才重算一次权重。
                const int idxA = std::clamp(ctx.solarFrameA, 0, static_cast<int>(ctx.solarFrames.size()) - 1);
                const int idxB = std::clamp(ctx.solarFrameB, 0, static_cast<int>(ctx.solarFrames.size()) - 1);
                ctx.d2dCtx->DrawBitmap(ctx.solarFrames[idxA].get(), dstRc, 1.0f,
                                       D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                if (idxB != idxA && ctx.solarBlend > 0.001f) {
                    ctx.d2dCtx->DrawBitmap(ctx.solarFrames[idxB].get(), dstRc, ctx.solarBlend,
                                           D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                }
            } else {
                ctx.d2dCtx->DrawBitmap(ctx.baseBmp.get(), dstRc, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }

            // 太阳壁纸自身已含昼夜光影，不再叠加极光与光尘，避免盖住原图。
            if (!ctx.solarFrames.empty()) {
                ctx.d2dCtx->PopAxisAlignedClip();
                continue;
            }

            // 2. 多重流光极光波带（复用缓存 RadialGradientBrush，零每帧 COM 分配）
            for (int i = 0; i < 3; ++i) {
                if (!ctx.orbBrushes[i]) continue;
                const float phase = t * (0.44f + i * 0.14f) + i * 2.09f;
                const float cx = mx + mw * (0.5f + 0.34f * std::cos(phase));
                const float cy = my + mh * (0.44f + 0.26f * std::sin(phase * 0.82f));
                const float rx = mw * (0.36f + 0.05f * std::sin(t * 0.7f + i));
                const float ry = mh * (0.32f + 0.05f * std::cos(t * 0.6f + i));
                ctx.orbBrushes[i]->SetCenter(D2D1::Point2F(cx, cy));
                ctx.orbBrushes[i]->SetRadiusX(rx);
                ctx.orbBrushes[i]->SetRadiusY(ry);
                ctx.d2dCtx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rx, ry), ctx.orbBrushes[i].get());
            }

            // 3. 24 颗悬浮呼吸光尘微粒缓慢上浮飘移
            if (ctx.sparkBrush) {
                for (int p = 0; p < 24; ++p) {
                    const float seed = static_cast<float>(p) * 17.371f;
                    const float rx = std::fmod(seed * 97.0f + t * (14.0f + (p % 5) * 4.5f) +
                                                   std::sin(t * 0.8f + seed) * 28.0f,
                                               mw);
                    float ry = mh - std::fmod(seed * 61.0f + t * (18.0f + (p % 4) * 5.0f), mh);
                    if (ry < 0.0f) ry += mh;
                    const float px = mx + (rx < 0.0f ? rx + mw : rx);
                    const float py = my + ry;
                    const float alpha = 0.16f + 0.30f * (0.5f + 0.5f * std::sin(t * 1.9f + seed));
                    const float rad = 1.6f + (p % 3) * 1.15f;
                    ctx.sparkBrush->SetOpacity(alpha);
                    ctx.d2dCtx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(px, py), rad, rad), ctx.sparkBrush.get());
                }
            }

            ctx.d2dCtx->PopAxisAlignedClip();
        }

        const HRESULT endHr = ctx.d2dCtx->EndDraw();
        if (FAILED(endHr)) {
            LOG(L"LiveDynamicWallpaperEngine: EndDraw failed hr=0x%08X, rebuilding D3D11/DComp pipeline",
                static_cast<unsigned>(endHr));
            ReleaseRenderResources(ctx);
            return;
        }
        const HRESULT presHr = ctx.swapChain->Present(0, 0);
        if (FAILED(presHr)) {
            LOG(L"LiveDynamicWallpaperEngine: Present failed hr=0x%08X, rebuilding D3D11/DComp pipeline",
                static_cast<unsigned>(presHr));
            ReleaseRenderResources(ctx);
            return;
        }
        ctx.forceFirstFrame = false;
    }

    LRESULT HandleWndMsg(ThreadRenderContext& ctx, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (ctx.msgTaskbarCreated != 0 && msg == ctx.msgTaskbarCreated) {
            bool want = false;
            {
                std::lock_guard<std::mutex> lk(m_mtx);
                want = m_wantActive;
            }
            if (want) {
                EnsureAttachedAndZOrder(ctx, hwnd, true, true);
                ReleaseRenderResources(ctx);
                ctx.forceFirstFrame = true;
                RenderDynamicFrame(ctx, hwnd);
            }
            return 0;
        }
        switch (msg) {
            case WM_NCHITTEST:
                return HTTRANSPARENT;
            case WM_ERASEBKGND:
                return 1;
            case WM_CLOSE:
                DestroyWindow(hwnd);
                return 0;
            case WM_DESTROY:
                KillTimer(hwnd, 1);
                ReleaseRenderResources(ctx);
                PostQuitMessage(0);
                return 0;
            case WM_DISPLAYCHANGE:
            case WM_DPICHANGED: {
                bool want = false;
                {
                    std::lock_guard<std::mutex> lk(m_mtx);
                    want = m_wantActive;
                }
                if (want) {
                    EnsureAttachedAndZOrder(ctx, hwnd, true, false);
                    ReleaseRenderResources(ctx);
                    ctx.forceFirstFrame = true;
                    RenderDynamicFrame(ctx, hwnd);
                }
                return 0;
            }
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                BeginPaint(hwnd, &ps);
                EndPaint(hwnd, &ps);
                bool want = false;
                {
                    std::lock_guard<std::mutex> lk(m_mtx);
                    want = m_wantActive;
                }
                if (want) RenderDynamicFrame(ctx, hwnd);
                return 0;
            }
            case kMsgStartOrUpdate: {
                bool want = false;
                {
                    std::lock_guard<std::mutex> lk(m_mtx);
                    want = m_wantActive;
                }
                if (want) {
                    if (wParam != 0) ReleaseRenderResources(ctx);
                    EnsureAttachedAndZOrder(ctx, hwnd, true, true);
                    ctx.forceFirstFrame = true;
                    SetTimer(hwnd, 1, 33, nullptr);  // 30 FPS 丝滑 D3D11 + DirectComposition 硬件渲染
                    RenderDynamicFrame(ctx, hwnd);
                }
                return 0;
            }
            case kMsgStop:
                KillTimer(hwnd, 1);
                ShowWindow(hwnd, SW_HIDE);
                return 0;
            case kMsgReattach: {
                bool want = false;
                {
                    std::lock_guard<std::mutex> lk(m_mtx);
                    want = m_wantActive;
                }
                if (want) {
                    EnsureAttachedAndZOrder(ctx, hwnd, true, false);
                    ctx.forceFirstFrame = true;
                    RenderDynamicFrame(ctx, hwnd);
                }
                return 0;
            }
            case kMsgResetDevice: {
                bool want = false;
                {
                    std::lock_guard<std::mutex> lk(m_mtx);
                    want = m_wantActive;
                }
                ReleaseRenderResources(ctx);
                if (want) {
                    EnsureAttachedAndZOrder(ctx, hwnd, true, true);
                    ctx.forceFirstFrame = true;
                    SetTimer(hwnd, 1, 33, nullptr);
                    RenderDynamicFrame(ctx, hwnd);
                }
                return 0;
            }
            case WM_TIMER:
                if (wParam == 1) {
                    bool want = false;
                    {
                        std::lock_guard<std::mutex> lk(m_mtx);
                        want = m_wantActive;
                    }
                    if (!want) {
                        KillTimer(hwnd, 1);
                        ShowWindow(hwnd, SW_HIDE);
                        return 0;
                    }
                    RenderDynamicFrame(ctx, hwnd);
                }
                return 0;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    std::mutex m_mtx;
    std::mutex m_threadMtx;
    std::thread m_workerThread;
    std::atomic<bool> m_started{false};
    std::atomic<bool> m_shuttingDown{false};
    std::atomic<uint64_t> m_generation{0};
    std::atomic<HWND> m_hwnd{nullptr};
    std::atomic<DWORD> m_workerTid{0};
    bool m_wantActive = false;
    bool m_imageDirty = false;
    bool m_brushesDirty = true;
    uint64_t m_fileWriteTime = 0;
    uint64_t m_fileSize = 0;
    std::wstring m_imagePath;
    std::wstring m_entryId;
};

std::atomic<uint64_t> g_applyWallpaperSeq{0};

std::filesystem::path MakeUniqueDestPath(const std::filesystem::path& dstDir,
                                         const std::filesystem::path& filename) {
    std::error_code ec;
    std::filesystem::path cand = dstDir / filename;
    if (!std::filesystem::exists(cand, ec)) return cand;
    const std::wstring stem = filename.stem().wstring();
    const std::wstring ext = filename.extension().wstring();
    for (int seq = 1; seq < 10000; ++seq) {
        cand = dstDir / (stem + L"_" + std::to_wstring(seq) + ext);
        if (!std::filesystem::exists(cand, ec)) return cand;
    }
    return dstDir / (stem + L"_" + std::to_wstring(GetTickCount64()) + ext);
}

bool IsSupportedImageExt(const std::filesystem::path& p) {
    std::wstring ext = p.extension().wstring();
    if (!ext.empty()) CharLowerBuffW(ext.data(), static_cast<DWORD>(ext.size()));
    return ext == L".jpg" || ext == L".jpeg" || ext == L".png" || ext == L".bmp" || ext == L".webp" ||
           ext == L".heic";
}

bool VerifyWicImageMinDimensions(const std::wstring& path, UINT minW, UINT minH) {
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool valid = false;
    {
        winrt::com_ptr<IWICImagingFactory> wic;
        winrt::com_ptr<IWICBitmapDecoder> dec;
        winrt::com_ptr<IWICBitmapFrameDecode> frame;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(wic.put()))) &&
            wic &&
            SUCCEEDED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                     WICDecodeMetadataCacheOnDemand, dec.put())) &&
            dec && SUCCEEDED(dec->GetFrame(0, frame.put())) && frame) {
            UINT w = 0, h = 0;
            if (SUCCEEDED(frame->GetSize(&w, &h)) && w >= minW && h >= minH) {
                valid = true;
            }
        }
    }
    if (SUCCEEDED(coHr)) CoUninitialize();
    return valid;
}

}  // namespace

void WallpaperManager::SharedState::NotifyUiChanged() const {
    HWND hwnd = nullptr;
    UINT msg = 0;
    {
        std::lock_guard<std::mutex> lk(mutex);
        hwnd = notifyHwnd;
        msg = notifyMsg;
    }
    if (hwnd && msg != 0 && IsWindow(hwnd)) {
        PostMessageW(hwnd, msg, 0, 0);
    }
}

WallpaperManager::WallpaperManager() {
    m_state->lastRotateTickMs = GetTickCount64();
}

WallpaperManager::~WallpaperManager() {
    if (m_state) m_state->alive.store(false);
    LiveDynamicWallpaperEngine::Instance().Shutdown();
}

void WallpaperManager::SetNotifyTarget(HWND notifyHwnd, UINT notifyMsg) {
    std::lock_guard<std::mutex> lk(m_state->mutex);
    m_state->notifyHwnd = notifyHwnd;
    m_state->notifyMsg = notifyMsg;
}

void WallpaperManager::NotifyUiChanged() const {
    if (m_state) m_state->NotifyUiChanged();
}

std::wstring WallpaperManager::StatusText() const {
    std::lock_guard<std::mutex> lk(m_state->mutex);
    return m_state->statusText;
}

std::wstring WallpaperManager::CurrentWallpaperPath() const {
    std::lock_guard<std::mutex> lk(m_state->mutex);
    if (m_state->entries.empty()) return m_state->lastAppliedPath;
    const int idx = std::clamp(m_state->currentIndex, 0, static_cast<int>(m_state->entries.size()) - 1);
    return m_state->entries[idx].path;
}

std::wstring WallpaperManager::UserWallpaperDir() {
    const std::wstring dir = Str::RoamingDataDir() + L"\\wallpapers";
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return dir;
}

std::wstring WallpaperManager::CloudCacheDir() {
    const std::wstring dir = Str::LocalDataDir() + L"\\wallpapers_4k";
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return dir;
}

std::wstring WallpaperManager::BuiltInThumbsDir() {
    if (const std::wstring found = Str::ResolveBundledPath(L"wallpapers\\thumbs"); !found.empty()) {
        return found;
    }
    wchar_t exeBuf[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, exeBuf, ARRAYSIZE(exeBuf));
    return (std::filesystem::path(exeBuf).parent_path() / L"wallpapers" / L"thumbs").wstring();
}

std::wstring WallpaperManager::BuiltInWallpaperDir() {
    if (const std::wstring found = Str::ResolveBundledPath(L"wallpapers"); !found.empty()) {
        return found;
    }
    wchar_t exeBuf[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, exeBuf, ARRAYSIZE(exeBuf));
    return (std::filesystem::path(exeBuf).parent_path() / L"wallpapers").wstring();
}

bool WallpaperManager::IsValidImageFile(const std::wstring& filePath, uint64_t minBytes) {
    if (filePath.empty()) return false;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(filePath.c_str(), GetFileExInfoStandard, &fad)) return false;
    if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return false;
    const uint64_t sz = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
    if (sz < minBytes) return false;

    // 校验真实图片文件魔数（JPEG / PNG / BMP / WebP / HEIC），杜绝把 HTTP 报错 HTML 或损坏半截文件误判为缓存
    std::ifstream ifs(std::filesystem::path(filePath), std::ios::binary);
    if (!ifs.is_open()) return false;
    unsigned char hdr[12]{};
    ifs.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
    const std::streamsize got = ifs.gcount();
    if (got < 4) return false;

    const bool isJpg = (hdr[0] == 0xFF && hdr[1] == 0xD8 && hdr[2] == 0xFF);
    const bool isPng = (hdr[0] == 0x89 && hdr[1] == 0x50 && hdr[2] == 0x4E && hdr[3] == 0x47);
    const bool isBmp = (hdr[0] == 0x42 && hdr[1] == 0x4D);
    const bool isWebp = (got >= 12 && hdr[0] == 'R' && hdr[1] == 'I' && hdr[2] == 'F' && hdr[3] == 'F' &&
                         hdr[8] == 'W' && hdr[9] == 'E' && hdr[10] == 'B' && hdr[11] == 'P');
    // ISO-BMFF（HEIC/HEIF）：偏移 4 起为 "ftyp"，随后是品牌标记。
    const bool isHeif = (got >= 12 && hdr[4] == 'f' && hdr[5] == 't' && hdr[6] == 'y' && hdr[7] == 'p');
    return isJpg || isPng || isBmp || isWebp || isHeif;
}

bool WallpaperManager::IsValidCached4KFile(const std::wstring& filePath) {
    return IsValidImageFile(filePath, 250ull * 1024ull);
}

bool WallpaperManager::EnsureDefaultWallpaper(const std::wstring& fixedPath) {
    if (fixedPath.empty() || IsValidImageFile(fixedPath, 256)) return false;
    const std::wstring fileName = std::filesystem::path(fixedPath).filename().wstring();
    if (fileName.empty()) return false;
    const std::wstring bundled = BuiltInWallpaperDir() + L"\\" + fileName;
    if (!IsValidImageFile(bundled, 256)) return false;
    SHCreateDirectoryExW(nullptr, Str::ParentDirectory(fixedPath).c_str(), nullptr);
    if (CopyFileW(bundled.c_str(), fixedPath.c_str(), FALSE)) {
        LOG(L"WallpaperManager: provisioned default wallpaper %s -> %s", bundled.c_str(), fixedPath.c_str());
        return true;
    }
    LOG(L"WallpaperManager: provision default wallpaper failed (err=%lu)", GetLastError());
    return false;
}

bool WallpaperManager::IsDynamicWallpaperPath(const std::filesystem::path& p) {
    std::wstring lower = p.stem().wstring();
    if (!lower.empty()) CharLowerBuffW(lower.data(), static_cast<DWORD>(lower.size()));
    if (lower.find(L"dyn_") != std::wstring::npos || lower.find(L"dynamic") != std::wstring::npos) return true;
    // 苹果太阳壁纸是多帧 .heic，按太阳高度角切换，归入动态壁纸走实时渲染层。
    std::wstring ext = p.extension().wstring();
    if (!ext.empty()) CharLowerBuffW(ext.data(), static_cast<DWORD>(ext.size()));
    return ext == L".heic";
}

std::wstring WallpaperManager::FriendlyWallpaperTitle(const std::filesystem::path& p, bool builtIn) {
    std::wstring stem = p.stem().wstring();
    std::wstring lower = stem;
    if (!lower.empty()) CharLowerBuffW(lower.data(), static_cast<DWORD>(lower.size()));

    if (builtIn) {
        for (const auto& def : kOfficialCloudCatalog) {
            if (lower == def.id) return def.title;
        }
    }
    if (IsDynamicWallpaperPath(p)) {
        return L"✦ 动态 · " + (stem.size() > 14 ? stem.substr(0, 13) + L"…" : stem);
    }
    if (stem.size() > 18) stem = stem.substr(0, 17) + L"…";
    return stem;
}

void WallpaperManager::RefreshCatalog(const std::wstring& customDir) {
    std::vector<WallpaperEntry> discovered;
    std::unordered_set<std::wstring> seenLower;
    std::unordered_set<std::wstring> seenIdsLower;

    const std::wstring cacheDir = CloudCacheDir();
    const std::wstring cacheThumbsDir = cacheDir + L"\\thumbs";
    SHCreateDirectoryExW(nullptr, cacheThumbsDir.c_str(), nullptr);
    const std::wstring bundledThumbsDir = BuiltInThumbsDir();

    // 1. 32 款官方云端真 4K 壁纸（含 5 款实时 GPU 动态壁纸，4K JPG 作为高清基础纹理缓存，零安装包膨胀）
    for (const auto& def : kOfficialCloudCatalog) {
        WallpaperEntry we;
        we.id = def.id;
        we.displayName = def.title;
        we.builtIn = true;
        we.isCloud = true;
        we.isDynamic = def.isDynamic;
        we.path = cacheDir + L"\\" + def.id + L".jpg";
        we.cloudUrl = std::wstring(kCloudBaseUrl) + def.id + L".jpg";
        we.thumbUrl = std::wstring(kCloudBaseUrl) + L"thumbs/" + def.id + L".jpg";
        const std::wstring bundledThumb = bundledThumbsDir + L"\\" + def.id + L".jpg";
        const std::wstring cachedThumb = cacheThumbsDir + L"\\" + def.id + L".jpg";
        if (IsValidImageFile(bundledThumb, 512)) {
            we.thumbPath = bundledThumb;
        } else {
            we.thumbPath = cachedThumb;
        }
        if (!IsValidCached4KFile(we.path)) {
            const std::wstring localBuiltIn4k = BuiltInWallpaperDir() + L"\\" + def.id + L".jpg";
            const std::wstring localRepo4k = Str::ResolveBundledPath(std::wstring(L"website\\wallpapers\\") + def.id + L".jpg");
            if (IsValidCached4KFile(localBuiltIn4k)) {
                CopyFileW(localBuiltIn4k.c_str(), we.path.c_str(), FALSE);
            } else if (!localRepo4k.empty() && IsValidCached4KFile(localRepo4k)) {
                CopyFileW(localRepo4k.c_str(), we.path.c_str(), FALSE);
            }
        }
        we.isDownloaded = IsValidCached4KFile(we.path);

        std::wstring key = we.path;
        CharLowerBuffW(key.data(), static_cast<DWORD>(key.size()));
        seenLower.insert(key);
        std::wstring idLow = we.id;
        CharLowerBuffW(idLow.data(), static_cast<DWORD>(idLow.size()));
        seenIdsLower.insert(idLow);
        discovered.push_back(std::move(we));
    }

    // 2. 用户导入的本地自定义壁纸（%APPDATA%\MacDock\wallpapers 与自定义目录）
    auto scanUserFolder = [&](const std::wstring& dir) {
        if (dir.empty()) return;
        std::error_code ec;
        if (!std::filesystem::exists(dir, ec)) return;

        std::vector<std::filesystem::path> files;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (entry.is_regular_file(ec) && IsSupportedImageExt(entry.path())) {
                files.push_back(entry.path());
            }
        }
        std::sort(files.begin(), files.end());
        int dupSeq = 1;
        for (const auto& f : files) {
            std::wstring full = f.wstring();
            std::wstring key = full;
            CharLowerBuffW(key.data(), static_cast<DWORD>(key.size()));
            if (seenLower.insert(key).second) {
                WallpaperEntry we;
                std::wstring candId = f.stem().wstring();
                std::wstring candLow = candId;
                if (!candLow.empty()) CharLowerBuffW(candLow.data(), static_cast<DWORD>(candLow.size()));
                if (candId.empty() || seenIdsLower.count(candLow) > 0) {
                    candId = L"local_" + candId + L"_" + std::to_wstring(++dupSeq);
                    candLow = candId;
                    CharLowerBuffW(candLow.data(), static_cast<DWORD>(candLow.size()));
                }
                seenIdsLower.insert(candLow);
                we.id = std::move(candId);
                we.path = full;
                we.thumbPath = full;
                we.displayName = FriendlyWallpaperTitle(f, false);
                we.builtIn = false;
                we.isCloud = false;
                we.isDynamic = IsDynamicWallpaperPath(f);
                we.isDownloaded = IsValidImageFile(full, 256);
                discovered.push_back(std::move(we));
            }
        }
    };

    scanUserFolder(UserWallpaperDir());
    if (!customDir.empty()) {
        scanUserFolder(Str::ExpandEnv(customDir));
    }

    std::lock_guard<std::mutex> lk(m_state->mutex);
    for (auto& nw : discovered) {
        for (auto& old : m_state->entries) {
            const bool sameItem = (!nw.id.empty() && nw.id == old.id && nw.isCloud == old.isCloud) ||
                                  (_wcsicmp(nw.path.c_str(), old.path.c_str()) == 0);
            if (sameItem) {
                if (!old.thumb.Empty()) nw.thumb = std::move(old.thumb);
                nw.isDownloading = old.isDownloading;
                nw.downloadProgress = old.downloadProgress;
                break;
            }
        }
    }
    m_state->entries = std::move(discovered);
    m_state->customDir = customDir;
    if (!m_state->entries.empty()) {
        m_state->currentIndex = std::clamp(m_state->currentIndex, 0, static_cast<int>(m_state->entries.size()) - 1);
    } else {
        m_state->currentIndex = 0;
    }
}

std::vector<WallpaperEntry> WallpaperManager::Entries() {
    std::lock_guard<std::mutex> lk(m_state->mutex);
    for (auto& e : m_state->entries) {
        if (e.isCloud && !e.isDownloading) {
            // 双向实时同步缓存状态：用户手动删除本地缓存 .jpg 后立即反映为未缓存，点击即可重新拉取！
            e.isDownloaded = IsValidCached4KFile(e.path);
        } else if (!e.isCloud) {
            e.isDownloaded = IsValidImageFile(e.path, 256);
        }
    }
    return m_state->entries;
}

std::vector<WallpaperEntry> WallpaperManager::EntriesMeta() {
    std::lock_guard<std::mutex> lk(m_state->mutex);
    std::vector<WallpaperEntry> out;
    out.reserve(m_state->entries.size());
    for (const auto& e : m_state->entries) {
        WallpaperEntry meta = e;
        meta.thumb.bgra.clear();
        meta.thumb.width = 0;
        meta.thumb.height = 0;
        out.push_back(std::move(meta));
    }
    return out;
}

size_t WallpaperManager::Count() const {
    std::lock_guard<std::mutex> lk(m_state->mutex);
    return m_state->entries.size();
}

IconBitmap WallpaperManager::DecodeThumbWic(const std::wstring& imagePath, int dstW, int dstH) {
    IconBitmap out;
    if (imagePath.empty() || dstW <= 0 || dstH <= 0) return out;
    if (!IsValidImageFile(imagePath, 256)) return out;

    winrt::com_ptr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(wic.put()))) ||
        !wic) {
        return out;
    }
    winrt::com_ptr<IWICBitmapDecoder> dec;
    if (FAILED(wic->CreateDecoderFromFilename(imagePath.c_str(), nullptr, GENERIC_READ,
                                              WICDecodeMetadataCacheOnDemand, dec.put())) ||
        !dec) {
        return out;
    }
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    if (FAILED(dec->GetFrame(0, frame.put())) || !frame) return out;

    winrt::com_ptr<IWICBitmapScaler> scaler;
    if (FAILED(wic->CreateBitmapScaler(scaler.put())) || !scaler) return out;
    if (FAILED(scaler->Initialize(frame.get(), static_cast<UINT>(dstW), static_cast<UINT>(dstH),
                                  WICBitmapInterpolationModeHighQualityCubic))) {
        return out;
    }

    winrt::com_ptr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(conv.put())) || !conv) return out;
    if (FAILED(conv->Initialize(scaler.get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return out;
    }

    out.width = dstW;
    out.height = dstH;
    out.bgra.resize(static_cast<size_t>(dstW) * dstH * 4);
    if (FAILED(conv->CopyPixels(nullptr, static_cast<UINT>(dstW * 4),
                                static_cast<UINT>(out.bgra.size()), out.bgra.data()))) {
        return {};
    }
    return out;
}

IconBitmap WallpaperManager::DecodeWallpaperSample(const std::wstring& imagePath, int dstW, int dstH) {
    return DecodeThumbWic(imagePath, dstW, dstH);
}

void WallpaperManager::TrimDecodedThumbnails() {
    if (!m_state) return;
    std::lock_guard<std::mutex> lk(m_state->mutex);
    for (auto& e : m_state->entries) {
        e.thumb = {};
    }
}

IconBitmap WallpaperManager::GetThumbnail(size_t index) {
    std::wstring decodeSrc;
    std::wstring decodeEntryId;
    std::wstring decodeEntryPath;
    std::wstring entryId;
    std::wstring thumbUrl;
    std::wstring cacheThumbDst;
    const ULONGLONG nowMs = GetTickCount64();
    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        if (index >= m_state->entries.size()) return {};
        auto& e = m_state->entries[index];
        if (!e.thumb.Empty()) return e.thumb;

        if (!e.thumbPath.empty() && IsValidImageFile(e.thumbPath, 256)) {
            decodeSrc = e.thumbPath;
            decodeEntryId = e.id;
            decodeEntryPath = e.path;
        } else if (IsValidCached4KFile(e.path)) {
            decodeSrc = e.path;
            decodeEntryId = e.id;
            decodeEntryPath = e.path;
        } else if (e.isCloud && !e.thumbUrl.empty()) {
            auto itFail = m_state->thumbFailUntilMs.find(e.id);
            if (itFail == m_state->thumbFailUntilMs.end() || nowMs >= itFail->second) {
                entryId = e.id;
                thumbUrl = e.thumbUrl;
                cacheThumbDst = CloudCacheDir() + L"\\thumbs\\" + e.id + L".jpg";
            }
        }
    }

    if (!decodeSrc.empty()) {
        IconBitmap decoded = DecodeThumbWic(decodeSrc, 192, 108);
        if (!decoded.Empty()) {
            std::lock_guard<std::mutex> lk(m_state->mutex);
            for (auto& e : m_state->entries) {
                if ((!decodeEntryId.empty() && e.id == decodeEntryId) ||
                    (!decodeEntryPath.empty() && _wcsicmp(e.path.c_str(), decodeEntryPath.c_str()) == 0)) {
                    e.thumb = decoded;
                    break;
                }
            }
        }
        return decoded;
    }

    // 单文件裸运行未带 thumbs 目录时，异步从云端拉取 18KB 超轻预览图并自动刷新界面（失败退避 60s）
    if (!thumbUrl.empty() && !cacheThumbDst.empty() && m_state) {
        static std::mutex s_inflightMtx;
        static std::unordered_set<std::wstring> s_inflightThumbs;
        bool shouldStart = false;
        {
            std::lock_guard<std::mutex> lk(s_inflightMtx);
            shouldStart = s_inflightThumbs.insert(entryId).second;
        }
        if (shouldStart) {
            auto state = m_state;
            std::thread([state, entryId, thumbUrl, cacheThumbDst]() {
                const bool dlOk = DownloadUrlToFileWinHttp(thumbUrl, cacheThumbDst, 1024, nullptr) &&
                                  IsValidImageFile(cacheThumbDst, 1024);
                if (!dlOk) DeleteFileW(cacheThumbDst.c_str());
                if (state->alive.load()) {
                    bool notify = false;
                    {
                        std::lock_guard<std::mutex> lk(state->mutex);
                        if (state->alive.load()) {
                            if (dlOk) {
                                state->thumbFailUntilMs.erase(entryId);
                                for (auto& e : state->entries) {
                                    if (e.id == entryId) {
                                        e.thumbPath = cacheThumbDst;
                                        break;
                                    }
                                }
                                notify = true;
                            } else {
                                state->thumbFailUntilMs[entryId] = GetTickCount64() + 60000ULL;
                            }
                        }
                    }
                    if (notify) state->NotifyUiChanged();
                }
                std::lock_guard<std::mutex> lk(s_inflightMtx);
                s_inflightThumbs.erase(entryId);
            }).detach();
        }
    }
    return {};
}

bool WallpaperManager::DownloadUrlToFileWinHttp(const std::wstring& url, const std::wstring& dstPath,
                                                uint64_t minExpectedBytes,
                                                const std::function<void(int)>& onProgress) {
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[256]{};
    wchar_t pathBuf[1024]{};
    uc.lpszHostName = hostBuf;
    uc.dwHostNameLength = ARRAYSIZE(hostBuf);
    uc.lpszUrlPath = pathBuf;
    uc.dwUrlPathLength = ARRAYSIZE(pathBuf);
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) {
        return false;
    }

    // 注意：<shlobj.h> 会间接引入 <wininet.h>（INTERNET_SCHEME_HTTPS=4），而 WinHttpCrackUrl 返回 WinHTTP 协议值 2
    const bool isHttps = (static_cast<int>(uc.nScheme) == 2) ||
                         (uc.nPort == INTERNET_DEFAULT_HTTPS_PORT) ||
                         (_wcsnicmp(url.c_str(), L"https://", 8) == 0);
    const std::wstring partPath = dstPath + L".part";
    SHCreateDirectoryExW(nullptr, std::filesystem::path(dstPath).parent_path().wstring().c_str(), nullptr);

    auto tryDownload = [&](DWORD accessType, LPCWSTR proxyName, LPCWSTR proxyBypass, const wchar_t* tag) -> bool {
        HINTERNET hSession = WinHttpOpen(
            L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) MacDock/4.0.0 (+https://macdock-win.pages.dev)",
            accessType, proxyName, proxyBypass, 0);
        if (!hSession) return false;
        WinHttpSetTimeouts(hSession, 8000, 10000, 20000, 30000);
        DWORD proto = WINHTTP_PROTOCOL_FLAG_HTTP2;
        WinHttpSetOption(hSession, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &proto, sizeof(proto));

        bool ok = false;
        HINTERNET hConn = WinHttpConnect(hSession, hostBuf, uc.nPort, 0);
        if (hConn) {
            const DWORD flags = isHttps ? WINHTTP_FLAG_SECURE : 0;
            HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", pathBuf, nullptr, WINHTTP_NO_REFERER,
                                                WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
            if (hReq) {
                DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
                WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));
                const wchar_t* reqHdrs = L"Accept: image/jpeg,image/*,*/*;q=0.8\r\nAccept-Encoding: identity\r\n";
                if (WinHttpSendRequest(hReq, reqHdrs, static_cast<DWORD>(-1L),
                                       WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                    WinHttpReceiveResponse(hReq, nullptr)) {
                    DWORD statusCode = 0, scSz = sizeof(statusCode);
                    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &scSz,
                                        WINHTTP_NO_HEADER_INDEX);
                    if (statusCode == 200) {
                        constexpr uint64_t kMaxWallpaperDownloadBytes = 64ULL * 1024ULL * 1024ULL;
                        wchar_t lenBuf[64]{};
                        DWORD lenSz = sizeof(lenBuf);
                        uint64_t totalBytes = 0;
                        if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CONTENT_LENGTH,
                                                WINHTTP_HEADER_NAME_BY_INDEX, lenBuf, &lenSz,
                                                WINHTTP_NO_HEADER_INDEX)) {
                            totalBytes = _wcstoui64(lenBuf, nullptr, 10);
                        }

                        if (totalBytes > kMaxWallpaperDownloadBytes) {
                            LOG(L"WallpaperManager[%s]: Content-Length %llu exceeds 64MB limit for %s", tag,
                                static_cast<unsigned long long>(totalBytes), url.c_str());
                        } else {
                            std::ofstream ofs(std::filesystem::path(partPath),
                                              std::ios::binary | std::ios::trunc);
                            if (ofs.is_open()) {
                                uint64_t downloaded = 0;
                                int lastReportedPct = -1;
                                DWORD avail = 0;
                                std::vector<char> chunk(65536);
                                bool readErr = false;
                                for (;;) {
                                    avail = 0;
                                    if (!WinHttpQueryDataAvailable(hReq, &avail)) {
                                        readErr = true;
                                        break;
                                    }
                                    if (avail == 0) break;
                                    const DWORD toRead =
                                        std::min<DWORD>(avail, static_cast<DWORD>(chunk.size()));
                                    DWORD got = 0;
                                    if (!WinHttpReadData(hReq, chunk.data(), toRead, &got) || got == 0) {
                                        readErr = true;
                                        break;
                                    }
                                    if (got > kMaxWallpaperDownloadBytes - downloaded) {
                                        LOG(L"WallpaperManager[%s]: stream exceeded 64MB limit for %s", tag,
                                            url.c_str());
                                        readErr = true;
                                        break;
                                    }
                                    ofs.write(chunk.data(), got);
                                    if (!ofs.good()) {
                                        readErr = true;
                                        break;
                                    }
                                    downloaded += got;
                                    if (onProgress && totalBytes > 0) {
                                        const int pct = static_cast<int>(
                                            std::min<uint64_t>(99, (downloaded * 100) / totalBytes));
                                        if (pct >= lastReportedPct + 4) {
                                            lastReportedPct = pct;
                                            onProgress(pct);
                                        }
                                    }
                                }
                                ofs.flush();
                                if (!ofs.good()) readErr = true;
                                ofs.close();
                                const bool sizeMatches =
                                    (totalBytes == 0 || downloaded == totalBytes) &&
                                    (downloaded >= minExpectedBytes) &&
                                    (downloaded <= kMaxWallpaperDownloadBytes);
                                if (!readErr && sizeMatches) {
                                    ok = MoveFileExW(partPath.c_str(), dstPath.c_str(),
                                                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) !=
                                         FALSE;
                                } else {
                                    LOG(L"WallpaperManager[%s]: incomplete stream readErr=%d got=%llu expected=%llu",
                                        tag, static_cast<int>(readErr),
                                        static_cast<unsigned long long>(downloaded),
                                        static_cast<unsigned long long>(totalBytes));
                                }
                            }
                        }
                    } else {
                        LOG(L"WallpaperManager[%s]: HTTP status %lu for %s", tag, statusCode, url.c_str());
                    }
                } else {
                    LOG(L"WallpaperManager[%s]: WinHttp request failed err=%lu for %s",
                        tag, GetLastError(), url.c_str());
                }
                WinHttpCloseHandle(hReq);
            }
            WinHttpCloseHandle(hConn);
        }
        WinHttpCloseHandle(hSession);
        if (!ok) DeleteFileW(partPath.c_str());
        return ok;
    };

    // 1. 优先走系统自动代理（Win10/11 系统代理 / PAC）
    if (tryDownload(WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, L"auto")) {
        return true;
    }

    // 2. 兼容管理员提权进程下显式读取当前用户 IE/Clash 系统代理（如 127.0.0.1:7897）
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG ieCfg{};
    bool triedNamed = false;
    if (WinHttpGetIEProxyConfigForCurrentUser(&ieCfg)) {
        if (ieCfg.lpszProxy && ieCfg.lpszProxy[0] != L'\0') {
            triedNamed = true;
            const bool namedOk = tryDownload(
                WINHTTP_ACCESS_TYPE_NAMED_PROXY, ieCfg.lpszProxy,
                (ieCfg.lpszProxyBypass && ieCfg.lpszProxyBypass[0] != L'\0') ? ieCfg.lpszProxyBypass
                                                                             : WINHTTP_NO_PROXY_BYPASS,
                L"ie_proxy");
            if (ieCfg.lpszProxy) GlobalFree(ieCfg.lpszProxy);
            if (ieCfg.lpszProxyBypass) GlobalFree(ieCfg.lpszProxyBypass);
            if (ieCfg.lpszAutoConfigUrl) GlobalFree(ieCfg.lpszAutoConfigUrl);
            if (namedOk) return true;
        } else {
            if (ieCfg.lpszProxy) GlobalFree(ieCfg.lpszProxy);
            if (ieCfg.lpszProxyBypass) GlobalFree(ieCfg.lpszProxyBypass);
            if (ieCfg.lpszAutoConfigUrl) GlobalFree(ieCfg.lpszAutoConfigUrl);
        }
    }
    (void)triedNamed;

    // 3. 兜底直连（防止用户关闭代理软件后残留注册表导致代理端口拒绝连接）
    return tryDownload(WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, L"direct");
}

void WallpaperManager::StartCloudDownloadAsync(const std::wstring& entryId, const std::wstring& cloudUrl,
                                               const std::wstring& dstPath, const std::wstring& displayName,
                                               bool isDynamic) {
    auto state = m_state;
    if (!state) return;
    {
        std::lock_guard<std::mutex> lk(state->mutex);
        for (auto& e : state->entries) {
            if (e.id == entryId) {
                if (e.isDownloading) return;
                e.isDownloading = true;
                e.downloadProgress = 2;
                break;
            }
        }
        state->statusText = L"☁ 正在从云端服务器下载真 4K 原画「" + displayName + L"」(2%)…";
    }
    state->NotifyUiChanged();

    std::thread([state, entryId, cloudUrl, dstPath, displayName, isDynamic]() {
        const std::wstring stagingPath = dstPath + L".verify";
        const bool netOk = DownloadUrlToFileWinHttp(
            cloudUrl, stagingPath, 250ull * 1024ull, [state, entryId, displayName](int pct) {
                if (!state->alive.load()) return;
                {
                    std::lock_guard<std::mutex> lk(state->mutex);
                    if (!state->alive.load()) return;
                    for (auto& e : state->entries) {
                        if (e.id == entryId) {
                            e.downloadProgress = pct;
                            break;
                        }
                    }
                    state->statusText = L"☁ 正在从云端服务器下载真 4K 原画「" + displayName + L"」(" +
                                        std::to_wstring(pct) + L"%)…";
                }
                state->NotifyUiChanged();
            });

        bool verifiedOk = false;
        if (netOk && IsValidImageFile(stagingPath, 250ull * 1024ull) &&
            VerifyWicImageMinDimensions(stagingPath, 3840, 2160)) {
            verifiedOk = MoveFileExW(stagingPath.c_str(), dstPath.c_str(),
                                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
        } else {
            DeleteFileW(stagingPath.c_str());
        }

        if (!state->alive.load()) return;

        bool shouldApplyNow = false;
        {
            std::lock_guard<std::mutex> lk(state->mutex);
            if (!state->alive.load()) return;
            for (auto& e : state->entries) {
                if (e.id == entryId) {
                    e.isDownloading = false;
                    e.downloadProgress = verifiedOk ? 100 : 0;
                    e.isDownloaded = verifiedOk && IsValidCached4KFile(dstPath);
                    break;
                }
            }
            if (verifiedOk) {
                state->statusText = isDynamic
                                        ? (L"✦ 已完成真 4K 动态壁纸缓存并启动 30fps GPU 引擎：「" + displayName + L"」")
                                        : (L"✓ 已完成真 4K (3840×2160) 原画下载并应用：「" + displayName + L"」");
                if (state->requestedApplyId == entryId && state->mode != L"off") {
                    state->lastAppliedPath = dstPath;
                    shouldApplyNow = true;
                }
            } else {
                state->statusText = L"⚠ 云端 4K 壁纸「" + displayName + L"」下载失败，请检查网络连接后再次点击重试";
            }
        }

        if (shouldApplyNow) {
            ApplyDesktopWallpaperAsync(dstPath, isDynamic);
            SyncLiveDynamicOverlayState(isDynamic, dstPath, entryId, true);
        }
        state->NotifyUiChanged();
    }).detach();
}

void WallpaperManager::SyncLiveDynamicOverlayState(bool active, const std::wstring& imagePath,
                                                   const std::wstring& entryId, bool forceReload) {
    if (active && !imagePath.empty() && IsValidImageFile(imagePath, 1024)) {
        LiveDynamicWallpaperEngine::Instance().StartOrUpdate(imagePath, entryId, forceReload);
    } else {
        LiveDynamicWallpaperEngine::Instance().Stop();
    }
}

void WallpaperManager::OnDisplayOrDeviceChanged() {
    bool isDyn = false;
    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        if (m_state->mode != L"off" && !m_state->entries.empty()) {
            const int idx = std::clamp(m_state->currentIndex, 0, static_cast<int>(m_state->entries.size()) - 1);
            isDyn = m_state->entries[idx].isDynamic;
        }
    }
    if (isDyn) {
        LiveDynamicWallpaperEngine::Instance().RequestDeviceReset();
    }
}

void WallpaperManager::ReloadDynamicWallpaper() {
    size_t targetIdx = 0;
    bool hasTarget = false;
    bool targetIsDynamic = false;
    bool fileReady = false;
    std::wstring dynPath, dynId, dispName;
    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        if (m_state->mode != L"off" && !m_state->entries.empty()) {
            targetIdx = static_cast<size_t>(
                std::clamp(m_state->currentIndex, 0, static_cast<int>(m_state->entries.size()) - 1));
            hasTarget = true;
            const auto& e = m_state->entries[targetIdx];
            targetIsDynamic = e.isDynamic;
            dynPath = e.path;
            dynId = e.id;
            dispName = e.displayName;
            fileReady = e.isCloud ? IsValidCached4KFile(e.path) : IsValidImageFile(e.path, 256);
            if (!targetIsDynamic) {
                m_state->statusText =
                    L"ℹ 当前选中的是静态壁纸「" + dispName + L"」，请先点击带「✦ 动态」标识的壁纸再重载引擎";
            } else if (fileReady) {
                m_state->statusText =
                    L"✦ 已强制重载动态壁纸引擎（DirectComposition + D3D11）：「" + dispName + L"」";
            }
        }
    }
    if (hasTarget && targetIsDynamic && fileReady) {
        // 避免在重载时再次调用 IDesktopWallpaper::SetWallpaper 导致 Explorer 重新抬升静态 WorkerW！
        LiveDynamicWallpaperEngine::Instance().StartOrUpdate(dynPath, dynId, true);
        NotifyUiChanged();
    } else if (hasTarget && targetIsDynamic) {
        EnsureEntryAvailableAndApply(targetIdx, true);
    } else if (hasTarget) {
        NotifyUiChanged();
    } else {
        LiveDynamicWallpaperEngine::Instance().RequestDeviceReset();
    }
}

void WallpaperManager::SetRotationSelection(bool customOnly, const std::vector<std::wstring>& selectedIds) {
    std::lock_guard<std::mutex> lk(m_state->mutex);
    m_state->rotateCustomOnly = customOnly;
    m_state->rotateSelectedIds.clear();
    for (const auto& id : selectedIds) {
        if (!id.empty()) {
            std::wstring low = id;
            CharLowerBuffW(low.data(), static_cast<DWORD>(low.size()));
            m_state->rotateSelectedIds.insert(std::move(low));
        }
    }
}

int WallpaperManager::PickNextRotationIndexLocked(int fromIndex) const {
    const int n = static_cast<int>(m_state->entries.size());
    if (n <= 0) return 0;
    const int start = std::clamp(fromIndex, 0, n - 1);
    if (m_state->rotateCustomOnly && !m_state->rotateSelectedIds.empty()) {
        for (int step = 1; step <= n; ++step) {
            const int cand = (start + step) % n;
            std::wstring cid = m_state->entries[cand].id;
            if (!cid.empty()) CharLowerBuffW(cid.data(), static_cast<DWORD>(cid.size()));
            std::wstring cpath = m_state->entries[cand].path;
            if (!cpath.empty()) CharLowerBuffW(cpath.data(), static_cast<DWORD>(cpath.size()));
            if (m_state->rotateSelectedIds.count(cid) > 0 || m_state->rotateSelectedIds.count(cpath) > 0) {
                return cand;
            }
        }
        // 已勾选列表在当前目录无任何匹配项时，稳妥回退保持当前项而非越权轮换未勾选壁纸
        return start;
    }
    return (start + 1) % n;
}

void WallpaperManager::EnsureEntryAvailableAndApply(size_t index, bool forceReloadDynamic) {
    std::wstring pathToApply;
    std::wstring entryId;
    std::wstring cloudUrl;
    std::wstring dstPath;
    std::wstring displayName;
    bool needCloudDownload = false;
    bool isDynamic = false;

    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        if (index >= m_state->entries.size()) return;
        auto& e = m_state->entries[index];
        m_state->requestedApplyId = e.id;
        entryId = e.id;
        isDynamic = e.isDynamic;
        displayName = e.displayName;

        const bool fileReady = e.isCloud ? IsValidCached4KFile(e.path) : IsValidImageFile(e.path, 256);
        if (fileReady) {
            e.isDownloaded = true;
            m_state->lastAppliedPath = e.path;
            pathToApply = e.path;
            m_state->statusText = isDynamic
                                      ? (L"✦ 已启用 30fps 实时流光动态壁纸：「" + e.displayName + L"」")
                                      : (L"✓ 当前已应用真 4K 超清壁纸：「" + e.displayName + L"」");
        } else if (e.isCloud) {
            e.isDownloaded = false;
            needCloudDownload = true;
            cloudUrl = e.cloudUrl;
            dstPath = e.path;
        } else {
            e.isDownloaded = false;
            m_state->statusText = L"⚠ 本地壁纸文件不存在或已损坏：「" + e.displayName + L"」";
        }
    }

    if (!pathToApply.empty()) {
        ApplyDesktopWallpaperAsync(pathToApply, isDynamic);
        SyncLiveDynamicOverlayState(isDynamic, pathToApply, entryId, forceReloadDynamic);
        NotifyUiChanged();
    } else if (needCloudDownload) {
        StartCloudDownloadAsync(entryId, cloudUrl, dstPath, displayName, isDynamic);
    } else {
        NotifyUiChanged();
    }
}

void WallpaperManager::ApplyDesktopWallpaperAsync(const std::wstring& imagePath, bool notifyLiveReattach) {
    if (imagePath.empty() || GetFileAttributesW(imagePath.c_str()) == INVALID_FILE_ATTRIBUTES) return;

    // 测试沙箱保护：LayoutTests 的 SandboxGuard 把数据目录指向 %TEMP%\MacDockLayoutTests_*，
    // 但测试里调用的 NextWallpaper()/TickRotation() 等内部会走到这里。若目标图落在测试临时沙箱目录，
    // 绝不能去改真实桌面壁纸，否则每次构建/跑测试都会把用户桌面覆盖成沙箱里的图。
    if (imagePath.find(L"MacDockLayoutTests") != std::wstring::npos) {
        LOG(L"WallpaperManager: skip applying desktop wallpaper for test sandbox -> %s", imagePath.c_str());
        return;
    }

    const uint64_t seq = g_applyWallpaperSeq.fetch_add(1, std::memory_order_acq_rel) + 1;
    std::thread([imagePath, notifyLiveReattach, seq]() {
        if (g_applyWallpaperSeq.load(std::memory_order_acquire) != seq) return;
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool applied = false;
        if (g_applyWallpaperSeq.load(std::memory_order_acquire) == seq) {
            winrt::com_ptr<IDesktopWallpaper> dw;
            if (SUCCEEDED(CoCreateInstance(__uuidof(DesktopWallpaper), nullptr, CLSCTX_ALL,
                                           IID_PPV_ARGS(dw.put()))) &&
                dw) {
                dw->SetPosition(DWPOS_FILL);
                if (g_applyWallpaperSeq.load(std::memory_order_acquire) == seq &&
                    SUCCEEDED(dw->SetWallpaper(nullptr, imagePath.c_str()))) {
                    applied = true;
                }
            }
        }
        if (!applied && g_applyWallpaperSeq.load(std::memory_order_acquire) == seq) {
            SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, const_cast<wchar_t*>(imagePath.c_str()),
                                  SPIF_UPDATEINIFILE | SPIF_SENDWININICHANGE);
        }
        if (g_applyWallpaperSeq.load(std::memory_order_acquire) == seq) {
            LOG(L"WallpaperManager: applied 4K desktop wallpaper -> %s", imagePath.c_str());
        }
        if (SUCCEEDED(hr)) CoUninitialize();

        // 关键修复：Explorer 刷新系统静态壁纸后会异步把静态 WorkerW 抬升到最前；
        // 分两段（320ms + 1100ms）向动态壁纸引擎投递重挂 Z-order 指令，确保 Win11 24H2/25H2 动态层绝不被静态图盖住！
        if (notifyLiveReattach && g_applyWallpaperSeq.load(std::memory_order_acquire) == seq) {
            Sleep(320);
            if (g_applyWallpaperSeq.load(std::memory_order_acquire) != seq) return;
            LiveDynamicWallpaperEngine::Instance().RequestReattach();
            Sleep(780);
            if (g_applyWallpaperSeq.load(std::memory_order_acquire) != seq) return;
            LiveDynamicWallpaperEngine::Instance().RequestReattach();
        }
    }).detach();
}

void WallpaperManager::Configure(const std::wstring& mode, int selectedIndex, const std::wstring& fixedPath,
                                 int rotateMinutes, const std::wstring& customDir) {
    const bool provisioned = EnsureDefaultWallpaper(fixedPath);
    bool needRescan = false;
    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        needRescan = provisioned || m_state->entries.empty() || (customDir != m_state->customDir);
    }
    if (needRescan) {
        RefreshCatalog(customDir);
    }

    bool shouldTriggerApply = false;
    bool ensureDynamicRunning = false;
    bool turnedOff = false;
    size_t targetIdx = 0;
    std::wstring dynPath, dynId;
    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        const bool modeChanged = (mode != m_state->mode);
        m_state->mode = mode;
        m_state->rotateMinutes = std::clamp(rotateMinutes, 1, 10080);

        if (m_state->mode == L"off") {
            turnedOff = true;
        } else if (!m_state->entries.empty()) {
            if (!fixedPath.empty() && mode == L"fixed") {
                const std::wstring fixedStem = std::filesystem::path(fixedPath).stem().wstring();
                for (size_t i = 0; i < m_state->entries.size(); ++i) {
                    if (_wcsicmp(m_state->entries[i].path.c_str(), fixedPath.c_str()) == 0 ||
                        (!m_state->entries[i].id.empty() && !fixedStem.empty() &&
                         _wcsicmp(m_state->entries[i].id.c_str(), fixedStem.c_str()) == 0)) {
                        selectedIndex = static_cast<int>(i);
                        break;
                    }
                }
            }
            m_state->currentIndex = std::clamp(selectedIndex, 0, static_cast<int>(m_state->entries.size()) - 1);
            // 若处于「仅轮播已勾选壁纸」模式，自动对齐到已勾选列表内
            if (m_state->mode == L"rotate" && m_state->rotateCustomOnly && !m_state->rotateSelectedIds.empty()) {
                std::wstring cid = m_state->entries[m_state->currentIndex].id;
                if (!cid.empty()) CharLowerBuffW(cid.data(), static_cast<DWORD>(cid.size()));
                if (m_state->rotateSelectedIds.count(cid) == 0) {
                    m_state->currentIndex = PickNextRotationIndexLocked(m_state->currentIndex);
                }
            }
            targetIdx = static_cast<size_t>(m_state->currentIndex);
            const auto& entry = m_state->entries[m_state->currentIndex];
            const bool fileReady = entry.isCloud ? IsValidCached4KFile(entry.path) : IsValidImageFile(entry.path, 256);
            // 关键修复：严禁在无关设置变更时因为 isDynamic 而无条件重调 IDesktopWallpaper::SetWallpaper（那会把静态 WorkerW 抬到动态层上方！）
            if (modeChanged || _wcsicmp(entry.path.c_str(), m_state->lastAppliedPath.c_str()) != 0 || !fileReady) {
                shouldTriggerApply = true;
            } else if (entry.isDynamic) {
                ensureDynamicRunning = true;
                dynPath = entry.path;
                dynId = entry.id;
            }
        }
        if (modeChanged) {
            m_state->lastRotateTickMs = GetTickCount64();
        }
    }

    if (turnedOff) {
        g_applyWallpaperSeq.fetch_add(1, std::memory_order_acq_rel);
        LiveDynamicWallpaperEngine::Instance().Stop();
    } else if (shouldTriggerApply) {
        EnsureEntryAvailableAndApply(targetIdx, false);
    } else if (ensureDynamicRunning) {
        SyncLiveDynamicOverlayState(true, dynPath, dynId, false);
    }
}

bool WallpaperManager::ApplyByIndex(int index) {
    size_t targetIdx = 0;
    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        if (m_state->entries.empty()) return false;
        m_state->currentIndex = std::clamp(index, 0, static_cast<int>(m_state->entries.size()) - 1);
        if (m_state->mode == L"off") m_state->mode = L"fixed";
        m_state->lastRotateTickMs = GetTickCount64();
        m_state->lastDynamicTickMs = m_state->lastRotateTickMs;
        targetIdx = static_cast<size_t>(m_state->currentIndex);
    }
    // 用户显式点击壁纸卡片时传入 forceReloadDynamic=true，即使删缓存重下同名 .jpg 也强制重载 GPU 纹理与 Z-order
    EnsureEntryAvailableAndApply(targetIdx, true);
    return true;
}

int WallpaperManager::NextWallpaper() {
    int nextIdx = 0;
    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        if (m_state->entries.empty()) return 0;
        m_state->currentIndex = PickNextRotationIndexLocked(m_state->currentIndex);
        if (m_state->mode == L"off") m_state->mode = L"fixed";
        nextIdx = m_state->currentIndex;
        m_state->lastRotateTickMs = GetTickCount64();
    }
    EnsureEntryAvailableAndApply(static_cast<size_t>(nextIdx), true);
    return nextIdx;
}

bool WallpaperManager::TickRotation(int& outNewIndex) {
    size_t targetIdx = 0;
    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        if (m_state->mode != L"rotate" || m_state->entries.size() < 2) return false;
        const ULONGLONG now = GetTickCount64();
        const ULONGLONG intervalMs = static_cast<ULONGLONG>(m_state->rotateMinutes) * 60ull * 1000ull;
        if (now - m_state->lastRotateTickMs < intervalMs) return false;

        m_state->lastRotateTickMs = now;
        const int nextCand = PickNextRotationIndexLocked(m_state->currentIndex);
        if (nextCand == m_state->currentIndex) return false;
        m_state->currentIndex = nextCand;
        outNewIndex = m_state->currentIndex;
        targetIdx = static_cast<size_t>(m_state->currentIndex);
    }
    EnsureEntryAvailableAndApply(targetIdx, true);
    return true;
}

void WallpaperManager::RenderAndApplyDynamicFrameAsync(const std::wstring& baseImagePath, float) {
    ApplyDesktopWallpaperAsync(baseImagePath, true);
}

void WallpaperManager::TickDynamicLiveFrame() {
    std::wstring dynPath;
    std::wstring dynId;
    std::wstring redownloadUrl;
    std::wstring redownloadName;
    bool wantDyn = false;
    bool triggerRedownload = false;
    const ULONGLONG now = GetTickCount64();
    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        if (m_state->mode != L"off" && !m_state->entries.empty()) {
            const int idx = std::clamp(m_state->currentIndex, 0, static_cast<int>(m_state->entries.size()) - 1);
            auto& e = m_state->entries[idx];
            if (e.isDynamic) {
                const bool ready = e.isCloud ? IsValidCached4KFile(e.path) : IsValidImageFile(e.path, 256);
                if (ready) {
                    e.isDownloaded = true;
                    wantDyn = true;
                    dynPath = e.path;
                    dynId = e.id;
                } else if (e.isCloud && !e.isDownloading && (now - m_state->lastAutoRedownloadMs >= 30000ULL)) {
                    // 缓存目录中的 4K 基础纹理被意外删除后自动触发自愈重下并恢复动态引擎！
                    e.isDownloaded = false;
                    m_state->lastAutoRedownloadMs = now;
                    m_state->requestedApplyId = e.id;
                    triggerRedownload = true;
                    dynId = e.id;
                    dynPath = e.path;
                    redownloadUrl = e.cloudUrl;
                    redownloadName = e.displayName;
                }
            }
        }
    }
    if (triggerRedownload) {
        StartCloudDownloadAsync(dynId, redownloadUrl, dynPath, redownloadName, true);
        return;
    }
    SyncLiveDynamicOverlayState(wantDyn, dynPath, dynId, false);
}

bool WallpaperManager::ImportArchiveOrImage(const std::wstring& filePath, int& outImportedCount) {
    outImportedCount = 0;
    if (filePath.empty() || GetFileAttributesW(filePath.c_str()) == INVALID_FILE_ATTRIBUTES) return false;

    const std::filesystem::path src(filePath);
    const std::filesystem::path dstDir(UserWallpaperDir());
    std::wstring ext = src.extension().wstring();
    if (!ext.empty()) CharLowerBuffW(ext.data(), static_cast<DWORD>(ext.size()));

    if (IsSupportedImageExt(src)) {
        std::error_code ec;
        if (std::filesystem::is_symlink(src, ec)) return false;
        const std::filesystem::path dst = MakeUniqueDestPath(dstDir, src.filename());
        if (std::filesystem::copy_file(src, dst, std::filesystem::copy_options::none, ec)) {
            outImportedCount = 1;
            return true;
        }
        return false;
    }

    if (ext == L".zip") {
        wchar_t tmpBase[MAX_PATH]{};
        GetTempPathW(ARRAYSIZE(tmpBase), tmpBase);
        const std::filesystem::path stageDir =
            std::filesystem::path(tmpBase) / (L"macdock_wp_" + std::to_wstring(GetTickCount64()));
        std::error_code ec;
        std::filesystem::create_directories(stageDir, ec);

        wchar_t sysDir[MAX_PATH]{};
        GetSystemDirectoryW(sysDir, ARRAYSIZE(sysDir));
        const std::wstring tarExe = std::wstring(sysDir) + L"\\tar.exe";
        std::wstring cmd = L"\"" + tarExe + L"\" -xf \"" + filePath + L"\" -C \"" + stageDir.wstring() + L"\"";

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        bool tarOk = false;
        if (CreateProcessW(tarExe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                           nullptr, &si, &pi)) {
            const DWORD waitRes = WaitForSingleObject(pi.hProcess, 15000);
            if (waitRes == WAIT_OBJECT_0) {
                DWORD exitCode = 1;
                if (GetExitCodeProcess(pi.hProcess, &exitCode) && exitCode == 0) {
                    tarOk = true;
                }
            } else {
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 1000);
            }
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }

        if (tarOk) {
            for (const auto& entry : std::filesystem::recursive_directory_iterator(
                     stageDir, std::filesystem::directory_options::skip_permission_denied, ec)) {
                std::error_code entryEc;
                if (entry.is_symlink(entryEc) || entryEc) continue;
                if (!entry.is_regular_file(entryEc) || entryEc) continue;
                if (!IsSupportedImageExt(entry.path())) continue;
                const std::wstring fn = entry.path().filename().wstring();
                if (!fn.empty() && fn[0] == L'.') continue;
                const std::filesystem::path dst = MakeUniqueDestPath(dstDir, entry.path().filename());
                if (std::filesystem::copy_file(entry.path(), dst, std::filesystem::copy_options::none,
                                               entryEc)) {
                    ++outImportedCount;
                }
            }
        }
        std::filesystem::remove_all(stageDir, ec);
        return tarOk && outImportedCount > 0;
    }
    return false;
}
