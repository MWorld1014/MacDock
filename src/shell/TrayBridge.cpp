#include "pch.h"

#include "core/Log.h"
#include "core/MathUtil.h"
#include "core/StringUtil.h"
#include "shell/AppResolver.h"
#include "shell/GameWindowLogic.h"
#include "shell/Launcher.h"
#include "shell/TaskbarController.h"
#include "shell/TrayBridge.h"
#include "shell/TrayWakeLogic.h"
#include "shell/WorkAreaLogic.h"

extern "C" __declspec(dllimport) BOOL WINAPI InternetSetOptionW(LPVOID hInternet, DWORD dwOption, LPVOID lpBuffer,
                                                                DWORD dwBufferLength);

namespace {

struct ScopedComInit {
    HRESULT hr = E_FAIL;
    explicit ScopedComInit(DWORD dwCoInit) : hr(CoInitializeEx(nullptr, dwCoInit)) {}
    ~ScopedComInit() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
    ScopedComInit(const ScopedComInit&) = delete;
    ScopedComInit& operator=(const ScopedComInit&) = delete;
};

struct CachedBgIcon {
    IconBitmap color;
    IconBitmap monoWhite;
    IconBitmap monoDark;
    uint64_t snapHash = 0;
    uint64_t revision = 1;
    uint64_t lastUsedTick = 0;
    bool isGenericFallback = false;
};

std::mutex g_iconCacheMutex;
std::unordered_map<std::wstring, CachedBgIcon> g_bgIconCache;
std::mutex g_bgSnapshotMutex;
std::vector<BackgroundTrayApp> g_lastBgSnapshot;
std::mutex g_lastNativePopupPidsMutex;
std::unordered_set<DWORD> g_lastNativeTrayPopupPids;

uint64_t ComputeByteHash64(const void* data, size_t len) {
    uint64_t h = 14695981039346656037ULL;
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

// 解码 Windows 11 NotifyIconSettings 注册表中的实时 PNG IconSnapshot（可选输出原始宽高）
IconBitmap DecodePngIconSnapshot(const uint8_t* pngData, DWORD pngLen, int targetSize = 64,
                                 int* outRawW = nullptr, int* outRawH = nullptr) {
    if (outRawW) *outRawW = 0;
    if (outRawH) *outRawH = 0;
    IconBitmap out;
    if (!pngData || pngLen < 24) return out;
    // 校验 PNG Magic: 89 50 4E 47 0D 0A 1A 0A
    if (pngData[0] != 0x89 || pngData[1] != 0x50 || pngData[2] != 0x4E || pngData[3] != 0x47) {
        return out;
    }

    winrt::com_ptr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(wic.put()))) ||
        !wic) {
        return out;
    }

    winrt::com_ptr<IWICStream> stream;
    if (FAILED(wic->CreateStream(stream.put())) || !stream) return out;
    if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(pngData), pngLen))) return out;

    winrt::com_ptr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnLoad,
                                            decoder.put())) ||
        !decoder) {
        return out;
    }

    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.put())) || !frame) return out;

    UINT rawW = 0, rawH = 0;
    if (SUCCEEDED(frame->GetSize(&rawW, &rawH))) {
        if (outRawW) *outRawW = static_cast<int>(rawW);
        if (outRawH) *outRawH = static_cast<int>(rawH);
    }

    winrt::com_ptr<IWICBitmapScaler> scaler;
    if (FAILED(wic->CreateBitmapScaler(scaler.put())) || !scaler) return out;
    if (FAILED(scaler->Initialize(frame.get(), static_cast<UINT>(targetSize),
                                  static_cast<UINT>(targetSize),
                                  WICBitmapInterpolationModeHighQualityCubic))) {
        return out;
    }

    winrt::com_ptr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(conv.put())) || !conv) return out;
    if (FAILED(conv->Initialize(scaler.get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return out;
    }

    out.width = targetSize;
    out.height = targetSize;
    out.bgra.resize(static_cast<size_t>(targetSize) * targetSize * 4, 0);
    if (FAILED(conv->CopyPixels(nullptr, static_cast<UINT>(targetSize * 4),
                                static_cast<UINT>(out.bgra.size()), out.bgra.data()))) {
        out = {};
    }
    return out;
}

// 质检注册表托盘快照是否为低清/纯灰度陈旧占位（例如 Chrome 16x16 单色麦克风、QQ 16x16 离线灰企鹅）
bool IsLowQualityGrayscaleSnapshot(const IconBitmap& bmp, int rawW, int rawH) {
    if (bmp.Empty() || bmp.width <= 0 || bmp.height <= 0) return true;
    const size_t total = static_cast<size_t>(bmp.width) * bmp.height;
    size_t opaque = 0;
    size_t colorful = 0;
    for (size_t i = 0; i < total; ++i) {
        const uint8_t a = bmp.bgra[i * 4 + 3];
        if (a < 32) continue;
        ++opaque;
        const int b = (static_cast<int>(bmp.bgra[i * 4 + 0]) * 255) / a;
        const int g = (static_cast<int>(bmp.bgra[i * 4 + 1]) * 255) / a;
        const int r = (static_cast<int>(bmp.bgra[i * 4 + 2]) * 255) / a;
        const int mx = std::max(r, std::max(g, b));
        const int mn = std::min(r, std::min(g, b));
        if (mx - mn > 24) ++colorful;
    }
    if (opaque < total / 16) return true;
    const float colorRatio = static_cast<float>(colorful) / static_cast<float>(opaque);
    if (colorRatio < 0.03f && (rawW <= 20 || rawH <= 20)) return true;
    return false;
}

// 为开启节点/系统代理运行中的 Clash（变鲜亮橙色）与 v2rayN（变鲜亮红色）动态重绘托盘图标，保留中心纯白猫咪/V字镂空！
IconBitmap RecolorProxyTrayIcon(const IconBitmap& src, bool isOrange) {
    if (src.Empty()) return src;
    IconBitmap out = src;
    const int w = out.width;
    const int h = out.height;
    for (int y = 0; y < h; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(std::max(1, h - 1));
        for (int x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4;
            const uint8_t a = out.bgra[idx + 3];
            if (a == 0) continue;

            // 反预乘提取真实 RGB
            const int b = std::min(255, (static_cast<int>(out.bgra[idx + 0]) * 255) / static_cast<int>(a));
            const int g = std::min(255, (static_cast<int>(out.bgra[idx + 1]) * 255) / static_cast<int>(a));
            const int r = std::min(255, (static_cast<int>(out.bgra[idx + 2]) * 255) / static_cast<int>(a));

            const int maxC = std::max({r, g, b});
            const int minC = std::min({r, g, b});
            const float cw = mathx::Clamp((235.0f - static_cast<float>(minC)) / 110.0f, 0.0f, 1.0f);
            const float lum = mathx::Clamp((static_cast<float>(maxC) / 255.0f) * 1.12f, 0.68f, 1.0f);

            float tr = 0.0f, tg = 0.0f, tb = 0.0f;
            if (isOrange) {
                tr = 255.0f * lum;
                tg = mathx::Lerp(162.0f, 94.0f, v) * lum;
                tb = mathx::Lerp(26.0f, 8.0f, v) * lum;
            } else {
                tr = mathx::Lerp(252.0f, 220.0f, v) * lum;
                tg = mathx::Lerp(56.0f, 32.0f, v) * lum;
                tb = mathx::Lerp(48.0f, 28.0f, v) * lum;
            }

            const int nr = std::clamp(static_cast<int>(std::lround(r * (1.0f - cw) + tr * cw)), 0, 255);
            const int ng = std::clamp(static_cast<int>(std::lround(g * (1.0f - cw) + tg * cw)), 0, 255);
            const int nb = std::clamp(static_cast<int>(std::lround(b * (1.0f - cw) + tb * cw)), 0, 255);

            out.bgra[idx + 0] = static_cast<uint8_t>((nb * static_cast<int>(a)) / 255);
            out.bgra[idx + 1] = static_cast<uint8_t>((ng * static_cast<int>(a)) / 255);
            out.bgra[idx + 2] = static_cast<uint8_t>((nr * static_cast<int>(a)) / 255);
        }
    }
    return out;
}

// 实时检测 Clash / v2rayN 当前是否已开启系统代理或 TUN 节点运行
bool QueryLiveProxyActiveState(const std::wstring& pinKey, const std::wstring& exePath) {
    const bool isClash = (pinKey == L"clash-verge" || pinKey == L"clash" || pinKey == L"flclash" ||
                          pinKey == L"mihomo-party");
    const bool isV2ray = (pinKey == L"v2rayn");
    if (!isClash && !isV2ray) return false;

    DWORD proxyEnable = 0;
    wchar_t proxyServer[256]{};
    wchar_t autoConfigUrl[256]{};
    HKEY hInet = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings", 0, KEY_READ,
                      &hInet) == ERROR_SUCCESS) {
        DWORD type = 0;
        DWORD cbDword = sizeof(proxyEnable);
        if (RegQueryValueExW(hInet, L"ProxyEnable", nullptr, &type, reinterpret_cast<BYTE*>(&proxyEnable),
                             &cbDword) != ERROR_SUCCESS ||
            type != REG_DWORD) {
            proxyEnable = 0;
        }
        type = 0;
        DWORD cbSrv = sizeof(proxyServer) - sizeof(wchar_t);
        if (RegQueryValueExW(hInet, L"ProxyServer", nullptr, &type, reinterpret_cast<BYTE*>(proxyServer),
                             &cbSrv) == ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ)) {
            const size_t chars = std::min<size_t>(cbSrv / sizeof(wchar_t), ARRAYSIZE(proxyServer) - 1);
            proxyServer[chars] = L'\0';
        } else {
            proxyServer[0] = L'\0';
        }
        type = 0;
        DWORD cbPac = sizeof(autoConfigUrl) - sizeof(wchar_t);
        if (RegQueryValueExW(hInet, L"AutoConfigURL", nullptr, &type, reinterpret_cast<BYTE*>(autoConfigUrl),
                             &cbPac) == ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ)) {
            const size_t chars = std::min<size_t>(cbPac / sizeof(wchar_t), ARRAYSIZE(autoConfigUrl) - 1);
            autoConfigUrl[chars] = L'\0';
        } else {
            autoConfigUrl[0] = L'\0';
        }
        RegCloseKey(hInet);
    }

    if (isClash) {
        if (proxyEnable != 0 && wcsstr(proxyServer, L"1080") == nullptr) return true;
        // 检查 Clash Verge 的 verge.yaml 中是否开启了 enable_tun_mode: true
        const std::wstring vergeYaml =
            Str::ExpandEnv(L"%APPDATA%\\io.github.clash-verge-rev.clash-verge-rev\\verge.yaml");
        HANDLE hf = CreateFileW(vergeYaml.c_str(), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf != INVALID_HANDLE_VALUE) {
            char buf[4096]{};
            DWORD rd = 0;
            if (ReadFile(hf, buf, sizeof(buf) - 1, &rd, nullptr)) {
                buf[std::min<DWORD>(rd, static_cast<DWORD>(sizeof(buf) - 1))] = '\0';
            }
            CloseHandle(hf);
            if (strstr(buf, "enable_tun_mode: true") != nullptr) return true;
        }
        return false;
    }

    if (isV2ray) {
        if (proxyEnable != 0 && (proxyServer[0] == L'\0' || wcsstr(proxyServer, L"1080") != nullptr)) {
            return true;
        }
        if (autoConfigUrl[0] != L'\0') return true;
        if (!exePath.empty()) {
            std::error_code ec;
            const std::filesystem::path cfgPath =
                std::filesystem::path(exePath).parent_path() / L"guiConfigs" / L"guiNConfig.json";
            if (std::filesystem::exists(cfgPath, ec)) {
                HANDLE hf = CreateFileW(cfgPath.c_str(), GENERIC_READ,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (hf != INVALID_HANDLE_VALUE) {
                    constexpr DWORD kMaxCfgBytes = 256 * 1024;
                    LARGE_INTEGER fileSize{};
                    DWORD toRead = kMaxCfgBytes;
                    if (GetFileSizeEx(hf, &fileSize) && fileSize.QuadPart > 0) {
                        toRead = static_cast<DWORD>(
                            std::min<LONGLONG>(fileSize.QuadPart, static_cast<LONGLONG>(kMaxCfgBytes)));
                    }
                    std::string buf(toRead, '\0');
                    DWORD totalRead = 0;
                    while (totalRead < toRead) {
                        DWORD rd = 0;
                        if (!ReadFile(hf, buf.data() + totalRead, toRead - totalRead, &rd, nullptr) ||
                            rd == 0) {
                            break;
                        }
                        totalRead += rd;
                    }
                    CloseHandle(hf);
                    buf.resize(totalRead);
                    if (buf.find("\"EnableTun\": true") != std::string::npos ||
                        buf.find("\"EnableTun\":true") != std::string::npos ||
                        buf.find("\"SysProxyType\": 1") != std::string::npos ||
                        buf.find("\"SysProxyType\":1") != std::string::npos ||
                        buf.find("\"SysProxyType\": 3") != std::string::npos ||
                        buf.find("\"SysProxyType\":3") != std::string::npos) {
                        return true;
                    }
                }
            }
        }
        return false;
    }
    return false;
}

// 为高权限受限或提取失败的微信（Weixin.exe / WeChat.exe）生成 1:1 原生翠绿双气泡高清矢量图标，100% 杜绝微信后台图标变白！
IconBitmap RenderWeChatFallbackColorIcon(int sz = 64) {
    IconBitmap out;
    out.width = sz;
    out.height = sz;
    out.bgra.resize(static_cast<size_t>(sz) * sz * 4, 0);

    const float half = sz * 0.5f;
    const float rad = sz * 0.225f;
    const float ext = half - sz * 0.06f;

    auto insideEllipse = [](float px, float py, float cx, float cy, float rx, float ry) -> float {
        const float dx = (px - cx) / rx;
        const float dy = (py - cy) / ry;
        return 1.0f - (dx * dx + dy * dy);
    };

    for (int y = 0; y < sz; ++y) {
        for (int x = 0; x < sz; ++x) {
            const float px = x + 0.5f;
            const float py = y + 0.5f;
            const float dx = std::fabs(px - half) - (ext - rad);
            const float dy = std::fabs(py - half) - (ext - rad);
            const float sdf = std::sqrt(std::max(dx, 0.0f) * std::max(dx, 0.0f) +
                                        std::max(dy, 0.0f) * std::max(dy, 0.0f)) +
                              std::min(std::max(dx, dy), 0.0f) - rad;
            const float plateA = mathx::Clamp(0.6f - sdf, 0.0f, 1.0f);
            if (plateA <= 0.004f) continue;

            const float vGrad = static_cast<float>(y) / static_cast<float>(sz);
            float r = mathx::Lerp(46.0f, 7.0f, vGrad);
            float g = mathx::Lerp(218.0f, 193.0f, vGrad);
            float b = mathx::Lerp(108.0f, 96.0f, vGrad);

            // 左上大气泡 + 右下小气泡
            const float b1 = insideEllipse(px, py, sz * 0.43f, sz * 0.43f, sz * 0.23f, sz * 0.19f);
            const float b2 = insideEllipse(px, py, sz * 0.62f, sz * 0.58f, sz * 0.19f, sz * 0.155f);
            if (b2 > 0.0f) {
                const float w = mathx::Clamp(b2 * 5.0f, 0.0f, 1.0f);
                r = mathx::Lerp(r, 245.0f, w * 0.92f);
                g = mathx::Lerp(g, 255.0f, w * 0.92f);
                b = mathx::Lerp(b, 248.0f, w * 0.92f);
            } else if (b1 > 0.0f) {
                const float w = mathx::Clamp(b1 * 5.0f, 0.0f, 1.0f);
                r = mathx::Lerp(r, 255.0f, w);
                g = mathx::Lerp(g, 255.0f, w);
                b = mathx::Lerp(b, 255.0f, w);
            }

            // 气泡眼睛绿点
            if (insideEllipse(px, py, sz * 0.36f, sz * 0.40f, sz * 0.032f, sz * 0.032f) > 0.0f ||
                insideEllipse(px, py, sz * 0.50f, sz * 0.40f, sz * 0.032f, sz * 0.032f) > 0.0f ||
                insideEllipse(px, py, sz * 0.56f, sz * 0.56f, sz * 0.026f, sz * 0.026f) > 0.0f ||
                insideEllipse(px, py, sz * 0.68f, sz * 0.56f, sz * 0.026f, sz * 0.026f) > 0.0f) {
                r = 16.0f;
                g = 185.0f;
                b = 88.0f;
            }

            const uint8_t outA = static_cast<uint8_t>(std::lround(plateA * 255.0f));
            const size_t idx = (static_cast<size_t>(y) * sz + x) * 4;
            out.bgra[idx + 0] = static_cast<uint8_t>((static_cast<int>(b) * outA) / 255);
            out.bgra[idx + 1] = static_cast<uint8_t>((static_cast<int>(g) * outA) / 255);
            out.bgra[idx + 2] = static_cast<uint8_t>((static_cast<int>(r) * outA) / 255);
            out.bgra[idx + 3] = outA;
        }
    }
    return out;
}

bool IsKnownBackgroundTrayExecutable(const std::wstring& exeNameLower) {
    static const wchar_t* kKnown[] = {
        L"weixin.exe",           L"wechat.exe",          L"qq.exe",               L"tim.exe",
        L"aliworkbench.exe",     L"qianniu.exe",         L"aliim.exe",            L"wangwang.exe",
        L"cloudmusic.exe",       L"qqmusic.exe",         L"kugou.exe",            L"kuwomusic.exe",
        L"kwmusic.exe",          L"soda.exe",            L"sodamusic.exe",        L"qishui.exe",
        L"spotify.exe",          L"applemusic.exe",      L"itunes.exe",           L"lx-music-desktop.exe",
        L"douyin.exe",           L"douyin_tray.exe",     L"dingtalk.exe",         L"feishu.exe",
        L"lark.exe",             L"wxwork.exe",          L"telegram.exe",         L"discord.exe",
        L"steam.exe",            L"epicgameslauncher.exe", L"watt toolkit.exe",   L"steam++.exe",
        L"uu.exe",               L"leigod.exe",          L"clash-verge.exe",      L"clash.exe",
        L"flclash.exe",          L"mihomo-party.exe",    L"clash-nyanpasu.exe",   L"sparkle.exe",
        L"karing.exe",           L"nekoray.exe",         L"nekobox.exe",          L"v2rayn.exe",
        L"hiddify.exe",          L"tailscale-ipn.exe",   L"zerotier_desktop_ui.exe",
        L"baidunetdisk.exe",     L"adrive.exe",          L"quark.exe",            L"quarkclouddrive.exe",
        L"onedrive.exe",         L"115chrome.exe",       L"cloud-drive-ui.exe",   L"fn-sync-client.exe",
        L"nutstoreclient.exe",   L"nutstore.exe",        L"everything.exe",
        L"listary.exe",          L"snipaste.exe",        L"pixpin.exe",           L"picrope.exe",
        L"sharex.exe",           L"flameshot.exe",       L"screenbox.exe",        L"pot.exe",
        L"ditto.exe",            L"copyq.exe",           L"quicker.exe",          L"utools.exe",
        L"powertoys.exe",        L"workbuddy.exe",       L"files.exe",            L"trafficmonitor.exe",
        L"translucenttb.exe",    L"eartrumpet.exe",      L"autohotkey.exe",       L"autohotkey64.exe",
        L"sunloginclient.exe",   L"todesk.exe",          L"gameviewer.exe",       L"rustdesk.exe",
        L"radeonsoftware.exe",   L"nvtray.exe",          L"nahimiccompanion.exe", L"pcmanager.exe",
        L"honorpcmanager.exe",   L"idm.exe",             L"idman.exe",            L"motrix.exe",
        L"qbittorrent.exe",      L"obs64.exe",           L"potplayer64.exe",      L"potplayermini64.exe",
        L"foobar2000.exe",       L"musicbee.exe",        L"wallpaper32.exe",      L"wallpaper64.exe",
        L"lively.exe",           L"pddworkbench.exe",    L"pddim.exe",            L"pinduoduo.exe",
        L"pddmerchant.exe",      L"windhawk.exe",        L"360tray.exe",          L"360safe.exe",
        L"360sdtray.exe",        L"360sd.exe",
    };
    for (const wchar_t* k : kKnown) {
        if (exeNameLower == k) return true;
    }
    return false;
}

bool IsMultiAccountCapableTrayExe(const std::wstring& exeNameLower) {
    return exeNameLower == L"aliworkbench.exe" || exeNameLower == L"qianniu.exe" ||
           exeNameLower == L"aliim.exe" || exeNameLower == L"wangwang.exe";
}

bool IsUsefulTrayButton(const std::wstring& name) {
    if (name.empty()) return false;
    if (name == L"通知 V 形" || name == L"Notification Chevron" || name == L"Show Hidden Icons" ||
        name == L"显示隐藏的图标") {
        return false;
    }
    return true;
}

bool IsSystemNoiseProcess(const std::wstring& exeNameLower) {
    static const wchar_t* kSkip[] = {
        L"explorer.exe",
        L"macdock.exe",
        L"macdockisland.exe",
        L"shellexperiencehost.exe",
        L"startmenuexperiencehost.exe",
        L"searchhost.exe",
        L"searchapp.exe",
        L"textinputhost.exe",
        L"applicationframehost.exe",
        L"monotificationux.exe",
        L"securityhealthsystray.exe",
        L"backgroundtaskhost.exe",
        L"runtimebroker.exe",
        L"dllhost.exe",
        L"svchost.exe",
        L"conhost.exe",
        L"ctfmon.exe",
        L"sihost.exe",
        L"taskhostw.exe",
        L"widgets.exe",
        L"widgetservice.exe",
        L"msedgewebview2.exe",
        L"nvcontainer.exe",
        L"igfxem.exe",
        L"rtkauduservice64.exe",
        L"baidunetdiskunite.exe",
        L"baidunetdiskrender.exe",
        L"douyin_guard.exe",
        L"crashpad_handler.exe",
        L"alilang_helper.exe",
        L"aliworkbenchrender.exe",
        L"aliworkbenchhelper.exe",
        L"qianniurender.exe",
        L"jucheck.exe",
        L"gameviewerhealthd.exe",
        L"gameviewerserver.exe",
        L"gameviewerservice.exe",
        L"wechatappex.exe",
        L"weixinext.exe",
        L"weixinupdate.exe",
        L"wechatplayer.exe",
        L"wechatutility.exe",
        L"listaryhookhost32.exe",
        L"listaryhookhost64.exe",
        L"listaryservice.exe",
        L"verge-mihomo.exe",
        L"geminicrashpadhandler.exe",
        L"intelgraphicssoftware.overlay.exe",
        L"intelgraphicssoftware.service.exe",
        L"intelgraphicssoftware.service.graphics.exe",
        L"presentmonservice.exe",
        L"officeclicktorun.exe",
        L"endurancegamingprocess.exe",
        L"esrv.exe",
        L"esrv_svc.exe",
        L"sursvc.exe",
        L"telemetry_agent.exe",
        L"collector_service.exe",
        L"dsaservice.exe",
        L"dsaupdateservice.exe",
        L"codex-windows-sandbox-service.exe",
        L"adb.exe",
        L"ffmpeg.exe",
        L"git.exe",
        L"ssh-agent.exe",
        L"powershell.exe",
        L"pwsh.exe",
        L"pushnotificationslongrunningtask.exe",
        L"tabtip.exe",
        L"language_server.exe",
        L"language_server_windows_x64.exe",
        L"node.exe",
        L"crossdeviceresume.exe",
        L"goodixsessionservice.exe",
        L"intel_pie_service.exe",
        L"intelaudioservice.exe",
        L"inteldisplayumservice.exe",
        L"ipf_helper.exe",
        L"ipf_uf.exe",
        L"ipfsvc.exe",
        L"widgetboard.exe",
        L"microsoftstartfeedprovider.exe",
        L"offloaditemservice.exe",
        L"shellhost.exe",
        L"wmiprvse.exe",
        L"wmiregistrationservice.exe",
        L"wudfhost.exe",
        L"dax3api.exe",
        L"aggregatorhost.exe",
        L"rsappui.exe",
        L"applemobiledevicelauncher.exe",
        L"applemobiledeviceprocess.exe",
        L"phoneexperiencehost.exe",
        // 需求 7 & 需求 4 防线：彻底屏蔽输入法后台服务、WPS 云守护及常见无图标更新/崩溃守护进程，
        // 杜绝图 3 中 ImeService 出现两个默认蓝色图标且永远无法消失，以及 wpscloudsvr 劫持 WPS 启动！
        L"imeservice.exe",
        L"sgsmartassistant.exe",
        L"sgtool.exe",
        L"sogoucloud.exe",
        L"sogouimebroker.exe",
        L"sogouimehost.exe",
        L"baiduime.exe",
        L"baiduimeupdate.exe",
        L"baiduimeservice.exe",
        L"iflyimeservice.exe",
        L"iflyserver.exe",
        L"qqpycloud.exe",
        L"qqpyservice.exe",
        L"wximehelper.exe",
        L"chxsmartscreen.exe",
        L"wpscloudsvr.exe",
        L"wpsupdate.exe",
        L"wpsnotify.exe",
        L"wpscloudlaunch.exe",
        L"ksolaunch_helper.exe",
        L"crashhandler.exe",
        L"googleupdate.exe",
        L"microsoftedgeupdate.exe",
    };
    for (const wchar_t* s : kSkip) {
        if (exeNameLower == s) return true;
    }
    if (exeNameLower.find(L"imeservice") != std::wstring::npos ||
        exeNameLower.find(L"imebroker") != std::wstring::npos ||
        exeNameLower.find(L"crashpad") != std::wstring::npos) {
        return true;
    }
    return false;
}

std::wstring NormalizeNotifyExecutablePath(const std::wstring& raw) {
    if (raw.empty()) return {};
    std::wstring s = Str::ExpandEnv(raw);
    if (!s.empty() && s.front() == L'{') {
        const size_t close = s.find(L'}');
        if (close != std::wstring::npos) {
            const std::wstring guidStr = s.substr(0, close + 1);
            const std::wstring rest = s.substr(close + 1);
            GUID kfid{};
            if (SUCCEEDED(CLSIDFromString(guidStr.c_str(), &kfid))) {
                const std::wstring base = Str::KnownFolder(kfid);
                if (!base.empty()) s = base + rest;
            }
        }
    }
    return s;
}

std::wstring ComputeTrayPinKey(const std::wstring& exePath) {
    const std::filesystem::path p(exePath);
    std::wstring stem = p.stem().wstring();
    const size_t dash = stem.find(L'-');
    if (dash != std::wstring::npos && dash >= 3 && dash + 1 < stem.size() &&
        stem[dash + 1] >= L'0' && stem[dash + 1] <= L'9') {
        stem = stem.substr(0, dash);
    }
    const std::wstring low = AppResolver::NormalizeLower(stem);
    if (low == L"douyin_tray") return L"douyin";
    if (low == L"wechat") return L"weixin";
    if (low.find(L"gameviewer") == 0) return L"gameviewer";
    if (low == L"league of legends") return L"leagueoflegends_game";
    if (low == L"leagueclientux" || low == L"leagueclient") return L"leagueoflegends_client";
    if (low == L"steamwebhelper") return L"steam";
    return low;
}

std::wstring CleanTrayFriendlyName(const std::wstring& exePath, const std::wstring& tooltip) {
    const std::filesystem::path p(exePath);
    std::wstring stem = p.stem().wstring();
    const size_t dash = stem.find(L'-');
    if (dash != std::wstring::npos && dash >= 3 && dash + 1 < stem.size() &&
        stem[dash + 1] >= L'0' && stem[dash + 1] <= L'9') {
        stem = stem.substr(0, dash);
    }
    const std::wstring lower = AppResolver::NormalizeLower(stem);
    if (lower == L"weixin" || lower == L"wechat") return L"微信";
    if (lower == L"league of legends") return L"英雄联盟 · 游戏窗口";
    if (lower == L"leagueclientux" || lower == L"leagueclient") return L"英雄联盟 · 主页";
    if (lower == L"cloudmusic") return L"网易云音乐";
    if (lower == L"qqmusic") return L"QQ音乐";
    if (lower == L"applemusic") return L"Apple Music";
    if (lower == L"clash-verge" || lower == L"clash") return L"Clash Verge";
    if (lower == L"gameviewer") return L"UU远程";
    if (lower == L"douyin_tray" || lower == L"douyin") return L"抖音";
    if (lower == L"steam" || lower == L"steamwebhelper") return L"Steam";
    if (lower == L"chrome") return L"Chrome";
    if (lower == L"antigravity") return L"Antigravity";
    if (lower == L"workbuddy") return L"WorkBuddy";
    if (lower == L"geminiapplauncher") return L"Gemini";
    if (lower == L"intelgraphicssoftware") return L"Intel 显卡";
    if (lower == L"onedrive") return L"OneDrive";
    if (lower == L"everything") return L"Everything";
    if (lower == L"listary") return L"Listary";

    // 清理首行 tooltip（保留千牛子账号「店铺名:客服名」冒号格式，仅剔除系统托盘前缀与盘符路径）
    if (!tooltip.empty()) {
        std::wstring firstLine = tooltip;
        const size_t nl = firstLine.find_first_of(L"\r\n");
        if (nl != std::wstring::npos) firstLine.resize(nl);
        for (const wchar_t* pfx : {L"系统托盘图标 ", L"System Tray Icon "}) {
            if (firstLine.rfind(pfx, 0) == 0) firstLine.erase(0, wcslen(pfx));
        }
        const bool isDrivePath = (firstLine.size() > 3 && firstLine[1] == L':' &&
                                  (firstLine[2] == L'\\' || firstLine[2] == L'/'));
        if (!firstLine.empty() && firstLine.size() <= 32 && !isDrivePath &&
            firstLine.find(L"http://") == std::wstring::npos &&
            firstLine.find(L"https://") == std::wstring::npos) {
            if (lower == L"aliworkbench" || lower == L"qianniu") {
                if (firstLine.find(L"千牛") == std::wstring::npos) {
                    return L"千牛 · " + firstLine;
                }
            }
            return firstLine;
        }
    }
    if (lower == L"aliworkbench" || lower == L"qianniu") return L"千牛工作台";
    if (lower == L"aliim" || lower == L"wangwang") return L"阿里旺旺";
    return stem.empty() ? L"后台应用" : stem;
}

void CollectFromHwnd(IUIAutomation* uia, HWND rootHwnd, bool fromOverflow,
                     std::vector<TrayIconEntry>& out) {
    if (!uia || !rootHwnd || !IsWindow(rootHwnd)) return;

    winrt::com_ptr<IUIAutomationElement> rootEl;
    if (FAILED(uia->ElementFromHandle(rootHwnd, rootEl.put())) || !rootEl) return;

    VARIANT varBtn{};
    varBtn.vt = VT_I4;
    varBtn.lVal = UIA_ButtonControlTypeId;
    winrt::com_ptr<IUIAutomationCondition> cond;
    if (FAILED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, varBtn, cond.put())) || !cond) return;

    winrt::com_ptr<IUIAutomationElementArray> found;
    if (FAILED(rootEl->FindAll(TreeScope_Descendants, cond.get(), found.put())) || !found) return;

    int count = 0;
    found->get_Length(&count);
    for (int i = 0; i < count && out.size() < 96; ++i) {
        winrt::com_ptr<IUIAutomationElement> el;
        if (FAILED(found->GetElement(i, el.put())) || !el) continue;

        BSTR bName = nullptr;
        el->get_CurrentName(&bName);
        std::wstring name = bName ? std::wstring(bName) : L"";
        if (bName) SysFreeString(bName);
        if (!IsUsefulTrayButton(name)) continue;

        BSTR bAid = nullptr;
        el->get_CurrentAutomationId(&bAid);
        std::wstring aid = bAid ? std::wstring(bAid) : L"";
        if (bAid) SysFreeString(bAid);

        if (!fromOverflow && aid.find(L"Appid:") == 0) continue;
        if (aid == L"StartButton" || aid == L"SearchButton" || aid == L"TaskViewButton" ||
            aid == L"WidgetsButton" || aid == L"SystemTrayIcon" || aid == L"ClockButton" ||
            aid == L"InnerContent" || aid == L"NotificationCenterButton" ||
            aid == L"QuickSettingsButton" || aid == L"LanguageBarButton" ||
            aid == L"PenWorkspaceButton" || aid == L"TouchKeyboardButton") {
            continue;
        }
        if (!fromOverflow && aid.empty() &&
            (name.find(L"网络 ") == 0 || name.find(L"Network ") == 0 ||
             name.find(L"扬声器") == 0 || name.find(L"Speakers") == 0 ||
             name.find(L"电池") == 0 || name.find(L"Battery") == 0 ||
             name.find(L"时钟") == 0 || name.find(L"Clock") == 0)) {
            continue;
        }

        TrayIconEntry entry;
        entry.name = std::move(name);
        entry.automationId = std::move(aid);
        el->get_CurrentBoundingRectangle(&entry.bounds);
        entry.fromOverflow = fromOverflow;

        // 保留同名不同位置的双开托盘按钮（例如双开千牛或双开客户端在托盘中的两个独立按钮！）
        bool dup = false;
        for (const auto& existing : out) {
            if (existing.name == entry.name &&
                std::abs(existing.bounds.left - entry.bounds.left) <= 4 &&
                std::abs(existing.bounds.top - entry.bounds.top) <= 4) {
                dup = true;
                break;
            }
        }
        if (!dup) out.push_back(std::move(entry));
    }
}

// 实时探测系统内拥有真实托盘回调窗口 (HWND_MESSAGE / 顶层隐藏托盘宿主窗) 的全部进程 PID 与回调句柄
std::unordered_map<DWORD, HWND> CollectLiveTrayCallbackWindows() {
    std::unordered_map<DWORD, HWND> pidToTrayHwnd;
    auto inspectHwnd = [&](HWND hwnd) {
        if (!hwnd || !IsWindow(hwnd)) return;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid <= 4) return;

        wchar_t cls[128]{};
        GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
        wchar_t title[128]{};
        InternalGetWindowText(hwnd, title, ARRAYSIZE(title));

        // 需求 7 防线：不再将任意隐藏的 WindowsForms10.Window.* 一律视作活跃托盘图标，
        // 防止并无托盘图标或已 NIM_DELETE 的 .NET 后台工具/输入法辅助窗永久残留在菜单栏！
        const bool isWpfTraySink =
            (wcscmp(cls, L"WindowMessageSink") == 0 || wcsncmp(cls, L"WPFTaskbarIcon", 14) == 0 ||
             wcsncmp(cls, L"H.NotifyIcon_", 13) == 0 ||
             (wcsncmp(cls, L"HwndWrapper[Mochi.Desktop", 25) == 0 && GetWindow(hwnd, GW_OWNER) == nullptr));
        const bool isTrayCallback =
            isWpfTraySink ||
            wcscmp(cls, L"Gemini.AppLauncher.MessageWindow") == 0 ||
            wcscmp(cls, L"ListaryRustTrayHost") == 0 ||
            (wcsstr(cls, L"Tray") != nullptr || wcsstr(cls, L"tray") != nullptr ||
             wcsstr(cls, L"NotifyIcon") != nullptr || wcsstr(cls, L"notifyicon") != nullptr ||
             wcsstr(cls, L"StatusIcon") != nullptr || wcsstr(cls, L"SysTray") != nullptr ||
             wcsstr(cls, L"TaskbarIcon") != nullptr || wcsstr(cls, L"TASKBAR") != nullptr ||
             wcscmp(cls, L"QSystemTrayIconSys") == 0 ||
             wcsstr(title, L"Tray") != nullptr || wcsstr(title, L"NotifyIcon") != nullptr ||
             _wcsicmp(title, L"CA4BDE8A-7139-44FE-96B2-9CF79E381B20") == 0);
        if (isTrayCallback && wcscmp(cls, L"Shell_TrayWnd") != 0 &&
            wcscmp(cls, L"Shell_SecondaryTrayWnd") != 0 && wcscmp(cls, L"TrayNotifyWnd") != 0) {
            if (pidToTrayHwnd.find(pid) == pidToTrayHwnd.end()) {
                pidToTrayHwnd[pid] = hwnd;
            }
        }
    };

    HWND msgChild = nullptr;
    while ((msgChild = FindWindowExW(HWND_MESSAGE, msgChild, nullptr, nullptr)) != nullptr) {
        inspectHwnd(msgChild);
    }
    struct ScanCtx {
        const std::function<void(HWND)>* fn = nullptr;
    };
    std::function<void(HWND)> fnWrap = inspectHwnd;
    ScanCtx sctx{&fnWrap};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            (*reinterpret_cast<ScanCtx*>(lp)->fn)(hwnd);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&sctx));
    return pidToTrayHwnd;
}

bool IsSolidWhitePlaceholderIcon(const IconBitmap& bmp) {
    if (bmp.Empty() || bmp.width <= 0 || bmp.height <= 0) return true;
    if (!IconExtractor::IsSuspiciousBlankWhiteIcon(bmp)) return false;
    // 区分「异常全白实心方块（不透明面积 >= 88%）」与「OneDrive/Steam/蓝牙等透明底纯白矢量图标（不透明面积通常 < 72%）」
    const size_t total = static_cast<size_t>(bmp.width) * bmp.height;
    size_t opaque = 0;
    for (size_t i = 0; i < total; ++i) {
        if (bmp.bgra[i * 4 + 3] > 64) ++opaque;
    }
    return (static_cast<float>(opaque) / static_cast<float>(std::max<size_t>(1, total))) >= 0.88f;
}

bool IsBogusHelperWindow(HWND hwnd, const std::wstring& exeNameLower, bool requireMainSizeWhenHidden) {
    if (!hwnd || !IsWindow(hwnd)) return true;

    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((style & WS_CHILD) != 0) return true;
    if ((style & WS_DISABLED) != 0) return true;
    if ((ex & WS_EX_TRANSPARENT) != 0) return true;
    if (!IsWindowVisible(hwnd) && (ex & WS_EX_NOACTIVATE) != 0) return true;

    wchar_t preCls[64]{};
    GetClassNameW(hwnd, preCls, ARRAYSIZE(preCls));
    if (game_logic::IsKnownGameWindowClass(preCls)) {
        return false;
    }

    const bool visible = IsWindowVisible(hwnd) != FALSE;
    // Listary 是纯热键搜索栏工具，无常规桌面主窗口，严禁采集其隐藏辅助窗（如 ListaryPreviewPopup）
    if (!visible && exeNameLower == L"listary.exe") return true;

    // 关键修复（专治 QQ 音乐 TXGuiFoundation、网易云 OrpheusBrowserHost、酷狗、钉钉、WPS 等关闭到托盘的隐藏主窗）：
    // 这类客户端收起到托盘时常给主窗挂隐藏 Owner 或临时加上 WS_EX_TOOLWINDOW 以藏匿 Alt+Tab；
    // 仅在窗口不可见且拥有明确的大主窗尺寸时放行，避免误杀真正隐藏主窗！
    const bool hasOwner = (GetWindow(hwnd, GW_OWNER) != nullptr);
    const bool isToolWin = ((ex & WS_EX_TOOLWINDOW) != 0 && (ex & WS_EX_APPWINDOW) == 0);
    if (visible && (hasOwner || isToolWin)) return true;
    if (!visible && (hasOwner || isToolWin)) {
        WINDOWPLACEMENT wpChk{sizeof(wpChk)};
        RECT rcChk{};
        if (GetWindowPlacement(hwnd, &wpChk)) rcChk = wpChk.rcNormalPosition;
        else if (!GetWindowRect(hwnd, &rcChk)) return true;
        if ((rcChk.right - rcChk.left) < 480 || (rcChk.bottom - rcChk.top) < 320) {
            return true;
        }
    }

    wchar_t cls[128]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (wcsncmp(cls, L"GDI+", 4) == 0 || wcscmp(cls, L"IME") == 0 || wcscmp(cls, L"MSCTFIME UI") == 0 ||
        wcscmp(cls, L"SysShadow") == 0 || wcscmp(cls, L"tooltips_class32") == 0 ||
        wcscmp(cls, L"DummyWindowClass") == 0 || wcscmp(cls, L"ToastWnd") == 0 ||
        wcscmp(cls, L"WeChatNotifyWndForPC") == 0 || wcscmp(cls, L"Chrome_WidgetWin_0") == 0 ||
        wcscmp(cls, L"Electron_NotifyIconHostWindow") == 0 || wcscmp(cls, L"Chrome_StatusTrayWindow") == 0 ||
        wcscmp(cls, L"tray_icon_app") == 0 || wcscmp(cls, L"global_hotkey_app") == 0 ||
        wcscmp(cls, L"Tao Thread Event Target") == 0 || wcscmp(cls, L"Winit Thread Event Target") == 0 ||
        wcscmp(cls, L"CrossDeviceResumeWindowClass") == 0 || wcscmp(cls, L"MS_WebcheckMonitor") == 0 ||
        wcscmp(cls, L"OperationStatusWindow") == 0 || wcscmp(cls, L"ConsoleWindowClass") == 0 ||
        wcscmp(cls, L"TRAY_CLASS") == 0 || wcscmp(cls, L"ListaryRustTrayHost") == 0 ||
        wcscmp(cls, L"Gemini.AppLauncher.MessageWindow") == 0 ||
        wcscmp(cls, L"Static") == 0 || wcscmp(cls, L"Button") == 0 || wcscmp(cls, L"Edit") == 0 ||
        wcscmp(cls, L"ComboBox") == 0 || wcscmp(cls, L"ListBox") == 0 || wcscmp(cls, L"ScrollBar") == 0 ||
        wcscmp(cls, L"SysListView32") == 0 || wcscmp(cls, L"SysTreeView32") == 0 ||
        wcscmp(cls, L"MDIClient") == 0 || wcscmp(cls, L"OleMainThreadWndClass") == 0 ||
        wcscmp(cls, L"DDEMLEvent") == 0 || wcscmp(cls, L"Message") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
        wcsncmp(cls, L"msctls_", 7) == 0 || wcsncmp(cls, L"RichEdit", 8) == 0 ||
        wcsncmp(cls, L"H.NotifyIcon_", 13) == 0 ||
        wcsstr(cls, L"TrayIconMessageWindowClass") != nullptr ||
        wcsstr(cls, L"QSystemTrayIconSys") != nullptr) {
        return true;
    }

    wchar_t title[160]{};
    InternalGetWindowText(hwnd, title, ARRAYSIZE(title));
    if (!title[0]) return true;
    if (_wcsnicmp(title, L"GDI+ Window", 11) == 0 || wcsstr(title, L"PreviewPopup") != nullptr ||
        _wcsicmp(title, L"Default IME") == 0 || _wcsicmp(title, L"MSCTFIME UI") == 0 ||
        _wcsicmp(title, L"DesktopWindowXamlSource") == 0 || wcsstr(title, L"BroadcastEventWindow") != nullptr ||
        wcsstr(title, L"TrayIconMessageWindow") != nullptr || _wcsicmp(title, L"HiddenWindow") == 0 ||
        _wcsicmp(title, L"LauncherSearchWindow") == 0 || _wcsicmp(title, L"CrossDeviceResumeWindow") == 0 ||
        _wcsicmp(title, L"MS_WebcheckMonitor") == 0 ||
        wcsstr(title, L"tgp_cross_mgs_wnd") != nullptr || wcsstr(title, L"cross_mgs") != nullptr ||
        _wcsicmp(title, L"CA4BDE8A-7139-44FE-96B2-9CF79E381B20") == 0) {
        return true;
    }

    if (!visible && requireMainSizeWhenHidden) {
        WINDOWPLACEMENT wp{sizeof(wp)};
        RECT rc{};
        if (GetWindowPlacement(hwnd, &wp)) {
            rc = wp.rcNormalPosition;
        } else if (!GetWindowRect(hwnd, &rc)) {
            return true;
        }
        const int w = rc.right - rc.left;
        const int h = rc.bottom - rc.top;
        // 兼容 PicRope 等轻量截图/贴图悬浮工具主窗（放宽下限至 140x100，仍过滤 0x0 隐藏消息窗）
        if (w < 140 || h < 100) return true;
        // 真机防线：微信 4.x 存在 175x197 隐藏辅助窗 (cls='Qt51514QWindowIcon', title='Weixin')，严禁误当成主窗！
        if (tray_wake::IsWeChatSmallAuxiliaryWindow(exeNameLower, cls, title, visible, w, h)) {
            return true;
        }
    } else if (exeNameLower == L"weixin.exe" || exeNameLower == L"wechat.exe") {
        WINDOWPLACEMENT wp{sizeof(wp)};
        RECT rc{};
        if (GetWindowPlacement(hwnd, &wp)) {
            rc = wp.rcNormalPosition;
        } else {
            GetWindowRect(hwnd, &rc);
        }
        const int w = rc.right - rc.left;
        const int h = rc.bottom - rc.top;
        if (tray_wake::IsWeChatSmallAuxiliaryWindow(exeNameLower, cls, title, visible, w, h)) {
            return true;
        }
    }
    return false;
}

// 实时跨多进程查找目标后台应用的最佳主窗口（strictPidOnly=true 时严格限定 hintPid，用于微信/千牛多开隔离）：
HWND FindBestAppMainWindow(const std::wstring& exePath, DWORD hintPid, const std::wstring& preferredTitle = {},
                           bool allowHidden = false, bool strictPidOnly = false) {
    std::wstring targetNameLower =
        AppResolver::NormalizeLower(std::filesystem::path(exePath).filename().wstring());
    if (targetNameLower == L"qqsclauncher.exe" || targetNameLower == L"qqlauncher.exe") {
        targetNameLower = L"qq.exe";
    } else if (targetNameLower == L"timsclauncher.exe") {
        targetNameLower = L"tim.exe";
    }
    const std::wstring prefTitleLower = AppResolver::NormalizeLower(preferredTitle);

    std::unordered_set<DWORD> familyPids;
    if (hintPid != 0) familyPids.insert(hintPid);

    if (!strictPidOnly || familyPids.empty()) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe{sizeof(pe)};
            if (Process32FirstW(snap, &pe)) {
                do {
                    if (pe.th32ProcessID <= 4) continue;
                    const std::wstring nmLow = AppResolver::NormalizeLower(pe.szExeFile);
                    bool match = false;
                    if (!targetNameLower.empty() && nmLow == targetNameLower) {
                        match = true;
                    } else if ((targetNameLower == L"douyin_tray.exe" || targetNameLower == L"douyin.exe") &&
                               (nmLow == L"douyin.exe" || nmLow == L"douyin_tray.exe")) {
                        match = true;
                    } else if ((targetNameLower == L"weixin.exe" && nmLow == L"wechat.exe") ||
                               (targetNameLower == L"wechat.exe" && nmLow == L"weixin.exe")) {
                        match = true;
                    } else if ((targetNameLower == L"aliworkbench.exe" || targetNameLower == L"qianniu.exe" ||
                                targetNameLower == L"aliim.exe") &&
                               (nmLow == L"aliworkbench.exe" || nmLow == L"qianniu.exe" || nmLow == L"aliim.exe")) {
                        match = true;
                    }
                    if (match) familyPids.insert(pe.th32ProcessID);
                } while (Process32NextW(snap, &pe));
            }
            CloseHandle(snap);
        }
    }
    if (familyPids.empty()) return nullptr;

    struct SearchCtx {
        const std::unordered_set<DWORD>* pids = nullptr;
        DWORD hintPid = 0;
        std::wstring exeNameLower;
        std::wstring prefTitleLower;
        bool allowHidden = false;
        HWND bestHwnd = nullptr;
        int bestScore = -1;
    } ctx{&familyPids, hintPid, targetNameLower, prefTitleLower, allowHidden, nullptr, -1};

    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<SearchCtx*>(lp);
            const bool vis = IsWindowVisible(hwnd) != FALSE;
            if (!vis && !c->allowHidden) return TRUE;

            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid == 0 || c->pids->find(pid) == c->pids->end()) return TRUE;
            if (IsBogusHelperWindow(hwnd, c->exeNameLower, true)) return TRUE;

            int score = 0;
            if (vis) {
                DWORD cloaked = 0;
                const bool isCloaked =
                    SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
                    cloaked != 0;
                if (isCloaked && !c->allowHidden) return TRUE;
                if (!isCloaked) {
                    score = IsIconic(hwnd) ? 80 : 100;
                } else {
                    score = 50;
                }
            } else {
                score = 65;
            }

            if (c->hintPid != 0 && pid == c->hintPid) {
                score += 35;
            }

            wchar_t cls[96]{};
            GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
            wchar_t title[160]{};
            InternalGetWindowText(hwnd, title, ARRAYSIZE(title));
            if (title[0] && !c->prefTitleLower.empty()) {
                const std::wstring tLow = AppResolver::NormalizeLower(title);
                if (tLow == c->prefTitleLower) score += 55;
                else if (tLow.find(c->prefTitleLower) != std::wstring::npos) score += 30;
            }
            if (c->exeNameLower == L"weixin.exe" || c->exeNameLower == L"wechat.exe") {
                WINDOWPLACEMENT wxWp{sizeof(wxWp)};
                RECT wxRc{};
                if (GetWindowPlacement(hwnd, &wxWp)) wxRc = wxWp.rcNormalPosition;
                else GetWindowRect(hwnd, &wxRc);
                const int wxW = wxRc.right - wxRc.left;
                const int wxH = wxRc.bottom - wxRc.top;
                if (tray_wake::IsWeChatSmallAuxiliaryWindow(c->exeNameLower, cls, title, vis, wxW, wxH)) {
                    return TRUE;
                }
                if (wcscmp(cls, L"WeChatMainWndForPC") == 0 || wcscmp(cls, L"mmui::MainWindow") == 0 ||
                    wcscmp(title, L"微信") == 0 || wcscmp(title, L"WeChat") == 0 ||
                    wcscmp(title, L"微信测试版") == 0) {
                    score += (wxW >= 420 && wxH >= 320) ? 155 : 90;
                } else if (wcscmp(title, L"Weixin") == 0) {
                    score += (wxW >= 420 && wxH >= 320) ? 65 : -80;
                } else if (wcsstr(title, L"登录") != nullptr) {
                    score -= 80;
                }
            } else if (c->exeNameLower == L"qq.exe" || c->exeNameLower == L"tim.exe") {
                // NTQQ 9.9 (Chrome_WidgetWin_1) 与经典 QQ/TIM (TXGuiFoundation) 主面板标题精确为 "QQ" 或 "TIM"
                if (wcscmp(title, L"QQ") == 0 || wcscmp(title, L"TIM") == 0) {
                    score += 140;
                } else if (wcsstr(title, L"登录") != nullptr) {
                    score -= 60;
                }
            } else if (c->exeNameLower == L"aliworkbench.exe" || c->exeNameLower == L"qianniu.exe" ||
                       c->exeNameLower == L"aliim.exe") {
                if (wcscmp(cls, L"StandardFrame") == 0 || wcsstr(title, L"千牛") != nullptr ||
                    wcsstr(title, L"工作台") != nullptr || wcsstr(title, L"接待") != nullptr) {
                    score += 110;
                }
            } else if (c->exeNameLower == L"qqmusic.exe") {
                if (wcsstr(title, L"歌词") != nullptr || wcsstr(title, L"迷你") != nullptr ||
                    wcsstr(title, L"浮窗") != nullptr) {
                    score -= 120;
                } else if (wcscmp(cls, L"TXGuiFoundation") == 0 || wcsstr(title, L"QQ音乐") != nullptr ||
                           wcsstr(title, L"QQMusic") != nullptr) {
                    score += 130;
                }
            } else if (c->exeNameLower == L"cloudmusic.exe") {
                if (wcscmp(cls, L"OrpheusBrowserHost") == 0 || wcsstr(title, L"网易云音乐") != nullptr) {
                    score += 130;
                } else if (wcsstr(title, L"歌词") != nullptr || wcsstr(title, L"迷你") != nullptr) {
                    score -= 120;
                }
            } else if (c->exeNameLower == L"wegame.exe") {
                if (wcscmp(cls, L"CefTopWindow") == 0 || _wcsicmp(title, L"WeGame") == 0) {
                    score += 155;
                } else if (wcsstr(title, L"悬浮") != nullptr || wcsstr(title, L"迷你") != nullptr) {
                    score -= 120;
                } else {
                    score -= 40;
                }
            } else if (c->exeNameLower == L"league of legends.exe") {
                if (wcscmp(cls, L"RiotWindowClass") == 0) {
                    score += 220;
                }
            } else if (c->exeNameLower == L"leagueclientux.exe" || c->exeNameLower == L"leagueclient.exe") {
                if (wcscmp(cls, L"RCLIENT") == 0 || _wcsicmp(title, L"League of Legends") == 0) {
                    score += 180;
                }
            } else if (c->exeNameLower == L"kugou.exe" || c->exeNameLower == L"kwmusic.exe" ||
                       c->exeNameLower == L"kuwomusic.exe" || c->exeNameLower == L"sodamusic.exe" ||
                       c->exeNameLower == L"qishui.exe" || c->exeNameLower == L"dingtalk.exe" ||
                       c->exeNameLower == L"feishu.exe" || c->exeNameLower == L"wxwork.exe" ||
                       c->exeNameLower == L"wps.exe" || c->exeNameLower == L"baidunetdisk.exe" ||
                       c->exeNameLower == L"doubao.exe") {
                if (wcsstr(title, L"歌词") != nullptr || wcsstr(title, L"悬浮") != nullptr ||
                    wcsstr(title, L"迷你") != nullptr) {
                    score -= 100;
                } else {
                    score += 60;
                }
            }

            // 给具备常规主窗口框架样式或现代 GUI 宿主类名的真实主窗加分，避免误选隐藏辅助壳窗
            const LONG_PTR winStyle = GetWindowLongPtrW(hwnd, GWL_STYLE);
            if ((winStyle & (WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) != 0 ||
                wcscmp(cls, L"Chrome_WidgetWin_1") == 0 || wcscmp(cls, L"CefTopWindow") == 0 ||
                wcsncmp(cls, L"Qt", 2) == 0) {
                score += 25;
            }

            WINDOWPLACEMENT wp{sizeof(wp)};
            if (GetWindowPlacement(hwnd, &wp) && (wp.rcNormalPosition.right - wp.rcNormalPosition.left) >= 280 &&
                (wp.rcNormalPosition.bottom - wp.rcNormalPosition.top) >= 320) {
                score += 15;
            }
            if (score > c->bestScore) {
                c->bestScore = score;
                c->bestHwnd = hwnd;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    return ctx.bestHwnd;
}

// 若应用为辅助托盘守护进程或快捷方式启动器（如 douyin_tray.exe / QQScLauncher.exe），映射到真正的主程序！
std::wstring ResolveLaunchableMainExe(const std::wstring& exePath) {
    if (exePath.empty()) return {};
    const std::filesystem::path p(exePath);
    const std::wstring fnLow = AppResolver::NormalizeLower(p.filename().wstring());
    if (fnLow == L"douyin_tray.exe" || fnLow == L"douyin_guard.exe" || fnLow == L"douyin_widget.exe") {
        const std::filesystem::path cand0 = p.parent_path() / L"douyin.exe";
        const std::filesystem::path cand1 = p.parent_path().parent_path() / L"douyin.exe";
        const std::filesystem::path cand2 = p.parent_path().parent_path().parent_path() / L"douyin.exe";
        std::error_code ec;
        if (std::filesystem::exists(cand0, ec)) return cand0.wstring();
        if (std::filesystem::exists(cand1, ec)) return cand1.wstring();
        if (std::filesystem::exists(cand2, ec)) return cand2.wstring();
        return {};
    }
    if (fnLow == L"qqsclauncher.exe" || fnLow == L"qqlauncher.exe") {
        const std::filesystem::path cand0 = p.parent_path() / L"QQ.exe";
        std::error_code ec;
        if (std::filesystem::exists(cand0, ec)) return cand0.wstring();
    }
    if (fnLow == L"steamwebhelper.exe") {
        const std::wstring steamMain = tray_wake::NormalizeSteamExePath(exePath);
        std::error_code ec;
        if (steamMain != exePath && std::filesystem::exists(steamMain, ec)) return steamMain;
    }
    if (fnLow == L"windhawk.exe") {
        const std::wstring whMain = tray_wake::NormalizeWindhawkExePath(exePath);
        std::error_code ec;
        if (whMain != exePath && std::filesystem::exists(whMain, ec)) return whMain;
    }
    if (const std::wstring main360 = tray_wake::Resolve360MainExeName(fnLow); !main360.empty()) {
        std::error_code ec;
        for (const auto& baseDir : {p.parent_path(), p.parent_path().parent_path(),
                                    p.parent_path().parent_path().parent_path()}) {
            if (baseDir.empty()) continue;
            const std::filesystem::path cand = baseDir / main360;
            if (std::filesystem::exists(cand, ec)) return cand.wstring();
        }
    }
    if (fnLow == L"wpscloudsvr.exe" || fnLow == L"wpsupdate.exe" || fnLow == L"wpsnotify.exe") {
        std::error_code ec;
        for (const auto& baseDir : {p.parent_path(), p.parent_path().parent_path(),
                                    p.parent_path().parent_path().parent_path()}) {
            if (baseDir.empty()) continue;
            if (std::filesystem::exists(baseDir / L"ksolaunch.exe", ec)) {
                return (baseDir / L"ksolaunch.exe").wstring();
            }
            if (std::filesystem::exists(baseDir / L"wps.exe", ec)) {
                return (baseDir / L"wps.exe").wstring();
            }
        }
    }
    return exePath;
}

DWORD QueryProcessIntegrityLevel(HANDLE hProc) {
    if (!hProc) return 0;
    HANDLE hTok = nullptr;
    if (!OpenProcessToken(hProc, TOKEN_QUERY, &hTok) || !hTok) return 0;
    DWORD len = 0;
    GetTokenInformation(hTok, TokenIntegrityLevel, nullptr, 0, &len);
    DWORD il = 0;
    if (len > 0) {
        std::vector<uint8_t> buf(len);
        auto* til = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf.data());
        if (GetTokenInformation(hTok, TokenIntegrityLevel, til, len, &len) && til->Label.Sid) {
            const DWORD subCnt = *GetSidSubAuthorityCount(til->Label.Sid);
            if (subCnt > 0) {
                il = *GetSidSubAuthority(til->Label.Sid, subCnt - 1);
            }
        }
    }
    CloseHandle(hTok);
    return il;
}

void EnableCurrentProcessImpersonatePrivilege() {
    HANDLE hTok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hTok) || !hTok) return;
    TOKEN_PRIVILEGES tp{};
    if (LookupPrivilegeValueW(nullptr, SE_IMPERSONATE_NAME, &tp.Privileges[0].Luid)) {
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(hTok, FALSE, &tp, sizeof(tp), nullptr, nullptr);
    }
    CloseHandle(hTok);
}

// 使用与桌面 Shell (explorer.exe) 一致的令牌和正确安装目录拉起单实例应用
bool LaunchDeElevatedViaExplorerToken(const std::wstring& exePath, const std::wstring& extraArgs = {}) {
    const std::wstring target = ResolveLaunchableMainExe(exePath);
    if (target.empty()) return false;
    const std::wstring workDir = Str::ParentDirectory(target);
    const std::wstring fullCmd =
        extraArgs.empty() ? (L"\"" + target + L"\"") : (L"\"" + target + L"\" " + extraArgs);

    HWND shellHwnd = GetShellWindow();
    DWORD shellPid = 0;
    if (shellHwnd) GetWindowThreadProcessId(shellHwnd, &shellPid);
    if (shellPid != 0) {
        if (HANDLE hProc = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, shellPid)) {
            const DWORD selfIl = QueryProcessIntegrityLevel(GetCurrentProcess());
            const DWORD shellIl = QueryProcessIntegrityLevel(hProc);
            if (selfIl > shellIl && shellIl != 0) {
                EnableCurrentProcessImpersonatePrivilege();
                HANDLE hTok = nullptr;
                if (OpenProcessToken(hProc, TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_QUERY, &hTok) && hTok) {
                    HANDLE hDup = nullptr;
                    if (DuplicateTokenEx(hTok, MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenPrimary,
                                         &hDup) &&
                        hDup) {
                        STARTUPINFOW si{sizeof(si)};
                        PROCESS_INFORMATION pi{};
                        std::wstring cmd = fullCmd;
                        if (CreateProcessWithTokenW(hDup, LOGON_WITH_PROFILE, target.c_str(), cmd.data(), 0,
                                                    nullptr, workDir.empty() ? nullptr : workDir.c_str(), &si,
                                                    &pi)) {
                            CloseHandle(pi.hThread);
                            CloseHandle(pi.hProcess);
                            CloseHandle(hDup);
                            CloseHandle(hTok);
                            CloseHandle(hProc);
                            return true;
                        }
                        CloseHandle(hDup);
                    }
                    CloseHandle(hTok);
                }
            }
            CloseHandle(hProc);
        }
    }

    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    std::wstring cmd = fullCmd;
    if (CreateProcessW(target.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                       workDir.empty() ? nullptr : workDir.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return true;
    }

    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpFile = target.c_str();
    sei.lpParameters = extraArgs.empty() ? nullptr : extraArgs.c_str();
    sei.lpDirectory = workDir.empty() ? nullptr : workDir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

bool TryInvokeInHwnd(IUIAutomation* uia, HWND rootHwnd, const std::wstring& targetName) {
    if (!uia || !rootHwnd || !IsWindow(rootHwnd) || targetName.empty()) return false;

    winrt::com_ptr<IUIAutomationElement> rootEl;
    if (FAILED(uia->ElementFromHandle(rootHwnd, rootEl.put())) || !rootEl) return false;

    auto tryTriggerElement = [](IUIAutomationElement* el) -> bool {
        if (!el) return false;
        winrt::com_ptr<IUIAutomationInvokePattern> inv;
        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(inv.put()))) && inv) {
            return SUCCEEDED(inv->Invoke());
        }
        return false;
    };

    // 1. 精确名称匹配
    VARIANT varName{};
    varName.vt = VT_BSTR;
    varName.bstrVal = SysAllocString(targetName.c_str());
    winrt::com_ptr<IUIAutomationCondition> cond;
    const HRESULT hr = uia->CreatePropertyCondition(UIA_NamePropertyId, varName, cond.put());
    SysFreeString(varName.bstrVal);
    if (SUCCEEDED(hr) && cond) {
        winrt::com_ptr<IUIAutomationElement> el;
        if (SUCCEEDED(rootEl->FindFirst(TreeScope_Descendants, cond.get(), el.put())) && el) {
            if (tryTriggerElement(el.get())) return true;
        }
    }

    // 2. 安全子串匹配（仅在真实托盘容器内部匹配，严禁命中关闭/退出按钮）
    const std::wstring targetLower = AppResolver::NormalizeLower(targetName);
    if (targetLower.size() < 2) return false;

    VARIANT varBtn{};
    varBtn.vt = VT_I4;
    varBtn.lVal = UIA_ButtonControlTypeId;
    winrt::com_ptr<IUIAutomationCondition> btnCond;
    if (SUCCEEDED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, varBtn, btnCond.put())) && btnCond) {
        winrt::com_ptr<IUIAutomationElementArray> arr;
        if (SUCCEEDED(rootEl->FindAll(TreeScope_Descendants, btnCond.get(), arr.put())) && arr) {
            int count = 0;
            arr->get_Length(&count);
            for (int i = 0; i < count && i < 96; ++i) {
                winrt::com_ptr<IUIAutomationElement> item;
                if (FAILED(arr->GetElement(i, item.put())) || !item) continue;
                BSTR bName = nullptr;
                item->get_CurrentName(&bName);
                std::wstring nm = bName ? std::wstring(bName) : L"";
                if (bName) SysFreeString(bName);
                if (nm.empty()) continue;
                const std::wstring nmLower = AppResolver::NormalizeLower(nm);
                if (nmLower.find(L"关闭") != std::wstring::npos || nmLower.find(L"退出") != std::wstring::npos ||
                    nmLower.find(L"close") != std::wstring::npos || nmLower.find(L"quit") != std::wstring::npos) {
                    continue;
                }
                if (nmLower.find(targetLower) != std::wstring::npos) {
                    if (tryTriggerElement(item.get())) return true;
                }
            }
        }
    }
    return false;
}

}  // namespace

IconBitmap TrayBridge::MakeMonochromeMenuIcon(const IconBitmap& src, bool pureWhite) {
    if (src.Empty() || src.width <= 0 || src.height <= 0) return {};

    const int w = src.width;
    const int h = src.height;
    const size_t total = static_cast<size_t>(w) * h;

    size_t opaqueCount = 0;
    double borderR = 0.0, borderG = 0.0, borderB = 0.0;
    size_t borderSamples = 0;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4;
            const uint8_t a = src.bgra[idx + 3];
            if (a > 40) {
                ++opaqueCount;
                const float nx = std::fabs((x + 0.5f) / w - 0.5f) * 2.0f;
                const float ny = std::fabs((y + 0.5f) / h - 0.5f) * 2.0f;
                const float edgeDist = std::max(nx, ny);
                if (edgeDist >= 0.62f && edgeDist <= 0.84f && a > 180) {
                    const float invA = 255.0f / static_cast<float>(a);
                    borderB += src.bgra[idx + 0] * invA;
                    borderG += src.bgra[idx + 1] * invA;
                    borderR += src.bgra[idx + 2] * invA;
                    ++borderSamples;
                }
            }
        }
    }

    const float coverage = static_cast<float>(opaqueCount) / static_cast<float>(total);
    const bool solidPlateIcon = (coverage > 0.64f && borderSamples > 8);
    const float bgR = solidPlateIcon ? static_cast<float>(borderR / borderSamples) : 0.0f;
    const float bgG = solidPlateIcon ? static_cast<float>(borderG / borderSamples) : 0.0f;
    const float bgB = solidPlateIcon ? static_cast<float>(borderB / borderSamples) : 0.0f;

    const uint8_t fgR = pureWhite ? 250 : 24;
    const uint8_t fgG = pureWhite ? 251 : 25;
    const uint8_t fgB = pureWhite ? 255 : 30;

    IconBitmap out;
    out.width = w;
    out.height = h;
    out.bgra.resize(total * 4, 0);

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4;
            const uint8_t a = src.bgra[idx + 3];
            if (a < 12) continue;

            float maskAlpha = 0.0f;
            if (!solidPlateIcon) {
                maskAlpha = (static_cast<float>(a) / 255.0f) * 0.96f;
            } else {
                const float invA = 255.0f / static_cast<float>(std::max<uint8_t>(a, 1));
                const float r = src.bgra[idx + 2] * invA;
                const float g = src.bgra[idx + 1] * invA;
                const float b = src.bgra[idx + 0] * invA;
                const float colorDist =
                    std::sqrt((r - bgR) * (r - bgR) + (g - bgG) * (g - bgG) + (b - bgB) * (b - bgB)) /
                    255.0f;

                bool isRim = false;
                if (x > 1 && x + 2 < w && y > 1 && y + 2 < h && a > 140) {
                    const uint8_t aL = src.bgra[(static_cast<size_t>(y) * w + (x - 2)) * 4 + 3];
                    const uint8_t aR = src.bgra[(static_cast<size_t>(y) * w + (x + 2)) * 4 + 3];
                    const uint8_t aU = src.bgra[(static_cast<size_t>(y - 2) * w + x) * 4 + 3];
                    const uint8_t aD = src.bgra[(static_cast<size_t>(y + 2) * w + x) * 4 + 3];
                    if (aL < 60 || aR < 60 || aU < 60 || aD < 60) isRim = true;
                }

                const float glyphAlpha = mathx::Clamp((colorDist - 0.14f) * 2.6f, 0.0f, 1.0f);
                maskAlpha = isRim ? std::max(glyphAlpha, 0.78f * (a / 255.0f))
                                  : (glyphAlpha * (a / 255.0f));
            }

            const uint8_t outA = static_cast<uint8_t>(std::lround(mathx::Clamp(maskAlpha, 0.0f, 1.0f) * 255.0f));
            if (outA == 0) continue;
            out.bgra[idx + 0] = static_cast<uint8_t>((static_cast<int>(fgB) * outA) / 255);
            out.bgra[idx + 1] = static_cast<uint8_t>((static_cast<int>(fgG) * outA) / 255);
            out.bgra[idx + 2] = static_cast<uint8_t>((static_cast<int>(fgR) * outA) / 255);
            out.bgra[idx + 3] = outA;
        }
    }
    return out;
}

// 当某托盘应用的 exe 图标提取失败或为全白占位块时，生成精致的蓝灰圆角回退徽章，绝不把真实托盘软件静默丢弃！
IconBitmap RenderGenericTrayFallbackIcon(const std::wstring& appName, int sizePx) {
    IconBitmap out;
    out.width = sizePx;
    out.height = sizePx;
    out.bgra.assign(static_cast<size_t>(sizePx) * sizePx * 4, 0);
    // 根据名称确定柔和的 macOS 风格渐变色相
    uint32_t h = 2166136261u;
    for (wchar_t ch : appName) {
        h ^= static_cast<uint32_t>(ch);
        h *= 16777619u;
    }
    static constexpr uint8_t kPal[][3] = {
        {64, 156, 255},  {88, 196, 132}, {154, 118, 255},
        {255, 148, 72},  {64, 198, 214}, {238, 108, 156},
    };
    const auto& rgb = kPal[h % std::size(kPal)];
    const float half = sizePx * 0.5f;
    const float pad = sizePx * 0.08f;
    const float boxHalf = half - pad;
    const float rad = sizePx * 0.24f;
    for (int y = 0; y < sizePx; ++y) {
        for (int x = 0; x < sizePx; ++x) {
            const float dx = std::fabs(x + 0.5f - half) - (boxHalf - rad);
            const float dy = std::fabs(y + 0.5f - half) - (boxHalf - rad);
            const float ox = std::max(dx, 0.0f);
            const float oy = std::max(dy, 0.0f);
            const float sdf = std::sqrt(ox * ox + oy * oy) + std::min(std::max(dx, dy), 0.0f) - rad;
            const float cov = mathx::Clamp(0.5f - sdf, 0.0f, 1.0f);
            if (cov <= 0.001f) continue;
            // 中间画一个精致的洁白圆点/环状标识
            const float distC = std::hypot(x + 0.5f - half, y + 0.5f - half);
            const float ringCov = mathx::Clamp(1.0f - std::fabs(distC - sizePx * 0.19f) / (sizePx * 0.055f), 0.0f, 1.0f);
            const float grad = 1.0f - 0.18f * (static_cast<float>(y) / static_cast<float>(sizePx));
            const float r = std::clamp(rgb[0] * grad * (1.0f - ringCov * 0.85f) + 255.0f * (ringCov * 0.85f), 0.0f, 255.0f);
            const float g = std::clamp(rgb[1] * grad * (1.0f - ringCov * 0.85f) + 255.0f * (ringCov * 0.85f), 0.0f, 255.0f);
            const float b = std::clamp(rgb[2] * grad * (1.0f - ringCov * 0.85f) + 255.0f * (ringCov * 0.85f), 0.0f, 255.0f);
            const auto a = static_cast<uint8_t>(std::lround(cov * 255.0f));
            const size_t idx = (static_cast<size_t>(y) * sizePx + x) * 4;
            out.bgra[idx + 0] = static_cast<uint8_t>((static_cast<int>(b) * a) / 255);
            out.bgra[idx + 1] = static_cast<uint8_t>((static_cast<int>(g) * a) / 255);
            out.bgra[idx + 2] = static_cast<uint8_t>((static_cast<int>(r) * a) / 255);
            out.bgra[idx + 3] = a;
        }
    }
    return out;
}

bool IsMultiProcNonTrayBrowser(const std::wstring& fileNameLower) {
    return fileNameLower == L"chrome.exe" || fileNameLower == L"msedge.exe" ||
           fileNameLower == L"firefox.exe" || fileNameLower == L"brave.exe" ||
           fileNameLower == L"opera.exe" || fileNameLower == L"code.exe" ||
           fileNameLower == L"windowsterminal.exe" || fileNameLower == L"cmd.exe" ||
           fileNameLower == L"powershell.exe" || fileNameLower == L"pwsh.exe" ||
           fileNameLower == L"explorer.exe";
}

bool ProcessGroupHasVisibleRegularWindow(const std::vector<DWORD>& pids) {
    if (pids.empty()) return false;
    struct VisCtx {
        const std::vector<DWORD>* pids = nullptr;
        bool hasVisible = false;
    } ctx{&pids, false};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<VisCtx*>(lp);
            if (!IsWindowVisible(hwnd)) return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (std::find(c->pids->begin(), c->pids->end(), pid) == c->pids->end()) return TRUE;
            if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;
            const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if ((ex & WS_EX_TOOLWINDOW) != 0) return TRUE;
            DWORD cloaked = 0;
            if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
                return TRUE;
            }
            RECT rc{};
            if (GetWindowRect(hwnd, &rc) && (rc.right - rc.left) >= 160 && (rc.bottom - rc.top) >= 100) {
                c->hasVisible = true;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.hasVisible;
}

// 单次亚毫秒扫描当前会话内拥有任意存活窗口（含 HWND_MESSAGE 隐藏消息宿主窗，排除纯 IME/GDI+ 壳窗口）的 PID 集合：
// 用于精准放行注册在 NotifyIconSettings 中但位于 Win11 折叠溢出区 (IsPromoted==0) 的真实后台应用（如 Tauri/Flutter/Electron/自定义类），
// 同时杜绝零窗口后台守护服务残留上榜！
std::unordered_set<DWORD> CollectPidsWithAnyLiveSessionWindow() {
    std::unordered_set<DWORD> pids;
    auto recordHwnd = [&](HWND h) {
        if (!h || !IsWindow(h)) return;
        wchar_t cls[96]{};
        GetClassNameW(h, cls, ARRAYSIZE(cls));
        if (wcscmp(cls, L"IME") == 0 || wcscmp(cls, L"MSCTFIME UI") == 0 ||
            wcsncmp(cls, L"GDI+ Hook", 9) == 0) {
            return;
        }
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid > 4) pids.insert(pid);
    };
    HWND msgChild = nullptr;
    while ((msgChild = FindWindowExW(HWND_MESSAGE, msgChild, nullptr, nullptr)) != nullptr) {
        recordHwnd(msgChild);
    }
    struct LiveWinCtx {
        std::unordered_set<DWORD>* out = nullptr;
    } ctx{&pids};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            if (!h || !IsWindow(h)) return TRUE;
            wchar_t cls[96]{};
            GetClassNameW(h, cls, ARRAYSIZE(cls));
            if (wcscmp(cls, L"IME") == 0 || wcscmp(cls, L"MSCTFIME UI") == 0 ||
                wcsncmp(cls, L"GDI+ Hook", 9) == 0) {
                return TRUE;
            }
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid > 4) reinterpret_cast<LiveWinCtx*>(lp)->out->insert(pid);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return pids;
}

std::vector<BackgroundTrayApp> TrayBridge::EnumerateBackgroundApps(size_t maxCount, bool forceRefresh) {
    struct ProcGroup {
        DWORD primaryPid = 0;
        std::vector<DWORD> pids;
        std::wstring exePath;
        std::wstring nameLower;
    };
    std::unordered_map<std::wstring, ProcGroup> runningByPath;
    std::unordered_map<std::wstring, ProcGroup> runningByName;
    std::unordered_map<DWORD, std::wstring> pidToExePath;
    std::unordered_map<DWORD, std::wstring> pidToNameLower;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID <= 4) continue;
                const std::wstring nameLower = AppResolver::NormalizeLower(pe.szExeFile);
                if (IsSystemNoiseProcess(nameLower)) continue;

                std::wstring fullPath = workarea_logic::QueryProcessImagePathSafe(pe.th32ProcessID);
                if (!fullPath.empty() && fullPath.find_first_of(L"\\/") == std::wstring::npos) {
                    fullPath.clear();
                }

                if (!fullPath.empty()) {
                    const std::wstring pathLower = AppResolver::NormalizeLower(fullPath);
                    if (pathLower.find(L"\\windows\\system32\\") != std::wstring::npos ||
                        pathLower.find(L"\\windows\\syswow64\\") != std::wstring::npos ||
                        pathLower.find(L"\\windows\\systemapps\\") != std::wstring::npos ||
                        pathLower.find(L"\\windows\\immersivecontrolpanel\\") != std::wstring::npos) {
                        continue;
                    }
                    pidToExePath[pe.th32ProcessID] = fullPath;
                    auto& pgPath = runningByPath[pathLower];
                    if (pgPath.primaryPid == 0) {
                        pgPath.primaryPid = pe.th32ProcessID;
                        pgPath.exePath = fullPath;
                        pgPath.nameLower = nameLower;
                    }
                    pgPath.pids.push_back(pe.th32ProcessID);
                }

                pidToNameLower[pe.th32ProcessID] = nameLower;
                auto& pgName = runningByName[nameLower];
                if (pgName.primaryPid == 0) {
                    pgName.primaryPid = pe.th32ProcessID;
                    pgName.nameLower = nameLower;
                }
                if (pgName.exePath.empty() && !fullPath.empty()) {
                    pgName.exePath = fullPath;
                }
                pgName.pids.push_back(pe.th32ProcessID);
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

    auto mergeFamily = [&](const wchar_t* a, const wchar_t* b) {
        auto itA = runningByName.find(a);
        auto itB = runningByName.find(b);
        if (itA != runningByName.end() && itB != runningByName.end()) {
            for (DWORD p : itB->second.pids) {
                if (std::find(itA->second.pids.begin(), itA->second.pids.end(), p) == itA->second.pids.end()) {
                    itA->second.pids.push_back(p);
                }
            }
            for (DWORD p : itA->second.pids) {
                if (std::find(itB->second.pids.begin(), itB->second.pids.end(), p) == itB->second.pids.end()) {
                    itB->second.pids.push_back(p);
                }
            }
        }
    };
    mergeFamily(L"weixin.exe", L"wechat.exe");
    mergeFamily(L"douyin_tray.exe", L"douyin.exe");
    mergeFamily(L"aliworkbench.exe", L"qianniu.exe");
    mergeFamily(L"aliworkbench.exe", L"aliim.exe");
    mergeFamily(L"geminiapplauncher.exe", L"gemini.exe");
    mergeFamily(L"listary.exe", L"listaryservice.exe");
    mergeFamily(L"steam.exe", L"steamwebhelper.exe");

    // 实时采集系统内真正存活的托盘回调窗口与会话存活窗口属主集合（零跨进程侵入、亚毫秒完成）
    const auto liveTrayCallbackByPid = CollectLiveTrayCallbackWindows();
    const auto pidsWithLiveWindow = CollectPidsWithAnyLiveSessionWindow();
    auto groupHasLiveTrayCallback = [&](const ProcGroup& pg, HWND* outCb = nullptr) -> bool {
        for (DWORD p : pg.pids) {
            auto it = liveTrayCallbackByPid.find(p);
            if (it != liveTrayCallbackByPid.end()) {
                if (outCb) *outCb = it->second;
                return true;
            }
        }
        return false;
    };
    auto groupOwnsAnyLiveWindow = [&](const ProcGroup& pg) -> bool {
        for (DWORD p : pg.pids) {
            if (pidsWithLiveWindow.find(p) != pidsWithLiveWindow.end()) return true;
        }
        return false;
    };

    // 低频（8秒缓存）枚举原生托盘与溢出区按钮名称（覆盖 TrayNotifyWnd / NotifyIconOverflowWindow / TopLevelWindowForOverflowXamlIsland），
    // 由于 UIA 仅向 explorer.exe 的托盘容器读取按钮 Name，不会向微信/CEF 主窗口发 WM_GETOBJECT，同时保证自定义托盘软件 100% 同步显示！
    static std::mutex s_uiaCacheMutex;
    static ULONGLONG s_lastUiaTickMs = 0;
    static std::vector<TrayIconEntry> s_cachedUiaIcons;
    std::vector<TrayIconEntry> uiaIconsSnapshot;
    {
        std::lock_guard<std::mutex> ulk(s_uiaCacheMutex);
        const ULONGLONG nowTick = GetTickCount64();
        if (forceRefresh || s_cachedUiaIcons.empty() || nowTick - s_lastUiaTickMs >= 3000) {
            s_lastUiaTickMs = nowTick;
            s_cachedUiaIcons = EnumerateTrayIcons();
        }
        uiaIconsSnapshot = s_cachedUiaIcons;
    }

    std::vector<BackgroundTrayApp> result;
    std::unordered_set<std::wstring> seenKeys;
    std::unordered_set<std::wstring> seenPinKeys;
    std::unordered_set<std::wstring> seenFriendlyNames;

    auto populateAppIcons = [&](BackgroundTrayApp& app, const std::wstring& cacheKey,
                                const std::wstring& resolvedExe, bool isWeChat,
                                const std::vector<uint8_t>& iconSnapPng) -> bool {
        const bool isClash = (app.pinKey == L"clash-verge" || app.pinKey == L"clash" ||
                              app.pinKey == L"flclash" || app.pinKey == L"mihomo-party");
        const bool isV2ray = (app.pinKey == L"v2rayn");
        app.proxyActive = (isClash || isV2ray) ? QueryLiveProxyActiveState(app.pinKey, app.exePath) : false;

        const uint64_t snapHash =
            !iconSnapPng.empty() ? ComputeByteHash64(iconSnapPng.data(), iconSnapPng.size()) : 0;

        std::lock_guard<std::mutex> lock(g_iconCacheMutex);
        auto cIt = g_bgIconCache.find(cacheKey);
        uint64_t nextRevision = 1;
        const bool snapChanged =
            (cIt != g_bgIconCache.end() && snapHash != 0 && cIt->second.snapHash != snapHash);
        const bool retryFallback =
            (cIt != g_bgIconCache.end() && cIt->second.isGenericFallback &&
             (snapHash != 0 || (app.mainHwnd && IsWindow(app.mainHwnd))));
        if (cIt != g_bgIconCache.end() && (cIt->second.color.Empty() || snapChanged || retryFallback)) {
            nextRevision = cIt->second.revision + 1;
            g_bgIconCache.erase(cIt);
            cIt = g_bgIconCache.end();
        }
        if (cIt == g_bgIconCache.end()) {
            constexpr size_t kMaxBgIconCacheEntries = 256;
            if (g_bgIconCache.size() >= kMaxBgIconCacheEntries) {
                auto oldest = g_bgIconCache.begin();
                for (auto it = g_bgIconCache.begin(); it != g_bgIconCache.end(); ++it) {
                    if (it->second.lastUsedTick < oldest->second.lastUsedTick) {
                        oldest = it;
                    }
                }
                if (oldest != g_bgIconCache.end()) g_bgIconCache.erase(oldest);
            }
            CachedBgIcon ci;
            ci.snapHash = snapHash;
            ci.revision = nextRevision;
            ci.lastUsedTick = GetTickCount64();

            auto isUsableTrayBmp = [](const IconBitmap& b) -> bool {
                return !b.Empty() && !IsSolidWhitePlaceholderIcon(b) &&
                       !IconExtractor::IsDefaultStockApplicationIcon(b);
            };

            // 需求 7 核心修复：禁用 ExtractForWindow 退化回 SIID_APPLICATION 默认蓝框图标，
            // 使真正有效的 NotifyIconSettings PNG 快照、回调窗口 HICON 与同目录主程序图标回退通道全面恢复生效！
            if (!resolvedExe.empty()) {
                ci.color = IconExtractor::ExtractForWindow(app.mainHwnd, resolvedExe, L"", 64, false);
            } else if (app.mainHwnd) {
                ci.color = IconExtractor::ExtractForWindow(app.mainHwnd, L"", L"", 64, false);
            }
            if (!isUsableTrayBmp(ci.color) && !resolvedExe.empty()) {
                const std::wstring mainExe = ResolveLaunchableMainExe(resolvedExe);
                if (!mainExe.empty() && _wcsicmp(mainExe.c_str(), resolvedExe.c_str()) != 0) {
                    IconBitmap mainBmp = IconExtractor::ExtractForWindow(app.mainHwnd, mainExe, L"", 64, false);
                    if (isUsableTrayBmp(mainBmp)) {
                        ci.color = std::move(mainBmp);
                    }
                }
            }
            if (!isUsableTrayBmp(ci.color) && !iconSnapPng.empty()) {
                int rawW = 0, rawH = 0;
                IconBitmap snapBmp = DecodePngIconSnapshot(iconSnapPng.data(),
                                                           static_cast<DWORD>(iconSnapPng.size()), 64,
                                                           &rawW, &rawH);
                if (isUsableTrayBmp(snapBmp) && !IsLowQualityGrayscaleSnapshot(snapBmp, rawW, rawH)) {
                    ci.color = std::move(snapBmp);
                } else if (ci.color.Empty() && isUsableTrayBmp(snapBmp)) {
                    ci.color = std::move(snapBmp);
                }
            }
            if (!isUsableTrayBmp(ci.color) && app.trayCallbackHwnd && IsWindow(app.trayCallbackHwnd)) {
                HICON cbIcon = reinterpret_cast<HICON>(GetClassLongPtrW(app.trayCallbackHwnd, GCLP_HICONSM));
                if (!cbIcon) cbIcon = reinterpret_cast<HICON>(GetClassLongPtrW(app.trayCallbackHwnd, GCLP_HICON));
                if (cbIcon) {
                    IconBitmap cbBmp = IconExtractor::FromHIcon(cbIcon, 64);
                    if (!cbBmp.Empty()) {
                        IconExtractor::NormalizeOpticalSize(cbBmp, 64);
                        if (isUsableTrayBmp(cbBmp)) {
                            ci.color = std::move(cbBmp);
                        }
                    }
                }
            }
            if (isWeChat && !isUsableTrayBmp(ci.color)) {
                ci.color = RenderWeChatFallbackColorIcon(64);
            }
            if (!isUsableTrayBmp(ci.color)) {
                ci.color = RenderGenericTrayFallbackIcon(app.name, 64);
                ci.isGenericFallback = true;
            }
            ci.monoWhite = MakeMonochromeMenuIcon(ci.color, true);
            ci.monoDark = MakeMonochromeMenuIcon(ci.color, false);
            cIt = g_bgIconCache.emplace(cacheKey, std::move(ci)).first;
        } else {
            cIt->second.lastUsedTick = GetTickCount64();
        }

        if (cIt->second.color.Empty()) {
            return false;
        }

        const uint64_t rawColorPixelHash =
            ComputeByteHash64(cIt->second.color.bgra.data(), cIt->second.color.bgra.size());
        if (app.proxyActive && (isClash || isV2ray)) {
            app.colorIcon = RecolorProxyTrayIcon(cIt->second.color, /*isOrange=*/isClash);
        } else {
            app.colorIcon = cIt->second.color;
        }
        app.monoWhiteIcon = cIt->second.monoWhite;
        app.monoDarkIcon = cIt->second.monoDark;
        const uint64_t baseRev = ((cIt->second.snapHash != 0) ? cIt->second.snapHash : rawColorPixelHash) ^
                                 (cIt->second.revision * 0x9E3779B97F4A7C15ULL);
        app.iconRevision = (baseRev << 2) | (app.proxyActive ? (isClash ? 2ULL : 1ULL) : 0ULL);
        return true;
    };

    // 专项支持：千牛 (AliWorkbench.exe / Qianniu.exe / AliIM.exe) 多账号同时登录独立托盘项！
    // 每个已登录千牛主窗口（无论当前可见还是已隐藏到系统托盘）各自生成一个可精准切回的独立托盘项，绝不互相覆盖！
    {
        std::unordered_set<DWORD> qnPids;
        std::wstring qnExePath;
        for (const wchar_t* qnName : {L"aliworkbench.exe", L"qianniu.exe", L"aliim.exe"}) {
            auto it = runningByName.find(qnName);
            if (it != runningByName.end()) {
                if (qnExePath.empty() && !it->second.exePath.empty()) qnExePath = it->second.exePath;
                for (DWORD p : it->second.pids) qnPids.insert(p);
            }
        }
        if (!qnPids.empty()) {
            struct QnAccountWin {
                HWND hwnd = nullptr;
                DWORD pid = 0;
                std::wstring title;
                int score = 0;
            };
            struct QnEnumCtx {
                const std::unordered_set<DWORD>* pids = nullptr;
                std::vector<QnAccountWin> accounts;
            } qnCtx{&qnPids, {}};

            EnumWindows(
                [](HWND hwnd, LPARAM lp) -> BOOL {
                    auto* c = reinterpret_cast<QnEnumCtx*>(lp);
                    DWORD pid = 0;
                    GetWindowThreadProcessId(hwnd, &pid);
                    if (pid == 0 || c->pids->find(pid) == c->pids->end()) return TRUE;
                    if (IsBogusHelperWindow(hwnd, L"aliworkbench.exe", /*requireMainSizeWhenHidden=*/true)) {
                        return TRUE;
                    }
                    wchar_t cls[96]{};
                    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
                    wchar_t title[192]{};
                    InternalGetWindowText(hwnd, title, ARRAYSIZE(title));
                    if (!title[0]) return TRUE;
                    // 过滤浮窗/小挂件，保留真实千牛工作台/接待中心主窗口（含收起到托盘后的隐藏主窗）
                    const bool looksMain =
                        (wcscmp(cls, L"StandardFrame") == 0 || wcsstr(title, L"千牛") != nullptr ||
                         wcsstr(title, L"工作台") != nullptr || wcsstr(title, L"接待") != nullptr ||
                         wcsstr(title, L"旺旺") != nullptr || wcsncmp(cls, L"Chrome_WidgetWin_", 17) == 0 ||
                         wcsncmp(cls, L"Qt", 2) == 0);
                    if (!looksMain) return TRUE;
                    int score = 0;
                    if (wcscmp(cls, L"StandardFrame") == 0) score += 100;
                    if (IsWindowVisible(hwnd)) score += 40;
                    if (wcsstr(title, L"工作台") != nullptr || wcsstr(title, L"千牛") != nullptr) score += 30;
                    WINDOWPLACEMENT wp{sizeof(wp)};
                    RECT rc{};
                    if (GetWindowPlacement(hwnd, &wp)) {
                        rc = wp.rcNormalPosition;
                    } else {
                        GetWindowRect(hwnd, &rc);
                    }
                    const int w = std::max(0, static_cast<int>(rc.right - rc.left));
                    const int h = std::max(0, static_cast<int>(rc.bottom - rc.top));
                    score += std::min(50, (w * h) / 40000);
                    // 按 PID/主窗去重：同一千牛实例进程仅保留评分最高的代表主窗，防止单开双窗（工作台+接待窗）误判双开
                    for (auto& existing : c->accounts) {
                        if (existing.hwnd == hwnd || existing.pid == pid) {
                            if (score > existing.score) {
                                existing = {hwnd, pid, title, score};
                            }
                            return TRUE;
                        }
                    }
                    c->accounts.push_back({hwnd, pid, title, score});
                    return TRUE;
                },
                reinterpret_cast<LPARAM>(&qnCtx));

            if (qnCtx.accounts.size() >= 2) {
                seenPinKeys.insert(L"aliworkbench");
                seenPinKeys.insert(L"qianniu");
                seenPinKeys.insert(L"aliim");
                if (!qnExePath.empty()) seenKeys.insert(AppResolver::NormalizeLower(qnExePath));

                size_t idx = 0;
                for (const auto& acct : qnCtx.accounts) {
                    if (result.size() >= maxCount) break;
                    ++idx;
                    BackgroundTrayApp app;
                    const auto itP = pidToExePath.find(acct.pid);
                    app.exePath = (itP != pidToExePath.end() && !itP->second.empty())
                                      ? itP->second
                                      : (!qnExePath.empty() ? qnExePath : L"AliWorkbench.exe");
                    app.pid = acct.pid;
                    app.pids = {acct.pid};
                    app.mainHwnd = acct.hwnd;
                    auto cbIt = liveTrayCallbackByPid.find(acct.pid);
                    if (cbIt != liveTrayCallbackByPid.end()) app.trayCallbackHwnd = cbIt->second;
                    app.tooltip = acct.title;
                    app.name = acct.title;
                    if (app.name.find(L"千牛") == std::wstring::npos) {
                        app.name = L"千牛 - " + app.name;
                    }
                    app.pinKey = L"aliworkbench#" +
                                 std::to_wstring(reinterpret_cast<uintptr_t>(acct.hwnd));
                    app.isMultiInstanceAccount = true;
                    seenPinKeys.insert(app.pinKey);
                    seenFriendlyNames.insert(AppResolver::NormalizeLower(app.name));
                    if (populateAppIcons(app, AppResolver::NormalizeLower(app.exePath), app.exePath,
                                         false, {})) {
                        result.push_back(std::move(app));
                    }
                }
            }
        }
    }

    // 专项支持：微信 (Weixin.exe / WeChat.exe) 多开独立托盘项！
    // 每个独立微信实例进程按 PID 各自生成专属托盘图标与回调句柄，点击可精准唤醒第 1 / 第 2 / 第 N 个微信！
    {
        std::vector<DWORD> wxCandidatePids;
        std::wstring wxExePath;
        for (const wchar_t* wxName : {L"weixin.exe", L"wechat.exe"}) {
            auto it = runningByName.find(wxName);
            if (it != runningByName.end()) {
                if (wxExePath.empty() && !it->second.exePath.empty()) wxExePath = it->second.exePath;
                for (DWORD p : it->second.pids) {
                    if (std::find(wxCandidatePids.begin(), wxCandidatePids.end(), p) == wxCandidatePids.end()) {
                        wxCandidatePids.push_back(p);
                    }
                }
            }
        }
        if (wxCandidatePids.size() >= 2) {
            struct WxInstInfo {
                DWORD pid = 0;
                HWND mainHwnd = nullptr;
                HWND trayCbHwnd = nullptr;
                std::wstring title;
            };
            std::vector<WxInstInfo> wxInstances;
            std::sort(wxCandidatePids.begin(), wxCandidatePids.end());
            for (DWORD p : wxCandidatePids) {
                auto cbIt = liveTrayCallbackByPid.find(p);
                HWND cbHwnd = (cbIt != liveTrayCallbackByPid.end() && IsWindow(cbIt->second)) ? cbIt->second : nullptr;
                // 关键修复：微信 4.x 单账号登录会派生 4~6 个 Weixin.exe 子进程（含内嵌 Chromium/XWeb 渲染进程），
                // 子进程中的 Chrome_StatusTrayWindow 或辅助窗绝不能被误判为“多开第 2 个微信账号”！
                // 仅当该 PID 拥有真正的微信托盘回调窗（WxTrayIconMessageWindow / QTrayIconMessageWindow）
                // 或真正的微信主窗/登录窗（mmui::MainWindow / WeChatMainWndForPC / WeChatLoginWndForPC）时才计为独立账号实例！
                bool hasTrueWxTrayCb = false;
                if (cbHwnd) {
                    wchar_t cbCls[96]{};
                    wchar_t cbTitle[96]{};
                    GetClassNameW(cbHwnd, cbCls, ARRAYSIZE(cbCls));
                    InternalGetWindowText(cbHwnd, cbTitle, ARRAYSIZE(cbTitle));
                    hasTrueWxTrayCb =
                        (wcscmp(cbTitle, L"WxTrayIconMessageWindow") == 0 ||
                         wcscmp(cbTitle, L"QTrayIconMessageWindow") == 0 ||
                         wcsstr(cbTitle, L"TrayIconMessageWindow") != nullptr ||
                         wcsstr(cbCls, L"WxTrayIconMessageWindowClass") != nullptr ||
                         wcsstr(cbCls, L"QSystemTrayIconSys") != nullptr);
                    if (!hasTrueWxTrayCb) cbHwnd = nullptr;
                }
                const auto itP = pidToExePath.find(p);
                const std::wstring pExe = (itP != pidToExePath.end() && !itP->second.empty()) ? itP->second : wxExePath;
                HWND mainH = FindBestAppMainWindow(pExe, p, L"微信", /*allowHidden=*/true, /*strictPidOnly=*/true);
                bool hasTrueWxMain = false;
                std::wstring tStr;
                if (mainH && IsWindow(mainH)) {
                    wchar_t mCls[96]{};
                    wchar_t tBuf[160]{};
                    GetClassNameW(mainH, mCls, ARRAYSIZE(mCls));
                    InternalGetWindowText(mainH, tBuf, ARRAYSIZE(tBuf));
                    tStr = tBuf;
                    hasTrueWxMain =
                        (wcscmp(mCls, L"WeChatMainWndForPC") == 0 ||
                         wcscmp(mCls, L"WeChatLoginWndForPC") == 0 ||
                         wcscmp(mCls, L"mmui::MainWindow") == 0 ||
                         wcscmp(mCls, L"mmui::LoginWindow") == 0 ||
                         wcscmp(tBuf, L"微信") == 0 || wcscmp(tBuf, L"WeChat") == 0 ||
                         wcscmp(tBuf, L"Weixin") == 0 || wcscmp(tBuf, L"微信测试版") == 0);
                    if (!hasTrueWxMain) mainH = nullptr;
                }
                if (hasTrueWxTrayCb || hasTrueWxMain) {
                    wxInstances.push_back({p, mainH, cbHwnd, std::move(tStr)});
                }
            }
            if (wxInstances.size() >= 2) {
                seenPinKeys.insert(L"weixin");
                seenPinKeys.insert(L"wechat");
                if (!wxExePath.empty()) seenKeys.insert(AppResolver::NormalizeLower(wxExePath));
                for (size_t i = 0; i < wxInstances.size() && result.size() < maxCount; ++i) {
                    const auto& inst = wxInstances[i];
                    BackgroundTrayApp app;
                    const auto itP = pidToExePath.find(inst.pid);
                    app.exePath = (itP != pidToExePath.end() && !itP->second.empty())
                                      ? itP->second
                                      : (!wxExePath.empty() ? wxExePath : L"Weixin.exe");
                    app.pid = inst.pid;
                    app.pids = {inst.pid};
                    app.mainHwnd = inst.mainHwnd;
                    app.trayCallbackHwnd = inst.trayCbHwnd;
                    app.isMultiInstanceAccount = true;
                    app.pinKey = L"weixin#" + std::to_wstring(inst.pid);
                    app.name = L"微信 (" + std::to_wstring(i + 1) + L")";
                    app.tooltip = app.name;
                    seenPinKeys.insert(app.pinKey);
                    seenFriendlyNames.insert(AppResolver::NormalizeLower(app.name));
                    if (populateAppIcons(app, AppResolver::NormalizeLower(app.exePath), app.exePath,
                                         /*isWeChat=*/true, {})) {
                        result.push_back(std::move(app));
                    }
                }
            }
        }
    }

    auto appendAppFromGroup = [&](const ProcGroup& pg, const std::wstring& tip,
                                  const std::wstring& fallbackExe = {}, DWORD notifyUid = 0,
                                  const std::vector<uint8_t>& iconSnapPng = {},
                                  HWND explicitTrayCb = nullptr) {
        if (result.size() >= maxCount || pg.primaryPid == 0) return;
        const std::wstring resolvedExe = !pg.exePath.empty() ? pg.exePath : fallbackExe;
        const std::wstring effectivePath = !resolvedExe.empty() ? resolvedExe : pg.nameLower;
        if (effectivePath.empty()) return;

        std::wstring pinKey = ComputeTrayPinKey(effectivePath);
        if (pinKey == L"wechat") pinKey = L"weixin";
        if (pinKey == L"qianniu" || pinKey == L"aliim") pinKey = L"aliworkbench";
        const std::wstring dedupKey = AppResolver::NormalizeLower(effectivePath);
        if (seenKeys.count(dedupKey) > 0 || (!pinKey.empty() && seenPinKeys.count(pinKey) > 0)) {
            if (notifyUid != 0) {
                for (auto& existing : result) {
                    if (existing.pinKey == pinKey && existing.notifyUid == 0) {
                        existing.notifyUid = notifyUid;
                    }
                }
            }
            return;
        }
        seenKeys.insert(dedupKey);
        if (!pinKey.empty()) seenPinKeys.insert(pinKey);

        BackgroundTrayApp app;
        app.exePath = effectivePath;
        app.pid = pg.primaryPid;
        app.pids = pg.pids;
        if (app.pids.empty()) app.pids.push_back(pg.primaryPid);
        app.tooltip = tip;
        app.pinKey = pinKey;
        app.notifyUid = notifyUid;
        app.trayCallbackHwnd = explicitTrayCb;
        if (!app.trayCallbackHwnd) {
            groupHasLiveTrayCallback(pg, &app.trayCallbackHwnd);
        }
        app.name = CleanTrayFriendlyName(effectivePath, tip);
        const std::wstring friendlyNameLow = AppResolver::NormalizeLower(app.name);
        if (!friendlyNameLow.empty() && !seenFriendlyNames.insert(friendlyNameLow).second) {
            return;
        }

        app.mainHwnd = FindBestAppMainWindow(effectivePath, pg.primaryPid, app.name);
        if (!app.mainHwnd) {
            app.mainHwnd = FindBestAppMainWindow(effectivePath, pg.primaryPid, app.name, /*allowHidden=*/true);
        }
        if (app.mainHwnd && IsWindow(app.mainHwnd)) {
            DWORD mainPid = 0;
            GetWindowThreadProcessId(app.mainHwnd, &mainPid);
            if (mainPid != 0) app.pid = mainPid;
        }

        const bool isWeChat =
            (pinKey == L"weixin" || pg.nameLower == L"weixin.exe" || pg.nameLower == L"wechat.exe");
        if (!populateAppIcons(app, dedupKey, resolvedExe, isWeChat, iconSnapPng)) {
            return;
        }
        result.push_back(std::move(app));
    };

    // 2. 源一：交叉比对 HKCU\Control Panel\NotifyIconSettings 注册表（Windows 11 22H2+）
    //    先按 pinKey 择优聚合同一软件的多条历史注册表子键，优先取含 IconSnapshot / InitialTooltip / 精确路径匹配 / IsPromoted 最高条目，
    //    彻底杜绝旧空子键先占坑导致新图标与提示文本被丢弃！
    struct RegTrayCandidate {
        const ProcGroup* pg = nullptr;
        std::wstring normExe;
        std::wstring tip;
        DWORD notifyUid = 0;
        std::vector<uint8_t> snapPng;
        HWND cbHwnd = nullptr;
        int score = 0;
    };
    std::unordered_map<std::wstring, RegTrayCandidate> bestRegByPin;
    std::vector<std::wstring> bestRegOrder;
    HKEY hNotify = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ, &hNotify) ==
        ERROR_SUCCESS) {
        wchar_t subName[128]{};
        for (DWORD idx = 0; idx < 512; ++idx) {
            DWORD subLen = ARRAYSIZE(subName);
            const LONG enumRes =
                RegEnumKeyExW(hNotify, idx, subName, &subLen, nullptr, nullptr, nullptr, nullptr);
            if (enumRes == ERROR_NO_MORE_ITEMS) break;
            if (enumRes != ERROR_SUCCESS) continue;
            HKEY sub = nullptr;
            if (RegOpenKeyExW(hNotify, subName, 0, KEY_READ, &sub) != ERROR_SUCCESS) continue;

            wchar_t exeBuf[MAX_PATH * 2]{};
            DWORD exeType = 0;
            DWORD cbExe = sizeof(exeBuf) - sizeof(wchar_t);
            if (RegQueryValueExW(sub, L"ExecutablePath", nullptr, &exeType,
                                 reinterpret_cast<BYTE*>(exeBuf), &cbExe) == ERROR_SUCCESS &&
                (exeType == REG_SZ || exeType == REG_EXPAND_SZ)) {
                const size_t chars = std::min<size_t>(cbExe / sizeof(wchar_t), ARRAYSIZE(exeBuf) - 1);
                exeBuf[chars] = L'\0';
            } else {
                exeBuf[0] = L'\0';
            }

            wchar_t tipBuf[256]{};
            DWORD tipType = 0;
            DWORD cbTip = sizeof(tipBuf) - sizeof(wchar_t);
            if (RegQueryValueExW(sub, L"InitialTooltip", nullptr, &tipType,
                                 reinterpret_cast<BYTE*>(tipBuf), &cbTip) == ERROR_SUCCESS &&
                (tipType == REG_SZ || tipType == REG_EXPAND_SZ)) {
                const size_t chars = std::min<size_t>(cbTip / sizeof(wchar_t), ARRAYSIZE(tipBuf) - 1);
                tipBuf[chars] = L'\0';
            } else {
                tipBuf[0] = L'\0';
            }

            DWORD notifyUid = 0;
            DWORD uidType = 0;
            DWORD cbUid = sizeof(notifyUid);
            if (RegQueryValueExW(sub, L"UID", nullptr, &uidType, reinterpret_cast<BYTE*>(&notifyUid),
                                 &cbUid) != ERROR_SUCCESS ||
                uidType != REG_DWORD) {
                notifyUid = 0;
            }
            DWORD isPromoted = 0;
            DWORD promType = 0;
            DWORD cbPromoted = sizeof(isPromoted);
            if (RegQueryValueExW(sub, L"IsPromoted", nullptr, &promType,
                                 reinterpret_cast<BYTE*>(&isPromoted), &cbPromoted) != ERROR_SUCCESS ||
                promType != REG_DWORD) {
                isPromoted = 0;
            }

            std::vector<uint8_t> snapPng;
            DWORD cbSnap = 0;
            if (RegQueryValueExW(sub, L"IconSnapshot", nullptr, nullptr, nullptr, &cbSnap) == ERROR_SUCCESS &&
                cbSnap >= 24 && cbSnap <= 256 * 1024) {
                snapPng.resize(cbSnap);
                if (RegQueryValueExW(sub, L"IconSnapshot", nullptr, nullptr, snapPng.data(), &cbSnap) ==
                    ERROR_SUCCESS) {
                    snapPng.resize(cbSnap);
                } else {
                    snapPng.clear();
                }
            }
            RegCloseKey(sub);

            if (!exeBuf[0]) continue;
            const std::wstring normExe = NormalizeNotifyExecutablePath(exeBuf);
            const std::wstring normLower = AppResolver::NormalizeLower(normExe);
            const std::wstring fileNameLower =
                AppResolver::NormalizeLower(std::filesystem::path(normExe).filename().wstring());
            if (IsSystemNoiseProcess(fileNameLower)) continue;

            const ProcGroup* pgPtr = nullptr;
            bool exactPathHit = false;
            if (auto itPath = runningByPath.find(normLower); itPath != runningByPath.end()) {
                pgPtr = &itPath->second;
                exactPathHit = true;
            } else if (auto itName = runningByName.find(fileNameLower); itName != runningByName.end()) {
                pgPtr = &itName->second;
            }
            if (!pgPtr) continue;

            HWND cbHwnd = nullptr;
            bool isLiveTray =
                !IsMultiProcNonTrayBrowser(fileNameLower) &&
                (groupHasLiveTrayCallback(*pgPtr, &cbHwnd) ||
                 IsKnownBackgroundTrayExecutable(fileNameLower));
            if (!isLiveTray && tipBuf[0] != L'\0') {
                const std::wstring tipLow = AppResolver::NormalizeLower(tipBuf);
                for (const auto& ui : uiaIconsSnapshot) {
                    const std::wstring uiLow = AppResolver::NormalizeLower(ui.name);
                    if (!uiLow.empty() &&
                        (uiLow.find(tipLow) != std::wstring::npos || tipLow.find(uiLow) != std::wstring::npos)) {
                        isLiveTray = true;
                        break;
                    }
                }
            }
            // 兼顾「不丢 Win11 折叠溢出区 (IsPromoted==0) 后台应用」与「防 ImeService/已退出软件幽灵残留」双红线：
            // 只要该进程：(1) 当前真实存活且非系统噪音/多进程浏览器，(2) 在 NotifyIconSettings 中有真实图标快照或提示名/UID，
            // 且 (3) 当前会话内拥有存活窗口句柄（Shell_NotifyIconW 必绑存活 HWND，已退出软件与无窗口后台服务均为 false），即完整收录！
            if (!isLiveTray && !IsMultiProcNonTrayBrowser(fileNameLower) &&
                (!snapPng.empty() || tipBuf[0] != L'\0' || isPromoted != 0 || notifyUid != 0) &&
                groupOwnsAnyLiveWindow(*pgPtr)) {
                isLiveTray = true;
            }
            if (!isLiveTray) continue;

            std::wstring pkey = ComputeTrayPinKey(!pgPtr->exePath.empty() ? pgPtr->exePath : normExe);
            if (pkey == L"wechat") pkey = L"weixin";
            if (pkey == L"qianniu" || pkey == L"aliim") pkey = L"aliworkbench";
            const int sc = (exactPathHit ? 50 : 0) + (!snapPng.empty() ? 30 : 0) +
                           (tipBuf[0] != L'\0' ? 15 : 0) + (isPromoted != 0 ? 10 : 0) +
                           (notifyUid != 0 ? 5 : 0);
            auto itBest = bestRegByPin.find(pkey);
            if (itBest == bestRegByPin.end()) {
                bestRegOrder.push_back(pkey);
                bestRegByPin.emplace(pkey, RegTrayCandidate{pgPtr, normExe, tipBuf, notifyUid,
                                                            std::move(snapPng), cbHwnd, sc});
            } else if (sc > itBest->second.score) {
                if (notifyUid == 0 && itBest->second.notifyUid != 0) notifyUid = itBest->second.notifyUid;
                if (snapPng.empty() && !itBest->second.snapPng.empty()) snapPng = std::move(itBest->second.snapPng);
                if (!tipBuf[0] && !itBest->second.tip.empty()) {
                    itBest->second.pg = pgPtr;
                    itBest->second.normExe = normExe;
                    itBest->second.notifyUid = notifyUid;
                    itBest->second.snapPng = std::move(snapPng);
                    itBest->second.cbHwnd = cbHwnd ? cbHwnd : itBest->second.cbHwnd;
                    itBest->second.score = sc;
                } else {
                    itBest->second = RegTrayCandidate{pgPtr, normExe, tipBuf, notifyUid,
                                                      std::move(snapPng), cbHwnd, sc};
                }
            }
        }
        RegCloseKey(hNotify);
    }
    for (const auto& pk : bestRegOrder) {
        if (result.size() >= maxCount) break;
        const auto& c = bestRegByPin[pk];
        appendAppFromGroup(*c.pg, c.tip, c.normExe, c.notifyUid, c.snapPng, c.cbHwnd);
    }

    // 3. 源二：扫描当前拥有真实实时托盘回调窗口 (HWND_MESSAGE / 顶层隐藏托盘窗) 的所有存活进程！
    //    注意：普通多进程浏览器（Chrome / Edge / Firefox / VSCode）自带空壳 Chrome_StatusTrayWindow，
    //    若未在系统托盘实际出现可见/溢出按钮则严格过滤，彻底杜绝顶部菜单栏出现无菜单的幽灵浏览器图标！
    for (const auto& [cbPid, cbHwnd] : liveTrayCallbackByPid) {
        if (result.size() >= maxCount) break;
        auto itNm = pidToNameLower.find(cbPid);
        if (itNm == pidToNameLower.end() || IsSystemNoiseProcess(itNm->second)) continue;
        if (IsMultiProcNonTrayBrowser(itNm->second)) {
            const std::wstring stem = std::filesystem::path(itNm->second).stem().wstring();
            bool hasRealUiaBtn = false;
            for (const auto& ui : uiaIconsSnapshot) {
                const std::wstring uiLow = AppResolver::NormalizeLower(ui.name);
                if (!uiLow.empty() && stem.size() >= 3 && uiLow.find(stem) != std::wstring::npos) {
                    hasRealUiaBtn = true;
                    break;
                }
            }
            if (!hasRealUiaBtn) continue;
        }
        auto itPg = runningByName.find(itNm->second);
        if (itPg != runningByName.end()) {
            appendAppFromGroup(itPg->second, L"", L"", 0, {}, cbHwnd);
        }
    }

    // 4. 源三：扫描当前存活的已知常驻托盘进程（兼容 Windows 10、管理员权限进程及自定义托盘框架）
    for (const auto& [nameLow, pg] : runningByName) {
        if (result.size() >= maxCount) break;
        if (IsKnownBackgroundTrayExecutable(nameLow)) {
            appendAppFromGroup(pg, L"");
        }
    }

    // 5. 源四：补充匹配原生托盘与溢出区 (TrayNotifyWnd + NotifyIconOverflowWindow + TopLevelWindowForOverflowXamlIsland) 按钮！
    for (const auto& ui : uiaIconsSnapshot) {
        if (result.size() >= maxCount) break;
        const std::wstring uiLow = AppResolver::NormalizeLower(ui.name);
        if (uiLow.empty()) continue;
        for (const auto& [nameLow, pg] : runningByName) {
            if (IsSystemNoiseProcess(nameLow) || IsMultiProcNonTrayBrowser(nameLow)) continue;
            const std::wstring stem = std::filesystem::path(nameLow).stem().wstring();
            bool matched = (stem.size() >= 3 && uiLow.find(stem) != std::wstring::npos);
            if (!matched && !pg.exePath.empty()) {
                const std::wstring friendlyLow =
                    AppResolver::NormalizeLower(AppResolver::FriendlyNameForPath(pg.exePath));
                if (friendlyLow.size() >= 2 &&
                    (uiLow.find(friendlyLow) != std::wstring::npos ||
                     friendlyLow.find(uiLow) != std::wstring::npos)) {
                    matched = true;
                }
            }
            if (matched) {
                appendAppFromGroup(pg, ui.name);
                break;
            }
        }
    }

    // 6. 源五（工单 #134 专项适配）：英雄联盟对局游戏窗口 (League of Legends.exe / RiotWindowClass)
    //    游戏进程本身从不注册系统 NotifyIcon，且遭 Tencent ACE / Vanguard 剥离 OpenProcess 权限；
    //    在托盘列表显式提供独立「英雄联盟 · 游戏窗口」直达入口，点击即可毫秒切回对局而无需 Alt+Tab！
    if (result.size() < maxCount && seenPinKeys.count(L"leagueoflegends_game") == 0) {
        HWND riotHwnd = FindWindowW(L"RiotWindowClass", nullptr);
        auto itLolGame = runningByName.find(L"league of legends.exe");
        if (riotHwnd && IsWindow(riotHwnd)) {
            DWORD riotPid = 0;
            GetWindowThreadProcessId(riotHwnd, &riotPid);
            std::wstring gameExePath;
            if (itLolGame != runningByName.end() && !itLolGame->second.exePath.empty()) {
                gameExePath = itLolGame->second.exePath;
            } else if (riotPid > 4) {
                std::wstring p = workarea_logic::QueryProcessImagePathSafe(riotPid);
                if (p.find_first_of(L"\\/") != std::wstring::npos) gameExePath = std::move(p);
            }
            if (gameExePath.empty()) {
                for (const wchar_t* sibName : {L"leagueclientux.exe", L"leagueclient.exe", L"client.exe"}) {
                    auto itSib = runningByName.find(sibName);
                    if (itSib == runningByName.end() || itSib->second.exePath.empty()) continue;
                    if (sibName[0] == L'c' && !game_logic::IsLolClientExecutable(itSib->second.exePath)) continue;
                    for (const auto& cand : game_logic::BuildSiblingLolGameExeCandidates(itSib->second.exePath)) {
                        if (GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES) {
                            gameExePath = cand;
                            break;
                        }
                    }
                    if (!gameExePath.empty()) break;
                }
            }
            BackgroundTrayApp gameApp;
            gameApp.name = L"英雄联盟 · 游戏窗口";
            gameApp.tooltip = L"英雄联盟 · 游戏窗口（点击切回对局）";
            gameApp.pinKey = L"leagueoflegends_game";
            gameApp.exePath = !gameExePath.empty() ? gameExePath : L"League of Legends.exe";
            gameApp.pid = (riotPid > 4) ? riotPid : (itLolGame != runningByName.end() ? itLolGame->second.primaryPid : 0);
            if (itLolGame != runningByName.end()) gameApp.pids = itLolGame->second.pids;
            if (gameApp.pid != 0 && std::find(gameApp.pids.begin(), gameApp.pids.end(), gameApp.pid) == gameApp.pids.end()) {
                gameApp.pids.push_back(gameApp.pid);
            }
            gameApp.mainHwnd = riotHwnd;
            gameApp.isVirtualGameWindow = true;
            seenPinKeys.insert(gameApp.pinKey);
            seenFriendlyNames.insert(AppResolver::NormalizeLower(gameApp.name));
            if (populateAppIcons(gameApp, L"lol_game_virtual:" + AppResolver::NormalizeLower(gameApp.exePath),
                                 gameExePath, false, {})) {
                result.push_back(std::move(gameApp));
            }
        }
    }

    std::sort(result.begin(), result.end(),
              [](const BackgroundTrayApp& a, const BackgroundTrayApp& b) { return a.name < b.name; });

    {
        std::lock_guard<std::mutex> lk(g_bgSnapshotMutex);
        g_lastBgSnapshot = result;
    }
    return result;
}

std::vector<BackgroundTrayApp> TrayBridge::GetCachedBackgroundApps() {
    std::lock_guard<std::mutex> lk(g_bgSnapshotMutex);
    return g_lastBgSnapshot;
}

void TrayBridge::QuitBackgroundApp(const BackgroundTrayApp& app, std::function<void()> onCompleted) {
    std::vector<DWORD> targetPids = app.pids;
    if (targetPids.empty() && app.pid != 0) targetPids.push_back(app.pid);
    const std::wstring exeNameLower =
        AppResolver::NormalizeLower(std::filesystem::path(app.exePath).filename().wstring());
    const std::wstring pinKey = app.pinKey;
    const bool singleAccountOnly = (pinKey.find(L'#') != std::wstring::npos);

    std::thread([targetPids = std::move(targetPids), exeNameLower, pinKey, singleAccountOnly,
                 cb = std::move(onCompleted)]() {
        try {
            std::unordered_set<DWORD> allPids(targetPids.begin(), targetPids.end());
            if (!singleAccountOnly) {
                HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
                if (snap != INVALID_HANDLE_VALUE) {
                    PROCESSENTRY32W pe{sizeof(pe)};
                    if (Process32FirstW(snap, &pe)) {
                        do {
                            if (pe.th32ProcessID <= 4) continue;
                            const std::wstring nm = AppResolver::NormalizeLower(pe.szExeFile);
                            if ((!exeNameLower.empty() && nm == exeNameLower) ||
                                (pinKey == L"weixin" && (nm == L"weixin.exe" || nm == L"wechat.exe")) ||
                                (pinKey == L"douyin" && (nm == L"douyin.exe" || nm == L"douyin_tray.exe"))) {
                                allPids.insert(pe.th32ProcessID);
                            }
                        } while (Process32NextW(snap, &pe));
                    }
                    CloseHandle(snap);
                }
            }

            struct CloseCtx {
                const std::unordered_set<DWORD>* pids = nullptr;
            } cctx{&allPids};
            // UX-11：仅投递标准 WM_CLOSE 走软件优雅退出钩子（如代理清理系统代理、办公软件保存提示），
            // 严禁投递 WM_QUIT 粗暴打断消息循环！
            EnumWindows(
                [](HWND hwnd, LPARAM lp) -> BOOL {
                    const auto* c = reinterpret_cast<const CloseCtx*>(lp);
                    DWORD pid = 0;
                    GetWindowThreadProcessId(hwnd, &pid);
                    if (pid != 0 && c->pids->count(pid) > 0) {
                        PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    }
                    return TRUE;
                },
                reinterpret_cast<LPARAM>(&cctx));

            // 最多优雅等待 2500ms（每 100ms 轮询存活，提前退出即立即收尾不白等）
            auto collectAlivePids = [&]() -> std::vector<DWORD> {
                std::vector<DWORD> alive;
                for (DWORD pid : allPids) {
                    HANDLE hp = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
                    if (!hp) continue;
                    DWORD code = 0;
                    if (GetExitCodeProcess(hp, &code) && code == STILL_ACTIVE) {
                        alive.push_back(pid);
                    }
                    CloseHandle(hp);
                }
                return alive;
            };

            std::vector<DWORD> remaining;
            for (int waitIdx = 0; waitIdx < 25; ++waitIdx) {
                Sleep(100);
                remaining = collectAlivePids();
                if (remaining.empty()) break;
            }

            const bool isProxyApp =
                (exeNameLower.find(L"clash") != std::wstring::npos ||
                 exeNameLower.find(L"v2ray") != std::wstring::npos ||
                 exeNameLower.find(L"mihomo") != std::wstring::npos ||
                 exeNameLower.find(L"karing") != std::wstring::npos ||
                 exeNameLower.find(L"nekoray") != std::wstring::npos ||
                 exeNameLower.find(L"flclash") != std::wstring::npos ||
                 pinKey == L"clash" || pinKey == L"v2rayn");

            if (!remaining.empty()) {
                Launcher::ForceQuitProcesses(remaining, {}, L"", !singleAccountOnly);
            }

            // 若强退的是本地代理软件且系统代理仍残留在 127.0.0.1 / localhost，自动清理防全机断网！
            if (isProxyApp) {
                HKEY hk = nullptr;
                if (RegOpenKeyExW(HKEY_CURRENT_USER,
                                  L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings", 0,
                                  KEY_QUERY_VALUE, &hk) == ERROR_SUCCESS) {
                    DWORD proxyEn = 0;
                    DWORD cbEn = sizeof(proxyEn);
                    wchar_t srvBuf[256]{};
                    DWORD cbSrv = sizeof(srvBuf) - sizeof(wchar_t);
                    DWORD typeSrv = 0;
                    const bool enabledNow =
                        (RegQueryValueExW(hk, L"ProxyEnable", nullptr, nullptr,
                                          reinterpret_cast<BYTE*>(&proxyEn), &cbEn) == ERROR_SUCCESS &&
                         proxyEn != 0);
                    const bool hasSrv =
                        (RegQueryValueExW(hk, L"ProxyServer", nullptr, &typeSrv,
                                          reinterpret_cast<BYTE*>(srvBuf), &cbSrv) == ERROR_SUCCESS &&
                         (typeSrv == REG_SZ || typeSrv == REG_EXPAND_SZ));
                    RegCloseKey(hk);
                    if (enabledNow && hasSrv) {
                        const std::wstring srvLow = AppResolver::NormalizeLower(srvBuf);
                        if (srvLow.find(L"127.0.0.1") != std::wstring::npos ||
                            srvLow.find(L"localhost") != std::wstring::npos) {
                            SetSystemProxyEnabled(false);
                        }
                    }
                }
            }

            {
                ScopedComInit comInit(COINIT_APARTMENTTHREADED);
                EnumerateBackgroundApps(64);
            }
        } catch (...) {
        }
        if (cb) cb();
    }).detach();
}

std::unordered_set<DWORD> CollectAppFamilyPids(const std::wstring& exePath, DWORD hintPid,
                                              const std::vector<DWORD>& knownPids) {
    std::unordered_set<DWORD> familyPids(knownPids.begin(), knownPids.end());
    if (hintPid != 0) familyPids.insert(hintPid);

    std::filesystem::path targetPath(exePath);
    std::wstring targetNameLower = AppResolver::NormalizeLower(targetPath.filename().wstring());
    const std::wstring targetDirLower =
        exePath.empty() ? L"" : AppResolver::NormalizeLower(targetPath.parent_path().wstring());
    const bool allowSameDirFamily = tray_wake::IsDedicatedAppInstallDir(targetDirLower);

    if (targetNameLower == L"qqsclauncher.exe" || targetNameLower == L"qqlauncher.exe") {
        targetNameLower = L"qq.exe";
    } else if (targetNameLower == L"timsclauncher.exe") {
        targetNameLower = L"tim.exe";
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{sizeof(pe)};
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID <= 4) continue;
                const std::wstring nmLow = AppResolver::NormalizeLower(pe.szExeFile);
                bool match = false;
                if (!targetNameLower.empty() && nmLow == targetNameLower) {
                    match = true;
                } else if ((targetNameLower == L"douyin_tray.exe" && nmLow == L"douyin.exe") ||
                           (targetNameLower == L"douyin.exe" && nmLow == L"douyin_tray.exe")) {
                    match = true;
                } else if ((targetNameLower == L"weixin.exe" && nmLow == L"wechat.exe") ||
                           (targetNameLower == L"wechat.exe" && nmLow == L"weixin.exe")) {
                    match = true;
                } else if ((targetNameLower == L"aliworkbench.exe" || targetNameLower == L"qianniu.exe" ||
                            targetNameLower == L"aliim.exe") &&
                           (nmLow == L"aliworkbench.exe" || nmLow == L"qianniu.exe" || nmLow == L"aliim.exe")) {
                    match = true;
                } else if ((targetNameLower == L"360tray.exe" && nmLow == L"360safe.exe") ||
                           (targetNameLower == L"360safe.exe" && nmLow == L"360tray.exe") ||
                           (targetNameLower == L"360sdtray.exe" && nmLow == L"360sd.exe") ||
                           (targetNameLower == L"360sd.exe" && nmLow == L"360sdtray.exe") ||
                           (targetNameLower == L"steam.exe" && nmLow == L"steamwebhelper.exe") ||
                           (targetNameLower == L"steamwebhelper.exe" && nmLow == L"steam.exe") ||
                           (tray_wake::IsPddMerchantExeName(targetNameLower) &&
                            tray_wake::IsPddMerchantExeName(nmLow))) {
                    match = true;
                } else if ((targetNameLower == L"wps.exe" || targetNameLower == L"ksolaunch.exe" ||
                            targetNameLower == L"wpsoffice.exe" || targetNameLower == L"et.exe" ||
                            targetNameLower == L"wpp.exe") &&
                           (nmLow == L"wps.exe" || nmLow == L"wpsoffice.exe" || nmLow == L"et.exe" ||
                            nmLow == L"wpp.exe")) {
                    match = true;
                } else if (allowSameDirFamily &&
                           familyPids.find(pe.th32ProcessID) == familyPids.end()) {
                    // 归并独立安装子目录内的同套件守护/覆盖层进程（如 IntelGraphicsSoftware.exe 与 Overlay/Service、Steam 等）
                    if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID)) {
                        wchar_t pbuf[MAX_PATH * 2]{};
                        DWORD plen = ARRAYSIZE(pbuf);
                        if (QueryFullProcessImageNameW(hp, 0, pbuf, &plen) && plen > 0) {
                            const std::wstring candDirLower =
                                AppResolver::NormalizeLower(std::filesystem::path(pbuf).parent_path().wstring());
                            if (candDirLower == targetDirLower) {
                                match = true;
                            }
                        }
                        CloseHandle(hp);
                    }
                }
                if (match) familyPids.insert(pe.th32ProcessID);
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
    return familyPids;
}

// 原生托盘消息窗口直达唤醒（统一基于 tray_wake::ClassifyTrayCallbackWindow，支持两阶段渐进唤醒：
// Phase 1：单次精准协议直发（微信 4.x 强制使用 0x8385 + NOTIFYICON_VERSION_4 NIN_SELECT 0x0400，零冗余脉冲守住 UX-10 防闪回）
// Phase 2：仅当 Phase 1 等待后仍未唤出主窗时才触发一次兼容兜底（如 NTQQ/千牛双击、老版本 WM_LBUTTONUP、uid 探测）
// 严禁对 TrayWakeProtocol::None（如网易云 orpheus_trayicon_window）盲发任何 WM_USER/WM_APP 消息！）
bool TryTriggerNativeTrayCallbackWindow(const std::unordered_set<DWORD>& familyPids,
                                        HWND preferredCallbackHwnd = nullptr,
                                        DWORD notifyUid = 0,
                                        bool fallbackPhase = false) {
    if (familyPids.empty() && !preferredCallbackHwnd) return false;

    POINT pt{};
    GetCursorPos(&pt);
    const WPARAM wpPt = MAKEWPARAM(pt.x, pt.y);

    auto inspectAndTrigger = [&](HWND hwnd) -> bool {
        if (!hwnd || !IsWindow(hwnd)) return false;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (hwnd != preferredCallbackHwnd && (pid == 0 || familyPids.find(pid) == familyPids.end())) {
            return false;
        }

        wchar_t title[128]{};
        InternalGetWindowText(hwnd, title, ARRAYSIZE(title));
        wchar_t cls[128]{};
        GetClassNameW(hwnd, cls, ARRAYSIZE(cls));

        const tray_wake::TrayWakeSpec spec =
            tray_wake::ClassifyTrayCallbackWindow(cls, title, IsWindowVisible(hwnd) != FALSE);
        if (spec.protocol == tray_wake::TrayWakeProtocol::None) {
            return false;
        }
        if (fallbackPhase && !spec.allowPhase2Fallback) {
            return false;
        }

        AllowSetForegroundWindow(pid);
        switch (spec.protocol) {
            case tray_wake::TrayWakeProtocol::WeChat4NotifyV4:
                if (!fallbackPhase) {
                    // 真机实证铁律：微信 4.x WxTrayIconMessageWindow 注册为 NOTIFYICON_VERSION_4，
                    // 单次 0x8385 + MAKELPARAM(NIN_SELECT=0x0400, 0) 即可毫秒级精准唤醒已登录主窗！
                    PostMessageW(hwnd, 0x8385, wpPt, MAKELPARAM(0x0400 /*NIN_SELECT*/, 0));
                } else {
                    PostMessageW(hwnd, 0x8385, 0, WM_LBUTTONDOWN);
                    PostMessageW(hwnd, 0x8385, 0, WM_LBUTTONUP);
                }
                return true;

            case tray_wake::TrayWakeProtocol::QtTrayNotifyV4:
                if (!fallbackPhase) {
                    PostMessageW(hwnd, WM_APP + 101 /*0x8065*/, wpPt, MAKELPARAM(0x0400 /*NIN_SELECT*/, 0));
                } else {
                    PostMessageW(hwnd, WM_APP + 101 /*0x8065*/, 0, WM_LBUTTONDOWN);
                    PostMessageW(hwnd, WM_APP + 101 /*0x8065*/, 0, WM_LBUTTONUP);
                }
                return true;

            case tray_wake::TrayWakeProtocol::ElectronChromiumTray: {
                const WPARAM uid = (notifyUid != 0) ? notifyUid : 1;
                if (!fallbackPhase) {
                    PostMessageW(hwnd, WM_APP + 1 /*0x8001*/, uid, WM_LBUTTONDOWN);
                    PostMessageW(hwnd, WM_APP + 1 /*0x8001*/, uid, WM_LBUTTONUP);
                } else {
                    // 兼容 NTQQ 9.9 / 千牛 CEF 双击唤醒及未采到 notifyUid 时的 uid=0/2 兜底
                    PostMessageW(hwnd, WM_APP + 1 /*0x8001*/, uid, WM_LBUTTONDBLCLK);
                    if (notifyUid == 0) {
                        for (WPARAM altId : {WPARAM{0}, WPARAM{2}}) {
                            PostMessageW(hwnd, WM_APP + 1 /*0x8001*/, altId, WM_LBUTTONUP);
                            PostMessageW(hwnd, WM_APP + 1 /*0x8001*/, altId, WM_LBUTTONDBLCLK);
                        }
                    }
                }
                return true;
            }

            case tray_wake::TrayWakeProtocol::ListaryNotifyV4: {
                const WORD uid = static_cast<WORD>((notifyUid != 0) ? notifyUid : 1);
                PostMessageW(hwnd, 0x8055, wpPt, MAKELPARAM(WM_LBUTTONUP /*0x0202*/, uid));
                return true;
            }

            case tray_wake::TrayWakeProtocol::TauriTray: {
                const WPARAM uid = (notifyUid != 0) ? notifyUid : 2;
                PostMessageW(hwnd, 0x1772, uid, WM_LBUTTONDOWN);
                PostMessageW(hwnd, 0x1772, uid, WM_LBUTTONUP);
                return true;
            }

            case tray_wake::TrayWakeProtocol::GeminiTray: {
                const WPARAM uid = (notifyUid != 0) ? notifyUid : 1;
                PostMessageW(hwnd, WM_APP /*0x8000*/, uid, WM_LBUTTONUP /*0x0202*/);
                return true;
            }

            case tray_wake::TrayWakeProtocol::MochiTray: {
                const WPARAM uid = (notifyUid != 0) ? notifyUid : 1;
                PostMessageW(hwnd, 0x042A /*WM_USER+42*/, uid, WM_LBUTTONUP /*0x0202*/);
                return true;
            }

            case tray_wake::TrayWakeProtocol::DouyinTray:
                PostMessageW(hwnd, 0x041B, 0x65, WM_LBUTTONUP);
                return true;

            case tray_wake::TrayWakeProtocol::GameViewerTray:
                if (!fallbackPhase) {
                    PostMessageW(hwnd, 0x07E9, 1, WM_LBUTTONUP);
                } else {
                    PostMessageW(hwnd, 0x07E9, 1, WM_LBUTTONDBLCLK);
                }
                return true;

            case tray_wake::TrayWakeProtocol::HNotifyIconTray: {
                const WPARAM uid = (notifyUid != 0) ? notifyUid : 1;
                PostMessageW(hwnd, WM_USER + 1, uid, WM_LBUTTONDOWN);
                PostMessageW(hwnd, WM_USER + 1, uid, WM_LBUTTONUP);
                return true;
            }

            case tray_wake::TrayWakeProtocol::WpfTaskbarIconTray: {
                const WPARAM uid = (notifyUid != 0) ? notifyUid : 0;
                PostMessageW(hwnd, WM_USER /*0x0400*/, uid, WM_LBUTTONDOWN);
                PostMessageW(hwnd, WM_USER /*0x0400*/, uid, WM_LBUTTONUP);
                return true;
            }

            case tray_wake::TrayWakeProtocol::WinFormsTray: {
                const WPARAM uid = (notifyUid != 0) ? notifyUid : 1;
                PostMessageW(hwnd, 0x0800, uid, WM_LBUTTONDOWN);
                PostMessageW(hwnd, 0x0800, uid, WM_LBUTTONUP);
                return true;
            }

            case tray_wake::TrayWakeProtocol::WeChat3Restore:
                PostMessageW(hwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
                return true;

            case tray_wake::TrayWakeProtocol::None:
            default:
                return false;
        }
    };

    if (preferredCallbackHwnd && IsWindow(preferredCallbackHwnd)) {
        if (inspectAndTrigger(preferredCallbackHwnd)) return true;
    }

    bool triggered = false;
    HWND msgChild = nullptr;
    while ((msgChild = FindWindowExW(HWND_MESSAGE, msgChild, nullptr, nullptr)) != nullptr) {
        if (inspectAndTrigger(msgChild)) {
            triggered = true;
        }
    }

    struct EnumCtx {
        const std::function<bool(HWND)>* fn = nullptr;
        bool hit = false;
    };
    std::function<bool(HWND)> fnWrap = inspectAndTrigger;
    EnumCtx ectx{&fnWrap, false};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<EnumCtx*>(lp);
            if ((*c->fn)(hwnd)) c->hit = true;
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ectx));

    return triggered || ectx.hit;
}

bool TrayBridge::ActivateOrLaunchBackgroundApp(const BackgroundTrayApp& app) {
    RecordUserTrayInteraction();
    if (app.isVirtualGameWindow && app.mainHwnd && IsWindow(app.mainHwnd)) {
        LOG(L"TrayBridge::ActivateOrLaunchBackgroundApp [VirtualGameWindow]: %s hwnd=0x%p", app.name.c_str(),
            app.mainHwnd);
        return Launcher::ActivateWindow(app.mainHwnd);
    }
    std::wstring fnLow =
        AppResolver::NormalizeLower(std::filesystem::path(app.exePath).filename().wstring());
    if (fnLow == L"qqsclauncher.exe" || fnLow == L"qqlauncher.exe") fnLow = L"qq.exe";
    else if (fnLow == L"timsclauncher.exe") fnLow = L"tim.exe";
    // OneNote 任务栏托盘进程（ONENOTEM.EXE 的托盘助手）自身没有主界面窗口：
    // 其“打开”动作应启动同目录下的主程序 ONENOTE.EXE，避免在 MacDock 顶部菜单栏点击后毫无反应。
    if (fnLow == L"onenotem.exe") {
        const std::filesystem::path oneNoteK = std::filesystem::path(app.exePath).parent_path() / L"ONENOTE.EXE";
        std::error_code ec;
        if (std::filesystem::exists(oneNoteK, ec)) {
            Launcher::Launch(oneNoteK.wstring());
            return true;
        }
    }
    const bool preferNativeRelaunch = tray_wake::PrefersAppNativeRelaunchWake(fnLow, app.pinKey);

    const bool isWeChatFamily =
        (app.pinKey == L"weixin" || app.pinKey.rfind(L"weixin#", 0) == 0 ||
         fnLow == L"weixin.exe" || fnLow == L"wechat.exe");
    const bool isQqFamily =
        (app.pinKey == L"qq" || app.pinKey == L"tim" || fnLow == L"qq.exe" || fnLow == L"tim.exe");
    const bool isQianniuFamily =
        (app.pinKey.rfind(L"aliworkbench", 0) == 0 || app.pinKey == L"qianniu" || app.pinKey == L"aliim" ||
         fnLow == L"aliworkbench.exe" || fnLow == L"qianniu.exe" || fnLow == L"aliim.exe");
    // 关键修复：微信/千牛多开槽位隐藏到托盘时 mainHwnd 可能为空，不可再要求 mainHwnd != nullptr！
    const bool isSpecificMultiAccountSlot =
        app.isMultiInstanceAccount || (app.pinKey.find(L'#') != std::wstring::npos);

    // 0. 微信/千牛等多开专属槽位：精准恢复对应 PID 绑定的可见主窗，绝不误切到第 1 个实例！
    if (isSpecificMultiAccountSlot) {
        HWND ownVisible = (app.mainHwnd && IsWindow(app.mainHwnd) && IsWindowVisible(app.mainHwnd))
                              ? app.mainHwnd
                              : FindBestAppMainWindow(app.exePath, app.pid, app.name,
                                                      /*allowHidden=*/false, /*strictPidOnly=*/true);
        if (ownVisible && IsWindow(ownVisible) && IsWindowVisible(ownVisible) && !IsHungAppWindow(ownVisible)) {
            if (!isWeChatFamily) {
                return Launcher::ActivateWindow(ownVisible);
            }
            wchar_t cls[96]{};
            GetClassNameW(ownVisible, cls, ARRAYSIZE(cls));
            wchar_t title[160]{};
            InternalGetWindowText(ownVisible, title, ARRAYSIZE(title));
            WINDOWPLACEMENT wxWp{sizeof(wxWp)};
            RECT wxRc{};
            if (GetWindowPlacement(ownVisible, &wxWp)) wxRc = wxWp.rcNormalPosition;
            else GetWindowRect(ownVisible, &wxRc);
            if (tray_wake::IsWeChatTrueMainWindowCandidate(cls, title, wxRc.right - wxRc.left,
                                                           wxRc.bottom - wxRc.top)) {
                return Launcher::ActivateWindow(ownVisible);
            }
        }
    }

    // 1. 查找当前已处于可见状态的主窗口（排除独立子聊天窗与 175x197 隐藏/浮层辅助窗对主面板唤醒的拦截）
    HWND visibleMain = isSpecificMultiAccountSlot
                           ? nullptr
                           : FindBestAppMainWindow(app.exePath, app.pid, app.name, /*allowHidden=*/false);
    if (!visibleMain && !isSpecificMultiAccountSlot && app.mainHwnd && IsWindow(app.mainHwnd) &&
        IsWindowVisible(app.mainHwnd)) {
        if (!IsBogusHelperWindow(app.mainHwnd, fnLow, true)) {
            visibleMain = app.mainHwnd;
        }
    }
    if (isWeChatFamily && visibleMain && IsWindow(visibleMain)) {
        wchar_t cls[96]{};
        GetClassNameW(visibleMain, cls, ARRAYSIZE(cls));
        wchar_t title[160]{};
        InternalGetWindowText(visibleMain, title, ARRAYSIZE(title));
        WINDOWPLACEMENT wxWp{sizeof(wxWp)};
        RECT wxRc{};
        if (GetWindowPlacement(visibleMain, &wxWp)) wxRc = wxWp.rcNormalPosition;
        else GetWindowRect(visibleMain, &wxRc);
        if (!tray_wake::IsWeChatTrueMainWindowCandidate(cls, title, wxRc.right - wxRc.left,
                                                        wxRc.bottom - wxRc.top)) {
            visibleMain = nullptr;
        }
    } else if (isQqFamily && visibleMain && IsWindow(visibleMain)) {
        // 若 QQ 主面板已隐藏到托盘、仅余独立聊天窗，点击托盘/Dock QQ 应优先把主面板唤出（除非没有隐藏主面板）
        wchar_t title[160]{};
        InternalGetWindowText(visibleMain, title, ARRAYSIZE(title));
        if (wcscmp(title, L"QQ") != 0 && wcscmp(title, L"TIM") != 0) {
            HWND hiddenTrueMain = FindBestAppMainWindow(app.exePath, app.pid,
                                                        (fnLow == L"tim.exe") ? L"TIM" : L"QQ",
                                                        /*allowHidden=*/true);
            if (hiddenTrueMain && hiddenTrueMain != visibleMain && !IsWindowVisible(hiddenTrueMain)) {
                visibleMain = nullptr;
            }
        }
    }
    if (visibleMain && IsWindow(visibleMain) && IsWindowVisible(visibleMain) && !IsHungAppWindow(visibleMain) &&
        !(preferNativeRelaunch && IsIconic(visibleMain))) {
        LOG(L"TrayBridge::ActivateOrLaunchBackgroundApp [VisibleMain]: %s hwnd=0x%p", app.name.c_str(),
            visibleMain);
        return Launcher::ActivateWindow(visibleMain);
    }

    // 2. 目标应用已收起到系统托盘（!IsWindowVisible）：先在当前交互线程授予前台解锁权限，再由后台工作线程执行唤醒，UI 0ms 阻塞
    {
        HWND curFg = GetForegroundWindow();
        const DWORD fgTid = curFg ? GetWindowThreadProcessId(curFg, nullptr) : 0;
        const DWORD selfTid = GetCurrentThreadId();
        const bool attached = (fgTid != 0 && fgTid != selfTid) && (AttachThreadInput(fgTid, selfTid, TRUE) != FALSE);
        AllowSetForegroundWindow(ASFW_ANY);
        if (app.pid != 0) AllowSetForegroundWindow(app.pid);
        for (DWORD p : app.pids) {
            if (p != 0) AllowSetForegroundWindow(p);
        }
        if (attached) AttachThreadInput(fgTid, selfTid, FALSE);
    }
    const BackgroundTrayApp copy = app;

    std::thread([copy, fnLow, isWeChatFamily, isQqFamily, isQianniuFamily, isSpecificMultiAccountSlot,
                 preferNativeRelaunch]() {
        try {
            AllowSetForegroundWindow(ASFW_ANY);
            const std::unordered_set<DWORD> familyPids =
                isSpecificMultiAccountSlot
                    ? std::unordered_set<DWORD>{copy.pid}
                    : CollectAppFamilyPids(copy.exePath, copy.pid, copy.pids);

            auto checkWokenWindow = [&]() -> HWND {
                HWND found = nullptr;
                if (isSpecificMultiAccountSlot) {
                    if (copy.mainHwnd && IsWindow(copy.mainHwnd) && IsWindowVisible(copy.mainHwnd)) {
                        found = copy.mainHwnd;
                    } else {
                        found = FindBestAppMainWindow(copy.exePath, copy.pid, copy.name,
                                                      /*allowHidden=*/false, /*strictPidOnly=*/true);
                    }
                } else {
                    const std::wstring prefTitle = isQqFamily
                                                       ? ((fnLow == L"tim.exe") ? L"TIM" : L"QQ")
                                                       : ((fnLow == L"cloudmusic.exe") ? L"网易云音乐" : copy.name);
                    found = FindBestAppMainWindow(copy.exePath, copy.pid, prefTitle, /*allowHidden=*/false);
                }
                if (!found || !IsWindow(found) || !IsWindowVisible(found)) return nullptr;
                // v2rayN：托盘点击可能只是把已关闭的窗口留在 iconic，不能当作唤醒成功去外部恢复，
                // 必须等应用自己的单实例入口把它真正显示出来（非最小化）。
                if (preferNativeRelaunch && IsIconic(found)) return nullptr;
                return found;
            };

            auto hasWebViewOrCefChild = [](HWND parent) -> bool {
                if (!parent || !IsWindow(parent)) return false;
                bool found = false;
                EnumChildWindows(
                    parent,
                    [](HWND child, LPARAM lp) -> BOOL {
                        wchar_t ccls[96]{};
                        if (GetClassNameW(child, ccls, ARRAYSIZE(ccls))) {
                            if (wcsncmp(ccls, L"Chrome_WidgetWin_", 17) == 0 ||
                                wcscmp(ccls, L"Chrome_RenderWidgetHostHWND") == 0 ||
                                wcscmp(ccls, L"Intermediate D3D Window") == 0 ||
                                wcscmp(ccls, L"CefBrowserWindow") == 0 ||
                                wcsstr(ccls, L"WebView") != nullptr) {
                                *reinterpret_cast<bool*>(lp) = true;
                                return FALSE;
                            }
                        }
                        return TRUE;
                    },
                    reinterpret_cast<LPARAM>(&found));
                return found;
            };

            // 阶段 A-1：原生托盘回调消息精准单发唤醒（微信 4.x 0x8385 + NIN_SELECT、Qt 0x8065 + NIN_SELECT、Electron/Tauri/WPF 等）
            const bool hadNativeTrayCallback =
                TryTriggerNativeTrayCallbackWindow(familyPids, copy.trayCallbackHwnd, copy.notifyUid,
                                                   /*fallbackPhase=*/false);
            if (hadNativeTrayCallback) {
                const int waitRounds = isWeChatFamily ? 12 : 7;
                for (int attempt = 0; attempt < waitRounds; ++attempt) {
                    Sleep(40);
                    if (HWND woken = checkWokenWindow(); woken && IsWindow(woken) && IsWindowVisible(woken)) {
                        LOG(L"TrayBridge::ActivateOrLaunchBackgroundApp [StageA1 NativeTray Woken]: %s hwnd=0x%p",
                            copy.name.c_str(), woken);
                        Launcher::ActivateWindow(woken);
                        return;
                    }
                }
            }

            // 阶段 A-2：仅当 Stage A-1 未唤出可见主窗且协议允许二阶段兼容补发时才执行；
            // BUG 5 铁律：微信 4.x (WeChat4NotifyV4) 与 Qt 托盘为 Toggle 切换，禁止二次发点击把刚弹出的窗口又藏回去！
            if (TryTriggerNativeTrayCallbackWindow(familyPids, copy.trayCallbackHwnd, copy.notifyUid,
                                                   /*fallbackPhase=*/true)) {
                for (int attempt = 0; attempt < 5; ++attempt) {
                    Sleep(45);
                    if (HWND woken = checkWokenWindow(); woken && IsWindow(woken) && IsWindowVisible(woken)) {
                        LOG(L"TrayBridge::ActivateOrLaunchBackgroundApp [StageA2 FallbackTray Woken]: %s hwnd=0x%p",
                            copy.name.c_str(), woken);
                        Launcher::ActivateWindow(woken);
                        return;
                    }
                }
            }

            // 阶段 B：通过系统托盘 UIA InvokePattern 触发（多开同名槽位或微信已发过单次原生托盘唤醒时严禁再发一次 Toggle！）
            if (!(isSpecificMultiAccountSlot && isWeChatFamily) && !(hadNativeTrayCallback && isWeChatFamily)) {
                bool invoked = false;
                {
                    ScopedComInit comInit(COINIT_MULTITHREADED);
                    if (!copy.tooltip.empty()) invoked = TrayBridge::InvokeTrayIcon(copy.tooltip);
                    if (!invoked && !copy.name.empty()) invoked = TrayBridge::InvokeTrayIcon(copy.name);
                    if (!invoked && fnLow == L"cloudmusic.exe") invoked = TrayBridge::InvokeTrayIcon(L"网易云音乐");
                    if (!invoked && isWeChatFamily) invoked = TrayBridge::InvokeTrayIcon(L"微信");
                    if (!invoked && !fnLow.empty()) {
                        const std::wstring stem = std::filesystem::path(fnLow).stem().wstring();
                        if (stem.size() >= 3) invoked = TrayBridge::InvokeTrayIcon(stem);
                    }
                    if (!invoked && isQqFamily) invoked = TrayBridge::InvokeTrayIcon(L"QQ");
                    if (!invoked && isQianniuFamily) invoked = TrayBridge::InvokeTrayIcon(L"千牛");
                }
                if (invoked) {
                    for (int attempt = 0; attempt < 5; ++attempt) {
                        Sleep(45);
                        if (HWND woken = checkWokenWindow(); woken && IsWindow(woken) && IsWindowVisible(woken)) {
                            LOG(L"TrayBridge::ActivateOrLaunchBackgroundApp [StageB UIA Woken]: %s hwnd=0x%p",
                                copy.name.c_str(), woken);
                            Launcher::ActivateWindow(woken);
                            return;
                        }
                    }
                }
            }

            const std::wstring pinKeyLow = AppResolver::NormalizeLower(copy.pinKey);
            const std::wstring exePathLow = AppResolver::NormalizeLower(copy.exePath);
            const bool isMsixApp =
                tray_wake::IsMsixProtectedExePath(exePathLow) || fnLow == L"chatgpt.exe";
            const bool skipDirectHiddenWake =
                preferNativeRelaunch ||
                tray_wake::ShouldSkipDirectHiddenWindowShow(fnLow, pinKeyLow, exePathLow);

            // 需求 4 核心防线（ChatGPT 等 MSIX/WindowsApps 应用）：
            // 严禁走 Stage B2 强显隐藏 Electron 伴侣窗或 Stage C 裸启受保护 WindowsApps exe（会触发拒访或崩溃闪退）；
            // 直接读取存活进程的包 AUMID 并经 Out-of-Proc COM IApplicationActivationManager 干净唤醒！
            if (isMsixApp) {
                std::wstring msixAumid;
                for (DWORD p : familyPids) {
                    if (p <= 4) continue;
                    if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p)) {
                        UINT32 aLen = 0;
                        if (GetApplicationUserModelId(hp, &aLen, nullptr) == ERROR_INSUFFICIENT_BUFFER && aLen > 1) {
                            std::wstring rawAumid(aLen, L'\0');
                            if (GetApplicationUserModelId(hp, &aLen, rawAumid.data()) == ERROR_SUCCESS) {
                                while (!rawAumid.empty() && rawAumid.back() == L'\0') rawAumid.pop_back();
                                if (!rawAumid.empty()) {
                                    msixAumid = std::move(rawAumid);
                                    CloseHandle(hp);
                                    break;
                                }
                            }
                        }
                        CloseHandle(hp);
                    }
                }
                if (!msixAumid.empty()) {
                    ScopedComInit comInit(COINIT_APARTMENTTHREADED);
                    winrt::com_ptr<IApplicationActivationManager> aam;
                    if (SUCCEEDED(CoCreateInstance(CLSID_ApplicationActivationManager, nullptr,
                                                   CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(aam.put()))) &&
                        aam) {
                        DWORD activatedPid = 0;
                        if (SUCCEEDED(aam->ActivateApplication(msixAumid.c_str(), nullptr, AO_NONE, &activatedPid))) {
                            LOG(L"TrayBridge::ActivateOrLaunchBackgroundApp [MSIX AAM Woken]: %s aumid=%s",
                                copy.name.c_str(), msixAumid.c_str());
                            return;
                        }
                    }
                }
                LOG(L"TrayBridge::ActivateOrLaunchBackgroundApp [MSIX SkipUnsafeFallback]: %s", copy.name.c_str());
                return;
            }

            // 阶段 B2（架构铁律：必须排在 Stage C ReLaunch 之前！直接唤醒同进程已存在的隐藏主窗口，绝不先盲目重启 .exe 弹新登录窗！）
            // 需求 2 防线：对飞书/Lark 等 Electron 单实例应用跳过跨进程暴力 ShowWindow 隐藏 Chrome_WidgetWin_1，
            // 防止绕过其内部托盘/渲染恢复状态机导致弹出后完全无法操作！
            if (!skipDirectHiddenWake) {
                const std::wstring wantTitle = isQqFamily
                                                   ? ((fnLow == L"tim.exe") ? L"TIM" : L"QQ")
                                                   : ((fnLow == L"qqmusic.exe") ? L"QQ音乐"
                                                      : (fnLow == L"cloudmusic.exe") ? L"网易云音乐"
                                                      : (fnLow == L"wegame.exe") ? L"WeGame"
                                                      : (isWeChatFamily ? L"微信" : copy.name));
                HWND hiddenMain = (copy.mainHwnd && IsWindow(copy.mainHwnd) &&
                                   !IsBogusHelperWindow(copy.mainHwnd, fnLow, true))
                                      ? copy.mainHwnd
                                      : FindBestAppMainWindow(copy.exePath, copy.pid, wantTitle,
                                                              /*allowHidden=*/true,
                                                              /*strictPidOnly=*/isSpecificMultiAccountSlot);
                if (hiddenMain && IsWindow(hiddenMain)) {
                    wchar_t hCls[96]{};
                    GetClassNameW(hiddenMain, hCls, ARRAYSIZE(hCls));
                    DWORD targetPid = 0;
                    GetWindowThreadProcessId(hiddenMain, &targetPid);
                    AllowSetForegroundWindow(ASFW_ANY);
                    if (targetPid != 0) AllowSetForegroundWindow(targetPid);
                    DWORD_PTR dummyRes = 0;
                    SendMessageTimeoutW(hiddenMain, WM_SYSCOMMAND, SC_RESTORE, 0,
                                        SMTO_ABORTIFHUNG | SMTO_NORMAL, 120, &dummyRes);
                    ShowWindowAsync(hiddenMain, SW_SHOW);
                    WINDOWPLACEMENT wp{sizeof(wp)};
                    const bool restoreMax =
                        GetWindowPlacement(hiddenMain, &wp) && ((wp.flags & WPF_RESTORETOMAXIMIZED) != 0);
                    ShowWindowAsync(hiddenMain, restoreMax ? SW_SHOWMAXIMIZED : SW_RESTORE);
                    if (wcsncmp(hCls, L"HwndWrapper[", 12) == 0 || wcscmp(hCls, L"OrpheusBrowserHost") == 0 ||
                        wcsncmp(hCls, L"mmui::", 6) == 0 || wcsncmp(hCls, L"Qt", 2) == 0 ||
                        hasWebViewOrCefChild(hiddenMain)) {
                        PostMessageW(hiddenMain, WM_ACTIVATE, WA_ACTIVE, 0);
                        RedrawWindow(hiddenMain, nullptr, nullptr,
                                     RDW_INVALIDATE | RDW_FRAME | RDW_UPDATENOW | RDW_ALLCHILDREN);
                    }
                    for (int attempt = 0; attempt < 8; ++attempt) {
                        Sleep(35);
                        if (IsWindowVisible(hiddenMain)) {
                            LOG(L"TrayBridge::ActivateOrLaunchBackgroundApp [StageB2 DirectMainWake]: %s hwnd=0x%p",
                                copy.name.c_str(), hiddenMain);
                            Launcher::ActivateWindow(hiddenMain);
                            return;
                        }
                    }
                }
            }

            // 阶段 C（最终安全兜底）：实时复核进程是否仍存活；若进程存活且属于微信/QQ/千牛/企微/钉钉/TG/Discord/代理软件，
            // 严格禁止再次执行 exe（杜绝弹出全新微信登录窗口！）；飞书（Electron 单实例）与网易云等支持原生单实例 IPC 恢复。
            const std::unordered_set<DWORD> livePidsNow =
                isSpecificMultiAccountSlot
                    ? std::unordered_set<DWORD>{}
                    : CollectAppFamilyPids(copy.exePath, 0, {});
            const bool processStillAlive = !livePidsNow.empty() || !familyPids.empty();
            const std::wstring launchExe = ResolveLaunchableMainExe(copy.exePath);
            const bool allowSafeSingleInstanceRelaunch =
                !launchExe.empty() &&
                (!processStillAlive ||
                 tray_wake::CanRelaunchExeWhenProcessAlive(fnLow, pinKeyLow, isSpecificMultiAccountSlot));
            if (allowSafeSingleInstanceRelaunch) {
                const std::wstring relaunchArgs = (fnLow == L"cloudmusic.exe") ? L"--orpheus" : L"";
                bool launched = LaunchDeElevatedViaExplorerToken(launchExe, relaunchArgs);
                if (!launched) {
                    // 360 安全卫士 / 360 杀毒 / Windhawk 等需常规 Shell 通道（带 COM STA）拉起主界面
                    ScopedComInit comInit(COINIT_APARTMENTTHREADED);
                    AllowSetForegroundWindow(ASFW_ANY);
                    const std::wstring workDir = std::filesystem::path(launchExe).parent_path().wstring();
                    SHELLEXECUTEINFOW sei{sizeof(sei)};
                    sei.lpFile = launchExe.c_str();
                    sei.lpParameters = relaunchArgs.empty() ? nullptr : relaunchArgs.c_str();
                    sei.lpDirectory = workDir.empty() ? nullptr : workDir.c_str();
                    sei.nShow = SW_SHOWNORMAL;
                    launched = (ShellExecuteExW(&sei) != FALSE);
                }
                if (launched) {
                    const int maxPoll = (fnLow == L"cloudmusic.exe") ? 14 : 22;
                    for (int attempt = 0; attempt < maxPoll; ++attempt) {
                        Sleep(65);
                        HWND woken = checkWokenWindow();
                        if (woken && IsWindow(woken) && IsWindowVisible(woken)) {
                            LOG(L"TrayBridge::ActivateOrLaunchBackgroundApp [StageC ReLaunch Woken]: %s hwnd=0x%p",
                                copy.name.c_str(), woken);
                            Launcher::ActivateWindow(woken);
                            return;
                        }
                    }
                    LOG(L"TrayBridge::ActivateOrLaunchBackgroundApp [StageC NoVisibleWindow]: %s",
                        copy.name.c_str());
                }
            } else {
                LOG(L"TrayBridge::ActivateOrLaunchBackgroundApp [StageC BlockedForLiveProcess]: %s exe=%s pin=%s alive=%zu",
                    copy.name.c_str(), fnLow.c_str(), pinKeyLow.c_str(), familyPids.size());
            }
        } catch (...) {
        }
    }).detach();
    return true;
}

bool TrayBridge::TryWakeAppByNativeRelaunch(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) return false;

    std::wstring exePath;
    if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buf[32768]{};
        DWORD len = ARRAYSIZE(buf);
        if (QueryFullProcessImageNameW(hp, 0, buf, &len) && len > 0) {
            exePath.assign(buf, len);
        }
        CloseHandle(hp);
    }
    if (exePath.empty()) return false;

    const std::wstring fnLow =
        AppResolver::NormalizeLower(std::filesystem::path(exePath).filename().wstring());
    if (!tray_wake::PrefersAppNativeRelaunchWake(fnLow, L"")) return false;

    const DWORD pidCopy = pid;
    std::thread([exePath, pidCopy, hwnd]() {
        AllowSetForegroundWindow(ASFW_ANY);
        AllowSetForegroundWindow(pidCopy);
        bool launched = LaunchDeElevatedViaExplorerToken(exePath);
        if (!launched) {
            ScopedComInit comInit(COINIT_APARTMENTTHREADED);
            const std::wstring workDir = std::filesystem::path(exePath).parent_path().wstring();
            SHELLEXECUTEINFOW sei{sizeof(sei)};
            sei.lpFile = exePath.c_str();
            sei.lpDirectory = workDir.empty() ? nullptr : workDir.c_str();
            sei.nShow = SW_SHOWNORMAL;
            launched = (ShellExecuteExW(&sei) != FALSE);
        }
        if (!launched) {
            LOG(L"TrayBridge::TryWakeAppByNativeRelaunch [LaunchFailed]: %s", exePath.c_str());
            return;
        }
        for (int attempt = 0; attempt < 26; ++attempt) {
            Sleep(65);
            HWND woken = (hwnd && IsWindow(hwnd) && IsWindowVisible(hwnd) && !IsIconic(hwnd))
                             ? hwnd
                             : FindBestAppMainWindow(exePath, pidCopy, L"v2rayN", /*allowHidden=*/false);
            if (woken && IsWindow(woken) && IsWindowVisible(woken) && !IsIconic(woken)) {
                Launcher::ActivateWindow(woken);
                LOG(L"TrayBridge::TryWakeAppByNativeRelaunch [Woken]: %s hwnd=0x%p",
                    exePath.c_str(), woken);
                return;
            }
        }
        LOG(L"TrayBridge::TryWakeAppByNativeRelaunch [Timeout]: %s", exePath.c_str());
    }).detach();
    return true;
}

std::vector<TrayIconEntry> TrayBridge::EnumerateTrayIcons() {
    std::vector<TrayIconEntry> out;
    winrt::com_ptr<IUIAutomation> uia;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(uia.put()))) ||
        !uia) {
        return out;
    }

    if (HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        if (HWND notify = FindWindowExW(tray, nullptr, L"TrayNotifyWnd", nullptr)) {
            CollectFromHwnd(uia.get(), notify, false, out);
        }
        // Windows 11 22H2~25H2 固定托盘图标直接承载于 Shell_TrayWnd 下 XAML DesktopWindowContentBridge
        CollectFromHwnd(uia.get(), tray, false, out);
    }
    if (HWND overflow = FindWindowW(L"NotifyIconOverflowWindow", nullptr)) {
        CollectFromHwnd(uia.get(), overflow, true, out);
    }
    if (HWND topOverflow = FindWindowW(L"TopLevelWindowForOverflowXamlIsland", nullptr)) {
        CollectFromHwnd(uia.get(), topOverflow, true, out);
    }
    return out;
}

bool TrayBridge::InvokeTrayIcon(const std::wstring& name) {
    if (name.empty()) return false;
    winrt::com_ptr<IUIAutomation> uia;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(uia.put()))) ||
        !uia) {
        return false;
    }

    // 覆盖 Windows 10 TrayNotifyWnd、Windows 11 Shell_TrayWnd (XAML DesktopWindowContentBridge 托盘区，排除 Appid: 任务栏固定项)、
    // 经典 NotifyIconOverflowWindow 与 Windows 11 TopLevelWindowForOverflowXamlIsland
    if (HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        if (HWND notify = FindWindowExW(tray, nullptr, L"TrayNotifyWnd", nullptr)) {
            if (TryInvokeInHwnd(uia.get(), notify, name)) return true;
        }
        // Windows 11 22H2~25H2 固定托盘图标直接位于 Shell_TrayWnd 下 XAML Island 中
        winrt::com_ptr<IUIAutomationElement> rootEl;
        if (SUCCEEDED(uia->ElementFromHandle(tray, rootEl.put())) && rootEl) {
            VARIANT varBtn{};
            varBtn.vt = VT_I4;
            varBtn.lVal = UIA_ButtonControlTypeId;
            winrt::com_ptr<IUIAutomationCondition> btnCond;
            if (SUCCEEDED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, varBtn, btnCond.put())) && btnCond) {
                winrt::com_ptr<IUIAutomationElementArray> arr;
                if (SUCCEEDED(rootEl->FindAll(TreeScope_Descendants, btnCond.get(), arr.put())) && arr) {
                    const std::wstring wantLow = AppResolver::NormalizeLower(name);
                    int cnt = 0;
                    arr->get_Length(&cnt);
                    for (int i = 0; i < cnt && i < 160; ++i) {
                        winrt::com_ptr<IUIAutomationElement> item;
                        if (FAILED(arr->GetElement(i, item.put())) || !item) continue;
                        BSTR bAid = nullptr, bNm = nullptr;
                        std::wstring aid, nm;
                        if (SUCCEEDED(item->get_CurrentAutomationId(&bAid)) && bAid) {
                            aid.assign(bAid, SysStringLen(bAid));
                            SysFreeString(bAid);
                        }
                        if (aid.rfind(L"Appid:", 0) == 0) continue;
                        if (SUCCEEDED(item->get_CurrentName(&bNm)) && bNm) {
                            nm.assign(bNm, SysStringLen(bNm));
                            SysFreeString(bNm);
                        }
                        const std::wstring nmLow = AppResolver::NormalizeLower(nm);
                        if (nmLow.empty() || nmLow.find(L"关闭") != std::wstring::npos ||
                            nmLow.find(L"退出") != std::wstring::npos ||
                            nmLow.find(L"隐藏") != std::wstring::npos) {
                            continue;
                        }
                        if (nmLow == wantLow || (wantLow.size() >= 2 && nmLow.find(wantLow) != std::wstring::npos)) {
                            winrt::com_ptr<IUIAutomationInvokePattern> inv;
                            if (SUCCEEDED(item->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(inv.put()))) &&
                                inv && SUCCEEDED(inv->Invoke())) {
                                return true;
                            }
                        }
                    }
                }
            }
        }
    }
    if (HWND overflow = FindWindowW(L"NotifyIconOverflowWindow", nullptr)) {
        if (TryInvokeInHwnd(uia.get(), overflow, name)) return true;
    }
    if (HWND topOverflow = FindWindowW(L"TopLevelWindowForOverflowXamlIsland", nullptr)) {
        if (TryInvokeInHwnd(uia.get(), topOverflow, name)) return true;
    }
    return false;
}

namespace {

constexpr int kNativeCmdIdBase = 100000;

std::wstring CleanWin32MenuLabel(const std::wstring& raw) {
    std::wstring out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == L'\t') break;
        // 剥离 (&X) 形式的 Win32 助记符括号
        if (raw[i] == L'(' && i + 3 < raw.size() && raw[i + 1] == L'&' && raw[i + 3] == L')') {
            i += 3;
            continue;
        }
        if (raw[i] == L'&') {
            if (i + 1 < raw.size() && raw[i + 1] == L'&') {
                out.push_back(L'&');
                ++i;
            }
            continue;
        }
        out.push_back(raw[i]);
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'\r' || out.back() == L'\n')) {
        out.pop_back();
    }
    return out;
}

void ExtractWin32HMenuTree(HMENU hMenu, int depth, std::vector<ContextMenuItem>& outItems) {
    if (!hMenu || depth > 3) return;
    const int count = GetMenuItemCount(hMenu);
    if (count <= 0) return;

    for (int i = 0; i < count; ++i) {
        const UINT state = GetMenuState(hMenu, static_cast<UINT>(i), MF_BYPOSITION);
        if (state == 0xFFFFFFFF) continue;

        if ((state & MF_SEPARATOR) != 0) {
            if (!outItems.empty() && !outItems.back().separator) {
                outItems.push_back(ContextMenuItem::Separator());
            }
            continue;
        }

        wchar_t textBuf[256]{};
        GetMenuStringW(hMenu, static_cast<UINT>(i), textBuf, ARRAYSIZE(textBuf), MF_BYPOSITION);
        const std::wstring label = CleanWin32MenuLabel(textBuf);
        if (label.empty()) {
            if (!outItems.empty() && !outItems.back().separator) {
                outItems.push_back(ContextMenuItem::Separator());
            }
            continue;
        }

        ContextMenuItem item;
        item.label = label;
        item.enabled = ((state & (MF_DISABLED | MF_GRAYED)) == 0);
        item.checked = ((state & MF_CHECKED) != 0);
        item.destructive = (label == L"退出" || label == L"Exit" || label == L"Quit");

        HMENU hSub = GetSubMenu(hMenu, i);
        if (hSub != nullptr) {
            ExtractWin32HMenuTree(hSub, depth + 1, item.children);
            item.id = 0;
        } else {
            const UINT rawId = GetMenuItemID(hMenu, i);
            if (rawId == 0xFFFFFFFF || rawId == 0) {
                item.enabled = false;
            } else {
                item.id = kNativeCmdIdBase + static_cast<int>(rawId);
            }
        }
        outItems.push_back(std::move(item));
    }

    while (!outItems.empty() && outItems.back().separator) {
        outItems.pop_back();
    }
}

struct TrayRightClickTarget {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    UINT callbackMsg = 0;
    WPARAM uid = 0;
    bool supportsWin32HMenu = false;
    bool usesContextMenuLParam = false;
    bool postsWalkContextMenuEvent = false;
};

TrayRightClickTarget FindTrayRightClickTarget(const BackgroundTrayApp& app) {
    const bool isMultiSlot = app.isMultiInstanceAccount || (app.pinKey.find(L'#') != std::wstring::npos);
    const std::unordered_set<DWORD> familyPids =
        (isMultiSlot && app.pid != 0) ? std::unordered_set<DWORD>{app.pid}
                                      : CollectAppFamilyPids(app.exePath, app.pid, app.pids);
    TrayRightClickTarget found{};
    if (familyPids.empty()) return found;

    auto matchHwnd = [&](HWND hwnd) -> bool {
        if (!hwnd || !IsWindow(hwnd)) return false;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == 0 || familyPids.find(pid) == familyPids.end()) return false;

        wchar_t title[128]{};
        InternalGetWindowText(hwnd, title, ARRAYSIZE(title));
        wchar_t cls[128]{};
        GetClassNameW(hwnd, cls, ARRAYSIZE(cls));

        // 1. Tauri / WRY tray_icon_app (如 Clash Verge -> #32768 原生 HMENU)
        if (wcscmp(cls, L"tray_icon_app") == 0) {
            found = {hwnd, pid, 0x1772, (app.notifyUid != 0) ? app.notifyUid : 2, true, false};
            return true;
        }
        // 2. Electron / Chromium / OwlElectron (如 WorkBuddy / Antigravity / ChatGPT / Chrome)
        if (wcscmp(cls, L"Chrome_StatusTrayWindow") == 0) {
            found = {hwnd, pid, WM_APP + 1 /*0x8001*/, (app.notifyUid != 0) ? app.notifyUid : 1, true, false};
            return true;
        }
        if (wcsstr(cls, L"NotifyIconHostWindow") != nullptr) {
            found = {hwnd, pid, WM_APP + 1 /*0x8001*/, (app.notifyUid != 0) ? app.notifyUid : 1, true, false};
            return true;
        }
        // 3. 抖音托盘守护 (douyin_tray.exe, Cls="TRAY_CLASS")
        if (wcscmp(cls, L"TRAY_CLASS") == 0) {
            found = {hwnd, pid, 0x041B, (app.notifyUid != 0) ? app.notifyUid : 0x65, false, true};
            return true;
        }
        // 4. 网易 UU 远程 (GameViewer.exe, Title="CA4BDE8A-7139-44FE-96B2-9CF79E381B20")
        if (_wcsicmp(title, L"CA4BDE8A-7139-44FE-96B2-9CF79E381B20") == 0) {
            found = {hwnd, pid, 0x07E9, 1, false, false};
            return true;
        }
        // 5. 微信 4.2 / Qt5/Qt6 ("WxTrayIconMessageWindow" / "QTrayIconMessageWindow")
        if (wcscmp(title, L"WxTrayIconMessageWindow") == 0 ||
            wcsstr(cls, L"WxTrayIconMessageWindowClass") != nullptr) {
            found = {hwnd, pid, 0x8385, 0, false, true};
            return true;
        }
        if (wcscmp(title, L"QTrayIconMessageWindow") == 0 ||
            wcsstr(title, L"TrayIconMessageWindow") != nullptr ||
            wcsstr(cls, L"QSystemTrayIconSys") != nullptr) {
            found = {hwnd, pid, WM_APP + 101 /*0x8065*/, 0, false, true};
            return true;
        }
        // 6. H.NotifyIcon (如 v2rayN.exe, Cls="H.NotifyIcon_*")
        if (wcsncmp(cls, L"H.NotifyIcon_", 13) == 0) {
            found = {hwnd, pid, WM_USER + 1 /*0x0401*/, app.notifyUid, false, true};
            return true;
        }
        // 7. Listary ("ListaryRustTrayHost") — 机器码实证 uCallbackMessage = 0x8055 (NOTIFYICON_VERSION_4, LOWORD(lParam)==0x7B)
        if (wcscmp(cls, L"ListaryRustTrayHost") == 0) {
            found = {hwnd, pid, 0x8055, (app.notifyUid != 0) ? app.notifyUid : 1, true, true};
            return true;
        }
        // 7B. Google Gemini ("Gemini.AppLauncher.MessageWindow") — 机器码实证 uCallbackMessage = WM_APP (0x8000), LOWORD(lParam)==0x205
        if (wcscmp(cls, L"Gemini.AppLauncher.MessageWindow") == 0) {
            found = {hwnd, pid, WM_APP /*0x8000*/, (app.notifyUid != 0) ? app.notifyUid : 1, true, false};
            return true;
        }
        // 7C. 噜噜伴伴 ("HwndWrapper[Mochi.Desktop;;...]") — IL 实证 uCallbackMessage = 0x042A (WM_USER+42), 挂在无 Owner 的根窗口上
        if (wcsncmp(cls, L"HwndWrapper[Mochi.Desktop", 25) == 0 && GetWindow(hwnd, GW_OWNER) == nullptr) {
            found = {hwnd, pid, 0x042A /*WM_USER+42*/, (app.notifyUid != 0) ? app.notifyUid : 1, false, false};
            return true;
        }
        // 8. Everything ("EVERYTHING_TASKBAR_NOTIFICATION")
        if (wcscmp(cls, L"EVERYTHING_TASKBAR_NOTIFICATION") == 0) {
            found = {hwnd, pid, WM_USER, 0, true, false};
            return true;
        }
        // 9. .NET WinForms NotifyIcon ("WindowsForms10.Window.*") -> 微软官方固定常量 WM_USER + 1024 (0x0800)
        if (wcsncmp(cls, L"WindowsForms10.", 15) == 0 && !IsWindowVisible(hwnd)) {
            found = {hwnd, pid, WM_USER + 1024 /*0x0800*/, (app.notifyUid != 0) ? app.notifyUid : 1, false, true};
            return true;
        }
        // 10. Walk（Go lxn/walk 框架，如 Tailscale VPN 的 tailscale-ipn.exe）：托盘图标窗 cls="WalkNotifyIconSink"，
        //     回调消息为 lxn/walk 的 notifyIconMessageID = WM_USER+3(0x0403)，首个图标 uID=0；
        //     该窗口收到 WM_CONTEXTMENU 时弹出原生托盘菜单，故只送这一条（绝不能先送 RBUTTONDOWN/UP，会置 disableShowContextMenu 挡住菜单）。
        if (wcscmp(cls, L"WalkNotifyIconSink") == 0) {
            found = {hwnd, pid, 0x0403 /*WM_USER+3*/, 0, false, false, true};
            return true;
        }
        return false;
    };

    // 优先精准匹配该实例已绑定的 trayCallbackHwnd，确保微信/千牛多开右键绝不弹出其他实例的菜单！
    if (app.trayCallbackHwnd && matchHwnd(app.trayCallbackHwnd)) {
        return found;
    }

    HWND msgChild = nullptr;
    while ((msgChild = FindWindowExW(HWND_MESSAGE, msgChild, nullptr, nullptr)) != nullptr) {
        if (matchHwnd(msgChild)) return found;
    }

    struct EnumCtx {
        const std::function<bool(HWND)>* fn = nullptr;
        bool done = false;
    };
    std::function<bool(HWND)> fnWrap = matchHwnd;
    EnumCtx ectx{&fnWrap, false};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<EnumCtx*>(lp);
            if ((*c->fn)(hwnd)) {
                c->done = true;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ectx));
    if (found.hwnd) return found;

    // UX-01 安全红线：严禁对未知协议的自定义托盘窗口（如网易云 orpheus_trayicon_window）或 app.mainHwnd
    // 盲猜并群发 WM_USER / WM_APP 消息（极易命中目标软件内部退出/销毁消息或空指针解引用导致第三方软件瞬间闪退！）
    // 仅放行明确遵循 Hardcodet.NotifyIcon.Wpf 协议的 WindowMessageSink / WPFTaskbarIcon，其余未登记协议一律返回空，
    // 交由安全验证后的 Explorer 原生代理或 MacDock 安全兜底菜单处理。
    auto matchKnownWpfSink = [&](HWND hwnd) -> bool {
        if (!hwnd || !IsWindow(hwnd)) return false;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == 0 || familyPids.find(pid) == familyPids.end()) return false;
        wchar_t cls[128]{};
        GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
        if (wcscmp(cls, L"WindowMessageSink") == 0 || wcsncmp(cls, L"WPFTaskbarIcon", 14) == 0) {
            found = {hwnd, pid, WM_USER /*0x0400*/, (app.notifyUid != 0) ? app.notifyUid : 0, false, true};
            return true;
        }
        return false;
    };
    msgChild = nullptr;
    while ((msgChild = FindWindowExW(HWND_MESSAGE, msgChild, nullptr, nullptr)) != nullptr) {
        if (matchKnownWpfSink(msgChild)) return found;
    }
    return found;
}

// 仅枚举协议 100% 确证的多窗托盘宿主（如噜噜伴伴 Mochi.Desktop 的 HwndWrapper[Mochi.Desktop* -> 0x042A），
// 严禁对未知隐藏窗口群发盲猜 WM_USER/WM_APP 消息！
std::vector<TrayRightClickTarget> CollectExtraHiddenTrayTargets(const BackgroundTrayApp& app,
                                                                const std::unordered_set<DWORD>& familyPids,
                                                                HWND skipHwnd) {
    std::vector<TrayRightClickTarget> extras;
    if (familyPids.empty()) return extras;

    auto considerHwnd = [&](HWND hwnd) {
        if (!hwnd || hwnd == skipHwnd || !IsWindow(hwnd)) return;
        if (extras.size() >= 6) return;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == 0 || familyPids.find(pid) == familyPids.end()) return;
        wchar_t cls[128]{};
        if (!GetClassNameW(hwnd, cls, ARRAYSIZE(cls))) return;
        if (wcsncmp(cls, L"HwndWrapper[Mochi.Desktop", 25) != 0) return;
        for (const auto& ex : extras) {
            if (ex.hwnd == hwnd) return;
        }
        extras.push_back({hwnd, pid, 0x042A /*WM_USER+42*/, (app.notifyUid != 0) ? app.notifyUid : 1, false, false});
    };

    struct ExtraCtx {
        const std::function<void(HWND)>* fn = nullptr;
    };
    std::function<void(HWND)> fnWrap = considerHwnd;
    ExtraCtx ectx{&fnWrap};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            (*reinterpret_cast<ExtraCtx*>(lp)->fn)(hwnd);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ectx));
    return extras;
}

std::atomic<int> g_explorerTrayProxyDepth{0};

struct ExplorerTrayProxyGuard {
    struct StealthWindowSave {
        HWND hwnd = nullptr;
        LONG_PTR origExStyle = 0;
        bool addedLayered = false;
        COLORREF origCrKey = 0;
        BYTE origAlpha = 255;
        DWORD origFlags = 0;
        bool hadOrigLwa = false;
        bool hasClipRgn = false;
    };

    HWND shellTray = nullptr;
    HWND win11Overflow = nullptr;
    HWND classicOverflow = nullptr;
    bool weShowedShellTray = false;
    bool weOpenedOverflow = false;
    bool active = false;
    std::vector<StealthWindowSave> stealthSaves;

    StealthWindowSave* FindOrCreateSave(HWND hwnd) {
        if (!hwnd || !IsWindow(hwnd)) return nullptr;
        for (auto& s : stealthSaves) {
            if (s.hwnd == hwnd) return &s;
        }
        StealthWindowSave sv;
        sv.hwnd = hwnd;
        sv.origExStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if ((sv.origExStyle & WS_EX_LAYERED) != 0) {
            sv.hadOrigLwa = (GetLayeredWindowAttributes(hwnd, &sv.origCrKey, &sv.origAlpha, &sv.origFlags) != FALSE);
        } else {
            sv.addedLayered = true;
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, sv.origExStyle | WS_EX_LAYERED);
        }
        SetLayeredWindowAttributes(hwnd, 0, 1, LWA_ALPHA);
        stealthSaves.push_back(sv);
        return &stealthSaves.back();
    }

    // 双重隐身护盾（兼容 Win10 经典任务栏 + Win11 22H2~25H2 DirectComposition XAML 任务栏/溢出框）：
    // LWA_ALPHA=1 叠加内核 SetWindowRgn(0×0 空裁剪区)，DWM 将整个任务栏/溢出框 100% 裁剪隐形（零像素弹出），
    // 同时不影响 GetWindowRect、工作区与 UIA 元素树枚举！
    bool ApplyStealthEmptyClip(HWND hwnd) {
        StealthWindowSave* sv = FindOrCreateSave(hwnd);
        if (!sv) return false;
        HRGN emptyRgn = CreateRectRgn(0, 0, 0, 0);
        if (!emptyRgn) return false;
        if (SetWindowRgn(hwnd, emptyRgn, TRUE) != 0) {
            sv->hasClipRgn = true;
            return true;
        }
        DeleteObject(emptyRgn);
        return false;
    }

    // 仅在真正发送鼠标右键的 ~35ms 窗口期内，在目标托盘图标中心开启一个 3×3 物理像素针孔（藏于光标尖端下、肉眼完全不可见），
    // 既杜绝底部原任务栏或溢出框弹出，又让 WindowFromPoint 即使在 Chrome/VSCode 最大化遮挡时也能 100% 精准命中目标图标！
    bool ApplyStealthPinholeAt(HWND hwnd, int screenX, int screenY) {
        StealthWindowSave* sv = FindOrCreateSave(hwnd);
        if (!sv) return false;
        RECT winRc{};
        if (!GetWindowRect(hwnd, &winRc)) return false;
        const auto pin = tray_wake::ComputeTrayPinholeClipRect(winRc.left, winRc.top, winRc.right, winRc.bottom,
                                                               screenX, screenY, 1);
        if (!pin.valid) return false;
        HRGN pinRgn = CreateRectRgn(pin.left, pin.top, pin.right, pin.bottom);
        if (!pinRgn) return false;
        if (SetWindowRgn(hwnd, pinRgn, TRUE) != 0) {
            sv->hasClipRgn = true;
            return true;
        }
        DeleteObject(pinRgn);
        return false;
    }

    void ApplyStealthTransparency(HWND hwnd) {
        (void)ApplyStealthEmptyClip(hwnd);
    }

    void RestoreStealthAttributes(bool keepClipIfStillVisible, std::vector<HWND>& outDeferredUnclip) {
        for (auto it = stealthSaves.rbegin(); it != stealthSaves.rend(); ++it) {
            if (!it->hwnd || !IsWindow(it->hwnd)) continue;
            const bool stillVisible = (IsWindowVisible(it->hwnd) != FALSE);
            if (it->hasClipRgn) {
                if (keepClipIfStillVisible && stillVisible) {
                    // 严禁在窗口仍可见时提前撤掉 0×0 裁剪区，防止底部原任务栏闪烁 1 帧！
                    outDeferredUnclip.push_back(it->hwnd);
                } else {
                    SetWindowRgn(it->hwnd, nullptr, TRUE);
                }
            }
            if (it->addedLayered) {
                SetLayeredWindowAttributes(it->hwnd, 0, 255, LWA_ALPHA);
                const LONG_PTR curEx = GetWindowLongPtrW(it->hwnd, GWL_EXSTYLE);
                SetWindowLongPtrW(it->hwnd, GWL_EXSTYLE, curEx & ~WS_EX_LAYERED);
            } else if (it->hadOrigLwa) {
                SetLayeredWindowAttributes(it->hwnd, it->origCrKey, it->origAlpha, it->origFlags);
            } else {
                SetLayeredWindowAttributes(it->hwnd, 0, 255, LWA_ALPHA);
            }
        }
        stealthSaves.clear();
    }

    void Acquire() {
        if (!active) {
            g_explorerTrayProxyDepth.fetch_add(1, std::memory_order_acq_rel);
            active = true;
        }
    }

    void Restore(HWND activePopup = nullptr) {
        const bool shouldStayHidden = TaskbarController::IsGlobalTaskbarSuppressed();

        // 1. 先把全部托管窗口收紧为 0×0 裁剪区再同步隐藏，彻底消除隐藏前后任何 1 帧闪烁！
        for (const auto& s : stealthSaves) {
            if (s.hwnd && IsWindow(s.hwnd) && s.hasClipRgn) {
                if (HRGN r0 = CreateRectRgn(0, 0, 0, 0)) {
                    if (SetWindowRgn(s.hwnd, r0, TRUE) == 0) DeleteObject(r0);
                }
            }
        }

        auto hideNow = [](HWND hw) {
            if (!hw || !IsWindow(hw)) return;
            ShowWindow(hw, SW_HIDE);
            SetWindowPos(hw, HWND_BOTTOM, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_HIDEWINDOW);
            ShowWindowAsync(hw, SW_HIDE);
        };

        if (weOpenedOverflow) {
            if (win11Overflow && IsWindow(win11Overflow)) hideNow(win11Overflow);
            if (classicOverflow && IsWindow(classicOverflow)) hideNow(classicOverflow);
            weOpenedOverflow = false;
        }
        if (weShowedShellTray && shellTray && IsWindow(shellTray)) {
            hideNow(shellTray);
            weShowedShellTray = false;
        }

        // 等待 Explorer 线程真正完成隐藏（最多 48ms）后再撤销 SetWindowRgn
        if (shouldStayHidden) {
            for (int i = 0; i < 12; ++i) {
                const bool trayVis = (shellTray && IsWindow(shellTray) && IsWindowVisible(shellTray));
                const bool ovVis = (win11Overflow && IsWindow(win11Overflow) && IsWindowVisible(win11Overflow));
                if (!trayVis && !ovVis) break;
                if (trayVis) ShowWindowAsync(shellTray, SW_HIDE);
                if (ovVis) ShowWindowAsync(win11Overflow, SW_HIDE);
                Sleep(4);
            }
        }

        std::vector<HWND> deferredUnclip;
        RestoreStealthAttributes(shouldStayHidden, deferredUnclip);

        if (active) {
            g_explorerTrayProxyDepth.fetch_sub(1, std::memory_order_acq_rel);
            active = false;
        }
        if (shouldStayHidden) {
            TaskbarController::SuppressTaskbarsIfHidden();
            HWND ovWin11 = win11Overflow;
            HWND ovClassic = classicOverflow;
            // 防 Explorer 在右键菜单弹出/操作/关闭瞬间延时反扑弹回原任务栏：
            // 轻量定时核验 + 盯防 activePopup 关闭瞬间补一次静默隐藏（绝不干扰用户正常操作，若用户切回显示任务栏自动跳过）
            std::thread([deferredUnclip = std::move(deferredUnclip), activePopup, ovWin11, ovClassic]() {
                for (int delayMs : {50, 110, 220, 420}) {
                    Sleep(delayMs);
                    if (!TaskbarController::IsGlobalTaskbarSuppressed()) break;
                    TaskbarController::SuppressTaskbarsIfHidden();
                    if (ovWin11 && IsWindow(ovWin11) && IsWindowVisible(ovWin11)) ShowWindowAsync(ovWin11, SW_HIDE);
                    if (ovClassic && IsWindow(ovClassic) && IsWindowVisible(ovClassic)) {
                        ShowWindowAsync(ovClassic, SW_HIDE);
                    }
                }
                for (HWND hw : deferredUnclip) {
                    if (!hw || !IsWindow(hw)) continue;
                    if (TaskbarController::IsGlobalTaskbarSuppressed() && IsWindowVisible(hw)) {
                        ShowWindowAsync(hw, SW_HIDE);
                        Sleep(25);
                    }
                    SetWindowRgn(hw, nullptr, TRUE);
                }
                if (activePopup && TaskbarController::IsGlobalTaskbarSuppressed()) {
                    for (int i = 0; i < 80; ++i) {
                        if (!TaskbarController::IsGlobalTaskbarSuppressed()) break;
                        if (!IsWindow(activePopup) || !IsWindowVisible(activePopup)) {
                            TaskbarController::SuppressTaskbarsIfHidden();
                            Sleep(80);
                            TaskbarController::SuppressTaskbarsIfHidden();
                            break;
                        }
                        Sleep(150);
                    }
                }
            }).detach();
        }
    }

    ~ExplorerTrayProxyGuard() { Restore(); }
};

// 第二级 100% 通用原生引擎：直接从 Windows 11 Shell_TrayWnd 根节点与溢出窗查找真实系统托盘按钮，
// 由 explorer.exe 自己拿其内部保存的真实 (hWnd, uID, uCallbackMessage) 弹出 100% 原生 Windows 右键菜单！
bool TryTriggerExplorerNativeTrayRightClick(const BackgroundTrayApp& app, int anchorX, int anchorY,
                                            ExplorerTrayProxyGuard& outGuard) {
    winrt::com_ptr<IUIAutomation> uia;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(uia.put()))) ||
        !uia) {
        return false;
    }

    std::vector<std::wstring> needles;
    auto addNeedle = [&](const std::wstring& raw) {
        std::wstring low = AppResolver::NormalizeLower(raw);
        while (!low.empty() && iswspace(low.front())) low.erase(low.begin());
        while (!low.empty() && iswspace(low.back())) low.pop_back();
        if (low.size() >= 2 && std::find(needles.begin(), needles.end(), low) == needles.end()) {
            needles.push_back(std::move(low));
        }
    };
    addNeedle(app.tooltip);
    addNeedle(app.name);
    if (!app.exePath.empty()) {
        addNeedle(std::filesystem::path(app.exePath).stem().wstring());
    }
    // 针对带 "·" / "-" 分隔的品牌全称（如 "噜噜伴伴 · Lulu 3D"）及常见中英文可执行文件名建立双向匹配词表
    for (const auto& base : {app.tooltip, app.name}) {
        size_t pos = 0;
        while (pos < base.size()) {
            size_t next = base.find_first_of(L"·|-—/()（）", pos);
            std::wstring seg = (next == std::wstring::npos) ? base.substr(pos) : base.substr(pos, next - pos);
            addNeedle(seg);
            if (next == std::wstring::npos) break;
            pos = next + 1;
        }
    }
    const std::wstring exeLow = AppResolver::NormalizeLower(app.exePath);
    if (exeLow.find(L"mochi") != std::wstring::npos || app.name.find(L"噜噜") != std::wstring::npos) {
        addNeedle(L"噜噜伴伴");
        addNeedle(L"噜噜");
        addNeedle(L"lulu");
        addNeedle(L"mochi");
    }
    if (exeLow.find(L"lulufriend") != std::wstring::npos || app.name.find(L"水豚") != std::wstring::npos) {
        addNeedle(L"水豚");
        addNeedle(L"lulufriend");
    }
    if (exeLow.find(L"chatgpt") != std::wstring::npos || exeLow.find(L"owlelectron") != std::wstring::npos) {
        addNeedle(L"chatgpt");
    }
    if (exeLow.find(L"intel") != std::wstring::npos || app.name.find(L"Intel") != std::wstring::npos ||
        app.name.find(L"英特尔") != std::wstring::npos) {
        addNeedle(L"intel");
        addNeedle(L"英特尔");
        addNeedle(L"graphics");
        addNeedle(L"显卡");
    }
    if (exeLow.find(L"cloudmusic") != std::wstring::npos) {
        addNeedle(L"网易云音乐");
        addNeedle(L"网易云");
    }
    if (exeLow.find(L"baidunetdisk") != std::wstring::npos) {
        addNeedle(L"百度网盘");
    }
    if (exeLow.find(L"nutstore") != std::wstring::npos) {
        addNeedle(L"坚果云");
        addNeedle(L"nutstore");
    }
    if (exeLow.find(L"douyin") != std::wstring::npos) {
        addNeedle(L"抖音");
    }
    if (exeLow.find(L"listary") != std::wstring::npos) {
        addNeedle(L"listary");
    }
    if (exeLow.find(L"nvidia") != std::wstring::npos || exeLow.find(L"nvtray") != std::wstring::npos) {
        addNeedle(L"nvidia");
    }
    if (needles.empty()) return false;

    auto matchButtonName = [&](const std::wstring& btnName) -> int {
        const std::wstring low = AppResolver::NormalizeLower(btnName);
        if (low.empty()) return 0;
        // 排除任务栏左侧应用按钮与系统按钮（开始、搜索、任务视图、小组件、隐藏图标箭头、时间日期）
        if (low.find(L"隐藏") != std::wstring::npos || low.find(L"hidden") != std::wstring::npos ||
            low == L"开始" || low == L"start" || low == L"搜索" || low == L"search") {
            return 0;
        }
        int best = 0;
        for (const auto& nd : needles) {
            if (low == nd) return 100;
            if (low.find(nd) != std::wstring::npos || nd.find(low) != std::wstring::npos) {
                best = std::max(best, static_cast<int>(50 + std::min<size_t>(nd.size(), 30)));
            }
        }
        return best;
    };

    struct FoundTrayBtn {
        winrt::com_ptr<IUIAutomationElement> el;
        HWND containerHwnd = nullptr;
        RECT rect{};
        bool inOverflow = false;
        int score = 0;
    };

    // 构造支持 Button | ListItem | MenuItem 的 UIA 条件（兼容 Win11 22H2~25H2 XAML 溢出与托盘按钮）
    auto buildTrayItemCondition = [&]() -> winrt::com_ptr<IUIAutomationCondition> {
        VARIANT v1{}, v2{}, v3{};
        v1.vt = VT_I4; v1.lVal = UIA_ButtonControlTypeId;
        v2.vt = VT_I4; v2.lVal = UIA_ListItemControlTypeId;
        v3.vt = VT_I4; v3.lVal = UIA_MenuItemControlTypeId;
        winrt::com_ptr<IUIAutomationCondition> c1, c2, c3, c12, c123;
        uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v1, c1.put());
        uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v2, c2.put());
        uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v3, c3.put());
        if (c1 && c2 && SUCCEEDED(uia->CreateOrCondition(c1.get(), c2.get(), c12.put())) && c12 && c3 &&
            SUCCEEDED(uia->CreateOrCondition(c12.get(), c3.get(), c123.put())) && c123) {
            return c123;
        }
        return c1;
    };
    winrt::com_ptr<IUIAutomationCondition> itemCond = buildTrayItemCondition();
    if (!itemCond) return false;

    auto collectSearchRoots = [](HWND rootHwnd) -> std::vector<HWND> {
        std::vector<HWND> roots;
        if (!rootHwnd || !IsWindow(rootHwnd)) return roots;
        roots.push_back(rootHwnd);
        EnumChildWindows(
            rootHwnd,
            [](HWND ch, LPARAM lp) -> BOOL {
                wchar_t ccls[128]{};
                if (GetClassNameW(ch, ccls, ARRAYSIZE(ccls))) {
                    if (wcsstr(ccls, L"DesktopWindowContentBridge") != nullptr ||
                        wcscmp(ccls, L"TrayNotifyWnd") == 0 ||
                        wcscmp(ccls, L"SysPager") == 0 ||
                        wcscmp(ccls, L"ToolbarWindow32") == 0) {
                        reinterpret_cast<std::vector<HWND>*>(lp)->push_back(ch);
                    }
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&roots));
        return roots;
    };

    auto searchContainer = [&](HWND rootHwnd, bool inOverflow, FoundTrayBtn& best) {
        for (HWND subRoot : collectSearchRoots(rootHwnd)) {
            winrt::com_ptr<IUIAutomationElement> rootEl;
            if (FAILED(uia->ElementFromHandle(subRoot, rootEl.put())) || !rootEl) continue;

            winrt::com_ptr<IUIAutomationElementArray> arr;
            if (FAILED(rootEl->FindAll(TreeScope_Descendants, itemCond.get(), arr.put())) || !arr) continue;

            int count = 0;
            arr->get_Length(&count);
            for (int i = 0; i < count && i < 160; ++i) {
                winrt::com_ptr<IUIAutomationElement> item;
                if (FAILED(arr->GetElement(i, item.put())) || !item) continue;

                BSTR bName = nullptr, bAid = nullptr;
                std::wstring nameStr, aidStr;
                if (SUCCEEDED(item->get_CurrentName(&bName)) && bName) {
                    nameStr.assign(bName, SysStringLen(bName));
                    SysFreeString(bName);
                }
                if (SUCCEEDED(item->get_CurrentAutomationId(&bAid)) && bAid) {
                    aidStr.assign(bAid, SysStringLen(bAid));
                    SysFreeString(bAid);
                }
                if (!inOverflow && !aidStr.empty() && aidStr.find(L"Appid:") == 0) {
                    continue;  // 跳过任务栏应用固定图标，只认系统托盘图标！
                }
                const int sc = matchButtonName(nameStr);
                if (sc > best.score) {
                    RECT rc{};
                    item->get_CurrentBoundingRectangle(&rc);
                    best = {item, rootHwnd, rc, inOverflow, sc};
                }
            }
        }
    };

    HWND shellTray = FindWindowW(L"Shell_TrayWnd", nullptr);
    HWND win11Overflow = FindWindowW(L"TopLevelWindowForOverflowXamlIsland", nullptr);
    HWND classicOverflow = FindWindowW(L"NotifyIconOverflowWindow", nullptr);
    outGuard.shellTray = shellTray;
    outGuard.win11Overflow = win11Overflow;
    outGuard.classicOverflow = classicOverflow;
    const bool stealthMode = TaskbarController::IsGlobalTaskbarSuppressed();

    auto preClipOverflowIfPresent = [&]() {
        if (!stealthMode) return;
        win11Overflow = FindWindowW(L"TopLevelWindowForOverflowXamlIsland", nullptr);
        classicOverflow = FindWindowW(L"NotifyIconOverflowWindow", nullptr);
        outGuard.win11Overflow = win11Overflow;
        outGuard.classicOverflow = classicOverflow;
        if (win11Overflow && IsWindow(win11Overflow)) {
            outGuard.ApplyStealthEmptyClip(win11Overflow);
        }
        if (classicOverflow && IsWindow(classicOverflow)) {
            outGuard.ApplyStealthEmptyClip(classicOverflow);
        }
    };

    auto ensureShellTrayVisibleBriefly = [&]() -> bool {
        if (!shellTray || !IsWindow(shellTray)) return false;
        preClipOverflowIfPresent();
        if (!IsWindowVisible(shellTray)) {
            if (stealthMode) {
                // 双重隐身硬门禁：只有 SetWindowRgn(0×0 空裁剪区) 成功才允许短暂置可见供 UIA 读取；
                // 彻底杜绝 Win11 DirectComposition/XAML 原生任务栏在底部弹出！
                if (!outGuard.ApplyStealthEmptyClip(shellTray)) {
                    LOG(L"TryTriggerExplorerNativeTrayRightClick: SetWindowRgn failed on Shell_TrayWnd, aborting stealth show");
                    return false;
                }
            }
            SetWindowPos(shellTray, HWND_BOTTOM, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            outGuard.weShowedShellTray = true;
            Sleep(45);
        } else if (stealthMode) {
            outGuard.ApplyStealthEmptyClip(shellTray);
        }
        return true;
    };

    auto invokeChevron = [&]() -> bool {
        if (!ensureShellTrayVisibleBriefly()) return false;
        if (!shellTray) return false;
        preClipOverflowIfPresent();
        for (HWND subRoot : collectSearchRoots(shellTray)) {
            winrt::com_ptr<IUIAutomationElement> rootEl;
            if (FAILED(uia->ElementFromHandle(subRoot, rootEl.put())) || !rootEl) continue;
            winrt::com_ptr<IUIAutomationElementArray> arr;
            if (FAILED(rootEl->FindAll(TreeScope_Descendants, itemCond.get(), arr.put())) || !arr) continue;
            int cnt = 0;
            arr->get_Length(&cnt);
            for (int i = 0; i < cnt && i < 160; ++i) {
                winrt::com_ptr<IUIAutomationElement> item;
                if (FAILED(arr->GetElement(i, item.put())) || !item) continue;
                BSTR bAid = nullptr, bNm = nullptr;
                std::wstring aid, nm;
                if (SUCCEEDED(item->get_CurrentAutomationId(&bAid)) && bAid) {
                    aid.assign(bAid, SysStringLen(bAid));
                    SysFreeString(bAid);
                }
                if (SUCCEEDED(item->get_CurrentName(&bNm)) && bNm) {
                    nm.assign(bNm, SysStringLen(bNm));
                    SysFreeString(bNm);
                }
                const bool isChevron =
                    (aid == L"SystemTrayIcon" || aid == L"Chevron" ||
                     aid.find(L"Overflow") != std::wstring::npos ||
                     nm.find(L"隐藏的图标") != std::wstring::npos ||
                     nm.find(L"Hidden Icons") != std::wstring::npos ||
                     nm.find(L"Show Hidden") != std::wstring::npos ||
                     nm.find(L"显示隐藏") != std::wstring::npos);
                if (!isChevron) continue;

                winrt::com_ptr<IUIAutomationInvokePattern> inv;
                if (SUCCEEDED(item->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(inv.put()))) && inv) {
                    if (SUCCEEDED(inv->Invoke())) return true;
                }
                winrt::com_ptr<IUIAutomationTogglePattern> tog;
                if (SUCCEEDED(item->GetCurrentPatternAs(UIA_TogglePatternId, IID_PPV_ARGS(tog.put()))) && tog) {
                    if (SUCCEEDED(tog->Toggle())) return true;
                }
                // 仅当 UIA Invoke/Toggle 均不可用时才使用极小 3×3 针孔点击溢出箭头，点击后立刻恢复 0×0 空裁剪区
                RECT crc{};
                if (SUCCEEDED(item->get_CurrentBoundingRectangle(&crc)) && crc.right > crc.left && crc.bottom > crc.top) {
                    const int cx = (crc.left + crc.right) / 2;
                    const int cy = (crc.top + crc.bottom) / 2;
                    bool pinholeOk = true;
                    if (stealthMode) {
                        pinholeOk = outGuard.ApplyStealthPinholeAt(shellTray, cx, cy);
                        if (pinholeOk) {
                            SetWindowPos(shellTray, HWND_TOPMOST, 0, 0, 0, 0,
                                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                        }
                    }
                    bool clickedChevron = false;
                    if (pinholeOk) {
                        HWND hitTop = GetAncestor(WindowFromPoint(POINT{cx, cy}), GA_ROOT);
                        if (hitTop == shellTray) {
                            POINT prev{};
                            GetCursorPos(&prev);
                            SetCursorPos(cx, cy);
                            Sleep(10);
                            INPUT clk[2]{};
                            clk[0].type = INPUT_MOUSE; clk[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
                            clk[1].type = INPUT_MOUSE; clk[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
                            SendInput(2, clk, sizeof(INPUT));
                            Sleep(15);
                            SetCursorPos(prev.x, prev.y);
                            clickedChevron = true;
                        }
                    }
                    if (stealthMode) {
                        outGuard.ApplyStealthEmptyClip(shellTray);
                        SetWindowPos(shellTray, HWND_BOTTOM, 0, 0, 0, 0,
                                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                    }
                    if (clickedChevron) return true;
                }
            }
        }
        return false;
    };

    // 1. 先确保底层 Shell_TrayWnd 处于 0×0 隐身可枚举态，从固定托盘区和溢出窗里找
    if (!ensureShellTrayVisibleBriefly()) {
        outGuard.Restore();
        return false;
    }
    FoundTrayBtn found{};
    searchContainer(shellTray, false, found);
    searchContainer(win11Overflow, true, found);
    searchContainer(classicOverflow, true, found);

    // 2. 若未找到或坐标为空（说明图标藏在 Win11 未展开的溢出托盘中），静默展开溢出区并毫秒级施加 0×0 裁剪护盾后再扫！
    const bool needOverflowExpand =
        (!found.el || (found.inOverflow && (found.rect.right <= found.rect.left ||
                                            !IsWindowVisible(found.containerHwnd))));
    if (needOverflowExpand) {
        if (!ensureShellTrayVisibleBriefly()) {
            outGuard.Restore();
            return false;
        }
        if (!found.el) {
            searchContainer(shellTray, false, found);
        }
        if ((!found.el || found.inOverflow) && invokeChevron()) {
            outGuard.weOpenedOverflow = true;
            // 4ms 高频盯防新出现的溢出窗并第一时间施加 0×0 空裁剪区，彻底杜绝溢出浮窗闪现！
            bool overflowClippedVisible = false;
            for (int tick = 0; tick < 35; ++tick) {
                win11Overflow = FindWindowW(L"TopLevelWindowForOverflowXamlIsland", nullptr);
                classicOverflow = FindWindowW(L"NotifyIconOverflowWindow", nullptr);
                outGuard.win11Overflow = win11Overflow;
                outGuard.classicOverflow = classicOverflow;
                if (stealthMode) {
                    if (win11Overflow && IsWindow(win11Overflow)) {
                        outGuard.ApplyStealthEmptyClip(win11Overflow);
                    }
                    if (classicOverflow && IsWindow(classicOverflow)) {
                        outGuard.ApplyStealthEmptyClip(classicOverflow);
                    }
                }
                const bool ovNowVis =
                    (win11Overflow && IsWindow(win11Overflow) && IsWindowVisible(win11Overflow)) ||
                    (classicOverflow && IsWindow(classicOverflow) && IsWindowVisible(classicOverflow));
                if (ovNowVis && !overflowClippedVisible) {
                    overflowClippedVisible = true;
                    Sleep(48);  // 等待 XAML 溢出图标完成首帧布局即可，期间全程保持 0×0 裁剪隐形
                    if (stealthMode) {
                        if (win11Overflow && IsWindow(win11Overflow)) outGuard.ApplyStealthEmptyClip(win11Overflow);
                        if (classicOverflow && IsWindow(classicOverflow)) outGuard.ApplyStealthEmptyClip(classicOverflow);
                    }
                    break;
                }
                Sleep(4);
            }
            FoundTrayBtn refreshed{};
            searchContainer(win11Overflow, true, refreshed);
            searchContainer(classicOverflow, true, refreshed);
            if (refreshed.el && refreshed.rect.right > refreshed.rect.left) {
                found = std::move(refreshed);
            }
        }
    }

    if (!found.el) {
        auto dumpBtns = [&](HWND hw) -> std::wstring {
            if (!hw || !IsWindow(hw)) return L"(none)";
            winrt::com_ptr<IUIAutomationElement> r;
            if (FAILED(uia->ElementFromHandle(hw, r.put())) || !r) return L"(err)";
            winrt::com_ptr<IUIAutomationElementArray> a;
            if (FAILED(r->FindAll(TreeScope_Descendants, itemCond.get(), a.put())) || !a) return L"(empty)";
            int n = 0;
            a->get_Length(&n);
            std::wstring s;
            for (int i = 0; i < n && i < 36; ++i) {
                winrt::com_ptr<IUIAutomationElement> it;
                if (FAILED(a->GetElement(i, it.put())) || !it) continue;
                BSTR bn = nullptr;
                if (SUCCEEDED(it->get_CurrentName(&bn)) && bn) {
                    if (!s.empty()) s += L"|";
                    s.append(bn, SysStringLen(bn));
                    SysFreeString(bn);
                }
            }
            return s.empty() ? L"(0)" : s;
        };
        LOG(L"TryTriggerExplorerNativeTrayRightClick: UIA not found app=%s tip=%s tray=[%s] overflow=[%s]",
            app.name.c_str(), app.tooltip.c_str(), dumpBtns(shellTray).c_str(), dumpBtns(win11Overflow).c_str());
        outGuard.Restore();
        return false;
    }

    if (!found.inOverflow) {
        if (!ensureShellTrayVisibleBriefly()) {
            outGuard.Restore();
            return false;
        }
        found.el->get_CurrentBoundingRectangle(&found.rect);
    }

    bool sentRightClick = false;
    if (found.rect.right > found.rect.left && found.rect.bottom > found.rect.top) {
        const int bx = (found.rect.left + found.rect.right) / 2;
        const int by = (found.rect.top + found.rect.bottom) / 2;

        // 核心突破：在隐藏任务栏模式下，仅在目标图标中心 (bx, by) 开启 3×3 像素隐形针孔并短暂置顶 40ms！
        // 1) 整个底部任务栏与溢出框 99.9999% 被 DWM 彻底裁剪，肉眼零闪烁、零弹出（铁守 BUG 3）；
        // 2) 即使用户正全屏/最大化运行 Chrome、VSCode 等软件，WindowFromPoint 也能 100% 穿透命中目标托盘图标而不穿点！
        bool pinholeReady = true;
        if (stealthMode && found.containerHwnd && IsWindow(found.containerHwnd)) {
            if (shellTray && shellTray != found.containerHwnd) outGuard.ApplyStealthEmptyClip(shellTray);
            if (win11Overflow && win11Overflow != found.containerHwnd) outGuard.ApplyStealthEmptyClip(win11Overflow);
            if (classicOverflow && classicOverflow != found.containerHwnd) {
                outGuard.ApplyStealthEmptyClip(classicOverflow);
            }
            pinholeReady = outGuard.ApplyStealthPinholeAt(found.containerHwnd, bx, by);
            if (pinholeReady) {
                SetWindowPos(found.containerHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
        }

        // UX-01 防穿点护栏：强校验目标坐标最上层窗口确属 Explorer 托盘容器本身，严禁误点用户窗口！
        HWND topAtBtn = pinholeReady ? GetAncestor(WindowFromPoint(POINT{bx, by}), GA_ROOT) : nullptr;
        const bool isOwnContainer =
            (topAtBtn != nullptr) &&
            (topAtBtn == found.containerHwnd || topAtBtn == shellTray || topAtBtn == win11Overflow ||
             topAtBtn == classicOverflow);
        if (isOwnContainer) {
            POINT savedPt{anchorX, anchorY};
            GetCursorPos(&savedPt);

            SetCursorPos(bx, by);
            Sleep(14);
            INPUT in[2]{};
            in[0].type = INPUT_MOUSE;
            in[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
            in[1].type = INPUT_MOUSE;
            in[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
            SendInput(2, in, sizeof(INPUT));
            Sleep(32);
            SetCursorPos(savedPt.x, savedPt.y);
            sentRightClick = true;

            LOG(L"TryTriggerExplorerNativeTrayRightClick: stealth-clicked Explorer UIA btn app=%s pos=(%d,%d) overflow=%d stealth=%d",
                app.name.c_str(), bx, by, found.inOverflow ? 1 : 0, stealthMode ? 1 : 0);
        } else {
            LOG(L"TryTriggerExplorerNativeTrayRightClick: skipped SendInput because (%d,%d) is occluded by hwnd=0x%p pinhole=%d",
                bx, by, topAtBtn, pinholeReady ? 1 : 0);
        }

        // 右键发出瞬间立刻将针孔重新封死为 0×0 并沉底，不给原任务栏任何露脸窗口！
        if (stealthMode && found.containerHwnd && IsWindow(found.containerHwnd)) {
            outGuard.ApplyStealthEmptyClip(found.containerHwnd);
            SetWindowPos(found.containerHwnd, HWND_BOTTOM, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
    } else if (SUCCEEDED(found.el->SetFocus()) && found.containerHwnd) {
        PostMessageW(found.containerHwnd, WM_CONTEXTMENU,
                     reinterpret_cast<WPARAM>(found.containerHwnd), MAKELPARAM(anchorX, anchorY));
        sentRightClick = true;
    }

    if (!sentRightClick) {
        outGuard.Restore();
    }
    return sentRightClick;
}

}  // namespace

namespace {

std::atomic<uint64_t> g_lastUserTrayInteractionMs{0};

void GrantForegroundPermissionToTarget(DWORD targetPid) {
    HWND curFg = GetForegroundWindow();
    const DWORD fgThread = curFg ? GetWindowThreadProcessId(curFg, nullptr) : 0;
    const DWORD myThread = GetCurrentThreadId();

    bool attached = false;
    if (fgThread != 0 && fgThread != myThread) {
        attached = (AttachThreadInput(fgThread, myThread, TRUE) != FALSE);
    }
    AllowSetForegroundWindow(ASFW_ANY);
    if (targetPid != 0) {
        AllowSetForegroundWindow(targetPid);
    }
    if (attached) {
        AttachThreadInput(fgThread, myThread, FALSE);
    }
}

}  // namespace

bool TrayBridge::IsExplorerTrayProxyActive() {
    return g_explorerTrayProxyDepth.load(std::memory_order_acquire) > 0;
}

void TrayBridge::RecordUserTrayInteraction() {
    g_lastUserTrayInteractionMs.store(GetTickCount64(), std::memory_order_relaxed);
}

bool TrayBridge::IsWithinUserTrayClickSuppressionWindow(uint64_t windowMs) {
    const uint64_t last = g_lastUserTrayInteractionMs.load(std::memory_order_relaxed);
    if (last == 0) return false;
    const uint64_t now = GetTickCount64();
    return (now >= last) && (now - last <= windowMs);
}

void TrayBridge::DismissActiveNativeTrayPopup() {
    if (HWND hMenu32 = FindWindowW(L"#32768", nullptr)) {
        if (IsWindowVisible(hMenu32)) {
            PostMessageW(hMenu32, WM_CANCELMODE, 0, 0);
            PostMessageW(hMenu32, WM_KEYDOWN, VK_ESCAPE, 0);
            PostMessageW(hMenu32, WM_CLOSE, 0, 0);
        }
    }
    // 需求 4 防线：仅关闭刚才通过托盘右键触发的所属 PID 弹窗，严禁无差别向桌面所有 Qt 应用（如 WPS）弹窗发 WM_CLOSE！
    std::unordered_set<DWORD> allowedPids;
    {
        std::lock_guard<std::mutex> lk(g_lastNativePopupPidsMutex);
        allowedPids = g_lastNativeTrayPopupPids;
        g_lastNativeTrayPopupPids.clear();
    }
    if (allowedPids.empty()) return;

    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            if (!IsWindowVisible(hwnd)) return TRUE;
            const auto* pids = reinterpret_cast<const std::unordered_set<DWORD>*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid == 0 || pids->count(pid) == 0) return TRUE;
            wchar_t cls[128]{};
            if (!GetClassNameW(hwnd, cls, ARRAYSIZE(cls))) return TRUE;
            if (wcsncmp(cls, L"Qt", 2) == 0 && wcsstr(cls, L"QWindowPopupSaveBits") != nullptr) {
                PostMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
                PostMessageW(hwnd, WM_KEYUP, VK_ESCAPE, 0);
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&allowedPids));
}

std::vector<ContextMenuItem> TrayBridge::CaptureNativeTrayMenu(const BackgroundTrayApp& app,
                                                               HWND& outCallbackHwnd) {
    RecordUserTrayInteraction();
    outCallbackHwnd = nullptr;
    std::vector<ContextMenuItem> captured;

    const TrayRightClickTarget target = FindTrayRightClickTarget(app);
    if (!target.hwnd || !target.supportsWin32HMenu) return captured;

    const bool isMultiSlot = app.isMultiInstanceAccount || (app.pinKey.find(L'#') != std::wstring::npos);
    std::unordered_set<DWORD> familyPids =
        (isMultiSlot && app.pid != 0) ? std::unordered_set<DWORD>{app.pid}
                                      : CollectAppFamilyPids(app.exePath, app.pid, app.pids);
    if (target.pid != 0) familyPids.insert(target.pid);

    DismissActiveNativeTrayPopup();
    if (app.isVirtualGameWindow) {
        return captured;
    }
    GrantForegroundPermissionToTarget(target.pid);
    PostMessageW(target.hwnd, target.callbackMsg, target.uid, WM_RBUTTONDOWN);
    PostMessageW(target.hwnd, target.callbackMsg, target.uid, WM_RBUTTONUP);

    HWND hPopup = nullptr;
    for (int wait = 0; wait < 42; ++wait) {
        Sleep(3);
        HWND cand = nullptr;
        while ((cand = FindWindowExW(nullptr, cand, L"#32768", nullptr)) != nullptr) {
            if (!IsWindowVisible(cand)) continue;
            DWORD popPid = 0;
            GetWindowThreadProcessId(cand, &popPid);
            if (popPid != 0 && familyPids.count(popPid) > 0) {
                hPopup = cand;
                // 第一时间移出屏幕并隐藏，杜绝原生白框菜单闪烁
                SetWindowPos(hPopup, nullptr, -32000, -32000, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_HIDEWINDOW);
                break;
            }
        }
        if (hPopup) break;
    }

    if (hPopup) {
        DWORD_PTR menuRes = 0;
        if (SendMessageTimeoutW(hPopup, 0x01E1 /*MN_GETHMENU*/, 0, 0, SMTO_ABORTIFHUNG, 200, &menuRes) != 0 &&
            menuRes != 0) {
            HMENU hMenu = reinterpret_cast<HMENU>(menuRes);
            ExtractWin32HMenuTree(hMenu, 0, captured);
        }
        PostMessageW(hPopup, WM_CANCELMODE, 0, 0);
        PostMessageW(hPopup, WM_KEYDOWN, VK_ESCAPE, 0);
        PostMessageW(target.hwnd, WM_CANCELMODE, 0, 0);
        if (!captured.empty()) {
            outCallbackHwnd = target.hwnd;
        }
    }
    return captured;
}

bool TrayBridge::InvokeNativeTrayMenuCommand(HWND callbackHwnd, int commandId) {
    RecordUserTrayInteraction();
    if (!callbackHwnd || !IsWindow(callbackHwnd) || commandId < kNativeCmdIdBase) return false;
    const UINT rawId = static_cast<UINT>(commandId - kNativeCmdIdBase);
    DWORD pid = 0;
    GetWindowThreadProcessId(callbackHwnd, &pid);
    GrantForegroundPermissionToTarget(pid);
    return PostMessageW(callbackHwnd, WM_COMMAND /*0x0111*/, MAKEWPARAM(rawId, 0), 0) != FALSE;
}

bool TrayBridge::TriggerNativeTrayContextMenuAt(const BackgroundTrayApp& app, int screenX, int screenY) {
    RecordUserTrayInteraction();
    // 虚拟游戏窗口直达入口（如英雄联盟对局窗）本身无系统 NotifyIcon，直接交由 MacDock 安全兜底菜单，绝不触碰原任务栏！
    if (app.isVirtualGameWindow) {
        return false;
    }
    const TrayRightClickTarget target = FindTrayRightClickTarget(app);
    const std::unordered_set<DWORD> familyPids = CollectAppFamilyPids(app.exePath, app.pid, app.pids);
    const DWORD selfPid = GetCurrentProcessId();

    DismissActiveNativeTrayPopup();
    if (app.isVirtualGameWindow) {
        return false;
    }

    // 采集触发前全桌面所有已可见顶层窗口：
    // 不仅识别同进程新弹窗，还能 100% 捕获跨守护进程（如 douyin_tray->douyin / Intel 服务->UI / Mochi 辅助窗 / Explorer 托管菜单）新弹出的真原生菜单！
    std::unordered_set<HWND> preExistingAllVisible;
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            if (IsWindowVisible(hwnd)) {
                reinterpret_cast<std::unordered_set<HWND>*>(lp)->insert(hwnd);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&preExistingAllVisible));

    auto PumpIncomingSendMessagesSleep = [](DWORD ms) {
        const ULONGLONG start = GetTickCount64();
        while (true) {
            const ULONGLONG elapsed = GetTickCount64() - start;
            if (elapsed >= ms) break;
            const DWORD rem = static_cast<DWORD>(ms - elapsed);
            const DWORD waitRes = MsgWaitForMultipleObjectsEx(0, nullptr, rem, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
            if (waitRes == WAIT_OBJECT_0) {
                MSG dummy{};
                PeekMessageW(&dummy, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
            } else {
                break;
            }
        }
    };

    DWORD explorerPid = 0;
    if (HWND shTray = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        GetWindowThreadProcessId(shTray, &explorerPid);
    }
    bool allowExplorerPopup = false;

    auto scanForNativePopup = [&](HWND& outPopup, bool& outIsQt) -> bool {
        // UX-01 强 PID 校验：绝不抓取其他无关最大化窗口（如 VSCode/Chrome）的 #32768 或弹窗！
        auto isAuthorizedPopupPid = [&](DWORD pid) -> bool {
            if (pid == 0 || pid == selfPid) return false;
            if (pid == target.pid || familyPids.find(pid) != familyPids.end()) return true;
            if (allowExplorerPopup && explorerPid != 0 && pid == explorerPid) return true;
            return false;
        };

        if (HWND cand32 = FindWindowW(L"#32768", nullptr); cand32 && IsWindowVisible(cand32)) {
            DWORD p32 = 0;
            GetWindowThreadProcessId(cand32, &p32);
            if (isAuthorizedPopupPid(p32) &&
                preExistingAllVisible.find(cand32) == preExistingAllVisible.end()) {
                outPopup = cand32;
                outIsQt = false;
                return true;
            }
        }

        struct FindPopupCtx {
            const std::unordered_set<DWORD>* pids = nullptr;
            const std::unordered_set<HWND>* preAll = nullptr;
            DWORD targetPid = 0;
            DWORD explorerPid = 0;
            bool allowExplorer = false;
            DWORD selfPid = 0;
            HWND found = nullptr;
            bool qt = false;
        } pctx{&familyPids, &preExistingAllVisible, target.pid, explorerPid, allowExplorerPopup, selfPid, nullptr, false};

        EnumWindows(
            [](HWND hwnd, LPARAM lp) -> BOOL {
                if (!IsWindowVisible(hwnd)) return TRUE;
                auto* c = reinterpret_cast<FindPopupCtx*>(lp);
                DWORD pid = 0;
                GetWindowThreadProcessId(hwnd, &pid);
                if (pid == 0 || pid == c->selfPid) return TRUE;
                const bool inFamily = (pid == c->targetPid || c->pids->find(pid) != c->pids->end());
                const bool inExplorer = (c->allowExplorer && c->explorerPid != 0 && pid == c->explorerPid);
                if (!inFamily && !inExplorer) return TRUE;

                wchar_t wcls[128]{};
                if (!GetClassNameW(hwnd, wcls, ARRAYSIZE(wcls))) return TRUE;
                if (wcsncmp(wcls, L"MacDock", 7) == 0 ||
                    wcscmp(wcls, L"Shell_TrayWnd") == 0 ||
                    wcscmp(wcls, L"Shell_SecondaryTrayWnd") == 0 ||
                    wcscmp(wcls, L"NotifyIconOverflowWindow") == 0 ||
                    wcscmp(wcls, L"TopLevelWindowForOverflowXamlIsland") == 0 ||
                    wcscmp(wcls, L"tooltips_class32") == 0 ||
                    wcscmp(wcls, L"SysShadow") == 0 ||
                    wcscmp(wcls, L"Progman") == 0 ||
                    wcscmp(wcls, L"WorkerW") == 0) {
                    return TRUE;
                }
                const bool isNewlyShown = (c->preAll && c->preAll->find(hwnd) == c->preAll->end());
                if (wcscmp(wcls, L"#32768") == 0 && isNewlyShown) {
                    c->found = hwnd;
                    c->qt = false;
                    return FALSE;
                }

                if ((inFamily || inExplorer) && isNewlyShown &&
                    (wcsstr(wcls, L"Popup") != nullptr || wcsstr(wcls, L"Menu") != nullptr)) {
                    RECT rc{};
                    if (GetWindowRect(hwnd, &rc) && (rc.right - rc.left) >= 56 && (rc.bottom - rc.top) >= 24) {
                        c->found = hwnd;
                        c->qt = (wcsncmp(wcls, L"Qt", 2) == 0);
                        return FALSE;
                    }
                }
                if (isNewlyShown && inFamily) {
                    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
                    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                    const bool popupLike =
                        (style & WS_POPUP) != 0 || (exStyle & (WS_EX_TOPMOST | WS_EX_TOOLWINDOW)) != 0 ||
                        wcsstr(wcls, L"Popup") != nullptr || wcsstr(wcls, L"Menu") != nullptr ||
                        wcsncmp(wcls, L"Chrome_WidgetWin_", 17) == 0 ||
                        wcsncmp(wcls, L"HwndWrapper[", 12) == 0 ||
                        wcsncmp(wcls, L"Avalonia", 8) == 0 ||
                        wcsncmp(wcls, L"WinUIDesktop", 12) == 0 ||
                        wcsstr(wcls, L"orpheus") != nullptr ||
                        wcsstr(wcls, L"Xaml_WindowedPopupClass") != nullptr;
                    if (popupLike) {
                        RECT rc{};
                        if (GetWindowRect(hwnd, &rc)) {
                            const int w = rc.right - rc.left;
                            const int h = rc.bottom - rc.top;
                            if (w >= 56 && w <= 760 && h >= 24 && h <= 960) {
                                c->found = hwnd;
                                c->qt = true;
                                return FALSE;
                            }
                        }
                    }
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&pctx));

        if (pctx.found) {
            outPopup = pctx.found;
            outIsQt = pctx.qt;
            return true;
        }
        return false;
    };

    POINT curPt{};
    if (!GetCursorPos(&curPt) || std::abs(curPt.x - screenX) > 48 || std::abs(curPt.y - screenY) > 56) {
        curPt = {screenX, screenY};
    }
    const WPARAM wpPt = MAKEWPARAM(curPt.x, curPt.y);

    HWND hPopup = nullptr;
    bool isQtPopup = false;
    wchar_t cls[128]{};

    auto focusTargetCallbackHwnd = [&](HWND cbHwnd, DWORD cbPid) {
        GrantForegroundPermissionToTarget(cbPid);
        HWND curFg = GetForegroundWindow();
        const DWORD fgThread = curFg ? GetWindowThreadProcessId(curFg, nullptr) : 0;
        const DWORD myThread = GetCurrentThreadId();
        const bool attached =
            (fgThread != 0 && fgThread != myThread) && (AttachThreadInput(fgThread, myThread, TRUE) != FALSE);
        SetForegroundWindow(cbHwnd);
        if (attached) AttachThreadInput(fgThread, myThread, FALSE);
    };

    // 阶段 1：已知托盘回调窗口零闪烁高速直连通道（微信 / WorkBuddy / ChatGPT / Clash / Listary / v2rayN / Everything 等亚毫秒秒开）
    if (target.hwnd && IsWindow(target.hwnd)) {
        GetClassNameW(target.hwnd, cls, ARRAYSIZE(cls));
        focusTargetCallbackHwnd(target.hwnd, target.pid);

        const bool isTauriTray = (wcscmp(cls, L"tray_icon_app") == 0);
        const bool isElectronTray =
            (wcsstr(cls, L"NotifyIconHostWindow") != nullptr || wcscmp(cls, L"Chrome_StatusTrayWindow") == 0);
        const WPARAM tauriPrimaryId =
            (app.notifyUid != 0) ? static_cast<WPARAM>(app.notifyUid) : static_cast<WPARAM>(2);

        const bool isListaryTray = (wcscmp(cls, L"ListaryRustTrayHost") == 0);
        const bool isMochiTray = (wcsncmp(cls, L"HwndWrapper[Mochi.Desktop", 25) == 0);

        if (isListaryTray) {
            PostMessageW(target.hwnd, target.callbackMsg /*0x8055*/, wpPt,
                         MAKELPARAM(WM_CONTEXTMENU /*0x007B*/, static_cast<WORD>(target.uid)));
        } else if (isMochiTray) {
            PostMessageW(target.hwnd, target.callbackMsg /*0x042A*/, target.uid, WM_RBUTTONUP /*0x0205*/);
        } else if (wcsncmp(cls, L"H.NotifyIcon_", 13) == 0) {
            PostMessageW(target.hwnd, target.callbackMsg, wpPt,
                         MAKELPARAM(WM_CONTEXTMENU /*0x007B*/, static_cast<WORD>(target.uid)));
            PostMessageW(target.hwnd, target.callbackMsg, target.uid, WM_RBUTTONUP);
        } else if (target.postsWalkContextMenuEvent) {
            // Go walk 托盘图标（如 Tailscale）：只送这一条：msg=WM_USER+3，lParam 低字=WM_CONTEXTMENU、高字=图标 id，wParam=屏幕坐标。
            // 绝不能先送 RBUTTONDOWN/UP —— 会置 disableShowContextMenu 把菜单挡住。
            PostMessageW(target.hwnd, target.callbackMsg, wpPt,
                         MAKELPARAM(WM_CONTEXTMENU /*0x007B*/, static_cast<WORD>(target.uid)));
        } else if (target.usesContextMenuLParam) {
            PostMessageW(target.hwnd, target.callbackMsg, target.uid, WM_RBUTTONDOWN /*0x0204*/);
            PostMessageW(target.hwnd, target.callbackMsg, target.uid, WM_RBUTTONUP /*0x0205*/);
            PostMessageW(target.hwnd, target.callbackMsg, wpPt,
                         MAKELPARAM(WM_CONTEXTMENU /*0x007B*/, static_cast<WORD>(target.uid)));
        } else if (isTauriTray) {
            PostMessageW(target.hwnd, target.callbackMsg, tauriPrimaryId, WM_RBUTTONDOWN);
            PostMessageW(target.hwnd, target.callbackMsg, tauriPrimaryId, WM_RBUTTONUP);
        } else {
            PostMessageW(target.hwnd, target.callbackMsg, target.uid, WM_RBUTTONDOWN);
            PostMessageW(target.hwnd, target.callbackMsg, target.uid, WM_RBUTTONUP);
        }

        std::vector<std::pair<UINT, WPARAM>> retryQueue;
        if (isTauriTray) {
            const WPARAM altId = (tauriPrimaryId == 2) ? 1 : 2;
            retryQueue.push_back({target.callbackMsg, altId});
            retryQueue.push_back({target.callbackMsg, 0});
        } else if (isElectronTray) {
            // 需求 4 收紧：取消短时间连喷 6 个 UID 轰炸 Electron 托盘事件循环，仅低频补试 1 个备选 UID
            const WPARAM altUid = (target.uid == 1) ? WPARAM{0} : WPARAM{1};
            retryQueue.push_back({target.callbackMsg, altUid});
        }
        // UX-01：严禁对未知协议窗口轮番盲猜发送 0x1772 / WM_USER / WM_APP+1 等私有消息！

        size_t nextRetryIdx = 0;
        for (int wait = 0; wait < 18; ++wait) {
            PumpIncomingSendMessagesSleep(8);
            if (scanForNativePopup(hPopup, isQtPopup)) break;
            if (wait == 8 && nextRetryIdx < retryQueue.size()) {
                const auto [rMsg, rUid] = retryQueue[nextRetryIdx++];
                PostMessageW(target.hwnd, rMsg, rUid, WM_RBUTTONDOWN);
                PostMessageW(target.hwnd, rMsg, rUid, WM_RBUTTONUP);
            }
        }
    }

    // 阶段 1B：仅对协议 100% 确证的多窗应用（如 Mochi.Desktop 0x042A）执行精准补发，绝不对陌生隐藏窗盲喷！
    if (!hPopup || !IsWindowVisible(hPopup)) {
        const auto extraTargets = CollectExtraHiddenTrayTargets(app, familyPids, target.hwnd);
        if (!extraTargets.empty()) {
            for (const auto& ex : extraTargets) {
                if (ex.callbackMsg != 0x042A) continue;
                focusTargetCallbackHwnd(ex.hwnd, ex.pid);
                PostMessageW(ex.hwnd, 0x042A, ex.uid, WM_RBUTTONUP /*0x0205*/);
            }
            for (int wait = 0; wait < 10; ++wait) {
                PumpIncomingSendMessagesSleep(8);
                if (scanForNativePopup(hPopup, isQtPopup)) break;
            }
        }
    }

    // 阶段 2（v4.0.0 铁律锁定）：Win11 DirectComposition 会无视 SetWindowRgn/LWA_ALPHA 强制弹出原生任务栏与 XAML 溢出框；
    // 右击菜单栏或托盘图标时严禁进入 Explorer 原生任务栏代理通道，无法通过阶段 1 安全直连时直接回退 MacDock 液态玻璃托盘菜单！
    bool triggeredViaExplorer = false;
    ExplorerTrayProxyGuard explorerGuard{};
    constexpr bool allowExplorerProxy = false;
    if ((!hPopup || !IsWindowVisible(hPopup)) && allowExplorerProxy) {
        explorerGuard.Acquire();
        std::atomic<bool> workerDone{false};
        bool workerClicked = false;
        std::thread mtaWorker([&]() {
            ScopedComInit comInit(COINIT_MULTITHREADED);
            try {
                workerClicked = TryTriggerExplorerNativeTrayRightClick(app, screenX, screenY, explorerGuard);
            } catch (...) {
                workerClicked = false;
            }
            workerDone.store(true, std::memory_order_release);
        });
        while (!workerDone.load(std::memory_order_acquire)) {
            PumpIncomingSendMessagesSleep(8);
        }
        if (mtaWorker.joinable()) mtaWorker.join();

        if (workerClicked) {
            triggeredViaExplorer = true;
            allowExplorerPopup = true;
            for (int wait = 0; wait < 42; ++wait) {
                PumpIncomingSendMessagesSleep(8);
                if (scanForNativePopup(hPopup, isQtPopup)) break;
            }
        }
    }

    if (!hPopup || !IsWindowVisible(hPopup)) {
        explorerGuard.Restore();
        LOG(L"TriggerNativeTrayContextMenuAt: no popup for app=%s target=0x%p cls=%s msg=0x%X explorerFallback=%d",
            app.name.c_str(), target.hwnd, cls, target.callbackMsg, triggeredViaExplorer ? 1 : 0);
        return false;
    }

    if (isQtPopup) {
        PumpIncomingSendMessagesSleep(16);
    }
    {
        std::lock_guard<std::mutex> lk(g_lastNativePopupPidsMutex);
        g_lastNativeTrayPopupPids = familyPids;
        DWORD popupPid = 0;
        GetWindowThreadProcessId(hPopup, &popupPid);
        if (popupPid != 0) g_lastNativeTrayPopupPids.insert(popupPid);
    }

    // 将任意右下角弹出的原生右键菜单精准平移至顶部 Finder 栏被点击图标正下方 (screenX, screenY) 并置顶，随后静默恢复隐藏任务栏/溢出窗！
    RECT rc{};
    if (GetWindowRect(hPopup, &rc)) {
        const int w = std::max(80, static_cast<int>(rc.right - rc.left));
        const int h = std::max(40, static_cast<int>(rc.bottom - rc.top));
        HMONITOR mon = MonitorFromPoint(POINT{screenX, screenY}, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{sizeof(mi)};
        int monLeft = 0, monTop = 0;
        int monRight = GetSystemMetrics(SM_CXSCREEN);
        int monBottom = GetSystemMetrics(SM_CYSCREEN);
        if (GetMonitorInfoW(mon, &mi)) {
            monLeft = mi.rcMonitor.left;
            monTop = mi.rcMonitor.top;
            monRight = mi.rcMonitor.right;
            monBottom = mi.rcMonitor.bottom;
        }
        const int targetX = std::clamp(screenX - w / 3, monLeft + 6, std::max(monLeft + 6, monRight - w - 6));
        const int targetY = std::clamp(screenY, monTop + 24, std::max(monTop + 24, monBottom - h - 6));

        if (triggeredViaExplorer || isQtPopup || rc.top < screenY || std::abs(rc.top - targetY) > 72 ||
            std::abs(rc.left - targetX) > 160) {
            SetWindowPos(hPopup, HWND_TOPMOST, targetX, targetY, 0, 0,
                         SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
        } else {
            SetWindowPos(hPopup, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
        }
        LOG(L"TriggerNativeTrayContextMenuAt: opened popup=0x%p isQt=%d viaExplorer=%d app=%s targetPos=(%d,%d)",
            hPopup, isQtPopup ? 1 : 0, triggeredViaExplorer ? 1 : 0, app.name.c_str(), targetX, targetY);
    }

    explorerGuard.Restore(hPopup);
    if (hPopup && IsWindow(hPopup) && IsWindowVisible(hPopup)) {
        SetWindowPos(hPopup, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    TaskbarController::SuppressTaskbarsIfHidden();
    RecordUserTrayInteraction();
    return true;
}

bool TrayBridge::SetSystemProxyEnabled(bool enable, const std::wstring& exePath) {
    HKEY hInet = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings", 0,
                      KEY_READ | KEY_WRITE, &hInet) != ERROR_SUCCESS) {
        return false;
    }

    const DWORD val = enable ? 1 : 0;
    RegSetValueExW(hInet, L"ProxyEnable", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));

    if (enable) {
        wchar_t curSrv[256]{};
        DWORD srvType = 0;
        DWORD cbSrv = sizeof(curSrv) - sizeof(wchar_t);
        if (RegQueryValueExW(hInet, L"ProxyServer", nullptr, &srvType, reinterpret_cast<BYTE*>(curSrv),
                             &cbSrv) == ERROR_SUCCESS &&
            (srvType == REG_SZ || srvType == REG_EXPAND_SZ)) {
            const size_t chars = std::min<size_t>(cbSrv / sizeof(wchar_t), ARRAYSIZE(curSrv) - 1);
            curSrv[chars] = L'\0';
        } else {
            curSrv[0] = L'\0';
        }
        if (!curSrv[0]) {
            const std::wstring fnLow =
                AppResolver::NormalizeLower(std::filesystem::path(exePath).filename().wstring());
            const wchar_t* defSrv = (fnLow == L"v2rayn.exe") ? L"127.0.0.1:10808" : L"127.0.0.1:7897";
            RegSetValueExW(hInet, L"ProxyServer", 0, REG_SZ, reinterpret_cast<const BYTE*>(defSrv),
                           static_cast<DWORD>((wcslen(defSrv) + 1) * sizeof(wchar_t)));
        }
    }
    RegCloseKey(hInet);
    constexpr DWORD kInternetOptionRefresh = 37;
    constexpr DWORD kInternetOptionSettingsChanged = 39;
    InternetSetOptionW(nullptr, kInternetOptionSettingsChanged, nullptr, 0);
    InternetSetOptionW(nullptr, kInternetOptionRefresh, nullptr, 0);
    SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                       reinterpret_cast<LPARAM>(L"Internet Settings"));
    return true;
}
