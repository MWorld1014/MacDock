#include "pch.h"

#include <audiopolicy.h>
#include <cfgmgr32.h>
#include <dxgi1_4.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <netlistmgr.h>
#include <powrprof.h>
#include <setupapi.h>
#include <tcpmib.h>
#include <udpmib.h>
#include <wlanapi.h>

#include <winrt/Windows.Networking.Connectivity.h>

#include <unordered_map>

#include "core/Log.h"
#include "core/MathUtil.h"
#include "core/PerfState.h"
#include "core/StringUtil.h"
#include "shell/AppResolver.h"
#include "shell/SystemAudio.h"
#include "shell/WorkAreaLogic.h"

namespace {

winrt::com_ptr<IAudioEndpointVolume> OpenDefaultEndpointVolume() {
    winrt::com_ptr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(enumerator.put()))) ||
        !enumerator) {
        return nullptr;
    }
    winrt::com_ptr<IMMDevice> device;
    // 与 EnumerateOutputDevices 统一默认设备角色优先级（先 eMultimedia 再回退 eConsole），防止音量条与勾选设备不一致
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, device.put())) || !device) {
        if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.put())) || !device) {
            return nullptr;
        }
    }
    winrt::com_ptr<IAudioEndpointVolume> vol;
    if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(vol.put())))) {
        return nullptr;
    }
    return vol;
}

// CoreAudio IPolicyConfig / IPolicyConfigVista 未公开 COM 接口（Windows 7/10/11 切换系统默认播放设备标准方案）
struct __declspec(uuid("f8679f50-850a-41cf-9c72-430f290290c8")) IPolicyConfig : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, void*, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR wszDeviceId, ERole eRole) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};

struct __declspec(uuid("568b9108-44bf-40b4-9006-86afe5b5a620")) IPolicyConfigVista : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, void*, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR wszDeviceId, ERole eRole) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};

constexpr CLSID kClsidPolicyConfigClient = {
    0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};
constexpr CLSID kClsidPolicyConfigVistaClient = {
    0x294935ce, 0xf637, 0x4e7c, {0xa4, 0x1b, 0xab, 0x25, 0x54, 0x60, 0xb8, 0x62}};
constexpr PROPERTYKEY kPkeyDevFriendlyName = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
constexpr PROPERTYKEY kPkeyAudioFormFactor = {
    {0x1da5d803, 0xd492, 0x4edd, {0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e}}, 0};

int ClassifyAudioOutputKind(uint32_t formFactor, const std::wstring& name) {
    // EndpointFormFactor: Headphones=3, Headset=5, DigitalAudioDisplayDevice=9
    if (formFactor == 3 || formFactor == 5) return 1;
    if (formFactor == 9) return 2;
    const std::wstring low = AppResolver::NormalizeLower(name);
    if (low.find(L"airpods") != std::wstring::npos || low.find(L"headphone") != std::wstring::npos ||
        low.find(L"headset") != std::wstring::npos || low.find(L"earphone") != std::wstring::npos ||
        low.find(L"buds") != std::wstring::npos || low.find(L"耳机") != std::wstring::npos ||
        low.find(L"耳麦") != std::wstring::npos) {
        return 1;
    }
    if (low.find(L"hdmi") != std::wstring::npos || low.find(L"display") != std::wstring::npos ||
        low.find(L"monitor") != std::wstring::npos || low.find(L"nvidia") != std::wstring::npos ||
        low.find(L"显示器") != std::wstring::npos) {
        return 2;
    }
    return 0;
}

void SendMediaKey(WORD vk) {
    INPUT inputs[2]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = vk;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = vk;
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, inputs, sizeof(INPUT));
}

uint64_t FileTimeToU64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
}

std::wstring FormatMinutesChinese(int mins) {
    if (mins <= 0) return L"不到 1 分钟";
    const int h = mins / 60;
    const int m = mins % 60;
    wchar_t buf[48]{};
    if (h > 0 && m > 0) swprintf_s(buf, L"%d 小时 %d 分钟", h, m);
    else if (h > 0) swprintf_s(buf, L"%d 小时", h);
    else swprintf_s(buf, L"%d 分钟", m);
    return buf;
}

}  // namespace

bool SystemAudio::GetVolume(float& outLevel, bool& outMuted) {
    auto vol = OpenDefaultEndpointVolume();
    if (!vol) return false;
    float scalar = 0.0f;
    BOOL muted = FALSE;
    if (FAILED(vol->GetMasterVolumeLevelScalar(&scalar))) return false;
    if (FAILED(vol->GetMute(&muted))) muted = FALSE;
    outLevel = mathx::Clamp(scalar, 0.0f, 1.0f);
    outMuted = (muted != FALSE);
    return true;
}

bool SystemAudio::SetVolume(float level) {
    auto vol = OpenDefaultEndpointVolume();
    if (!vol) return false;
    const float clamped = mathx::Clamp(level, 0.0f, 1.0f);
    if (clamped > 0.005f) vol->SetMute(FALSE, nullptr);
    return SUCCEEDED(vol->SetMasterVolumeLevelScalar(clamped, nullptr));
}

bool SystemAudio::SetMute(bool muted) {
    auto vol = OpenDefaultEndpointVolume();
    if (!vol) return false;
    return SUCCEEDED(vol->SetMute(muted ? TRUE : FALSE, nullptr));
}

bool SystemAudio::AdjustVolume(float delta) {
    float cur = 0.5f;
    bool muted = false;
    if (!GetVolume(cur, muted)) return false;
    return SetVolume(cur + delta);
}

std::vector<AudioOutputDevice> SystemAudio::EnumerateOutputDevices() {
    std::vector<AudioOutputDevice> out;
    winrt::com_ptr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(enumerator.put()))) ||
        !enumerator) {
        return out;
    }

    std::wstring defaultId;
    {
        winrt::com_ptr<IMMDevice> defDev;
        if ((SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, defDev.put())) && defDev) ||
            (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, defDev.put())) && defDev)) {
            LPWSTR rawId = nullptr;
            if (SUCCEEDED(defDev->GetId(&rawId)) && rawId) {
                defaultId = rawId;
                CoTaskMemFree(rawId);
            }
        }
    }

    winrt::com_ptr<IMMDeviceCollection> col;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, col.put())) || !col) {
        return out;
    }
    UINT count = 0;
    if (FAILED(col->GetCount(&count))) return out;

    out.reserve(count);
    for (UINT i = 0; i < count; ++i) {
        winrt::com_ptr<IMMDevice> dev;
        if (FAILED(col->Item(i, dev.put())) || !dev) continue;
        LPWSTR rawId = nullptr;
        if (FAILED(dev->GetId(&rawId)) || !rawId) continue;
        AudioOutputDevice item;
        item.id = rawId;
        CoTaskMemFree(rawId);
        item.isDefault = (!defaultId.empty() && _wcsicmp(item.id.c_str(), defaultId.c_str()) == 0);

        uint32_t formFactor = 0;
        winrt::com_ptr<IPropertyStore> props;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, props.put())) && props) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(props->GetValue(kPkeyDevFriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
                item.name = pv.pwszVal;
            }
            PropVariantClear(&pv);

            PropVariantInit(&pv);
            if (SUCCEEDED(props->GetValue(kPkeyAudioFormFactor, &pv)) && pv.vt == VT_UI4) {
                formFactor = pv.ulVal;
            }
            PropVariantClear(&pv);
        }
        if (item.name.empty()) item.name = L"音频输出设备";
        item.deviceKind = ClassifyAudioOutputKind(formFactor, item.name);
        out.push_back(std::move(item));
    }

    std::stable_sort(out.begin(), out.end(), [](const AudioOutputDevice& a, const AudioOutputDevice& b) {
        if (a.isDefault != b.isDefault) return a.isDefault;
        return false;
    });
    return out;
}

std::wstring SystemAudio::GetDefaultOutputDeviceName() {
    const auto devs = EnumerateOutputDevices();
    for (const auto& d : devs) {
        if (d.isDefault) return d.name;
    }
    return devs.empty() ? L"" : devs.front().name;
}

bool SystemAudio::SetDefaultOutputDevice(const std::wstring& deviceId) {
    if (deviceId.empty()) return false;
    bool didCoInit = false;
    auto tryCreateAndSet = [&](bool& outConsoleOk, bool& outMediaOk, bool& outCommOk) {
        winrt::com_ptr<IPolicyConfig> pc;
        HRESULT hrCreate = CoCreateInstance(kClsidPolicyConfigClient, nullptr, CLSCTX_ALL,
                                            __uuidof(IPolicyConfig), reinterpret_cast<void**>(pc.put()));
        if (hrCreate == CO_E_NOTINITIALIZED && !didCoInit) {
            if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
                didCoInit = true;
                hrCreate = CoCreateInstance(kClsidPolicyConfigClient, nullptr, CLSCTX_ALL,
                                            __uuidof(IPolicyConfig), reinterpret_cast<void**>(pc.put()));
            }
        }
        if (SUCCEEDED(hrCreate) && pc) {
            const HRESULT h1 = pc->SetDefaultEndpoint(deviceId.c_str(), eConsole);
            const HRESULT h2 = pc->SetDefaultEndpoint(deviceId.c_str(), eMultimedia);
            const HRESULT h3 = pc->SetDefaultEndpoint(deviceId.c_str(), eCommunications);
            outConsoleOk = SUCCEEDED(h1);
            outMediaOk = SUCCEEDED(h2);
            outCommOk = SUCCEEDED(h3);
            if (!outConsoleOk || !outMediaOk || !outCommOk) {
                LOG(L"SystemAudio: IPolicyConfig partial (c=0x%08X m=0x%08X comm=0x%08X)",
                    static_cast<unsigned>(h1), static_cast<unsigned>(h2), static_cast<unsigned>(h3));
            }
        } else {
            LOG(L"SystemAudio: IPolicyConfig CoCreateInstance failed (0x%08X)", static_cast<unsigned>(hrCreate));
        }

        if (!outConsoleOk || !outMediaOk || !outCommOk) {
            winrt::com_ptr<IPolicyConfigVista> pcv;
            const HRESULT hrVista =
                CoCreateInstance(kClsidPolicyConfigVistaClient, nullptr, CLSCTX_ALL,
                                 __uuidof(IPolicyConfigVista), reinterpret_cast<void**>(pcv.put()));
            if (SUCCEEDED(hrVista) && pcv) {
                if (!outConsoleOk) outConsoleOk = SUCCEEDED(pcv->SetDefaultEndpoint(deviceId.c_str(), eConsole));
                if (!outMediaOk) outMediaOk = SUCCEEDED(pcv->SetDefaultEndpoint(deviceId.c_str(), eMultimedia));
                if (!outCommOk) outCommOk = SUCCEEDED(pcv->SetDefaultEndpoint(deviceId.c_str(), eCommunications));
            }
        }
    };

    bool cOk = false, mOk = false, commOk = false;
    tryCreateAndSet(cOk, mOk, commOk);
    if (didCoInit) CoUninitialize();
    const bool ok = (cOk || mOk || commOk);
    LOG(L"SystemAudio::SetDefaultOutputDevice id=%s ok=%d (c=%d m=%d comm=%d)",
        deviceId.c_str(), ok ? 1 : 0, cOk ? 1 : 0, mOk ? 1 : 0, commOk ? 1 : 0);
    return ok;
}

bool SystemAudio::GetBrightness(HMONITOR monitor, float& outLevel) {
    if (!monitor) monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    DWORD count = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(monitor, &count) || count == 0) return false;
    std::vector<PHYSICAL_MONITOR> mons(count);
    if (!GetPhysicalMonitorsFromHMONITOR(monitor, count, mons.data())) return false;

    DWORD lo = 0, cur = 0, hi = 100;
    const bool ok = GetMonitorBrightness(mons[0].hPhysicalMonitor, &lo, &cur, &hi) != FALSE && hi > lo;
    DestroyPhysicalMonitors(count, mons.data());
    if (!ok) return false;
    const DWORD clampedCur = std::clamp(cur, lo, hi);
    outLevel = mathx::Clamp(static_cast<float>(clampedCur - lo) / static_cast<float>(hi - lo), 0.0f, 1.0f);
    return true;
}

bool SystemAudio::SetBrightness(HMONITOR monitor, float level) {
    if (!monitor) monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    DWORD count = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(monitor, &count) || count == 0) return false;
    std::vector<PHYSICAL_MONITOR> mons(count);
    if (!GetPhysicalMonitorsFromHMONITOR(monitor, count, mons.data())) return false;

    DWORD lo = 0, cur = 0, hi = 100;
    bool ok = false;
    if (GetMonitorBrightness(mons[0].hPhysicalMonitor, &lo, &cur, &hi) && hi > lo) {
        const DWORD val = lo + static_cast<DWORD>(std::lround(mathx::Clamp(level, 0.0f, 1.0f) * (hi - lo)));
        ok = SetMonitorBrightness(mons[0].hPhysicalMonitor, val) != FALSE;
    }
    DestroyPhysicalMonitors(count, mons.data());
    return ok;
}

void SystemAudio::SendMediaPrev() { SendMediaKey(VK_MEDIA_PREV_TRACK); }
void SystemAudio::SendMediaPlayPause() { SendMediaKey(VK_MEDIA_PLAY_PAUSE); }
void SystemAudio::SendMediaNext() { SendMediaKey(VK_MEDIA_NEXT_TRACK); }

extern "C" __declspec(dllimport) BOOL WINAPI InternetGetConnectedState(LPDWORD lpdwFlags, DWORD dwReserved);

bool SystemAudio::IsNetworkConnected() {
    DWORD flags = 0;
    return InternetGetConnectedState(&flags, 0) != FALSE;
}

namespace {

bool IsVirtualAdapterDescription(const wchar_t* desc) {
    if (!desc || !desc[0]) return false;
    std::wstring low = desc;
    for (wchar_t& ch : low) ch = static_cast<wchar_t>(towlower(ch));
    static constexpr const wchar_t* kVirtualTokens[] = {
        L"virtual",   L"hyper-v",   L"vmware",    L"virtualbox", L"tap-windows", L"wintun",
        L"wireguard", L"tailscale", L"zerotier",  L"clash",      L"mihomo",      L"sing-box",
        L"sing-tun",  L"utun",      L"meta",      L"v2ray",      L"flclash",     L"nekobox",
        L"nekoray",   L"hiddify",   L"karing",    L"verge",      L"vpn",         L"proxy",
        L"tunnel",    L"easytier",  L"surge",     L"netbird",    L"mullvad",     L"amnezia",
        L"nordlynx",  L"km-test",   L"loopback",  L"teredo",     L"isatap",      L"6to4",
        L"bluetooth", L"wan miniport", L"npcap",  L"radmin",     L"hamachi",     L"sangfor",
        L"openvpn",   L"vethernet",
    };
    for (const wchar_t* tok : kVirtualTokens) {
        if (low.find(tok) != std::wstring::npos) return true;
    }
    size_t pos = low.find(L"tun");
    while (pos != std::wstring::npos) {
        const bool leftOk = (pos == 0 || !iswalnum(low[pos - 1]));
        const size_t after = pos + 3;
        const bool rightOk = (after >= low.size() || !iswalpha(low[after]));
        if (leftOk && rightOk) return true;
        pos = low.find(L"tun", pos + 1);
    }
    return false;
}

bool HasUsableUnicastAddress(const IP_ADAPTER_ADDRESSES* aa) {
    if (!aa) return false;
    for (const auto* ua = aa->FirstUnicastAddress; ua; ua = ua->Next) {
        if (!ua->Address.lpSockaddr) continue;
        const int fam = ua->Address.lpSockaddr->sa_family;
        if (fam == AF_INET) {
            const auto* sin = reinterpret_cast<const sockaddr_in*>(ua->Address.lpSockaddr);
            const uint32_t ip = ntohl(sin->sin_addr.s_addr);
            // 排除 127.x.x.x 与 169.254.x.x 链路本地无效地址
            if ((ip >> 24) != 127 && (ip >> 16) != 0xA9FE) return true;
        } else if (fam == AF_INET6) {
            const auto* sin6 = reinterpret_cast<const sockaddr_in6*>(ua->Address.lpSockaddr);
            // 排除 ::1 回环、:: 未指定地址与 fe80:: 链路本地地址
            if (!IN6_IS_ADDR_LOOPBACK(&sin6->sin6_addr) &&
                !IN6_IS_ADDR_UNSPECIFIED(&sin6->sin6_addr) &&
                !IN6_IS_ADDR_LINKLOCAL(&sin6->sin6_addr)) {
                return true;
            }
        }
    }
    return false;
}

// 电源覆层与省电阈值标准 GUID（Windows 10 / 11）
constexpr GUID kGuidBalancedScheme = {
    0x381b4222, 0xf694, 0x41f0, {0x96, 0x85, 0xff, 0x5b, 0xb2, 0x60, 0xdf, 0x2e}};
constexpr GUID kGuidMaxPowerSavings = {
    0xa1841308, 0x3541, 0x4fab, {0xbc, 0x81, 0xf7, 0x15, 0x56, 0xf2, 0x0b, 0x4a}};
constexpr GUID kGuidOverlayBetterBattery = {
    0x961cc777, 0x2547, 0x4f9d, {0x81, 0x74, 0x7d, 0x86, 0x18, 0x1b, 0x8a, 0x7a}};
constexpr GUID kGuidOverlayBalanced = {
    0x00000000, 0x0000, 0x0000, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}};
constexpr GUID kGuidSubEnergySaver = {
    0xde830923, 0xa562, 0x41af, {0xa0, 0x86, 0xe3, 0xa2, 0xc6, 0xba, 0xd2, 0xda}};
constexpr GUID kGuidEsBattThreshold = {
    0xe69653ca, 0xcf7f, 0x4f05, {0xaa, 0x73, 0xcb, 0x83, 0x3f, 0xa9, 0x0a, 0xd4}};

using PowerGetEffectiveOverlaySchemeFn = DWORD(WINAPI*)(GUID*);
using PowerSetActiveOverlaySchemeFn = DWORD(WINAPI*)(const GUID*);

PowerGetEffectiveOverlaySchemeFn ResolvePowerGetOverlayFn() {
    static auto fn = []() -> PowerGetEffectiveOverlaySchemeFn {
        HMODULE mod = GetModuleHandleW(L"powrprof.dll");
        if (!mod) mod = LoadLibraryW(L"powrprof.dll");
        return mod ? reinterpret_cast<PowerGetEffectiveOverlaySchemeFn>(
                         GetProcAddress(mod, "PowerGetEffectiveOverlayScheme"))
                   : nullptr;
    }();
    return fn;
}

PowerSetActiveOverlaySchemeFn ResolvePowerSetOverlayFn() {
    static auto fn = []() -> PowerSetActiveOverlaySchemeFn {
        HMODULE mod = GetModuleHandleW(L"powrprof.dll");
        if (!mod) mod = LoadLibraryW(L"powrprof.dll");
        return mod ? reinterpret_cast<PowerSetActiveOverlaySchemeFn>(
                         GetProcAddress(mod, "PowerSetActiveOverlayScheme"))
                   : nullptr;
    }();
    return fn;
}

void SavePowerSaverBackupToReg(const GUID* prevScheme, DWORD prevDcThreshold, DWORD prevAcThreshold) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\MacDock\\PowerSaver", 0, nullptr, 0, KEY_SET_VALUE,
                        nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return;
    }
    if (prevScheme) {
        wchar_t gbuf[64]{};
        if (StringFromGUID2(*prevScheme, gbuf, ARRAYSIZE(gbuf)) > 0) {
            RegSetValueExW(key, L"PrevScheme", 0, REG_SZ, reinterpret_cast<const BYTE*>(gbuf),
                           static_cast<DWORD>((wcslen(gbuf) + 1) * sizeof(wchar_t)));
        }
    }
    if (prevDcThreshold < 100) {
        RegSetValueExW(key, L"PrevEsThreshold", 0, REG_DWORD,
                       reinterpret_cast<const BYTE*>(&prevDcThreshold), sizeof(prevDcThreshold));
    }
    if (prevAcThreshold < 100) {
        RegSetValueExW(key, L"PrevEsAcThreshold", 0, REG_DWORD,
                       reinterpret_cast<const BYTE*>(&prevAcThreshold), sizeof(prevAcThreshold));
    }
    RegCloseKey(key);
}

bool LoadPowerSaverBackupFromReg(GUID& outPrevScheme, bool& hasPrevScheme, DWORD& outPrevDcThreshold,
                                 DWORD& outPrevAcThreshold) {
    hasPrevScheme = false;
    outPrevDcThreshold = 20;
    outPrevAcThreshold = 0;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\MacDock\\PowerSaver", 0, KEY_QUERY_VALUE, &key) !=
        ERROR_SUCCESS) {
        return false;
    }
    wchar_t gbuf[64]{};
    DWORD cb = sizeof(gbuf);
    DWORD type = 0;
    if (RegQueryValueExW(key, L"PrevScheme", nullptr, &type, reinterpret_cast<LPBYTE>(gbuf), &cb) ==
            ERROR_SUCCESS &&
        type == REG_SZ && gbuf[0]) {
        if (SUCCEEDED(CLSIDFromString(gbuf, &outPrevScheme))) {
            hasPrevScheme = true;
        }
    }
    DWORD thr = 20;
    DWORD cbThr = sizeof(thr);
    if (RegQueryValueExW(key, L"PrevEsThreshold", nullptr, &type, reinterpret_cast<LPBYTE>(&thr), &cbThr) ==
            ERROR_SUCCESS &&
        type == REG_DWORD && thr < 100) {
        outPrevDcThreshold = thr;
    }
    DWORD acThr = 0;
    DWORD cbAc = sizeof(acThr);
    if (RegQueryValueExW(key, L"PrevEsAcThreshold", nullptr, &type, reinterpret_cast<LPBYTE>(&acThr), &cbAc) ==
            ERROR_SUCCESS &&
        type == REG_DWORD && acThr < 100) {
        outPrevAcThreshold = acThr;
    }
    RegCloseKey(key);
    return true;
}

void ClearSavedPrevSchemeReg() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\MacDock\\PowerSaver", 0, KEY_SET_VALUE, &key) ==
        ERROR_SUCCESS) {
        RegDeleteValueW(key, L"PrevScheme");
        RegCloseKey(key);
    }
}

}  // namespace

NetworkStatusInfo SystemAudio::QueryNetworkStatus(bool forceRefresh) {
    static std::mutex s_mtx;
    static NetworkStatusInfo s_cached{};
    static uint64_t s_lastTickMs = 0;

    const uint64_t nowMs = GetTickCount64();
    {
        std::lock_guard<std::mutex> lk(s_mtx);
        if (!forceRefresh && s_lastTickMs != 0 && (nowMs - s_lastTickMs) < 3000) {
            return s_cached;
        }
    }

    NetworkStatusInfo info;
    const bool inetConn = IsNetworkConnected();

    // 0. 联查 GetIfTable2 构建物理硬件接口索引表，彻底拦截伪装成以太网的 TUN/Wintun/VPN 虚拟网卡，
    //    同时不依赖系统定位权限直接探测物理 IEEE 802.11 无线网卡存在性、Up 状态与协商速率信号兜底！
    std::unordered_map<ULONG, bool> physicalHwByIfIndex;
    bool wifiIfTableUp = false;
    int wifiLinkSpeedSignal = 0;
    {
        PMIB_IF_TABLE2 ifTable = nullptr;
        if (GetIfTable2(&ifTable) == NO_ERROR && ifTable) {
            for (ULONG i = 0; i < ifTable->NumEntries; ++i) {
                const MIB_IF_ROW2& row = ifTable->Table[i];
                const bool notVirtualDesc =
                    !IsVirtualAdapterDescription(row.Description) &&
                    !IsVirtualAdapterDescription(row.Alias);
                const bool isWifiMedia =
                    (row.Type == IF_TYPE_IEEE80211) ||
                    (row.PhysicalMediumType == NdisPhysicalMediumNative802_11) ||
                    (row.PhysicalMediumType == NdisPhysicalMediumWirelessLan);
                const bool isPhysicalHw =
                    !row.InterfaceAndOperStatusFlags.FilterInterface &&
                    notVirtualDesc &&
                    (isWifiMedia
                         ? (row.InterfaceAndOperStatusFlags.HardwareInterface ||
                            row.PhysicalMediumType != NdisPhysicalMediumUnspecified)
                         : (row.InterfaceAndOperStatusFlags.HardwareInterface &&
                            row.InterfaceAndOperStatusFlags.ConnectorPresent));
                physicalHwByIfIndex[row.InterfaceIndex] = isPhysicalHw;
                if (isPhysicalHw && isWifiMedia) {
                    info.hasWifiAdapter = true;
                    if (row.OperStatus == IfOperStatusUp) {
                        wifiIfTableUp = true;
                        const ULONG64 bps = std::max(row.TransmitLinkSpeed, row.ReceiveLinkSpeed);
                        const int sig = (bps >= 300000000ULL) ? 90
                                      : (bps >= 140000000ULL) ? 82
                                      : (bps >= 54000000ULL)  ? 72
                                                              : 65;
                        wifiLinkSpeedSignal = std::max(wifiLinkSpeedSignal, sig);
                    }
                }
            }
            FreeMibTable(ifTable);
        }
    }

    // 1. 通过 iphlpapi 枚举物理网络适配器（区分物理 Wi-Fi 模块与物理有线以太网卡，跳过一切 TUN/虚拟/VPN 网卡）
    ULONG bufLen = 16384;
    std::vector<BYTE> buf(bufLen);
    ULONG ret = GetAdaptersAddresses(AF_UNSPEC,
                                     GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                     nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &bufLen);
    if (ret == ERROR_BUFFER_OVERFLOW && bufLen > 0 && bufLen <= 1024 * 1024) {
        buf.resize(bufLen);
        ret = GetAdaptersAddresses(AF_UNSPEC,
                                   GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                   nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &bufLen);
    }
    std::wstring wifiAdapterName;
    std::wstring ethAdapterName;
    GUID wifiAdapterGuid{};
    bool hasWifiAdapterGuid = false;
    if (ret == NO_ERROR) {
        for (auto* aa = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()); aa; aa = aa->Next) {
            if (aa->IfType == IF_TYPE_SOFTWARE_LOOPBACK || aa->IfType == IF_TYPE_TUNNEL ||
                aa->IfType == IF_TYPE_PROP_VIRTUAL) {
                continue;
            }
            if (IsVirtualAdapterDescription(aa->Description) || IsVirtualAdapterDescription(aa->FriendlyName)) {
                continue;
            }
            if (!physicalHwByIfIndex.empty()) {
                auto it = physicalHwByIfIndex.find(aa->IfIndex);
                if (it != physicalHwByIfIndex.end() && !it->second) continue;
            }
            const bool up = (aa->OperStatus == IfOperStatusUp);
            if (aa->IfType == IF_TYPE_IEEE80211) {
                info.hasWifiAdapter = true;
                if (!hasWifiAdapterGuid && aa->AdapterName && aa->AdapterName[0]) {
                    std::wstring gStr = Str::FromUtf8(aa->AdapterName);
                    if (SUCCEEDED(CLSIDFromString(gStr.c_str(), &wifiAdapterGuid))) {
                        hasWifiAdapterGuid = true;
                    }
                }
                if (up && (HasUsableUnicastAddress(aa) || (wifiIfTableUp && inetConn))) {
                    info.wifiConnected = true;
                    if (wifiAdapterName.empty() && aa->FriendlyName && aa->FriendlyName[0]) {
                        wifiAdapterName = aa->FriendlyName;
                    }
                }
            } else if (aa->IfType == IF_TYPE_ETHERNET_CSMACD) {
                if (up && HasUsableUnicastAddress(aa)) {
                    info.ethernetConnected = true;
                    if (ethAdapterName.empty()) {
                        if (aa->FriendlyName && aa->FriendlyName[0]) {
                            ethAdapterName = aa->FriendlyName;
                        } else if (aa->Description && aa->Description[0]) {
                            ethAdapterName = aa->Description;
                        }
                    }
                }
            }
        }
    }
    info.adapterName = !wifiAdapterName.empty() ? wifiAdapterName : ethAdapterName;

    // 2. 动态探测 wlanapi.dll（零硬依赖，无 WLAN 服务的精简台式机系统不崩溃）以确认真实无线网卡、SSID 与信号强度
    using WlanOpenHandleFn = DWORD(WINAPI*)(DWORD, PVOID, PDWORD, PHANDLE);
    using WlanEnumInterfacesFn = DWORD(WINAPI*)(HANDLE, PVOID, PWLAN_INTERFACE_INFO_LIST*);
    using WlanQueryInterfaceFn = DWORD(WINAPI*)(HANDLE, const GUID*, WLAN_INTF_OPCODE, PVOID, PDWORD, PVOID*,
                                                PWLAN_OPCODE_VALUE_TYPE);
    using WlanFreeMemoryFn = VOID(WINAPI*)(PVOID);
    using WlanCloseHandleFn = DWORD(WINAPI*)(HANDLE, PVOID);

    static HMODULE s_wlanMod = LoadLibraryW(L"wlanapi.dll");
    if (s_wlanMod) {
        static auto pOpen = reinterpret_cast<WlanOpenHandleFn>(GetProcAddress(s_wlanMod, "WlanOpenHandle"));
        static auto pEnum = reinterpret_cast<WlanEnumInterfacesFn>(GetProcAddress(s_wlanMod, "WlanEnumInterfaces"));
        static auto pQuery = reinterpret_cast<WlanQueryInterfaceFn>(GetProcAddress(s_wlanMod, "WlanQueryInterface"));
        static auto pFree = reinterpret_cast<WlanFreeMemoryFn>(GetProcAddress(s_wlanMod, "WlanFreeMemory"));
        static auto pClose = reinterpret_cast<WlanCloseHandleFn>(GetProcAddress(s_wlanMod, "WlanCloseHandle"));
        if (pOpen && pEnum && pQuery && pFree && pClose) {
            HANDLE hWlan = nullptr;
            DWORD ver = 0;
            if (pOpen(2, nullptr, &ver, &hWlan) == ERROR_SUCCESS && hWlan) {
                PWLAN_INTERFACE_INFO_LIST list = nullptr;
                if (pEnum(hWlan, nullptr, &list) == ERROR_SUCCESS && list) {
                    if (list->dwNumberOfItems > 0) {
                        info.hasWifiAdapter = true;
                        for (DWORD i = 0; i < list->dwNumberOfItems; ++i) {
                            const auto& iface = list->InterfaceInfo[i];
                            if (iface.isState == wlan_interface_state_connected) {
                                info.wifiConnected = true;
                                DWORD sz = 0;
                                PWLAN_CONNECTION_ATTRIBUTES attr = nullptr;
                                WLAN_OPCODE_VALUE_TYPE opType{};
                                if (pQuery(hWlan, &iface.InterfaceGuid, wlan_intf_opcode_current_connection,
                                           nullptr, &sz, reinterpret_cast<PVOID*>(&attr), &opType) ==
                                        ERROR_SUCCESS &&
                                    attr) {
                                    info.wifiSignal =
                                        static_cast<int>(attr->wlanAssociationAttributes.wlanSignalQuality);
                                    const auto& d = attr->wlanAssociationAttributes.dot11Ssid;
                                    if (d.uSSIDLength > 0) {
                                        info.wifiSsid = Str::FromUtf8(
                                            std::string(reinterpret_cast<const char*>(d.ucSSID), d.uSSIDLength));
                                    }
                                    pFree(attr);
                                }
                                break;
                            }
                        }
                    }
                    pFree(list);
                }
                pClose(hWlan, nullptr);
            }
        }
    }

    // 3. TUN 模式 / Win11 关闭系统定位权限兜底：
    //    注意：关闭定位时 wd.GetConnectedSsid() 会单独抛出 E_ACCESSDENIED，必须独立 try/catch 隔离，
    //    确保 GetSignalBars() 与 ProfileName() 100% 正常执行而不被连带跳过！
    if (!info.wifiConnected || info.wifiSsid.empty() || info.wifiSignal <= 0) {
        try {
            namespace wnc = winrt::Windows::Networking::Connectivity;
            const auto profiles = wnc::NetworkInformation::GetConnectionProfiles();
            if (profiles) {
                for (const auto& p : profiles) {
                    if (!p || !p.IsWlanConnectionProfile()) continue;
                    info.hasWifiAdapter = true;
                    const auto lvl = p.GetNetworkConnectivityLevel();
                    if (lvl == wnc::NetworkConnectivityLevel::None) continue;
                    info.wifiConnected = true;
                    try {
                        if (auto wd = p.WlanConnectionProfileDetails()) {
                            const auto ssid = wd.GetConnectedSsid();
                            if (!ssid.empty()) info.wifiSsid = ssid.c_str();
                        }
                    } catch (...) {
                    }
                    try {
                        if (info.wifiSsid.empty()) {
                            const auto profName = p.ProfileName();
                            if (!profName.empty()) info.wifiSsid = profName.c_str();
                        }
                    } catch (...) {
                    }
                    try {
                        if (info.wifiSignal <= 0) {
                            if (auto bars = p.GetSignalBars()) {
                                info.wifiSignal = std::clamp(static_cast<int>(bars.Value()) * 20, 25, 100);
                            }
                        }
                    } catch (...) {
                    }
                    break;
                }
            }
        } catch (...) {
        }
    }

    // 4. Windows 原生任务栏同源 INetworkListManager COM 兜底（完全不受系统定位服务开关限制，读取当前连接的网络名称）
    if (info.wifiConnected && info.wifiSsid.empty()) {
        const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool needUninit = (hrCo == S_OK || hrCo == S_FALSE);
        winrt::com_ptr<INetworkListManager> nlm;
        if (SUCCEEDED(CoCreateInstance(__uuidof(NetworkListManager), nullptr, CLSCTX_ALL, IID_PPV_ARGS(nlm.put()))) && nlm) {
            winrt::com_ptr<IEnumNetworkConnections> enumConn;
            if (SUCCEEDED(nlm->GetNetworkConnections(enumConn.put())) && enumConn) {
                while (true) {
                    winrt::com_ptr<INetworkConnection> conn;
                    ULONG fetched = 0;
                    if (enumConn->Next(1, conn.put(), &fetched) != S_OK || fetched == 0 || !conn) break;
                    VARIANT_BOOL isConn = VARIANT_FALSE;
                    conn->get_IsConnected(&isConn);
                    if (isConn == VARIANT_FALSE) continue;
                    GUID adGuid{};
                    if (hasWifiAdapterGuid && SUCCEEDED(conn->GetAdapterId(&adGuid)) &&
                        !IsEqualGUID(adGuid, wifiAdapterGuid)) {
                        continue;
                    }
                    winrt::com_ptr<INetwork> net;
                    if (SUCCEEDED(conn->GetNetwork(net.put())) && net) {
                        BSTR bName = nullptr;
                        if (SUCCEEDED(net->GetName(&bName)) && bName) {
                            info.wifiSsid.assign(bName, SysStringLen(bName));
                            SysFreeString(bName);
                            if (!info.wifiSsid.empty()) break;
                        }
                    }
                }
            }
        }
        if (needUninit) CoUninitialize();
    }

    if (info.wifiConnected) {
        if (info.wifiSignal <= 0) {
            info.wifiSignal = (wifiLinkSpeedSignal > 0) ? wifiLinkSpeedSignal : 85;
        }
        if (info.wifiSsid.empty()) {
            info.wifiSsid = !wifiAdapterName.empty() ? wifiAdapterName : L"Wi-Fi";
        }
    }

    info.connected = info.wifiConnected || info.ethernetConnected || inetConn;
    if (info.adapterName.empty() && info.ethernetConnected) {
        info.adapterName = L"以太网";
    }

    {
        std::lock_guard<std::mutex> lk(s_mtx);
        s_cached = info;
        s_lastTickMs = nowMs;
    }
    return info;
}

bool SystemAudio::QueryPowerSaverEnabled() {
    SYSTEM_POWER_STATUS sps{};
    if (GetSystemPowerStatus(&sps) && sps.SystemStatusFlag != 0) {
        return true;
    }
    if (auto getOverlay = ResolvePowerGetOverlayFn()) {
        GUID overlay{};
        if (getOverlay(&overlay) == ERROR_SUCCESS) {
            if (IsEqualGUID(overlay, kGuidOverlayBetterBattery) || IsEqualGUID(overlay, kGuidMaxPowerSavings)) {
                return true;
            }
        }
    }
    GUID* activeScheme = nullptr;
    bool isMaxSavings = false;
    if (PowerGetActiveScheme(nullptr, &activeScheme) == ERROR_SUCCESS && activeScheme) {
        isMaxSavings = (IsEqualGUID(*activeScheme, kGuidMaxPowerSavings) != FALSE);
        LocalFree(activeScheme);
    }
    return isMaxSavings;
}

bool SystemAudio::SetPowerSaverEnabled(bool enabled) {
    GUID* curScheme = nullptr;
    if (PowerGetActiveScheme(nullptr, &curScheme) != ERROR_SUCCESS || !curScheme) {
        return false;
    }
    GUID activeGuid = *curScheme;
    LocalFree(curScheme);

    auto setOverlay = ResolvePowerSetOverlayFn();
    bool ok = false;

    if (enabled) {
        // 1. 若当前处于自定义高性能/卓越性能计划，先切换到系统平衡计划以解锁 Windows 原生节电引擎与能效覆层，
        // 并按实际修改的 targetScheme 同步备份原 DC 与 AC 节电阈值
        GUID targetScheme = activeGuid;
        const bool isCustomScheme =
            !IsEqualGUID(activeGuid, kGuidBalancedScheme) && !IsEqualGUID(activeGuid, kGuidMaxPowerSavings);
        if (isCustomScheme) {
            if (PowerSetActiveScheme(nullptr, &kGuidBalancedScheme) == ERROR_SUCCESS) {
                targetScheme = kGuidBalancedScheme;
            }
        }
        DWORD curDcThr = 20;
        if (PowerReadDCValueIndex(nullptr, &targetScheme, &kGuidSubEnergySaver, &kGuidEsBattThreshold,
                                  &curDcThr) != ERROR_SUCCESS) {
            curDcThr = 20;
        }
        DWORD curAcThr = 0;
        if (PowerReadACValueIndex(nullptr, &targetScheme, &kGuidSubEnergySaver, &kGuidEsBattThreshold,
                                  &curAcThr) != ERROR_SUCCESS) {
            curAcThr = 0;
        }
        SavePowerSaverBackupToReg(isCustomScheme ? &activeGuid : nullptr, curDcThr, curAcThr);

        // 2. 写入系统节电阈值为 100%（DC + AC 同步，适配 Win10 节电模式与 Win11 24H2 节能模式）
        if (PowerWriteDCValueIndex(nullptr, &targetScheme, &kGuidSubEnergySaver, &kGuidEsBattThreshold, 100) ==
            ERROR_SUCCESS) {
            ok = true;
        }
        PowerWriteACValueIndex(nullptr, &targetScheme, &kGuidSubEnergySaver, &kGuidEsBattThreshold, 100);

        // 3. 启用系统「最佳能效」电源覆层（插电与电池供电均立即降低 CPU/后台功耗）
        if (setOverlay && setOverlay(&kGuidOverlayBetterBattery) == ERROR_SUCCESS) {
            ok = true;
        }
        if (PowerSetActiveScheme(nullptr, &targetScheme) == ERROR_SUCCESS) {
            ok = true;
        }
        LOG(L"SystemAudio: SetPowerSaverEnabled(1) ok=%d", ok ? 1 : 0);
    } else {
        GUID prevScheme{};
        bool hasPrevScheme = false;
        DWORD prevDcThr = 20;
        DWORD prevAcThr = 0;
        LoadPowerSaverBackupFromReg(prevScheme, hasPrevScheme, prevDcThr, prevAcThr);
        if (prevDcThr >= 100) prevDcThr = 20;
        if (prevAcThr >= 100) prevAcThr = 0;

        // 检查当前是否处于电池低电量状态：若电量不高于原 DC 自动省电阈值，本次将 DC 阈值设为 0，
        // 避免 Windows 在用户手动关闭省电模式后立刻重新自动开启
        DWORD applyDcThr = prevDcThr;
        SYSTEM_POWER_STATUS sps{};
        if (GetSystemPowerStatus(&sps) && sps.ACLineStatus == 0 && sps.BatteryLifePercent != 255 &&
            sps.BatteryLifePercent <= applyDcThr) {
            applyDcThr = 0;
        }

        // 1. 恢复系统节电阈值（DC + AC 均按备份恢复，不再硬编码 AC=0）
        if (PowerWriteDCValueIndex(nullptr, &activeGuid, &kGuidSubEnergySaver, &kGuidEsBattThreshold, applyDcThr) ==
            ERROR_SUCCESS) {
            ok = true;
        }
        PowerWriteACValueIndex(nullptr, &activeGuid, &kGuidSubEnergySaver, &kGuidEsBattThreshold, prevAcThr);
        PowerWriteDCValueIndex(nullptr, &kGuidBalancedScheme, &kGuidSubEnergySaver, &kGuidEsBattThreshold,
                               applyDcThr);
        PowerWriteACValueIndex(nullptr, &kGuidBalancedScheme, &kGuidSubEnergySaver, &kGuidEsBattThreshold,
                               prevAcThr);

        // 2. 退出最佳能效覆层恢复平衡
        if (setOverlay && setOverlay(&kGuidOverlayBalanced) == ERROR_SUCCESS) {
            ok = true;
        }

        // 3. 若此前备份了用户原自定义电源方案（如卓越性能），无损切回；若已被删除则清除脏键并回退平衡计划
        if (hasPrevScheme && !IsEqualGUID(prevScheme, kGuidMaxPowerSavings)) {
            if (PowerSetActiveScheme(nullptr, &prevScheme) == ERROR_SUCCESS) {
                ok = true;
                ClearSavedPrevSchemeReg();
            } else {
                ClearSavedPrevSchemeReg();
                if (PowerSetActiveScheme(nullptr, &kGuidBalancedScheme) == ERROR_SUCCESS) {
                    ok = true;
                }
            }
        } else if (IsEqualGUID(activeGuid, kGuidMaxPowerSavings)) {
            if (PowerSetActiveScheme(nullptr, &kGuidBalancedScheme) == ERROR_SUCCESS) {
                ok = true;
            }
        } else {
            if (PowerSetActiveScheme(nullptr, &activeGuid) == ERROR_SUCCESS) {
                ok = true;
            }
        }
        LOG(L"SystemAudio: SetPowerSaverEnabled(0) ok=%d", ok ? 1 : 0);
    }
    return ok;
}

BatteryInfo SystemAudio::QueryBattery() {
    BatteryInfo info;
    info.powerSaver = QueryPowerSaverEnabled();
    SYSTEM_POWER_STATUS sps{};
    if (!GetSystemPowerStatus(&sps)) return info;
    if (sps.SystemStatusFlag != 0) info.powerSaver = true;
    if (sps.BatteryFlag == 128 || sps.BatteryFlag == 255 || sps.BatteryLifePercent == 255) {
        info.hasBattery = false;
        return info;
    }
    info.hasBattery = true;
    info.percent = std::clamp<int>(sps.BatteryLifePercent, 0, 100);
    info.acConnected = (sps.ACLineStatus == 1);
    info.charging = info.acConnected || ((sps.BatteryFlag & 8) != 0);
    if (!info.acConnected && sps.BatteryLifeTime != static_cast<DWORD>(-1)) {
        info.minutesRemaining = static_cast<int>(sps.BatteryLifeTime / 60);
    }

    SYSTEM_BATTERY_STATE sbs{};
    if (CallNtPowerInformation(SystemBatteryState, nullptr, 0, &sbs, sizeof(sbs)) == 0 &&
        sbs.BatteryPresent) {
        info.maxMwh = static_cast<int>(sbs.MaxCapacity);
        info.remainingMwh = static_cast<int>(sbs.RemainingCapacity);
        const int32_t rateMw = static_cast<int32_t>(sbs.Rate);
        if (rateMw != 0 && std::abs(rateMw) < 250000) {
            info.powerWatts = std::fabs(static_cast<float>(rateMw) / 1000.0f);
        }

        if (info.acConnected || sbs.Charging) {
            info.charging = true;
            if (info.percent >= 100 || (info.maxMwh > 0 && info.remainingMwh >= info.maxMwh)) {
                info.minutesToFull = 0;
            } else if (rateMw > 150 && info.maxMwh > info.remainingMwh) {
                const int64_t diffMwh = static_cast<int64_t>(info.maxMwh - info.remainingMwh);
                info.minutesToFull = std::clamp(static_cast<int>((diffMwh * 60) / rateMw), 1, 900);
            } else {
                // 部分笔记本固件瞬态不报告充电速率时，按标准恒流-恒压曲线估算预计充满时间
                info.minutesToFull = std::max(2, static_cast<int>(std::lround((100 - info.percent) * 1.15f)));
            }
        } else if (sbs.Discharging || !info.acConnected) {
            const int absRate = std::abs(rateMw);
            if (info.minutesRemaining < 0 && absRate > 150 && info.remainingMwh > 0) {
                info.minutesRemaining =
                    std::clamp(static_cast<int>((static_cast<int64_t>(info.remainingMwh) * 60) / absRate), 1, 1440);
            }
            if (info.minutesRemaining < 0) {
                info.minutesRemaining = std::max(5, info.percent * 3);
            }
        }
    } else if (info.charging) {
        info.minutesToFull = (info.percent >= 100) ? 0 : std::max(2, (100 - info.percent));
    }

    return info;
}

std::wstring SystemAudio::FormatBatteryTimeSummary(const BatteryInfo& bat) {
    if (!bat.hasBattery) return L"交流电源供电（台式机）";
    if (bat.acConnected || bat.charging) {
        if (bat.percent >= 100 || bat.minutesToFull == 0) {
            return L"电池已充满 · 正在使用电源适配器";
        }
        if (bat.minutesToFull > 0) {
            return L"预计充满还需 " + FormatMinutesChinese(bat.minutesToFull);
        }
        return L"正在充电中";
    }
    if (bat.minutesRemaining > 0) {
        return L"预计剩余续航 " + FormatMinutesChinese(bat.minutesRemaining);
    }
    return L"正在使用电池供电";
}

std::wstring SystemAudio::FormatBatteryStatusHeader(const BatteryInfo& bat) {
    if (!bat.hasBattery) {
        return bat.powerSaver ? L"电源 · 省电模式" : L"交流电源";
    }
    if (bat.powerSaver) {
        return bat.acConnected ? L"充电 · 省电模式" : L"电池 · 省电模式";
    }
    return bat.acConnected ? L"电池 · 正在充电" : L"电池 · 独立供电";
}

bool SystemAudio::SetSystemDarkTheme(bool dark) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const DWORD lightVal = dark ? 0u : 1u;
    RegSetValueExW(key, L"AppsUseLightTheme", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&lightVal),
                   sizeof(lightVal));
    RegSetValueExW(key, L"SystemUsesLightTheme", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&lightVal),
                   sizeof(lightVal));
    RegCloseKey(key);

    DWORD_PTR res = 0;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                        reinterpret_cast<LPARAM>(L"ImmersiveColorSet"), SMTO_ABORTIFHUNG, 150, &res);
    return true;
}

namespace {

std::wstring FormatWin32ErrorText(DWORD err) {
    if (err == 0) return L"";
    LPWSTR buf = nullptr;
    const DWORD len = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, err, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    std::wstring msg;
    if (len > 0 && buf) {
        msg.assign(buf, len);
        while (!msg.empty() && (msg.back() == L'\r' || msg.back() == L'\n' || msg.back() == L' ')) {
            msg.pop_back();
        }
        LocalFree(buf);
    }
    if (msg.empty()) {
        msg = L"Windows 系统拒绝了该操作";
    }
    return msg + L"（错误码 " + std::to_wstring(err) + L"）";
}

bool EnablePrivilege(const wchar_t* privilegeName, std::wstring* outError) {
    HANDLE rawToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &rawToken)) {
        if (outError) *outError = L"无法打开当前进程访问令牌：" + FormatWin32ErrorText(GetLastError());
        return false;
    }
    TOKEN_PRIVILEGES tkp{};
    if (!LookupPrivilegeValueW(nullptr, privilegeName, &tkp.Privileges[0].Luid)) {
        const DWORD err = GetLastError();
        CloseHandle(rawToken);
        if (outError) *outError = L"无法查询系统关机权限：" + FormatWin32ErrorText(err);
        return false;
    }
    tkp.PrivilegeCount = 1;
    tkp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    SetLastError(ERROR_SUCCESS);
    const BOOL ok = AdjustTokenPrivileges(rawToken, FALSE, &tkp, 0, nullptr, nullptr);
    const DWORD gle = GetLastError();
    CloseHandle(rawToken);
    if (!ok || gle != ERROR_SUCCESS) {
        if (outError) *outError = L"授予进程关机权限失败（可能受账户权限或组策略限制）：" + FormatWin32ErrorText(gle);
        return false;
    }
    return true;
}

bool TryRunShutdownCliFallback(bool reboot, std::wstring* outError) {
    wchar_t exePath[MAX_PATH]{};
    const DWORD expanded = ExpandEnvironmentStringsW(L"%WINDIR%\\System32\\shutdown.exe", exePath, MAX_PATH);
    if (expanded == 0 || expanded >= MAX_PATH) {
        if (outError) *outError = L"未能定位系统 shutdown.exe 可执行文件。";
        return false;
    }
    std::wstring cmdLine = std::wstring(L"\"") + exePath + L"\" " + (reboot ? L"/r /t 0 /f" : L"/s /t 0 /f");
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exePath, cmdLine.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                        &si, &pi)) {
        if (outError) *outError = L"无法启动 shutdown.exe：" + FormatWin32ErrorText(GetLastError());
        return false;
    }
    WaitForSingleObject(pi.hProcess, 1500);
    DWORD exitCode = 0;
    const bool hasExit = (GetExitCodeProcess(pi.hProcess, &exitCode) != FALSE);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (hasExit && exitCode != STILL_ACTIVE && exitCode != 0) {
        if (outError) *outError = L"shutdown.exe 返回失败：" + FormatWin32ErrorText(exitCode);
        return false;
    }
    return true;
}

bool ExecuteSystemPowerAction(bool reboot, std::wstring* outError) {
    std::wstring privError;
    const bool privOk = EnablePrivilege(SE_SHUTDOWN_NAME, &privError);

    // 首选 ExitWindowsEx：直接通知 Winlogon 执行当前交互会话的安全重启/关机，并在挂起窗口未响应时安全强制继续
    const UINT flags = (reboot ? EWX_REBOOT : (EWX_SHUTDOWN | EWX_POWEROFF)) | EWX_FORCEIFHUNG;
    const DWORD reason = SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_MINOR_OTHER | SHTDN_REASON_FLAG_PLANNED;
    if (ExitWindowsEx(flags, reason)) {
        return true;
    }
    const DWORD ewxErr = GetLastError();

    // 二次兜底：InitiateSystemShutdownExW（适配部分服务器策略或会话边界限制）
    if (InitiateSystemShutdownExW(nullptr, nullptr, 0, TRUE, reboot ? TRUE : FALSE, reason)) {
        return true;
    }
    const DWORD initErr = GetLastError();

    // 三次兜底：显式校验退出码的 shutdown.exe（仅在其确认成功退出时返回 true）
    std::wstring cliError;
    if (TryRunShutdownCliFallback(reboot, &cliError)) {
        return true;
    }

    if (outError) {
        if (!privOk && !privError.empty()) {
            *outError = privError;
        } else {
            *outError = FormatWin32ErrorText(ewxErr != ERROR_SUCCESS ? ewxErr : initErr);
            if (!cliError.empty()) {
                *outError += L"\n备用命令亦失败：" + cliError;
            }
        }
    }
    return false;
}

}  // namespace

bool SystemAudio::LockScreen(std::wstring* outError) {
    if (LockWorkStation()) return true;
    if (outError) *outError = FormatWin32ErrorText(GetLastError());
    return false;
}

bool SystemAudio::SleepSystem(std::wstring* outError) {
    if (SetSuspendState(FALSE, FALSE, FALSE)) return true;
    if (outError) *outError = FormatWin32ErrorText(GetLastError());
    return false;
}

bool SystemAudio::SignOutUser(std::wstring* outError) {
    if (ExitWindowsEx(EWX_LOGOFF | EWX_FORCEIFHUNG, 0)) return true;
    if (outError) *outError = FormatWin32ErrorText(GetLastError());
    return false;
}

bool SystemAudio::RestartSystem(std::wstring* outError) {
    return ExecuteSystemPowerAction(true, outError);
}

bool SystemAudio::ShutdownSystem(std::wstring* outError) {
    return ExecuteSystemPowerAction(false, outError);
}

SystemMetrics SystemAudio::SampleMetrics() {
    SystemMetrics m;

    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem) && mem.ullTotalPhys > 0) {
        m.ramPercent = static_cast<float>(mem.dwMemoryLoad);
        constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
        m.ramTotalGb = static_cast<float>(mem.ullTotalPhys / kGiB);
        m.ramUsedGb = static_cast<float>((mem.ullTotalPhys - mem.ullAvailPhys) / kGiB);
    }

    FILETIME idle{}, kernel{}, user{};
    if (GetSystemTimes(&idle, &kernel, &user)) {
        const uint64_t i = FileTimeToU64(idle);
        const uint64_t k = FileTimeToU64(kernel);
        const uint64_t u = FileTimeToU64(user);
        if (m_hasPrevCpu) {
            const uint64_t dIdle = i - m_prevIdle;
            const uint64_t dTotal = (k - m_prevKernel) + (u - m_prevUser);
            if (dTotal > 0) {
                const double busy = static_cast<double>(dTotal - std::min(dIdle, dTotal)) /
                                    static_cast<double>(dTotal);
                m.cpuPercent = mathx::Clamp(static_cast<float>(busy * 100.0), 0.0f, 100.0f);
            }
        }
        m_prevIdle = i;
        m_prevKernel = k;
        m_prevUser = u;
        m_hasPrevCpu = true;
    }

    return m;
}

namespace {

bool IsMessagingAudioCandidateExe(const std::wstring& exeNameLower) {
    static const wchar_t* kImExes[] = {
        L"weixin.exe",       L"wechat.exe",      L"qq.exe",          L"tim.exe",
        L"telegram.exe",     L"feishu.exe",      L"lark.exe",        L"dingtalk.exe",
        L"wxwork.exe",       L"discord.exe",     L"slack.exe",       L"outlook.exe",
        L"olk.exe",          L"thunderbird.exe", L"aliim.exe",       L"qianniu.exe",
        L"aliworkbench.exe", L"workbuddy.exe",   L"foxmail.exe",     L"hxoutlook.exe",
    };
    for (const wchar_t* k : kImExes) {
        if (exeNameLower == k) return true;
    }
    return false;
}

std::wstring QueryProcessExeFileNameLower(DWORD pid) {
    if (pid <= 4) return {};
    std::wstring res;
    if (HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buf[MAX_PATH * 2]{};
        DWORD len = ARRAYSIZE(buf);
        if (QueryFullProcessImageNameW(hProc, 0, buf, &len) && len > 0) {
            res = AppResolver::NormalizeLower(std::filesystem::path(std::wstring(buf, len)).filename().wstring());
        }
        CloseHandle(hProc);
    }
    return res;
}

}  // namespace

namespace {
struct CachedAudioEndpointSlot {
    winrt::com_ptr<IMMDevice> device;
    winrt::com_ptr<IAudioMeterInformation> masterMeter;
    winrt::com_ptr<IAudioSessionManager2> sessionMgr;
};
struct AudioPulseHistory {
    int activeTicks = 0;
    ULONGLONG lastAlertMs = 0;
};
struct ThreadAudioPulseCache {
    winrt::com_ptr<IMMDeviceEnumerator> enumerator;
    std::vector<CachedAudioEndpointSlot> slots;
    ULONGLONG lastRebindMs = 0;
    std::unordered_map<DWORD, std::wstring> pidExeCache;
    ULONGLONG lastPidCacheTrimMs = 0;
    std::unordered_map<std::wstring, AudioPulseHistory> history;
};
thread_local ThreadAudioPulseCache g_tlsAudioPulseCache;
}  // namespace

void SystemAudio::ReleaseThreadAudioCache() {
    g_tlsAudioPulseCache.slots.clear();
    g_tlsAudioPulseCache.enumerator = nullptr;
    g_tlsAudioPulseCache.pidExeCache.clear();
    g_tlsAudioPulseCache.history.clear();
    g_tlsAudioPulseCache.lastRebindMs = 0;
}

std::vector<DWORD> SystemAudio::PollBackgroundMessagingAudioPulses() {
    std::vector<DWORD> triggeredPids;

    // 极致省电架构（BUG-11 修复）：线程级复用 IMMDeviceEnumerator / 主输出 IAudioMeterInformation / PID->ExeName / PulseHistory 缓存！
    // 空闲静音期（masterPeak <= 0.002f）仅执行 1 次微秒级 COM 峰值读取即返回，0 次音频会话枚举、0 次 OpenProcess，空闲 CPU 趋近 0%！
    auto& tls = g_tlsAudioPulseCache;

    const ULONGLONG now = GetTickCount64();
    if (!tls.enumerator) {
        CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(tls.enumerator.put()));
    }
    if (!tls.enumerator) return triggeredPids;

    if (tls.slots.empty() || now - tls.lastRebindMs >= 5000ULL) {
        tls.lastRebindMs = now;
        tls.slots.clear();
        std::vector<std::wstring> seenIds;
        const ERole kRoles[] = {eMultimedia, eConsole, eCommunications};
        for (ERole role : kRoles) {
            winrt::com_ptr<IMMDevice> dev;
            if (SUCCEEDED(tls.enumerator->GetDefaultAudioEndpoint(eRender, role, dev.put())) && dev) {
                LPWSTR devId = nullptr;
                std::wstring idStr;
                if (SUCCEEDED(dev->GetId(&devId)) && devId) {
                    idStr = devId;
                    CoTaskMemFree(devId);
                }
                if (idStr.empty() || std::find(seenIds.begin(), seenIds.end(), idStr) == seenIds.end()) {
                    if (!idStr.empty()) seenIds.push_back(idStr);
                    CachedAudioEndpointSlot slot;
                    slot.device = dev;
                    dev->Activate(__uuidof(IAudioMeterInformation), CLSCTX_ALL, nullptr,
                                  reinterpret_cast<void**>(slot.masterMeter.put()));
                    dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                  reinterpret_cast<void**>(slot.sessionMgr.put()));
                    if (slot.sessionMgr) tls.slots.push_back(std::move(slot));
                }
            }
        }
    }
    if (tls.slots.empty()) return triggeredPids;

    auto& history = tls.history;

    // 快速静音短路门控：检查所有默认输出端点总峰值，完全静音时直接归零活跃计数并立即退出（0 次会话枚举！）
    bool anyAudioActivity = false;
    for (const auto& slot : tls.slots) {
        if (!slot.masterMeter) {
            anyAudioActivity = true;
            break;
        }
        float masterPeak = 0.0f;
        if (FAILED(slot.masterMeter->GetPeakValue(&masterPeak))) {
            tls.lastRebindMs = 0;  // 设备热插拔失效，下次重绑
            continue;
        }
        if (masterPeak > 0.002f) {
            anyAudioActivity = true;
            break;
        }
    }
    if (!anyAudioActivity) {
        for (auto& kv : history) kv.second.activeTicks = 0;
        return triggeredPids;
    }

    if (now - tls.lastPidCacheTrimMs >= 30000ULL || tls.pidExeCache.size() > 128) {
        tls.pidExeCache.clear();
        tls.lastPidCacheTrimMs = now;
    }
    auto lookupExeCached = [&](DWORD pid) -> const std::wstring& {
        auto it = tls.pidExeCache.find(pid);
        if (it != tls.pidExeCache.end()) return it->second;
        auto [insIt, _] = tls.pidExeCache.emplace(pid, QueryProcessExeFileNameLower(pid));
        return insIt->second;
    };

    HWND fgHwnd = GetForegroundWindow();
    DWORD fgPid = 0;
    if (fgHwnd) GetWindowThreadProcessId(fgHwnd, &fgPid);
    const std::wstring fgExeLower = (fgPid > 4) ? lookupExeCached(fgPid) : std::wstring{};

    struct ExeAudioSample {
        DWORD primaryPid = 0;
        float maxPeak = 0.0f;
    };
    std::unordered_map<std::wstring, ExeAudioSample> currentSamples;

    for (const auto& slot : tls.slots) {
        winrt::com_ptr<IAudioSessionEnumerator> sessEnum;
        if (FAILED(slot.sessionMgr->GetSessionEnumerator(sessEnum.put())) || !sessEnum) {
            tls.lastRebindMs = 0;
            continue;
        }
        int count = 0;
        if (FAILED(sessEnum->GetCount(&count)) || count <= 0) continue;

        for (int i = 0; i < count; ++i) {
            winrt::com_ptr<IAudioSessionControl> ctrl;
            if (FAILED(sessEnum->GetSession(i, ctrl.put())) || !ctrl) continue;
            winrt::com_ptr<IAudioMeterInformation> meter;
            if (FAILED(ctrl->QueryInterface(IID_PPV_ARGS(meter.put()))) || !meter) continue;
            float peak = 0.0f;
            if (FAILED(meter->GetPeakValue(&peak)) || peak <= 0.004f) continue;

            winrt::com_ptr<IAudioSessionControl2> ctrl2;
            if (FAILED(ctrl->QueryInterface(IID_PPV_ARGS(ctrl2.put()))) || !ctrl2) continue;
            DWORD pid = 0;
            if (FAILED(ctrl2->GetProcessId(&pid)) || pid <= 4 || pid == fgPid) continue;

            const std::wstring& exeLow = lookupExeCached(pid);
            if (exeLow.empty() || !IsMessagingAudioCandidateExe(exeLow)) continue;
            if (!fgExeLower.empty() && exeLow == fgExeLower) continue;

            auto& s = currentSamples[exeLow];
            if (s.primaryPid == 0) s.primaryPid = pid;
            if (peak > s.maxPeak) {
                s.maxPeak = peak;
                s.primaryPid = pid;
            }
        }
    }

    for (auto& [k, h] : history) {
        if (currentSamples.find(k) == currentSamples.end()) {
            h.activeTicks = 0;
        }
    }
    for (const auto& [exeLow, sample] : currentSamples) {
        auto& h = history[exeLow];
        if (sample.maxPeak > 0.008f) {
            ++h.activeTicks;
            if (h.activeTicks == 1 && (now - h.lastAlertMs >= 950)) {
                h.lastAlertMs = now;
                triggeredPids.push_back(sample.primaryPid);
            }
        } else if (sample.maxPeak <= 0.005f) {
            // 位于低电平滞回下限 (0.004f..0.005f] 时安全复位活跃计数，确保下一次消息脉冲上升沿正常触发
            h.activeTicks = 0;
        }
    }
    return triggeredPids;
}

std::wstring SystemAudio::FormatNetworkSpeedCompact(double bytesPerSec) {
    if (!(bytesPerSec > 0.0)) return L"0 K/s";
    wchar_t buf[32]{};
    const double kb = bytesPerSec / 1024.0;
    if (kb < 10.0) {
        swprintf_s(buf, L"%.1f K/s", kb);
    } else if (kb < 1000.0) {
        swprintf_s(buf, L"%.0f K/s", kb);
    } else {
        const double mb = kb / 1024.0;
        if (mb < 10.0) {
            swprintf_s(buf, L"%.1f M/s", mb);
        } else if (mb < 1000.0) {
            swprintf_s(buf, L"%.0f M/s", mb);
        } else {
            const double gb = mb / 1024.0;
            swprintf_s(buf, L"%.2f G/s", gb);
        }
    }
    return buf;
}

NetworkSpeedSample SystemAudio::SampleNetworkSpeed() {
    NetworkSpeedSample out{};
    PMIB_IF_TABLE2 table = nullptr;
    if (GetIfTable2(&table) != NO_ERROR || !table) {
        return out;
    }

    uint64_t totalRx = 0;
    uint64_t totalTx = 0;
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const MIB_IF_ROW2& row = table->Table[i];
        if (row.OperStatus != IfOperStatusUp) continue;
        if (row.InterfaceAndOperStatusFlags.FilterInterface) continue;
        if (!row.InterfaceAndOperStatusFlags.HardwareInterface) continue;
        if (row.Type != IF_TYPE_ETHERNET_CSMACD && row.Type != IF_TYPE_IEEE80211 &&
            row.Type != IF_TYPE_WWANPP && row.Type != IF_TYPE_WWANPP2) {
            continue;
        }
        if (IsVirtualAdapterDescription(row.Description) || IsVirtualAdapterDescription(row.Alias)) {
            continue;
        }
        totalRx += row.InOctets;
        totalTx += row.OutOctets;
    }
    FreeMibTable(table);

    static std::mutex s_netSpdMtx;
    static bool s_hasPrev = false;
    static uint64_t s_prevRx = 0;
    static uint64_t s_prevTx = 0;
    static uint64_t s_prevTickMs = 0;

    const uint64_t nowMs = GetTickCount64();
    std::lock_guard<std::mutex> lk(s_netSpdMtx);
    if (s_hasPrev && nowMs > s_prevTickMs) {
        const double dtSec = static_cast<double>(nowMs - s_prevTickMs) / 1000.0;
        if (dtSec >= 0.2 && dtSec <= 15.0) {
            const uint64_t dRx = (totalRx >= s_prevRx) ? (totalRx - s_prevRx) : 0;
            const uint64_t dTx = (totalTx >= s_prevTx) ? (totalTx - s_prevTx) : 0;
            out.downloadBytesPerSec = static_cast<double>(dRx) / dtSec;
            out.uploadBytesPerSec = static_cast<double>(dTx) / dtSec;
            out.valid = true;
        }
    }
    s_prevRx = totalRx;
    s_prevTx = totalTx;
    s_prevTickMs = nowMs;
    s_hasPrev = true;
    return out;
}

std::wstring SystemAudio::FormatStorageSizeCompact(uint64_t bytes) {
    wchar_t buf[32]{};
    const double gb = static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0);
    if (gb >= 1024.0) {
        swprintf_s(buf, L"%.2f TB", gb / 1024.0);
    } else if (gb >= 10.0) {
        swprintf_s(buf, L"%.1f GB", gb);
    } else if (gb >= 1.0) {
        swprintf_s(buf, L"%.2f GB", gb);
    } else {
        const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
        swprintf_s(buf, L"%.0f MB", mb);
    }
    return buf;
}

std::vector<ExternalDriveInfo> SystemAudio::EnumerateExternalDrives() {
    std::vector<ExternalDriveInfo> out;
    const DWORD mask = GetLogicalDrives();
    if (mask == 0) return out;

    wchar_t sysDir[MAX_PATH]{};
    wchar_t sysDriveLetter = L'C';
    if (GetSystemWindowsDirectoryW(sysDir, ARRAYSIZE(sysDir)) >= 2 && sysDir[1] == L':') {
        sysDriveLetter = static_cast<wchar_t>(towupper(sysDir[0]));
    }

    for (int i = 2; i < 26; ++i) {  // 跳过 A/B 软盘
        if ((mask & (1u << i)) == 0) continue;
        const wchar_t letter = static_cast<wchar_t>(L'A' + i);
        if (letter == sysDriveLetter) continue;

        wchar_t root[4] = {letter, L':', L'\\', L'\0'};
        const UINT dtype = GetDriveTypeW(root);
        if (dtype != DRIVE_REMOVABLE && dtype != DRIVE_FIXED) continue;

        bool isExternal = (dtype == DRIVE_REMOVABLE);
        bool isUsbFixed = false;
        std::wstring busLabel = (dtype == DRIVE_REMOVABLE) ? L"U 盘" : L"外接移动硬盘";

        wchar_t devPath[16]{};
        swprintf_s(devPath, L"\\\\.\\%c:", letter);
        HANDLE hVol = CreateFileW(devPath, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, 0, nullptr);
        if (hVol != INVALID_HANDLE_VALUE) {
            STORAGE_PROPERTY_QUERY q{};
            q.PropertyId = StorageDeviceProperty;
            q.QueryType = PropertyStandardQuery;
            alignas(8) uint8_t buf[512]{};
            DWORD bytesRet = 0;
            if (DeviceIoControl(hVol, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), buf, sizeof(buf), &bytesRet,
                                nullptr) &&
                bytesRet >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
                const auto* desc = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(buf);
                if (desc->BusType == BusTypeUsb) {
                    isExternal = true;
                    isUsbFixed = (dtype == DRIVE_FIXED);
                    busLabel = isUsbFixed ? L"USB 移动硬盘" : L"U 盘";
                } else if (desc->BusType == BusTypeSd || desc->BusType == BusTypeMmc) {
                    isExternal = true;
                    isUsbFixed = (dtype == DRIVE_FIXED);
                    busLabel = L"存储卡";
                } else if (desc->BusType == BusType1394) {
                    isExternal = true;
                    isUsbFixed = (dtype == DRIVE_FIXED);
                    busLabel = L"外接存储";
                }
            }
            CloseHandle(hVol);
        }

        if (!isExternal) continue;

        // 校验介质确实在线就绪（过滤空卡槽读卡器）
        ULARGE_INTEGER availBytes{}, totalBytes{}, freeBytes{};
        if (!GetDiskFreeSpaceExW(root, &availBytes, &totalBytes, &freeBytes) || totalBytes.QuadPart == 0) {
            continue;
        }

        wchar_t volName[MAX_PATH]{};
        GetVolumeInformationW(root, volName, ARRAYSIZE(volName), nullptr, nullptr, nullptr, nullptr, 0);

        ExternalDriveInfo info;
        info.driveLetter = letter;
        info.rootPath = root;
        info.volumeLabel = volName[0] ? volName : busLabel;
        info.busLabel = busLabel;
        info.totalBytes = totalBytes.QuadPart;
        info.freeBytes = freeBytes.QuadPart;
        info.isUsbFixed = isUsbFixed;
        out.push_back(std::move(info));
    }
    return out;
}

bool SystemAudio::EjectExternalDrive(wchar_t driveLetter, std::wstring* outError) {
    if (outError) outError->clear();
    const wchar_t letter = static_cast<wchar_t>(towupper(driveLetter));
    if (letter < L'C' || letter > L'Z') {
        if (outError) *outError = L"无效的驱动器盘符";
        return false;
    }

    wchar_t volPath[16]{};
    swprintf_s(volPath, L"\\\\.\\%c:", letter);
    DWORD deviceNumber = static_cast<DWORD>(-1);
    DWORD deviceType = 0;

    // 1. 先查询存储设备编号，并尝试锁卷+卸载文件系统缓存（冲刷未落盘脏数据）
    HANDLE hVol = CreateFileW(volPath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (hVol == INVALID_HANDLE_VALUE) {
        hVol = CreateFileW(volPath, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    }
    bool ioctlEjected = false;
    if (hVol != INVALID_HANDLE_VALUE) {
        STORAGE_DEVICE_NUMBER sdn{};
        DWORD ret = 0;
        if (DeviceIoControl(hVol, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &sdn, sizeof(sdn), &ret, nullptr)) {
            deviceNumber = sdn.DeviceNumber;
            deviceType = sdn.DeviceType;
        }
        // 冲刷并锁定卷，再卸载文件系统
        FlushFileBuffers(hVol);
        for (int attempt = 0; attempt < 4; ++attempt) {
            if (DeviceIoControl(hVol, FSCTL_LOCK_VOLUME, nullptr, 0, nullptr, 0, &ret, nullptr)) {
                DeviceIoControl(hVol, FSCTL_DISMOUNT_VOLUME, nullptr, 0, nullptr, 0, &ret, nullptr);
                PREVENT_MEDIA_REMOVAL pmr{};
                pmr.PreventMediaRemoval = FALSE;
                DeviceIoControl(hVol, IOCTL_STORAGE_MEDIA_REMOVAL, &pmr, sizeof(pmr), nullptr, 0, &ret, nullptr);
                if (DeviceIoControl(hVol, IOCTL_STORAGE_EJECT_MEDIA, nullptr, 0, nullptr, 0, &ret, nullptr)) {
                    ioctlEjected = true;
                }
                break;
            }
            Sleep(90);
        }
        CloseHandle(hVol);
    }

    // 2. 通过动态加载 SetupAPI + CfgMgr32 请求 Windows PnP 管理器「安全删除硬件并弹出媒体」
    if (deviceNumber != static_cast<DWORD>(-1)) {
        using SetupDiGetClassDevsWFn = HDEVINFO(WINAPI*)(const GUID*, PCWSTR, HWND, DWORD);
        using SetupDiEnumDeviceInterfacesFn = BOOL(WINAPI*)(HDEVINFO, PSP_DEVINFO_DATA, const GUID*, DWORD,
                                                            PSP_DEVICE_INTERFACE_DATA);
        using SetupDiGetDeviceInterfaceDetailWFn = BOOL(WINAPI*)(HDEVINFO, PSP_DEVICE_INTERFACE_DATA,
                                                                 PSP_DEVICE_INTERFACE_DETAIL_DATA_W, DWORD, PDWORD,
                                                                 PSP_DEVINFO_DATA);
        using SetupDiDestroyDeviceInfoListFn = BOOL(WINAPI*)(HDEVINFO);
        using CmGetParentFn = CONFIGRET(WINAPI*)(PDEVINST, DEVINST, ULONG);
        using CmRequestDeviceEjectWFn = CONFIGRET(WINAPI*)(DEVINST, PPNP_VETO_TYPE, LPWSTR, ULONG, ULONG);

        static HMODULE s_setupApi = LoadLibraryW(L"setupapi.dll");
        static HMODULE s_cfgMgr = LoadLibraryW(L"cfgmgr32.dll");
        if (s_setupApi && s_cfgMgr) {
            auto pGetClassDevs = reinterpret_cast<SetupDiGetClassDevsWFn>(
                GetProcAddress(s_setupApi, "SetupDiGetClassDevsW"));
            auto pEnumIf = reinterpret_cast<SetupDiEnumDeviceInterfacesFn>(
                GetProcAddress(s_setupApi, "SetupDiEnumDeviceInterfaces"));
            auto pGetDetail = reinterpret_cast<SetupDiGetDeviceInterfaceDetailWFn>(
                GetProcAddress(s_setupApi, "SetupDiGetDeviceInterfaceDetailW"));
            auto pDestroy = reinterpret_cast<SetupDiDestroyDeviceInfoListFn>(
                GetProcAddress(s_setupApi, "SetupDiDestroyDeviceInfoList"));
            auto pGetParent = reinterpret_cast<CmGetParentFn>(GetProcAddress(s_cfgMgr, "CM_Get_Parent"));
            auto pReqEject =
                reinterpret_cast<CmRequestDeviceEjectWFn>(GetProcAddress(s_cfgMgr, "CM_Request_Device_EjectW"));

            if (pGetClassDevs && pEnumIf && pGetDetail && pDestroy && pGetParent && pReqEject) {
                static constexpr GUID kGuidDevInterfaceDisk = {
                    0x53f56307, 0xb6bf, 0x11d0, {0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b}};
                HDEVINFO devInfo = pGetClassDevs(&kGuidDevInterfaceDisk, nullptr, nullptr,
                                                 DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
                if (devInfo != INVALID_HANDLE_VALUE) {
                    DEVINST matchedDevInst = 0;
                    SP_DEVICE_INTERFACE_DATA ifData{};
                    ifData.cbSize = sizeof(ifData);
                    for (DWORD idx = 0; pEnumIf(devInfo, nullptr, &kGuidDevInterfaceDisk, idx, &ifData); ++idx) {
                        DWORD reqSize = 0;
                        pGetDetail(devInfo, &ifData, nullptr, 0, &reqSize, nullptr);
                        if (reqSize == 0 || reqSize > 4096) continue;
                        std::vector<uint8_t> detailBuf(reqSize);
                        auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_W>(detailBuf.data());
                        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
                        SP_DEVINFO_DATA devData{};
                        devData.cbSize = sizeof(devData);
                        if (!pGetDetail(devInfo, &ifData, detail, reqSize, nullptr, &devData)) continue;

                        HANDLE hDisk = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                                   OPEN_EXISTING, 0, nullptr);
                        if (hDisk != INVALID_HANDLE_VALUE) {
                            STORAGE_DEVICE_NUMBER diskSdn{};
                            DWORD dRet = 0;
                            if (DeviceIoControl(hDisk, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &diskSdn,
                                                sizeof(diskSdn), &dRet, nullptr)) {
                                if (diskSdn.DeviceNumber == deviceNumber &&
                                    (deviceType == 0 || diskSdn.DeviceType == deviceType)) {
                                    matchedDevInst = devData.DevInst;
                                }
                            }
                            CloseHandle(hDisk);
                        }
                        if (matchedDevInst != 0) break;
                    }
                    pDestroy(devInfo);

                    if (matchedDevInst != 0) {
                        DEVINST parentInst = 0;
                        const DEVINST targetInst =
                            (pGetParent(&parentInst, matchedDevInst, 0) == CR_SUCCESS && parentInst != 0)
                                ? parentInst
                                : matchedDevInst;
                        for (int tries = 0; tries < 3; ++tries) {
                            PNP_VETO_TYPE vetoType = PNP_VetoTypeUnknown;
                            wchar_t vetoName[MAX_PATH]{};
                            const CONFIGRET cr =
                                pReqEject(targetInst, &vetoType, vetoName, ARRAYSIZE(vetoName), 0);
                            if (cr == CR_SUCCESS && vetoType == PNP_VetoTypeUnknown) {
                                return true;
                            }
                            if (tries == 2 && outError) {
                                *outError = vetoName[0]
                                                ? (std::wstring(L"设备正被占用：") + vetoName)
                                                : L"设备正被其他程序占用，请关闭相关文件后重试";
                            }
                            Sleep(180);
                        }
                    }
                }
            }
        }
    }

    if (ioctlEjected) {
        return true;
    }
    // 复核盘符是否已成功移除
    const DWORD maskAfter = GetLogicalDrives();
    if ((maskAfter & (1u << (letter - L'A'))) == 0) {
        return true;
    }
    if (outError && outError->empty()) {
        *outError = L"安全弹出失败，请确认没有文件正在读写该设备";
    }
    return false;
}

// ============================================================================
// 分进程实时流量排行统计引擎（零驱动 / 零特权通用 + 物理网卡真实总流量归一化）
// ============================================================================
std::wstring SystemAudio::FormatTrafficBytesCompact(uint64_t bytes) {
    wchar_t buf[32]{};
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ULL * 1024ULL) {
        const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
        swprintf_s(buf, mb >= 100.0 ? L"%.0f MB" : L"%.1f MB", mb);
    } else if (bytes >= 1024ULL) {
        swprintf_s(buf, L"%.0f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        swprintf_s(buf, L"%llu B", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

namespace {

struct AppTrafficSessionState {
    std::mutex mu;
    bool hasPrevPhys = false;
    uint64_t prevPhysRx = 0;
    uint64_t prevPhysTx = 0;
    uint64_t prevTickMs = 0;
    uint64_t sessionTotalUp = 0;
    uint64_t sessionTotalDown = 0;

    struct PidIoSnap {
        uint64_t readBytes = 0;
        uint64_t writeBytes = 0;
        uint64_t otherBytes = 0;
    };
    std::unordered_map<DWORD, PidIoSnap> prevPidIo;

    struct ExeTotals {
        std::wstring displayName;
        std::wstring exePath;
        uint64_t totalUp = 0;
        uint64_t totalDown = 0;
        double lastUpBps = 0.0;
        double lastDownBps = 0.0;
        int lastConns = 0;
    };
    std::unordered_map<std::wstring, ExeTotals> exeTotals;
};

AppTrafficSessionState& GetTrafficState() {
    static AppTrafficSessionState st;
    return st;
}

std::wstring FriendlyAppNameFromExe(const std::wstring& exeLow, const std::wstring& fullPath) {
    if (exeLow == L"chrome.exe") return L"Google Chrome";
    if (exeLow == L"msedge.exe") return L"Microsoft Edge";
    if (exeLow == L"firefox.exe") return L"Firefox";
    if (exeLow == L"weixin.exe" || exeLow == L"wechat.exe") return L"微信";
    if (exeLow == L"qq.exe") return L"QQ";
    if (exeLow == L"feishu.exe" || exeLow == L"lark.exe") return L"飞书";
    if (exeLow == L"steam.exe" || exeLow == L"steamwebhelper.exe") return L"Steam";
    if (exeLow == L"spotify.exe") return L"Spotify";
    if (exeLow == L"cloudmusic.exe") return L"网易云音乐";
    if (exeLow == L"qqmusic.exe") return L"QQ 音乐";
    if (exeLow == L"code.exe") return L"VS Code";
    if (exeLow == L"clash-verge.exe" || exeLow == L"mihomo.exe" || exeLow == L"verge-mihomo.exe")
        return L"Clash 代理核心";
    if (exeLow == L"karing.exe" || exeLow == L"v2rayn.exe" || exeLow == L"sing-box.exe") return L"代理网络核心";
    if (exeLow == L"douyin.exe") return L"抖音";
    if (exeLow == L"bilibili.exe") return L"哔哩哔哩";
    if (exeLow == L"quarkclouddrive.exe") return L"夸克网盘";
    if (exeLow == L"baidunetdisk.exe" || exeLow == L"baidunetdiskhost.exe") return L"百度网盘";
    if (exeLow == L"antigravity.exe") return L"Antigravity";
    if (exeLow == L"wps.exe") return L"WPS Office";
    if (exeLow == L"svchost.exe" || exeLow == L"system") return L"Windows 系统服务";

    if (!fullPath.empty()) {
        std::wstring stem = std::filesystem::path(fullPath).stem().wstring();
        if (!stem.empty()) {
            stem[0] = static_cast<wchar_t>(towupper(stem[0]));
            return stem;
        }
    }
    if (!exeLow.empty()) {
        std::wstring stem = std::filesystem::path(exeLow).stem().wstring();
        if (!stem.empty()) {
            stem[0] = static_cast<wchar_t>(towupper(stem[0]));
            return stem;
        }
    }
    return L"未知应用";
}

void QueryPhysicalNetworkOctets(uint64_t& outRx, uint64_t& outTx) {
    outRx = 0;
    outTx = 0;
    PMIB_IF_TABLE2 table = nullptr;
    if (GetIfTable2(&table) != NO_ERROR || !table) return;
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const MIB_IF_ROW2& row = table->Table[i];
        if (row.OperStatus != IfOperStatusUp) continue;
        if (row.InterfaceAndOperStatusFlags.FilterInterface) continue;
        if (!row.InterfaceAndOperStatusFlags.HardwareInterface) continue;
        if (row.Type != IF_TYPE_ETHERNET_CSMACD && row.Type != IF_TYPE_IEEE80211 &&
            row.Type != IF_TYPE_WWANPP && row.Type != IF_TYPE_WWANPP2) {
            continue;
        }
        if (IsVirtualAdapterDescription(row.Description) || IsVirtualAdapterDescription(row.Alias)) continue;
        outRx += row.InOctets;
        outTx += row.OutOctets;
    }
    FreeMibTable(table);
}

void CollectActiveNetworkPids(std::unordered_map<DWORD, int>& pidConns) {
    // TCP IPv4
    {
        ULONG sz = 0;
        if (GetExtendedTcpTable(nullptr, &sz, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) ==
                ERROR_INSUFFICIENT_BUFFER &&
            sz > 0) {
            std::vector<BYTE> buf(sz + 2048);
            sz = static_cast<ULONG>(buf.size());
            if (GetExtendedTcpTable(buf.data(), &sz, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
                const auto* tbl = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                    const auto& row = tbl->table[i];
                    if (row.dwOwningPid <= 4) continue;
                    if (row.dwState == MIB_TCP_STATE_ESTAB || row.dwState == MIB_TCP_STATE_SYN_SENT ||
                        row.dwState == MIB_TCP_STATE_CLOSE_WAIT) {
                        // 过滤纯本机回环 127.0.0.1（保留代理出口除外，统一计活跃连接）
                        pidConns[row.dwOwningPid] += 1;
                    }
                }
            }
        }
    }
    // TCP IPv6
    {
        ULONG sz = 0;
        if (GetExtendedTcpTable(nullptr, &sz, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0) ==
                ERROR_INSUFFICIENT_BUFFER &&
            sz > 0) {
            std::vector<BYTE> buf(sz + 2048);
            sz = static_cast<ULONG>(buf.size());
            if (GetExtendedTcpTable(buf.data(), &sz, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
                const auto* tbl = reinterpret_cast<const MIB_TCP6TABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                    const auto& row = tbl->table[i];
                    if (row.dwOwningPid <= 4) continue;
                    if (row.dwState == MIB_TCP_STATE_ESTAB || row.dwState == MIB_TCP_STATE_SYN_SENT) {
                        pidConns[row.dwOwningPid] += 1;
                    }
                }
            }
        }
    }
    // UDP IPv4 (覆盖 QUIC / HTTP3 / 音视频 / 游戏)
    {
        ULONG sz = 0;
        if (GetExtendedUdpTable(nullptr, &sz, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0) ==
                ERROR_INSUFFICIENT_BUFFER &&
            sz > 0) {
            std::vector<BYTE> buf(sz + 2048);
            sz = static_cast<ULONG>(buf.size());
            if (GetExtendedUdpTable(buf.data(), &sz, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0) == NO_ERROR) {
                const auto* tbl = reinterpret_cast<const MIB_UDPTABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                    if (tbl->table[i].dwOwningPid > 4) {
                        pidConns[tbl->table[i].dwOwningPid] += 1;
                    }
                }
            }
        }
    }
}

}  // namespace

void SystemAudio::ResetAppNetworkUsage() {
    auto& st = GetTrafficState();
    std::lock_guard<std::mutex> lk(st.mu);
    st.sessionTotalUp = 0;
    st.sessionTotalDown = 0;
    st.exeTotals.clear();
    st.prevPidIo.clear();
    st.hasPrevPhys = false;
}

AppNetworkUsageSnapshot SystemAudio::SampleAppNetworkUsage() {
    AppNetworkUsageSnapshot out;
    uint64_t physRx = 0, physTx = 0;
    QueryPhysicalNetworkOctets(physRx, physTx);

    std::unordered_map<DWORD, int> pidConns;
    CollectActiveNetworkPids(pidConns);

    const uint64_t nowMs = GetTickCount64();
    auto& st = GetTrafficState();
    std::lock_guard<std::mutex> lk(st.mu);

    uint64_t dRx = 0;
    uint64_t dTx = 0;
    double dtSec = 1.0;
    bool validDelta = false;
    if (st.hasPrevPhys && nowMs > st.prevTickMs) {
        dtSec = static_cast<double>(nowMs - st.prevTickMs) / 1000.0;
        if (dtSec >= 0.25 && dtSec <= 15.0) {
            dRx = (physRx >= st.prevPhysRx) ? (physRx - st.prevPhysRx) : 0;
            dTx = (physTx >= st.prevPhysTx) ? (physTx - st.prevPhysTx) : 0;
            validDelta = true;
        }
    }
    st.prevPhysRx = physRx;
    st.prevPhysTx = physTx;
    st.prevTickMs = nowMs;
    st.hasPrevPhys = true;

    if (validDelta) {
        out.totalDownloadBps = static_cast<double>(dRx) / dtSec;
        out.totalUploadBps = static_cast<double>(dTx) / dtSec;
        st.sessionTotalDown += dRx;
        st.sessionTotalUp += dTx;
    }

    struct ExeActivity {
        std::wstring exePath;
        int conns = 0;
        double rxWeight = 0.0;
        double txWeight = 0.0;
    };
    std::unordered_map<std::wstring, ExeActivity> curByExe;
    std::unordered_map<DWORD, AppTrafficSessionState::PidIoSnap> nextPidIo;

    double totalRxWeight = 0.0;
    double totalTxWeight = 0.0;

    for (const auto& [pid, connCount] : pidConns) {
        std::wstring imgPath;
        std::wstring exeLow;
        if (HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
            wchar_t pbuf[MAX_PATH * 2]{};
            DWORD plen = ARRAYSIZE(pbuf);
            if (QueryFullProcessImageNameW(hProc, 0, pbuf, &plen) && plen > 0) {
                imgPath.assign(pbuf, plen);
                exeLow = AppResolver::NormalizeLower(std::filesystem::path(imgPath).filename().wstring());
            }
            IO_COUNTERS ioc{};
            double rw = 0.0, tw = 0.0;
            if (GetProcessIoCounters(hProc, &ioc)) {
                AppTrafficSessionState::PidIoSnap cur{ioc.ReadTransferCount, ioc.WriteTransferCount,
                                                      ioc.OtherTransferCount};
                auto prevIt = st.prevPidIo.find(pid);
                if (prevIt != st.prevPidIo.end()) {
                    const uint64_t dOther =
                        (cur.otherBytes >= prevIt->second.otherBytes) ? (cur.otherBytes - prevIt->second.otherBytes) : 0;
                    const uint64_t dRead =
                        (cur.readBytes >= prevIt->second.readBytes) ? (cur.readBytes - prevIt->second.readBytes) : 0;
                    const uint64_t dWrite =
                        (cur.writeBytes >= prevIt->second.writeBytes) ? (cur.writeBytes - prevIt->second.writeBytes) : 0;
                    // Socket I/O 在 Windows 多记于 OtherTransferCount 与少量 Read/Write，结合连接数加权
                    rw = static_cast<double>(dOther) * 0.72 + static_cast<double>(dRead) * 0.28;
                    tw = static_cast<double>(dOther) * 0.58 + static_cast<double>(dWrite) * 0.42;
                }
                nextPidIo[pid] = cur;
            }
            CloseHandle(hProc);
            if (exeLow.empty()) {
                exeLow = workarea_logic::QueryProcessExeNameSafe(pid);
            }
            if (!exeLow.empty()) {
                // steamwebhelper 归并到 Steam
                if (exeLow == L"steamwebhelper.exe") exeLow = L"steam.exe";
                auto& act = curByExe[exeLow];
                if (act.exePath.empty() && !imgPath.empty()) act.exePath = imgPath;
                act.conns += connCount;
                act.rxWeight += rw;
                act.txWeight += tw;
                totalRxWeight += rw;
                totalTxWeight += tw;
            }
        } else {
            // 保护进程（零句柄探测进程名）按连接数参与保底权重
            exeLow = workarea_logic::QueryProcessExeNameSafe(pid);
            if (!exeLow.empty()) {
                auto& act = curByExe[exeLow];
                act.conns += connCount;
                const double baseW = static_cast<double>(connCount) * 64.0;
                act.rxWeight += baseW;
                act.txWeight += baseW * 0.5;
                totalRxWeight += baseW;
                totalTxWeight += baseW * 0.5;
            }
        }
    }
    st.prevPidIo = std::move(nextPidIo);

    // 若所有进程本帧 IO 增量为 0 但物理网卡有流量（例如内核态/受保护进程），退化为按连接数加权分摊
    double fallbackConnSum = 0.0;
    for (const auto& [k, act] : curByExe) fallbackConnSum += static_cast<double>(std::max(1, act.conns));

    for (auto& [k, tot] : st.exeTotals) {
        tot.lastDownBps = 0.0;
        tot.lastUpBps = 0.0;
        tot.lastConns = 0;
    }

    for (const auto& [exeLow, act] : curByExe) {
        auto& tot = st.exeTotals[exeLow];
        if (tot.exePath.empty() && !act.exePath.empty()) tot.exePath = act.exePath;
        if (tot.displayName.empty()) tot.displayName = FriendlyAppNameFromExe(exeLow, tot.exePath);
        tot.lastConns = act.conns;

        if (validDelta && (dRx > 0 || dTx > 0)) {
            const double rxShare = (totalRxWeight > 1.0)
                                       ? (act.rxWeight / totalRxWeight)
                                       : (fallbackConnSum > 0.0 ? static_cast<double>(act.conns) / fallbackConnSum : 0.0);
            const double txShare = (totalTxWeight > 1.0)
                                       ? (act.txWeight / totalTxWeight)
                                       : (fallbackConnSum > 0.0 ? static_cast<double>(act.conns) / fallbackConnSum : 0.0);
            const uint64_t appDrx = static_cast<uint64_t>(static_cast<double>(dRx) * rxShare + 0.5);
            const uint64_t appDtx = static_cast<uint64_t>(static_cast<double>(dTx) * txShare + 0.5);
            tot.totalDown += appDrx;
            tot.totalUp += appDtx;
            tot.lastDownBps = static_cast<double>(appDrx) / dtSec;
            tot.lastUpBps = static_cast<double>(appDtx) / dtSec;
        }
    }

    out.sessionTotalUpBytes = st.sessionTotalUp;
    out.sessionTotalDownBytes = st.sessionTotalDown;
    out.apps.reserve(st.exeTotals.size());
    for (const auto& [exeLow, tot] : st.exeTotals) {
        if (tot.lastConns <= 0 && tot.totalDown == 0 && tot.totalUp == 0) continue;
        AppNetworkUsageItem item;
        item.exeName = exeLow;
        item.displayName = tot.displayName;
        item.exePath = tot.exePath;
        item.uploadBps = tot.lastUpBps;
        item.downloadBps = tot.lastDownBps;
        item.totalUpBytes = tot.totalUp;
        item.totalDownBytes = tot.totalDown;
        item.activeConnections = tot.lastConns;
        out.apps.push_back(std::move(item));
    }

    std::sort(out.apps.begin(), out.apps.end(), [](const AppNetworkUsageItem& a, const AppNetworkUsageItem& b) {
        const double curA = a.downloadBps + a.uploadBps;
        const double curB = b.downloadBps + b.uploadBps;
        if (std::fabs(curA - curB) > 512.0) return curA > curB;
        const uint64_t totA = a.totalDownBytes + a.totalUpBytes;
        const uint64_t totB = b.totalDownBytes + b.totalUpBytes;
        if (totA != totB) return totA > totB;
        return a.activeConnections > b.activeConnections;
    });
    if (out.apps.size() > 14) out.apps.resize(14);
    return out;
}

// ============================================================================
// 航空仪表盘系统遥测引擎（CPU/集显/独显/内存/频率/功耗/温度 · 零硬依赖动态探测）
// ============================================================================
namespace {

struct ProcessorPowerInfoWin32 {
    ULONG Number;
    ULONG MaxMhz;
    ULONG CurrentMhz;
    ULONG MhzLimit;
    ULONG MaxIdleState;
    ULONG CurrentIdleState;
};

std::wstring SimplifyHardwareName(std::wstring raw, bool isCpu) {
    // 清理常见冗长品牌前缀，呈现如 "8940HX" / "i7-14700K" / "610M" / "RTX 5070 Ti"
    const wchar_t* stripTokens[] = {
        L"(R)", L"(TM)", L"Intel", L"Core", L"AMD", L"NVIDIA", L"GeForce", L"Radeon", L"Graphics",
        L"Processor", L"CPU", L"with", L"Laptop GPU", L"Mobile", L"Ryzen 9", L"Ryzen 7", L"Ryzen 5",
        L"12th Gen", L"13th Gen", L"14th Gen", L"Ultra 9", L"Ultra 7", L"Ultra 5",
    };
    if (!isCpu) {
        // 保留 RTX / GTX / RX / Arc 等型号关键前缀
        const wchar_t* gpuStrip[] = {L"(R)", L"(TM)", L"NVIDIA ", L"GeForce ", L"AMD ", L"Radeon ",
                                     L"Intel ", L"Graphics", L"Laptop GPU", L"Series", L"  "};
        for (const wchar_t* tok : gpuStrip) {
            size_t p = 0;
            while ((p = raw.find(tok, p)) != std::wstring::npos) {
                raw.erase(p, wcslen(tok));
            }
        }
    } else {
        size_t atPos = raw.find(L'@');
        if (atPos != std::wstring::npos) raw.resize(atPos);
        for (const wchar_t* tok : stripTokens) {
            size_t p = 0;
            while ((p = raw.find(tok, p)) != std::wstring::npos) {
                raw.erase(p, wcslen(tok));
            }
        }
    }
    raw = Str::Trim(raw);
    while (raw.find(L"  ") != std::wstring::npos) {
        raw.replace(raw.find(L"  "), 2, L" ");
    }
    if (raw.size() > 18) raw.resize(18);
    return raw;
}

struct AviationStaticHwInfo {
    bool probed = false;
    std::wstring cpuShort;
    std::wstring igpuShort;
    std::wstring dgpuShort;
    bool hasIgpu = false;
    bool hasDgpu = false;
    LUID igpuLuid{};
    LUID dgpuLuid{};
    UINT dgpuVendorId = 0;
    UINT dgpuDeviceId = 0;
    DEVINST dgpuDevInst = 0;
    bool dgpuDevInstFound = false;
};

void ResolveDgpuDevInstOnce(AviationStaticHwInfo& hw) {
    if (!hw.hasDgpu || hw.dgpuVendorId == 0) return;
    using SetupDiGetClassDevsWFn = HDEVINFO(WINAPI*)(const GUID*, PCWSTR, HWND, DWORD);
    using SetupDiEnumDeviceInfoFn = BOOL(WINAPI*)(HDEVINFO, DWORD, PSP_DEVINFO_DATA);
    using SetupDiDestroyDeviceInfoListFn = BOOL(WINAPI*)(HDEVINFO);
    using CmGetDeviceIdWFn = CONFIGRET(WINAPI*)(DEVINST, PWSTR, ULONG, ULONG);

    static HMODULE s_setup = LoadLibraryW(L"setupapi.dll");
    static HMODULE s_cfg = LoadLibraryW(L"cfgmgr32.dll");
    if (!s_setup || !s_cfg) return;

    auto pGetDevs = reinterpret_cast<SetupDiGetClassDevsWFn>(GetProcAddress(s_setup, "SetupDiGetClassDevsW"));
    auto pEnumInfo = reinterpret_cast<SetupDiEnumDeviceInfoFn>(GetProcAddress(s_setup, "SetupDiEnumDeviceInfo"));
    auto pDestroy = reinterpret_cast<SetupDiDestroyDeviceInfoListFn>(GetProcAddress(s_setup, "SetupDiDestroyDeviceInfoList"));
    auto pGetId = reinterpret_cast<CmGetDeviceIdWFn>(GetProcAddress(s_cfg, "CM_Get_Device_IDW"));
    if (!pGetDevs || !pEnumInfo || !pDestroy || !pGetId) return;

    // GUID_DEVCLASS_DISPLAY = {4D36E968-E325-11CE-BFC1-08002BE10318}
    static constexpr GUID kDisplayClassGuid = {
        0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
    HDEVINFO hInfo = pGetDevs(&kDisplayClassGuid, nullptr, nullptr, DIGCF_PRESENT);
    if (hInfo == INVALID_HANDLE_VALUE) return;

    wchar_t venTag[32]{};
    wchar_t devTag[32]{};
    swprintf_s(venTag, L"ven_%04x", hw.dgpuVendorId);
    swprintf_s(devTag, L"dev_%04x", hw.dgpuDeviceId);

    for (DWORD i = 0;; ++i) {
        SP_DEVINFO_DATA did{};
        did.cbSize = sizeof(did);
        if (!pEnumInfo(hInfo, i, &did)) break;
        wchar_t instId[512]{};
        if (pGetId(did.DevInst, instId, ARRAYSIZE(instId), 0) != CR_SUCCESS) continue;
        const std::wstring low = AppResolver::NormalizeLower(instId);
        if (low.find(venTag) != std::wstring::npos && low.find(devTag) != std::wstring::npos) {
            hw.dgpuDevInst = did.DevInst;
            hw.dgpuDevInstFound = true;
            break;
        }
    }
    pDestroy(hInfo);
}

// 通过 PnP 配置管理器只读查询设备电源态（DEVPKEY_Device_PowerData）：
// 纯内核设备树属性读取，绝不唤醒处于 D2 / D3cold 休眠态的 NVIDIA Optimus / AMD Switchable 独显！
bool QueryIsDgpuInLowPowerState(const AviationStaticHwInfo& hw) {
    if (!hw.dgpuDevInstFound || hw.dgpuDevInst == 0) return false;
    struct DevPropKeyLocal {
        GUID fmtid;
        ULONG pid;
    };
    using CmGetDevNodePropFn = CONFIGRET(WINAPI*)(DEVINST, const DevPropKeyLocal*, ULONG*, PBYTE, PULONG, ULONG);
    static HMODULE s_cfg = LoadLibraryW(L"cfgmgr32.dll");
    if (!s_cfg) return false;
    static auto pGetProp =
        reinterpret_cast<CmGetDevNodePropFn>(GetProcAddress(s_cfg, "CM_Get_DevNode_PropertyW"));
    if (!pGetProp) return false;

    // DEVPKEY_Device_PowerData = {{0x540B947E, 0x8B40, 0x45BC, {0xA8,0xA2,0x6A,0x0B,0x89,0x4C,0xBD,0xA2}}, 9}
    static constexpr DevPropKeyLocal kPkeyPowerData = {
        {0x540b947e, 0x8b40, 0x45bc, {0xa8, 0xa2, 0x6a, 0x0b, 0x89, 0x4c, 0xbd, 0xa2}}, 9};

    CM_POWER_DATA powerData{};
    ULONG propType = 0;
    ULONG cbSize = sizeof(powerData);
    if (pGetProp(hw.dgpuDevInst, &kPkeyPowerData, &propType, reinterpret_cast<PBYTE>(&powerData), &cbSize, 0) ==
            CR_SUCCESS &&
        cbSize >= sizeof(ULONG) + sizeof(DEVICE_POWER_STATE)) {
        return SystemAudio::IsDevicePowerStateLowPower(static_cast<int>(powerData.PD_MostRecentPowerState));
    }
    return false;
}

const AviationStaticHwInfo& QueryAviationStaticHw() {
    static AviationStaticHwInfo hw;
    static std::mutex mu;
    std::lock_guard<std::mutex> lk(mu);
    if (hw.probed) return hw;
    hw.probed = true;

    // 1. CPU 型号
    wchar_t cpuBuf[256]{};
    DWORD cb = sizeof(cpuBuf);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                     L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, cpuBuf, &cb) == ERROR_SUCCESS) {
        hw.cpuShort = SimplifyHardwareName(cpuBuf, true);
    }
    if (hw.cpuShort.empty()) hw.cpuShort = L"多核处理器";

    // 2. 通过 DXGI 枚举真实集显与独显（跳过微软软渲染 WARP）
    winrt::com_ptr<IDXGIFactory4> factory;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(factory.put()))) && factory) {
        for (UINT idx = 0;; ++idx) {
            winrt::com_ptr<IDXGIAdapter1> adp;
            if (FAILED(factory->EnumAdapters1(idx, adp.put())) || !adp) break;
            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(adp->GetDesc1(&desc))) continue;
            if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
            const std::wstring nameLow = AppResolver::NormalizeLower(desc.Description);
            if (nameLow.find(L"microsoft basic") != std::wstring::npos) continue;

            const bool isDiscrete = (desc.VendorId == 0x10DE) ||  // NVIDIA
                                    (desc.DedicatedVideoMemory >= 2ULL * 1024ULL * 1024ULL * 1024ULL &&
                                     desc.VendorId != 0x8086);
            if (isDiscrete && !hw.hasDgpu) {
                hw.hasDgpu = true;
                hw.dgpuShort = SimplifyHardwareName(desc.Description, false);
                hw.dgpuLuid = desc.AdapterLuid;
                hw.dgpuVendorId = desc.VendorId;
                hw.dgpuDeviceId = desc.DeviceId;
            } else if (!hw.hasIgpu) {
                hw.hasIgpu = true;
                hw.igpuShort = SimplifyHardwareName(desc.Description, false);
                hw.igpuLuid = desc.AdapterLuid;
            }
        }
    }
    ResolveDgpuDevInstOnce(hw);
    return hw;
}

// 动态探测 NVML（NVIDIA 显卡驱动自带 nvml.dll）以零依赖获取真实独显利用率、功耗(W)与温度(°C)
struct NvmlDynamicProbe {
    HMODULE mod = nullptr;
    bool inited = false;
    void* device = nullptr;
    using InitFn = int (*)();
    using ShutdownFn = int (*)();
    using GetHandleFn = int (*)(unsigned int, void**);
    using GetUtilFn = int (*)(void*, unsigned int*);
    using GetPowerFn = int (*)(void*, unsigned int*);
    using GetTempFn = int (*)(void*, int, unsigned int*);
    ShutdownFn pShutdown = nullptr;
    GetUtilFn pUtil = nullptr;
    GetPowerFn pPower = nullptr;
    GetTempFn pTemp = nullptr;

    void EnsureInit() {
        if (inited) return;
        inited = true;
        if (!mod) mod = LoadLibraryW(L"nvml.dll");
        if (!mod) return;
        auto pInit = reinterpret_cast<InitFn>(GetProcAddress(mod, "nvmlInit_v2"));
        if (!pInit) pInit = reinterpret_cast<InitFn>(GetProcAddress(mod, "nvmlInit"));
        pShutdown = reinterpret_cast<ShutdownFn>(GetProcAddress(mod, "nvmlShutdown"));
        auto pGet = reinterpret_cast<GetHandleFn>(GetProcAddress(mod, "nvmlDeviceGetHandleByIndex_v2"));
        if (!pGet) pGet = reinterpret_cast<GetHandleFn>(GetProcAddress(mod, "nvmlDeviceGetHandleByIndex"));
        pUtil = reinterpret_cast<GetUtilFn>(GetProcAddress(mod, "nvmlDeviceGetUtilizationRates"));
        pPower = reinterpret_cast<GetPowerFn>(GetProcAddress(mod, "nvmlDeviceGetPowerUsage"));
        pTemp = reinterpret_cast<GetTempFn>(GetProcAddress(mod, "nvmlDeviceGetTemperature"));
        if (pInit && pGet && pInit() == 0) {
            pGet(0, &device);
        }
    }

    // 当检测到双显卡笔记本独显进入休眠或连续零负载时主动释放 NVML 会话，避免驱动引用计数阻碍进入 D3cold
    void ShutdownIfActive() {
        if (!inited) return;
        if (device && pShutdown) {
            pShutdown();
        }
        device = nullptr;
        inited = false;
    }

    void Query(int& outUtil, int& outPowerW, int& outTempC) {
        EnsureInit();
        outUtil = -1;
        outPowerW = -1;
        outTempC = -1;
        if (!device) return;
        if (pUtil) {
            unsigned int rates[2]{};  // [0]=gpu, [1]=memory
            if (pUtil(device, rates) == 0) outUtil = static_cast<int>(std::min<unsigned int>(100u, rates[0]));
        }
        if (pPower) {
            unsigned int mw = 0;
            if (pPower(device, &mw) == 0) outPowerW = static_cast<int>((mw + 500u) / 1000u);
        }
        if (pTemp) {
            unsigned int t = 0;
            if (pTemp(device, 0 /*NVML_TEMPERATURE_GPU*/, &t) == 0 && t > 0 && t < 130) {
                outTempC = static_cast<int>(t);
            }
        }
    }
};

// 动态加载 pdh.dll 采样 GPU 3D 引擎占用（同时区分集显 LUID 与独显 LUID）
struct PdhGpuMonitor {
    HMODULE mod = nullptr;
    void* query = nullptr;
    void* counter = nullptr;
    bool tried = false;
    using OpenFn = LONG(WINAPI*)(LPCWSTR, DWORD_PTR, void**);
    using AddFn = LONG(WINAPI*)(void*, LPCWSTR, DWORD_PTR, void**);
    using CollectFn = LONG(WINAPI*)(void*);
    using GetArrFn = LONG(WINAPI*)(void*, DWORD, LPDWORD, LPDWORD, void*);
    CollectFn pCollect = nullptr;
    GetArrFn pGetArr = nullptr;

    struct PdhFmtCounterItemW {
        LPWSTR szName;
        DWORD CStatus;
        double doubleValue;
    };

    void EnsureInit() {
        if (tried) return;
        tried = true;
        mod = LoadLibraryW(L"pdh.dll");
        if (!mod) return;
        auto pOpen = reinterpret_cast<OpenFn>(GetProcAddress(mod, "PdhOpenQueryW"));
        auto pAdd = reinterpret_cast<AddFn>(GetProcAddress(mod, "PdhAddEnglishCounterW"));
        pCollect = reinterpret_cast<CollectFn>(GetProcAddress(mod, "PdhCollectQueryData"));
        pGetArr = reinterpret_cast<GetArrFn>(GetProcAddress(mod, "PdhGetFormattedCounterArrayW"));
        if (pOpen && pAdd && pCollect && pGetArr) {
            if (pOpen(nullptr, 0, &query) == 0 && query) {
                if (pAdd(query, L"\\GPU Engine(*engtype_3D)\\Utilization Percentage", 0, &counter) == 0 && counter) {
                    pCollect(query);  // 预热基线
                }
            }
        }
    }

    void SampleByLuid(const LUID& igpuLuid, bool hasIgpu, const LUID& dgpuLuid, bool hasDgpu,
                      float& outIgpuPct, float& outDgpuPct) {
        EnsureInit();
        outIgpuPct = -1.0f;
        outDgpuPct = -1.0f;
        if (!query || !counter || !pCollect || !pGetArr) return;
        if (pCollect(query) != 0) return;

        DWORD bufSz = 0, itemCnt = 0;
        const LONG st1 = pGetArr(counter, 0x00000200 /*PDH_FMT_DOUBLE*/, &bufSz, &itemCnt, nullptr);
        if (st1 != static_cast<LONG>(0x800007D2L) /*PDH_MORE_DATA*/ || bufSz == 0 || bufSz > 2 * 1024 * 1024) return;
        std::vector<BYTE> buf(bufSz);
        if (pGetArr(counter, 0x00000200, &bufSz, &itemCnt, buf.data()) != 0) return;

        wchar_t igTag[48]{}, dgTag[48]{};
        if (hasIgpu) swprintf_s(igTag, L"luid_0x%08X_0x%08X", igpuLuid.HighPart, igpuLuid.LowPart);
        if (hasDgpu) swprintf_s(dgTag, L"luid_0x%08X_0x%08X", dgpuLuid.HighPart, dgpuLuid.LowPart);
        std::wstring igLow = AppResolver::NormalizeLower(igTag);
        std::wstring dgLow = AppResolver::NormalizeLower(dgTag);

        double igSum = 0.0, dgSum = 0.0;
        const auto* items = reinterpret_cast<const PdhFmtCounterItemW*>(buf.data());
        for (DWORD i = 0; i < itemCnt; ++i) {
            if (items[i].CStatus != 0 || !items[i].szName) continue;
            const double val = items[i].doubleValue;
            if (!(val > 0.0)) continue;
            const std::wstring nLow = AppResolver::NormalizeLower(items[i].szName);
            if (hasDgpu && !dgLow.empty() && nLow.find(dgLow) != std::wstring::npos) {
                dgSum += val;
            } else if (hasIgpu && !igLow.empty() && nLow.find(igLow) != std::wstring::npos) {
                igSum += val;
            }
        }
        if (hasIgpu) outIgpuPct = mathx::Clamp(static_cast<float>(igSum), 0.0f, 100.0f);
        if (hasDgpu) outDgpuPct = mathx::Clamp(static_cast<float>(dgSum), 0.0f, 100.0f);
    }
};

}  // namespace

bool SystemAudio::IsDevicePowerStateLowPower(int devicePowerStateInt) {
    // PowerDeviceD2 = 3, PowerDeviceD3 = 4 (D3hot / D3cold)
    return devicePowerStateInt >= static_cast<int>(PowerDeviceD2);
}

AviationTelemetrySnapshot SystemAudio::SampleAviationTelemetry() {
    static std::mutex s_mu;
    static SystemAudio s_cpuSampler;
    static NvmlDynamicProbe s_nvml;
    static PdhGpuMonitor s_pdh;
    static int s_sampleCounter = 0;
    static int s_dgpuIdleStreak = 0;
    static AviationTelemetrySnapshot s_last{};
    static ULONGLONG s_lastTickMs = 0;

    std::lock_guard<std::mutex> lk(s_mu);
    // 锁屏、全屏独占游戏或系统省电模式下自动暂停重型硬件遥测，彻底消除后台功耗与掉帧风险
    if (perf_state::ShouldSkipHeavyTelemetry() && s_last.sampleCount > 0) {
        return s_last;
    }
    const ULONGLONG now = GetTickCount64();
    if (s_lastTickMs != 0 && (now - s_lastTickMs) < 900ULL) {
        return s_last;
    }
    s_lastTickMs = now;
    ++s_sampleCounter;

    const auto& hw = QueryAviationStaticHw();
    AviationTelemetrySnapshot out;
    out.cpuShortName = hw.cpuShort;
    out.igpuShortName = hw.igpuShort;
    out.dgpuShortName = hw.dgpuShort;
    out.hasIgpu = hw.hasIgpu;
    out.hasDgpu = hw.hasDgpu;
    out.sampleCount = s_sampleCounter;

    // 1. CPU & 内存
    const SystemMetrics bm = s_cpuSampler.SampleMetrics();
    out.cpuPercent = bm.cpuPercent;
    out.ramPercent = bm.ramPercent;
    out.ramUsedGb = bm.ramUsedGb;
    out.ramTotalGb = bm.ramTotalGb;
    out.ramAvailGb = std::max(0.0f, bm.ramTotalGb - bm.ramUsedGb);

    // 2. CPU 实时频率 (MHz)
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    const DWORD cpuCnt = std::clamp<DWORD>(si.dwNumberOfProcessors, 1, 128);
    std::vector<ProcessorPowerInfoWin32> ppi(cpuCnt);
    if (CallNtPowerInformation(ProcessorInformation, nullptr, 0, ppi.data(),
                               static_cast<ULONG>(ppi.size() * sizeof(ProcessorPowerInfoWin32))) == 0) {
        uint64_t sumMhz = 0;
        ULONG maxMhz = 0;
        for (const auto& c : ppi) {
            sumMhz += c.CurrentMhz;
            if (c.CurrentMhz > maxMhz) maxMhz = c.CurrentMhz;
        }
        out.cpuFreqMhz = static_cast<int>(maxMhz > 0 ? maxMhz : (sumMhz / cpuCnt));
    }

    // 3. 集显 / 独显利用率 (PDH + CfgMgr32 D3 休眠防唤醒保护 + NVML)
    float pdhIgpu = -1.0f, pdhDgpu = -1.0f;
    s_pdh.SampleByLuid(hw.igpuLuid, hw.hasIgpu, hw.dgpuLuid, hw.hasDgpu, pdhIgpu, pdhDgpu);
    if (pdhIgpu >= 0.0f) out.igpuPercent = pdhIgpu;
    if (pdhDgpu >= 0.0f) out.dgpuPercent = pdhDgpu;

    if (hw.hasDgpu) {
        // 核心防唤醒红线：先经 CfgMgr32 PnP 属性检查独显是否处于 D2/D3 休眠态；
        // 若处于休眠态（或双显卡笔记本上 PDH 确认独显引擎持续 0% 静默），绝不调用 NVML 或 DXGI QueryVideoMemoryInfo 唤醒独显！
        const bool pnpSleeping = QueryIsDgpuInLowPowerState(hw);
        if (pnpSleeping) {
            s_nvml.ShutdownIfActive();
            s_dgpuIdleStreak = 3;
            out.dgpuSleeping = true;
            out.dgpuPercent = 0.0f;
            out.dgpuPowerWatts = 0;
            out.dgpuVramUsedGb = 0.0f;
        } else if (hw.hasIgpu && pdhDgpu >= 0.0f && pdhDgpu < 0.05f && s_dgpuIdleStreak >= 3) {
            // Optimus 双显卡持续零 3D 负载：释放 NVML 并跳过 PCIe 轮询，放行显卡自然进入 D3cold
            s_nvml.ShutdownIfActive();
            out.dgpuSleeping = true;
            out.dgpuPercent = 0.0f;
            out.dgpuPowerWatts = 0;
            out.dgpuVramUsedGb = 0.0f;
        } else {
            int nvUtil = -1, nvPower = -1, nvTemp = -1;
            s_nvml.Query(nvUtil, nvPower, nvTemp);
            if (nvUtil >= 0) out.dgpuPercent = static_cast<float>(nvUtil);
            if (nvPower >= 0) out.dgpuPowerWatts = nvPower;
            if (nvTemp >= 0) {
                out.storageOrGpuTempC = nvTemp;
                out.tempIsGpu = true;
            }
            if (hw.hasIgpu && out.dgpuPercent < 0.5f) {
                ++s_dgpuIdleStreak;
            } else {
                s_dgpuIdleStreak = 0;
            }

            // 4. 仅在独显处于 D0 活跃态时查询显存占用
            winrt::com_ptr<IDXGIFactory4> factory;
            if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(factory.put()))) && factory) {
                winrt::com_ptr<IDXGIAdapter3> adp3;
                if (SUCCEEDED(factory->EnumAdapterByLuid(hw.dgpuLuid, IID_PPV_ARGS(adp3.put()))) && adp3) {
                    DXGI_QUERY_VIDEO_MEMORY_INFO vmi{};
                    if (SUCCEEDED(adp3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vmi))) {
                        out.dgpuVramUsedGb =
                            static_cast<float>(static_cast<double>(vmi.CurrentUsage) / (1024.0 * 1024.0 * 1024.0));
                    }
                }
            }
        }
    }

    s_last = out;
    return out;
}
