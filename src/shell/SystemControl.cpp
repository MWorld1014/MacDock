#include "pch.h"

#include <wbemidl.h>
#include <devpropdef.h>
#include <wlanapi.h>
#include <bluetoothapis.h>

#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Networking.Connectivity.h>
#include <winrt/Windows.Networking.NetworkOperators.h>

#include "core/Log.h"
#include "core/MathUtil.h"
#include "core/StringUtil.h"
#include "shell/SystemAudio.h"
#include "shell/SystemControl.h"

namespace {

namespace wdr = winrt::Windows::Devices::Radios;

struct WinrtApartmentGuard {
    bool active = false;
    explicit WinrtApartmentGuard(winrt::apartment_type type = winrt::apartment_type::multi_threaded) {
        try {
            winrt::init_apartment(type);
            active = true;
        } catch (...) {
            active = false;
        }
    }
    ~WinrtApartmentGuard() {
        if (active) winrt::uninit_apartment();
    }
    WinrtApartmentGuard(const WinrtApartmentGuard&) = delete;
    WinrtApartmentGuard& operator=(const WinrtApartmentGuard&) = delete;
};

struct ComInitGuard {
    bool active = false;
    explicit ComInitGuard(DWORD coInit = COINIT_MULTITHREADED) {
        const HRESULT hr = CoInitializeEx(nullptr, coInit);
        active = SUCCEEDED(hr);
    }
    ~ComInitGuard() {
        if (active) CoUninitialize();
    }
    ComInitGuard(const ComInitGuard&) = delete;
    ComInitGuard& operator=(const ComInitGuard&) = delete;
};

// 动态加载 wlanapi.dll（彻底移除静态导入依赖，无 WLAN 服务的精简系统零崩溃）
struct WlanApiTable {
    using OpenHandleFn = DWORD(WINAPI*)(DWORD, PVOID, PDWORD, PHANDLE);
    using CloseHandleFn = DWORD(WINAPI*)(HANDLE, PVOID);
    using EnumInterfacesFn = DWORD(WINAPI*)(HANDLE, PVOID, PWLAN_INTERFACE_INFO_LIST*);
    using QueryInterfaceFn = DWORD(WINAPI*)(HANDLE, const GUID*, WLAN_INTF_OPCODE, PVOID, PDWORD, PVOID*,
                                            PWLAN_OPCODE_VALUE_TYPE);
    using GetAvailableNetworkListFn = DWORD(WINAPI*)(HANDLE, const GUID*, DWORD, PVOID,
                                                     PWLAN_AVAILABLE_NETWORK_LIST*);
    using GetProfileListFn = DWORD(WINAPI*)(HANDLE, const GUID*, PVOID, PWLAN_PROFILE_INFO_LIST*);
    using SetProfileFn = DWORD(WINAPI*)(HANDLE, const GUID*, DWORD, LPCWSTR, LPCWSTR, BOOL, PVOID, PDWORD);
    using ConnectFn = DWORD(WINAPI*)(HANDLE, const GUID*, const WLAN_CONNECTION_PARAMETERS*, PVOID);
    using DisconnectFn = DWORD(WINAPI*)(HANDLE, const GUID*, PVOID);
    using ScanFn = DWORD(WINAPI*)(HANDLE, const GUID*, const DOT11_SSID*, const WLAN_RAW_DATA*, PVOID);
    using FreeMemoryFn = VOID(WINAPI*)(PVOID);

    HMODULE mod = nullptr;
    OpenHandleFn openHandle = nullptr;
    CloseHandleFn closeHandle = nullptr;
    EnumInterfacesFn enumInterfaces = nullptr;
    QueryInterfaceFn queryInterface = nullptr;
    GetAvailableNetworkListFn getAvailableNetworkList = nullptr;
    GetProfileListFn getProfileList = nullptr;
    SetProfileFn setProfile = nullptr;
    ConnectFn connect = nullptr;
    DisconnectFn disconnect = nullptr;
    ScanFn scan = nullptr;
    FreeMemoryFn freeMemory = nullptr;

    WlanApiTable() {
        mod = LoadLibraryW(L"wlanapi.dll");
        if (!mod) return;
        openHandle = reinterpret_cast<OpenHandleFn>(GetProcAddress(mod, "WlanOpenHandle"));
        closeHandle = reinterpret_cast<CloseHandleFn>(GetProcAddress(mod, "WlanCloseHandle"));
        enumInterfaces = reinterpret_cast<EnumInterfacesFn>(GetProcAddress(mod, "WlanEnumInterfaces"));
        queryInterface = reinterpret_cast<QueryInterfaceFn>(GetProcAddress(mod, "WlanQueryInterface"));
        getAvailableNetworkList =
            reinterpret_cast<GetAvailableNetworkListFn>(GetProcAddress(mod, "WlanGetAvailableNetworkList"));
        getProfileList = reinterpret_cast<GetProfileListFn>(GetProcAddress(mod, "WlanGetProfileList"));
        setProfile = reinterpret_cast<SetProfileFn>(GetProcAddress(mod, "WlanSetProfile"));
        connect = reinterpret_cast<ConnectFn>(GetProcAddress(mod, "WlanConnect"));
        disconnect = reinterpret_cast<DisconnectFn>(GetProcAddress(mod, "WlanDisconnect"));
        scan = reinterpret_cast<ScanFn>(GetProcAddress(mod, "WlanScan"));
        freeMemory = reinterpret_cast<FreeMemoryFn>(GetProcAddress(mod, "WlanFreeMemory"));
    }

    bool ReadyBasic() const {
        return openHandle && closeHandle && enumInterfaces && freeMemory;
    }
};

const WlanApiTable& WlanApi() {
    static const WlanApiTable s_api;
    return s_api;
}

std::mutex g_displayMutex;
bool g_nightShiftOn = false;
bool g_trueToneOn = false;
bool g_savedInitialRamp = false;
WORD g_initialRamp[3][256]{};

std::string WideToUtf8Local(const std::wstring& ws) {
    if (ws.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0,
                                      nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring Utf8OrAnsiToWide(const char* data, size_t len) {
    if (!data || len == 0) return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, static_cast<int>(len), nullptr, 0);
    UINT cp = CP_UTF8;
    if (n <= 0) {
        cp = CP_ACP;
        n = MultiByteToWideChar(cp, 0, data, static_cast<int>(len), nullptr, 0);
    }
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(cp, 0, data, static_cast<int>(len), out.data(), n);
    return out;
}

std::wstring XmlEscape(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size() + 8);
    for (wchar_t ch : s) {
        if (ch == L'&') out += L"&amp;";
        else if (ch == L'<') out += L"&lt;";
        else if (ch == L'>') out += L"&gt;";
        else if (ch == L'"') out += L"&quot;";
        else if (ch == L'\'') out += L"&apos;";
        else out.push_back(ch);
    }
    return out;
}

std::wstring BytesToHex(const std::string& bytes) {
    static const wchar_t kHex[] = L"0123456789ABCDEF";
    std::wstring out;
    out.reserve(bytes.size() * 2);
    for (unsigned char b : bytes) {
        out.push_back(kHex[(b >> 4) & 0xF]);
        out.push_back(kHex[b & 0xF]);
    }
    return out;
}

// ---- 缓存 WMI root\WMI 服务连接（用于笔记本内建屏幕 0 延迟真实背光调节）----
winrt::com_ptr<IWbemServices> ConnectWmiNamespace() {
    winrt::com_ptr<IWbemLocator> loc;
    if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(loc.put()))) ||
        !loc) {
        return nullptr;
    }
    winrt::com_ptr<IWbemServices> svc;
    BSTR ns = SysAllocString(L"ROOT\\WMI");
    const HRESULT hr = loc->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, svc.put());
    SysFreeString(ns);
    if (FAILED(hr) || !svc) return nullptr;

    CoSetProxyBlanket(svc.get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL,
                      RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
    return svc;
}

bool WmiGetBrightness(float& outLevel) {
    auto svc = ConnectWmiNamespace();
    if (!svc) return false;

    BSTR lang = SysAllocString(L"WQL");
    BSTR query = SysAllocString(L"SELECT CurrentBrightness FROM WmiMonitorBrightness");
    winrt::com_ptr<IEnumWbemClassObject> enumerator;
    const HRESULT hr = svc->ExecQuery(lang, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                                      nullptr, enumerator.put());
    SysFreeString(lang);
    SysFreeString(query);
    if (FAILED(hr) || !enumerator) return false;

    winrt::com_ptr<IWbemClassObject> obj;
    ULONG returned = 0;
    if (SUCCEEDED(enumerator->Next(1500, 1, obj.put(), &returned)) && returned == 1 && obj) {
        VARIANT vt{};
        VariantInit(&vt);
        if (SUCCEEDED(obj->Get(L"CurrentBrightness", 0, &vt, nullptr, nullptr))) {
            int pct = -1;
            if (vt.vt == VT_UI1) pct = vt.bVal;
            else if (vt.vt == VT_I4) pct = vt.lVal;
            else if (vt.vt == VT_UI4) pct = static_cast<int>(vt.ulVal);
            else if (vt.vt == VT_I2) pct = vt.iVal;
            VariantClear(&vt);
            if (pct >= 0 && pct <= 100) {
                outLevel = mathx::Clamp(static_cast<float>(pct) / 100.0f, 0.0f, 1.0f);
                return true;
            }
        }
        VariantClear(&vt);
    }
    return false;
}

bool WmiSetBrightness(float level) {
    auto svc = ConnectWmiNamespace();
    if (!svc) return false;

    BSTR lang = SysAllocString(L"WQL");
    BSTR query = SysAllocString(L"SELECT * FROM WmiMonitorBrightnessMethods");
    winrt::com_ptr<IEnumWbemClassObject> enumerator;
    HRESULT hr = svc->ExecQuery(lang, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr,
                                enumerator.put());
    SysFreeString(lang);
    SysFreeString(query);
    if (FAILED(hr) || !enumerator) return false;

    winrt::com_ptr<IWbemClassObject> inst;
    ULONG returned = 0;
    if (FAILED(enumerator->Next(1500, 1, inst.put(), &returned)) || returned == 0 || !inst) return false;

    VARIANT pathVt{};
    VariantInit(&pathVt);
    if (FAILED(inst->Get(L"__PATH", 0, &pathVt, nullptr, nullptr)) || pathVt.vt != VT_BSTR) {
        VariantClear(&pathVt);
        return false;
    }

    BSTR clsName = SysAllocString(L"WmiMonitorBrightnessMethods");
    winrt::com_ptr<IWbemClassObject> clsObj;
    hr = svc->GetObject(clsName, 0, nullptr, clsObj.put(), nullptr);
    SysFreeString(clsName);
    if (FAILED(hr) || !clsObj) {
        VariantClear(&pathVt);
        return false;
    }

    winrt::com_ptr<IWbemClassObject> inSig;
    hr = clsObj->GetMethod(L"WmiSetBrightness", 0, inSig.put(), nullptr);
    if (FAILED(hr) || !inSig) {
        VariantClear(&pathVt);
        return false;
    }

    winrt::com_ptr<IWbemClassObject> inParams;
    hr = inSig->SpawnInstance(0, inParams.put());
    if (FAILED(hr) || !inParams) {
        VariantClear(&pathVt);
        return false;
    }

    const int pct = std::clamp(static_cast<int>(std::lround(level * 100.0f)), 0, 100);
    VARIANT vTimeout{}, vBright{};
    VariantInit(&vTimeout);
    VariantInit(&vBright);
    vTimeout.vt = VT_I4;
    vTimeout.lVal = 0;
    vBright.vt = VT_UI1;
    vBright.bVal = static_cast<BYTE>(pct);
    inParams->Put(L"Timeout", 0, &vTimeout, 0);
    inParams->Put(L"Brightness", 0, &vBright, 0);

    BSTR methodName = SysAllocString(L"WmiSetBrightness");
    winrt::com_ptr<IWbemClassObject> outParams;
    hr = svc->ExecMethod(pathVt.bstrVal, methodName, 0, nullptr, inParams.get(), outParams.put(), nullptr);
    SysFreeString(methodName);
    VariantClear(&pathVt);
    return SUCCEEDED(hr);
}

void ApplyGammaStateLocked() {
    HDC hdc = GetDC(nullptr);
    if (!hdc) return;
    if (!g_savedInitialRamp) {
        if (GetDeviceGammaRamp(hdc, g_initialRamp)) {
            g_savedInitialRamp = true;
        }
    }

    WORD ramp[3][256]{};
    float rMul = 1.0f;
    float gMul = 1.0f;
    float bMul = 1.0f;
    if (g_nightShiftOn) {
        rMul *= 1.0f;
        gMul *= 0.86f;
        bMul *= 0.66f;
    }
    if (g_trueToneOn) {
        rMul *= 1.0f;
        gMul *= 0.95f;
        bMul *= 0.89f;
    }

    for (int i = 0; i < 256; ++i) {
        const WORD baseR = g_savedInitialRamp ? g_initialRamp[0][i] : static_cast<WORD>(i * 257);
        const WORD baseG = g_savedInitialRamp ? g_initialRamp[1][i] : static_cast<WORD>(i * 257);
        const WORD baseB = g_savedInitialRamp ? g_initialRamp[2][i] : static_cast<WORD>(i * 257);
        ramp[0][i] = static_cast<WORD>(std::clamp(static_cast<int>(std::lround(baseR * rMul)), 0, 65535));
        ramp[1][i] = static_cast<WORD>(std::clamp(static_cast<int>(std::lround(baseG * gMul)), 0, 65535));
        ramp[2][i] = static_cast<WORD>(std::clamp(static_cast<int>(std::lround(baseB * bMul)), 0, 65535));
    }
    SetDeviceGammaRamp(hdc, ramp);
    ReleaseDC(nullptr, hdc);
}

struct CachedRadioEntry {
    bool valid = false;
    bool hasAdapter = false;
    bool isOn = false;
    ULONGLONG updatedMs = 0;
};

std::mutex g_radioCacheMutex;
CachedRadioEntry g_wifiRadioCache;
CachedRadioEntry g_btRadioCache;
ULONGLONG g_wifiOptimisticUntilMs = 0;
bool g_wifiOptimisticOn = false;
constexpr ULONGLONG kWifiOptimisticWindowMs = 1500;
std::atomic<bool> g_radioRefreshing{false};

// #6：亮度缓存按显示器分开存。原先是全局单值，双屏时一个控制中心的探测/调节会覆盖另一个，
// 导致外接屏亮度读不到或调错屏。HMONITOR 在会话内稳定，可直接作 key。
struct BrightnessCacheEntry {
    std::atomic<bool> cacheValid{false};
    std::atomic<bool> supported{false};
    std::atomic<float> cachedLevel{0.75f};
    std::atomic<ULONGLONG> updatedMs{0};
    std::atomic<bool> refreshing{false};
    std::atomic<float> pendingSet{-1.0f};
    std::atomic<bool> setWorkerActive{false};
};

std::mutex g_brightCacheMutex;
std::unordered_map<HMONITOR, std::unique_ptr<BrightnessCacheEntry>> g_brightCaches;

BrightnessCacheEntry& BrightnessCacheFor(HMONITOR monitor) {
    std::lock_guard<std::mutex> lock(g_brightCacheMutex);
    auto& slot = g_brightCaches[monitor];
    if (!slot) slot = std::make_unique<BrightnessCacheEntry>();
    return *slot;
}

void RefreshRadioCacheAsync() {
    bool expected = false;
    if (!g_radioRefreshing.compare_exchange_strong(expected, true)) return;

    std::thread([]() {
        {
            WinrtApartmentGuard aptGuard(winrt::apartment_type::multi_threaded);
            if (aptGuard.active) {
                try {
                    bool wHas = false, wOn = false;
                    bool bHas = false, bOn = false;
                    const auto radios = wdr::Radio::GetRadiosAsync().get();
                    for (const auto& r : radios) {
                        const auto k = r.Kind();
                        if (k == wdr::RadioKind::WiFi) {
                            wHas = true;
                            if (r.State() == wdr::RadioState::On) wOn = true;
                        } else if (k == wdr::RadioKind::Bluetooth) {
                            bHas = true;
                            if (r.State() == wdr::RadioState::On) bOn = true;
                        }
                    }
                    const ULONGLONG now = GetTickCount64();
                    {
                        std::lock_guard<std::mutex> lk(g_radioCacheMutex);
                        g_wifiRadioCache = {true, wHas, wOn, now};
                        g_btRadioCache = {true, bHas, bOn, now};
                    }
                } catch (...) {
                }
            }
        }
        g_radioRefreshing.store(false);
    }).detach();
}

bool QueryRadioState(wdr::RadioKind kind, bool& outHasAdapter, bool& outIsOn, bool* outCacheValid = nullptr) {
    const ULONGLONG now = GetTickCount64();
    bool needRefresh = false;
    bool valid = false;
    {
        std::lock_guard<std::mutex> lk(g_radioCacheMutex);
        const CachedRadioEntry& entry = (kind == wdr::RadioKind::WiFi) ? g_wifiRadioCache : g_btRadioCache;
        if (entry.valid) {
            valid = true;
            outHasAdapter = entry.hasAdapter;
            outIsOn = entry.isOn;
            if (now - entry.updatedMs > 3000) needRefresh = true;
        } else {
            valid = false;
            if (kind == wdr::RadioKind::WiFi) {
                // Wi-Fi 严禁在缓存未就绪时假定存在无线网卡（防止无 Wi-Fi 台式机首开控制中心误显 Wi-Fi）
                outHasAdapter = false;
                outIsOn = false;
            } else {
                // UX-17：蓝牙冷启动未枚举完成前不误报为“已开启”，避免关闭状态下首开控制中心闪现蓝高亮
                outHasAdapter = false;
                outIsOn = false;
            }
            needRefresh = true;
        }
    }
    if (outCacheValid) *outCacheValid = valid;
    if (needRefresh) {
        // 严禁在 STA UI 线程直接调用 Radio::GetRadiosAsync().get()，统一走 MTA 后台线程异步更新！
        RefreshRadioCacheAsync();
    }
    return outHasAdapter;
}

bool SetRadioState(wdr::RadioKind kind, bool on) {
    {
        std::lock_guard<std::mutex> lk(g_radioCacheMutex);
        CachedRadioEntry& entry = (kind == wdr::RadioKind::WiFi) ? g_wifiRadioCache : g_btRadioCache;
        entry.valid = true;
        entry.hasAdapter = true;
        entry.isOn = on;
        entry.updatedMs = GetTickCount64();
    }
    std::thread([kind, on]() {
        {
            WinrtApartmentGuard aptGuard(winrt::apartment_type::multi_threaded);
            if (aptGuard.active) {
                try {
                    const auto radios = wdr::Radio::GetRadiosAsync().get();
                    for (const auto& r : radios) {
                        if (r.Kind() == kind) {
                            r.SetStateAsync(on ? wdr::RadioState::On : wdr::RadioState::Off).get();
                        }
                    }
                } catch (...) {
                }
            }
        }
        RefreshRadioCacheAsync();
    }).detach();
    return true;
}

int ClassifyBluetoothDevice(ULONG cod, const std::wstring& name = L"", const std::wstring& category = L"") {
    const ULONG major = (cod >> 8) & 0x1F;
    if (major == 4) return 0;  // Audio / Headphones / Speaker
    if (major == 5) return 1;  // Peripheral (Mouse / Keyboard)
    if (major == 2) return 2;  // Phone

    auto toLow = [](const std::wstring& s) {
        std::wstring out = s;
        for (auto& ch : out) ch = static_cast<wchar_t>(towlower(ch));
        return out;
    };
    const std::wstring nl = toLow(name);
    const std::wstring cl = toLow(category);
    if (cl.find(L"mouse") != std::wstring::npos || cl.find(L"keyboard") != std::wstring::npos ||
        cl.find(L"input") != std::wstring::npos || cl.find(L"pointing") != std::wstring::npos ||
        cl.find(L"gaming") != std::wstring::npos ||
        nl.find(L"mouse") != std::wstring::npos || nl.find(L"鼠标") != std::wstring::npos ||
        nl.find(L"keyboard") != std::wstring::npos || nl.find(L"键盘") != std::wstring::npos ||
        nl.find(L"trackpad") != std::wstring::npos || nl.find(L"触控板") != std::wstring::npos ||
        nl.find(L"mx master") != std::wstring::npos || nl.find(L"mx anywhere") != std::wstring::npos ||
        nl.find(L"logi") != std::wstring::npos || nl.find(L"razer") != std::wstring::npos ||
        nl.find(L"g304") != std::wstring::npos || nl.find(L"g502") != std::wstring::npos ||
        nl.find(L"controller") != std::wstring::npos || nl.find(L"xbox") != std::wstring::npos ||
        nl.find(L"dualsense") != std::wstring::npos || nl.find(L"笔") != std::wstring::npos ||
        nl.find(L"pencil") != std::wstring::npos) {
        return 1;  // Input / Mouse / Keyboard / Peripheral
    }
    if (cl.find(L"audio") != std::wstring::npos || cl.find(L"headphone") != std::wstring::npos ||
        cl.find(L"headset") != std::wstring::npos || cl.find(L"speaker") != std::wstring::npos ||
        nl.find(L"airpods") != std::wstring::npos || nl.find(L"buds") != std::wstring::npos ||
        nl.find(L"headphone") != std::wstring::npos || nl.find(L"headset") != std::wstring::npos ||
        nl.find(L"ear") != std::wstring::npos || nl.find(L"audio") != std::wstring::npos ||
        nl.find(L"speaker") != std::wstring::npos || nl.find(L"耳机") != std::wstring::npos ||
        nl.find(L"音箱") != std::wstring::npos || nl.find(L"wh-1000") != std::wstring::npos ||
        nl.find(L"bose") != std::wstring::npos || nl.find(L"jbl") != std::wstring::npos) {
        return 0;  // Audio
    }
    if (cl.find(L"phone") != std::wstring::npos || nl.find(L"iphone") != std::wstring::npos ||
        nl.find(L"phone") != std::wstring::npos || nl.find(L"手机") != std::wstring::npos) {
        return 2;  // Phone
    }
    return 3;
}

uint64_t ParseBtMacAddress(const std::wstring& addr) {
    uint64_t val = 0;
    int digits = 0;
    for (wchar_t ch : addr) {
        int nib = -1;
        if (ch >= L'0' && ch <= L'9') nib = ch - L'0';
        else if (ch >= L'a' && ch <= L'f') nib = 10 + (ch - L'a');
        else if (ch >= L'A' && ch <= L'F') nib = 10 + (ch - L'A');
        if (nib >= 0) {
            val = (val << 4) | static_cast<uint64_t>(nib);
            ++digits;
        }
    }
    return digits >= 10 ? val : 0;
}

struct CachedBluetoothDevices {
    bool valid = false;
    bool hasAdapter = false;
    std::vector<BluetoothDeviceItem> devices;
    ULONGLONG updatedMs = 0;
};

std::mutex g_btDevCacheMutex;
CachedBluetoothDevices g_btDevCache;
std::atomic<bool> g_btDevRefreshing{false};

void RefreshBluetoothDevicesAsync(HWND notifyHwnd = nullptr, UINT notifyMsg = 0) {
    bool expected = false;
    if (!g_btDevRefreshing.compare_exchange_strong(expected, true)) return;

    std::thread([notifyHwnd, notifyMsg]() {
        {
            WinrtApartmentGuard aptGuard(winrt::apartment_type::multi_threaded);
            if (aptGuard.active) {
                try {
                    bool hasAdapter = false;
                    // 1) Classic Bluetooth 仅用于收集 ulClassofDevice 图标类别映射（严禁使用脏缓存 fConnected！）
                    std::unordered_map<uint64_t, DWORD> classicCodByAddr;
                    std::unordered_map<std::wstring, DWORD> classicCodByName;
                    {
                        BLUETOOTH_DEVICE_SEARCH_PARAMS sp{};
                        sp.dwSize = sizeof(sp);
                        sp.fReturnAuthenticated = TRUE;
                        sp.fReturnRemembered = TRUE;
                        sp.fReturnConnected = TRUE;
                        sp.fReturnUnknown = FALSE;
                        sp.fIssueInquiry = FALSE;
                        sp.cTimeoutMultiplier = 0;

                        BLUETOOTH_DEVICE_INFO info{};
                        info.dwSize = sizeof(info);
                        HBLUETOOTH_DEVICE_FIND hFind = BluetoothFindFirstDevice(&sp, &info);
                        if (hFind) {
                            hasAdapter = true;
                            do {
                                if (info.Address.ullLong != 0) {
                                    classicCodByAddr[info.Address.ullLong] = info.ulClassofDevice;
                                }
                                if (info.szName[0]) {
                                    std::wstring low = info.szName;
                                    for (auto& ch : low) ch = static_cast<wchar_t>(towlower(ch));
                                    classicCodByName[low] = info.ulClassofDevice;
                                }
                            } while (BluetoothFindNextDevice(hFind, &info));
                            BluetoothFindDeviceClose(hFind);
                        }
                    }

                    struct MergedBtEntry {
                        BluetoothDeviceItem item;
                        std::wstring containerId;
                    };
                    std::vector<MergedBtEntry> merged;

                    auto upsertAep = [&](BluetoothDeviceItem&& cand, const std::wstring& containerId) {
                        if (cand.name.empty()) cand.name = L"蓝牙设备";
                        std::wstring candLow = cand.name;
                        for (auto& ch : candLow) ch = static_cast<wchar_t>(towlower(ch));

                        for (auto& ex : merged) {
                            const bool sameContainer =
                                (!containerId.empty() && !ex.containerId.empty() &&
                                 _wcsicmp(containerId.c_str(), ex.containerId.c_str()) == 0);
                            const bool sameAddr =
                                (cand.address != 0 && ex.item.address != 0 && cand.address == ex.item.address);
                            std::wstring exLow = ex.item.name;
                            for (auto& ch : exLow) ch = static_cast<wchar_t>(towlower(ch));
                            const bool sameName = (!candLow.empty() && candLow == exLow);
                            if (sameContainer || sameAddr || sameName) {
                                ex.item.connected = ex.item.connected || cand.connected;
                                ex.item.remembered = ex.item.remembered || cand.remembered;
                                if (ex.item.address == 0 && cand.address != 0) ex.item.address = cand.address;
                                if (ex.item.deviceKind == 3 && cand.deviceKind != 3) ex.item.deviceKind = cand.deviceKind;
                                if (ex.containerId.empty() && !containerId.empty()) ex.containerId = containerId;
                                if (ex.item.name == L"蓝牙设备" && cand.name != L"蓝牙设备") ex.item.name = cand.name;
                                return;
                            }
                        }
                        merged.push_back({std::move(cand), containerId});
                    };

                    // 2) 以 Windows 11 设置页同源的 WinRT DeviceInformation AEP 为唯一连接态权威来源
                    try {
                        namespace wde = winrt::Windows::Devices::Enumeration;
                        namespace wdb = winrt::Windows::Devices::Bluetooth;
                        auto props = winrt::single_threaded_vector<winrt::hstring>({
                            L"System.Devices.Aep.IsConnected",
                            L"System.Devices.Aep.DeviceAddress",
                            L"System.Devices.Aep.Category",
                            L"System.Devices.Aep.IsPaired",
                            L"System.Devices.Aep.ContainerId",
                        });
                        struct AqsSpec {
                            const wchar_t* query;
                            bool isClassic;
                        };
                        const AqsSpec kAqsQueries[] = {
                            {L"System.Devices.Aep.ProtocolId:=\"{e0cbf06c-cd8b-4647-bb8a-263b43f0f974}\" AND System.Devices.Aep.IsPaired:=System.StructuredQueryType.Boolean#True",
                             true},
                            {L"System.Devices.Aep.ProtocolId:=\"{bb7bb05e-5972-42b5-94fc-76eaa7084d49}\" AND System.Devices.Aep.IsPaired:=System.StructuredQueryType.Boolean#True",
                             false},
                        };
                        for (const auto& spec : kAqsQueries) {
                            const auto devs = wde::DeviceInformation::FindAllAsync(
                                                  winrt::hstring(spec.query), props,
                                                  wde::DeviceInformationKind::AssociationEndpoint)
                                                  .get();
                            for (const auto& di : devs) {
                                hasAdapter = true;
                                BluetoothDeviceItem item;
                                item.name = std::wstring(di.Name().c_str());
                                item.remembered = true;
                                std::wstring catStr;
                                std::wstring containerId;
                                const auto pmap = di.Properties();
                                if (pmap.HasKey(L"System.Devices.Aep.IsConnected")) {
                                    auto v = pmap.Lookup(L"System.Devices.Aep.IsConnected");
                                    if (v) item.connected = winrt::unbox_value_or<bool>(v, false);
                                }
                                if (pmap.HasKey(L"System.Devices.Aep.DeviceAddress")) {
                                    auto v = pmap.Lookup(L"System.Devices.Aep.DeviceAddress");
                                    if (v) {
                                        const auto addrStr = winrt::unbox_value_or<winrt::hstring>(v, L"");
                                        item.address = ParseBtMacAddress(addrStr.c_str());
                                    }
                                }
                                if (pmap.HasKey(L"System.Devices.Aep.ContainerId")) {
                                    auto v = pmap.Lookup(L"System.Devices.Aep.ContainerId");
                                    if (v) {
                                        if (auto pv = v.try_as<winrt::Windows::Foundation::IPropertyValue>()) {
                                            if (pv.Type() == winrt::Windows::Foundation::PropertyType::Guid) {
                                                const auto g = pv.GetGuid();
                                                wchar_t gbuf[64]{};
                                                if (StringFromGUID2(reinterpret_cast<const GUID&>(g), gbuf,
                                                                    ARRAYSIZE(gbuf)) > 0) {
                                                    containerId = gbuf;
                                                }
                                            }
                                        }
                                    }
                                }
                                if (pmap.HasKey(L"System.Devices.Aep.Category")) {
                                    auto v = pmap.Lookup(L"System.Devices.Aep.Category");
                                    if (v) {
                                        if (auto s = v.try_as<winrt::Windows::Foundation::IPropertyValue>()) {
                                            if (s.Type() == winrt::Windows::Foundation::PropertyType::String) {
                                                catStr = s.GetString().c_str();
                                            } else if (s.Type() ==
                                                       winrt::Windows::Foundation::PropertyType::StringArray) {
                                                winrt::com_array<winrt::hstring> arr;
                                                s.GetStringArray(arr);
                                                for (const auto& cs : arr) {
                                                    catStr += cs.c_str();
                                                    catStr += L" ";
                                                }
                                            }
                                        }
                                    }
                                }

                                // Classic 设备当 Aep.IsConnected 为 true 时，再经 WinRT BluetoothDevice::ConnectionStatus 二次交叉核验，彻底根治假「已连接」！
                                if (spec.isClassic && item.connected) {
                                    try {
                                        auto btDev = wdb::BluetoothDevice::FromIdAsync(di.Id()).get();
                                        if (btDev) {
                                            item.connected =
                                                (btDev.ConnectionStatus() == wdb::BluetoothConnectionStatus::Connected);
                                            btDev.Close();
                                        }
                                    } catch (...) {
                                    }
                                }

                                DWORD cod = 0;
                                if (item.address != 0) {
                                    auto it = classicCodByAddr.find(item.address);
                                    if (it != classicCodByAddr.end()) cod = it->second;
                                }
                                if (cod == 0 && !item.name.empty()) {
                                    std::wstring low = item.name;
                                    for (auto& ch : low) ch = static_cast<wchar_t>(towlower(ch));
                                    auto it = classicCodByName.find(low);
                                    if (it != classicCodByName.end()) cod = it->second;
                                }
                                item.deviceKind = ClassifyBluetoothDevice(cod, item.name, catStr);
                                upsertAep(std::move(item), containerId);
                            }
                        }
                    } catch (...) {
                    }

                    std::vector<BluetoothDeviceItem> finalDevs;
                    finalDevs.reserve(merged.size());
                    for (auto& m : merged) finalDevs.push_back(std::move(m.item));

                    std::sort(finalDevs.begin(), finalDevs.end(),
                              [](const BluetoothDeviceItem& a, const BluetoothDeviceItem& b) {
                                  if (a.connected != b.connected) return a.connected > b.connected;
                                  if ((a.deviceKind == 1) != (b.deviceKind == 1)) return (a.deviceKind == 1);
                                  return a.name < b.name;
                              });

                    const ULONGLONG now = GetTickCount64();
                    {
                        std::lock_guard<std::mutex> lk(g_btDevCacheMutex);
                        g_btDevCache.valid = true;
                        g_btDevCache.hasAdapter = hasAdapter || !finalDevs.empty();
                        g_btDevCache.devices = std::move(finalDevs);
                        g_btDevCache.updatedMs = now;
                    }
                } catch (...) {
                }
            }
        }
        g_btDevRefreshing.store(false);
        if (notifyHwnd && notifyMsg != 0 && IsWindow(notifyHwnd)) {
            PostMessageW(notifyHwnd, notifyMsg, 0, 0);
        }
    }).detach();
}

}  // namespace

namespace {

// UX-09：精准识别指定 HMONITOR 是否为笔记本内置面板（仅内置面板走 WMI，外接显示器直接走 DDC/CI）
bool IsInternalLaptopMonitor(HMONITOR monitor) {
    if (!monitor) return true;
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(monitor, &mi)) return true;

    UINT32 numPaths = 0, numModes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &numPaths, &numModes) != ERROR_SUCCESS || numPaths == 0) {
        return (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(numPaths);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(numModes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &numPaths, paths.data(), &numModes, modes.data(), nullptr) !=
        ERROR_SUCCESS) {
        return (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    }

    for (UINT32 i = 0; i < numPaths; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME srcName{};
        srcName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        srcName.header.size = sizeof(srcName);
        srcName.header.adapterId = paths[i].sourceInfo.adapterId;
        srcName.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&srcName.header) != ERROR_SUCCESS) continue;
        if (_wcsicmp(srcName.viewGdiDeviceName, mi.szDevice) != 0) continue;

        const auto tech = paths[i].targetInfo.outputTechnology;
        return tech == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL ||
               tech == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED ||
               tech == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_UDI_EMBEDDED ||
               tech == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_LVDS;
    }
    return false;
}

}  // namespace

// ---- 显示器与亮度 ----

bool SystemControl::QueryHardwareBrightness(HMONITOR monitor, float& outLevel) {
    const ULONGLONG now = GetTickCount64();
    const bool isInternal = IsInternalLaptopMonitor(monitor);
    auto probeBright = [monitor, isInternal](float& lv) -> bool {
        if (isInternal) {
            return WmiGetBrightness(lv) || SystemAudio::GetBrightness(monitor, lv);
        }
        return SystemAudio::GetBrightness(monitor, lv);
    };

    // #6：取该显示器自己的缓存，双屏互不覆盖。
    BrightnessCacheEntry& cache = BrightnessCacheFor(monitor);

    if (cache.cacheValid.load()) {
        outLevel = cache.cachedLevel.load();
        if (now - cache.updatedMs.load() > 4500 && !cache.refreshing.exchange(true)) {
            std::thread([probeBright, &cache]() {
                {
                    ComInitGuard comGuard(COINIT_MULTITHREADED);
                    try {
                        float lv = cache.cachedLevel.load();
                        const bool sup = probeBright(lv);
                        cache.supported.store(sup);
                        if (sup) cache.cachedLevel.store(lv);
                        cache.updatedMs.store(GetTickCount64());
                    } catch (...) {
                    }
                }
                cache.refreshing.store(false);
            }).detach();
        }
        return cache.supported.load();
    }

    // 首次异步探测硬件亮度，绝不在 UI 主线程同步等待 DDC/CI I2C 总线（避免 400ms 卡顿）
    if (!cache.refreshing.exchange(true)) {
        std::thread([probeBright, &cache]() {
            {
                ComInitGuard comGuard(COINIT_MULTITHREADED);
                try {
                    float lv = 0.75f;
                    const bool sup = probeBright(lv);
                    cache.supported.store(sup);
                    if (sup) cache.cachedLevel.store(lv);
                    cache.updatedMs.store(GetTickCount64());
                    cache.cacheValid.store(true);
                } catch (...) {
                }
            }
            cache.refreshing.store(false);
        }).detach();
    }
    outLevel = cache.cachedLevel.load();
    return cache.supported.load();
}

bool SystemControl::SetHardwareBrightness(HMONITOR monitor, float level) {
    const float clamped = mathx::Clamp(level, 0.0f, 1.0f);
    const bool isInternal = IsInternalLaptopMonitor(monitor);
    // #6：写入该显示器自己的缓存与待设队列，调节一块屏不会串到另一块。
    BrightnessCacheEntry& cache = BrightnessCacheFor(monitor);
    cache.cachedLevel.store(clamped);
    cache.updatedMs.store(GetTickCount64());
    cache.pendingSet.store(clamped);

    bool expected = false;
    if (cache.setWorkerActive.compare_exchange_strong(expected, true)) {
        std::thread([monitor, isInternal, &cache]() {
            ComInitGuard comGuard(COINIT_MULTITHREADED);
            for (;;) {
                try {
                    while (true) {
                        const float target = cache.pendingSet.exchange(-1.0f);
                        if (target < 0.0f) break;
                        if (isInternal) {
                            if (!WmiSetBrightness(target)) {
                                SystemAudio::SetBrightness(monitor, target);
                            }
                        } else {
                            SystemAudio::SetBrightness(monitor, target);
                        }
                        cache.updatedMs.store(GetTickCount64());
                    }
                } catch (...) {
                }
                cache.setWorkerActive.store(false);
                // 退出前复查是否期间有新目标值写入，彻底消除 Lost Wakeup
                if (cache.pendingSet.load() >= 0.0f) {
                    bool retryExpected = false;
                    if (cache.setWorkerActive.compare_exchange_strong(retryExpected, true)) {
                        continue;
                    }
                }
                break;
            }
        }).detach();
    }
    return true;
}

DisplayStateSnapshot SystemControl::QueryDisplayState(HMONITOR monitor) {
    DisplayStateSnapshot snap;
    snap.hardwareBrightnessSupported = QueryHardwareBrightness(monitor, snap.brightness);
    // #6：已探测完成且确认不支持时，标记给 UI 显示明确提示，避免静默失败。
    {
        BrightnessCacheEntry& cache = BrightnessCacheFor(monitor);
        snap.brightnessUnsupported = cache.cacheValid.load() && !cache.supported.load();
    }
    {
        std::lock_guard<std::mutex> lock(g_displayMutex);
        snap.nightShiftEnabled = g_nightShiftOn;
        snap.trueToneEnabled = g_trueToneOn;
    }

    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    HMONITOR mon = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    std::wstring deviceName;
    if (GetMonitorInfoW(mon, &mi)) {
        deviceName = mi.szDevice;
        DISPLAY_DEVICEW dd{};
        dd.cb = sizeof(dd);
        if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0) && dd.DeviceString[0]) {
            snap.monitorName = dd.DeviceString;
        }
    }

    DEVMODEW cur{};
    cur.dmSize = sizeof(cur);
    const wchar_t* devPtr = deviceName.empty() ? nullptr : deviceName.c_str();
    if (EnumDisplaySettingsW(devPtr, ENUM_CURRENT_SETTINGS, &cur)) {
        snap.currentWidth = static_cast<int>(cur.dmPelsWidth);
        snap.currentHeight = static_cast<int>(cur.dmPelsHeight);
        snap.currentHz = static_cast<int>(cur.dmDisplayFrequency);
    }

    std::vector<int> hzList;
    std::vector<std::pair<int, int>> resList;
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    for (DWORD idx = 0; EnumDisplaySettingsW(devPtr, idx, &dm); ++idx) {
        if (dm.dmBitsPerPel < 32) continue;
        const int w = static_cast<int>(dm.dmPelsWidth);
        const int h = static_cast<int>(dm.dmPelsHeight);
        const int hz = static_cast<int>(dm.dmDisplayFrequency);
        if (w == snap.currentWidth && h == snap.currentHeight && hz >= 48) {
            if (std::find(hzList.begin(), hzList.end(), hz) == hzList.end()) hzList.push_back(hz);
        }
        if (w >= 1280 && h >= 720) {
            auto p = std::make_pair(w, h);
            if (std::find(resList.begin(), resList.end(), p) == resList.end()) resList.push_back(p);
        }
    }
    std::sort(hzList.begin(), hzList.end());
    if (hzList.empty() && snap.currentHz > 0) hzList.push_back(snap.currentHz);
    if (hzList.size() > 4) {
        // 保留最低与最高档位，确保选项精炼美观
        std::vector<int> trimmed = {hzList.front(), hzList[hzList.size() / 2], hzList.back()};
        if (std::find(trimmed.begin(), trimmed.end(), snap.currentHz) == trimmed.end()) {
            trimmed.push_back(snap.currentHz);
        }
        std::sort(trimmed.begin(), trimmed.end());
        trimmed.erase(std::unique(trimmed.begin(), trimmed.end()), trimmed.end());
        hzList = std::move(trimmed);
    }
    snap.availableRefreshRates = std::move(hzList);

    std::sort(resList.begin(), resList.end(), [](const auto& a, const auto& b) {
        return (a.first * a.second) > (b.first * b.second);
    });
    for (const auto& [w, h] : resList) {
        if (snap.resolutionOptions.size() >= 4) break;
        snap.resolutionOptions.push_back(
            {w, h, snap.currentHz, w == snap.currentWidth && h == snap.currentHeight});
    }
    return snap;
}

bool SystemControl::SetNightShiftEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(g_displayMutex);
    g_nightShiftOn = enabled;
    ApplyGammaStateLocked();
    return true;
}

bool SystemControl::IsNightShiftEnabled() {
    std::lock_guard<std::mutex> lock(g_displayMutex);
    return g_nightShiftOn;
}

bool SystemControl::SetTrueToneEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(g_displayMutex);
    g_trueToneOn = enabled;
    ApplyGammaStateLocked();
    return true;
}

bool SystemControl::IsTrueToneEnabled() {
    std::lock_guard<std::mutex> lock(g_displayMutex);
    return g_trueToneOn;
}

bool SystemControl::SwitchDisplayMode(int width, int height, int refreshHz, HMONITOR monitor) {
    const wchar_t* devName = nullptr;
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (monitor && GetMonitorInfoW(monitor, &mi) && mi.szDevice[0]) {
        devName = mi.szDevice;
    }
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsW(devName, ENUM_CURRENT_SETTINGS, &dm)) return false;
    dm.dmPelsWidth = static_cast<DWORD>(width);
    dm.dmPelsHeight = static_cast<DWORD>(height);
    dm.dmDisplayFrequency = static_cast<DWORD>(refreshHz);
    dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
    if (devName) {
        return ChangeDisplaySettingsExW(devName, &dm, nullptr, CDS_UPDATEREGISTRY, nullptr) ==
               DISP_CHANGE_SUCCESSFUL;
    }
    return ChangeDisplaySettingsW(&dm, CDS_UPDATEREGISTRY) == DISP_CHANGE_SUCCESSFUL;
}

void SystemControl::RestoreGammaRamp() {
    std::lock_guard<std::mutex> lock(g_displayMutex);
    if (!g_savedInitialRamp && !g_nightShiftOn && !g_trueToneOn) return;
    g_nightShiftOn = false;
    g_trueToneOn = false;
    HDC hdc = GetDC(nullptr);
    if (hdc) {
        if (g_savedInitialRamp) {
            SetDeviceGammaRamp(hdc, g_initialRamp);
        } else {
            WORD identity[3][256]{};
            for (int i = 0; i < 256; ++i) {
                identity[0][i] = identity[1][i] = identity[2][i] = static_cast<WORD>(i * 257);
            }
            SetDeviceGammaRamp(hdc, identity);
        }
        ReleaseDC(nullptr, hdc);
    }
}

// ---- Wi-Fi ----

namespace {

const WLAN_INTERFACE_INFO* SelectBestWlanInterface(const PWLAN_INTERFACE_INFO_LIST ifaceList) {
    if (!ifaceList || ifaceList->dwNumberOfItems == 0) return nullptr;
    const WLAN_INTERFACE_INFO* readyCandidate = nullptr;
    for (DWORD i = 0; i < ifaceList->dwNumberOfItems; ++i) {
        const auto& info = ifaceList->InterfaceInfo[i];
        if (info.isState == wlan_interface_state_connected) {
            return &info;
        }
        if (!readyCandidate && info.isState != wlan_interface_state_not_ready) {
            readyCandidate = &info;
        }
    }
    return readyCandidate ? readyCandidate : &ifaceList->InterfaceInfo[0];
}

bool IsLikelyVirtualProfileName(const std::wstring& name) {
    std::wstring low = name;
    for (auto& ch : low) ch = static_cast<wchar_t>(towlower(ch));
    static constexpr const wchar_t* kVirtTokens[] = {
        L"clash", L"mihomo", L"meta", L"sing-box", L"sing-tun", L"wintun", L"utun",
        L"wireguard", L"tailscale", L"zerotier", L"openvpn", L"v2ray", L"nekobox",
        L"nekoray", L"hiddify", L"karing", L"flclash", L"verge", L"vpn", L"proxy",
        L"tunnel", L"virtual", L"hyper-v", L"vethernet", L"vmware", L"vbox", L"wsl",
    };
    for (const wchar_t* tok : kVirtTokens) {
        if (low.find(tok) != std::wstring::npos) return true;
    }
    return false;
}

}  // namespace

WifiStateSnapshot SystemControl::QueryWifiState() {
    WifiStateSnapshot snap;
    const NetworkStatusInfo netInfo = SystemAudio::QueryNetworkStatus(true);
    snap.ethernetConnected = netInfo.ethernetConnected;
    snap.ethernetName = netInfo.adapterName;

    bool radioHas = false, radioOn = false, radioValid = false;
    QueryRadioState(wdr::RadioKind::WiFi, radioHas, radioOn, &radioValid);
    if (radioValid) {
        snap.hasAdapter = radioHas;
        snap.radioOn = radioOn;
    }

    bool inOptimisticWindow = false;
    bool optimisticOn = false;
    {
        std::lock_guard<std::mutex> lk(g_radioCacheMutex);
        if (GetTickCount64() < g_wifiOptimisticUntilMs) {
            inOptimisticWindow = true;
            optimisticOn = g_wifiOptimisticOn;
        }
    }

    bool wlanHasInterface = false;
    const auto& wlan = WlanApi();
    if (wlan.ReadyBasic()) {
        HANDLE hClient = nullptr;
        DWORD curVer = 0;
        if (wlan.openHandle(2, nullptr, &curVer, &hClient) == ERROR_SUCCESS && hClient) {
            PWLAN_INTERFACE_INFO_LIST ifaceList = nullptr;
            const DWORD enumRet = wlan.enumInterfaces(hClient, nullptr, &ifaceList);
            if (enumRet == ERROR_ACCESS_DENIED) {
                snap.locationPermissionDenied = true;
            }
            if (enumRet == ERROR_SUCCESS && ifaceList) {
                if (const WLAN_INTERFACE_INFO* bestIface = SelectBestWlanInterface(ifaceList)) {
                    wlanHasInterface = true;
                    snap.hasAdapter = true;
                    const auto& iface = *bestIface;
                    if (!radioValid || !radioHas) {
                        snap.radioOn = (iface.isState != wlan_interface_state_not_ready);
                    }

                    // 已知配置文件集合
                    std::unordered_set<std::wstring> savedProfiles;
                    PWLAN_PROFILE_INFO_LIST profList = nullptr;
                    if (wlan.getProfileList &&
                        wlan.getProfileList(hClient, &iface.InterfaceGuid, nullptr, &profList) == ERROR_SUCCESS &&
                        profList) {
                        for (DWORD i = 0; i < profList->dwNumberOfItems; ++i) {
                            savedProfiles.insert(profList->ProfileInfo[i].strProfileName);
                        }
                        wlan.freeMemory(profList);
                    }

                    // 当前连接状态（处于关 Wi-Fi 乐观窗口期内时忽略尚未落地的旧连接态，防止同帧回弹）
                    if (!(inOptimisticWindow && !optimisticOn) && wlan.queryInterface) {
                        DWORD connSize = 0;
                        PWLAN_CONNECTION_ATTRIBUTES connAttr = nullptr;
                        WLAN_OPCODE_VALUE_TYPE opType{};
                        const DWORD qRet = wlan.queryInterface(
                            hClient, &iface.InterfaceGuid, wlan_intf_opcode_current_connection, nullptr, &connSize,
                            reinterpret_cast<PVOID*>(&connAttr), &opType);
                        if (qRet == ERROR_SUCCESS && connAttr) {
                            const auto& d = connAttr->wlanAssociationAttributes.dot11Ssid;
                            snap.connectedSsid =
                                Utf8OrAnsiToWide(reinterpret_cast<const char*>(d.ucSSID), d.uSSIDLength);
                            snap.connectedSignal =
                                static_cast<int>(connAttr->wlanAssociationAttributes.wlanSignalQuality);
                            snap.connected = !snap.connectedSsid.empty() ||
                                             (connAttr->isState == wlan_interface_state_connected);
                            if (snap.connected) snap.radioOn = true;
                            wlan.freeMemory(connAttr);
                        } else if (qRet == ERROR_ACCESS_DENIED) {
                            snap.locationPermissionDenied = true;
                        }
                    }

                    // 附近可用 Wi-Fi 列表（按 SSID 去重取最强信号）
                    PWLAN_AVAILABLE_NETWORK_LIST netList = nullptr;
                    if (!(inOptimisticWindow && !optimisticOn) && wlan.getAvailableNetworkList) {
                        const DWORD listRet = wlan.getAvailableNetworkList(
                            hClient, &iface.InterfaceGuid,
                            WLAN_AVAILABLE_NETWORK_INCLUDE_ALL_MANUAL_HIDDEN_PROFILES, nullptr, &netList);
                        if (listRet == ERROR_ACCESS_DENIED) {
                            snap.locationPermissionDenied = true;
                        }
                        if (listRet == ERROR_SUCCESS && netList) {
                            std::unordered_map<std::wstring, WifiNetworkItem> dedup;
                            for (DWORD i = 0; i < netList->dwNumberOfItems; ++i) {
                                const auto& n = netList->Network[i];
                                if (n.dot11Ssid.uSSIDLength == 0) continue;
                                std::wstring ssid = Utf8OrAnsiToWide(
                                    reinterpret_cast<const char*>(n.dot11Ssid.ucSSID), n.dot11Ssid.uSSIDLength);
                                if (ssid.empty()) continue;

                                WifiNetworkItem item;
                                item.ssid = ssid;
                                item.profileName = n.strProfileName;
                                item.signalQuality = static_cast<int>(n.wlanSignalQuality);
                                item.connected = (n.dwFlags & WLAN_AVAILABLE_NETWORK_CONNECTED) != 0 ||
                                                 (snap.connected && ssid == snap.connectedSsid);
                                item.secured = (n.bSecurityEnabled != FALSE);
                                item.hasProfile =
                                    (n.dwFlags & WLAN_AVAILABLE_NETWORK_HAS_PROFILE) != 0 ||
                                    (!item.profileName.empty()) || (savedProfiles.count(ssid) > 0);
                                if (item.profileName.empty() && savedProfiles.count(ssid) > 0) item.profileName = ssid;

                                auto it = dedup.find(ssid);
                                if (it == dedup.end()) {
                                    dedup.emplace(ssid, std::move(item));
                                } else {
                                    if (item.connected) it->second.connected = true;
                                    if (item.hasProfile) {
                                        it->second.hasProfile = true;
                                        if (it->second.profileName.empty()) it->second.profileName = item.profileName;
                                    }
                                    if (item.signalQuality > it->second.signalQuality) {
                                        it->second.signalQuality = item.signalQuality;
                                    }
                                }
                            }
                            wlan.freeMemory(netList);

                            for (auto& [k, v] : dedup) snap.networks.push_back(std::move(v));
                            std::sort(snap.networks.begin(), snap.networks.end(),
                                      [](const WifiNetworkItem& a, const WifiNetworkItem& b) {
                                          if (a.connected != b.connected) return a.connected > b.connected;
                                          if (a.hasProfile != b.hasProfile) return a.hasProfile > b.hasProfile;
                                          return a.signalQuality > b.signalQuality;
                                      });
                        }
                    }
                }
                wlan.freeMemory(ifaceList);
            }
            wlan.closeHandle(hClient, nullptr);
        }
    }

    // TUN / Win11 关闭定位权限场景兜底：若 WlanEnumInterfaces 或 WlanQueryInterface 因位置服务关闭被拒 (ERROR_ACCESS_DENIED)，
    // 完整复用 SystemAudio::QueryNetworkStatus 已核验的物理 Wi-Fi 连接、信号强度与 INetworkListManager / Profile 名称。
    if (netInfo.hasWifiAdapter && !wlanHasInterface && !radioValid && !(inOptimisticWindow && !optimisticOn)) {
        snap.radioOn = true;
    }
    if (!(inOptimisticWindow && !optimisticOn) && netInfo.wifiConnected) {
        if (!snap.connected) {
            snap.connected = true;
            snap.radioOn = true;
        }
        if (snap.connectedSsid.empty()) {
            snap.connectedSsid = !netInfo.wifiSsid.empty() ? netInfo.wifiSsid : L"Wi-Fi";
        }
        if (snap.connectedSignal <= 0) {
            snap.connectedSignal = (netInfo.wifiSignal > 0) ? netInfo.wifiSignal : 85;
        }
    }

    if (!(inOptimisticWindow && !optimisticOn) && snap.connected && !snap.connectedSsid.empty()) {
        bool foundConnected = false;
        for (auto& item : snap.networks) {
            if (item.ssid == snap.connectedSsid) {
                item.connected = true;
                if (item.signalQuality <= 0 && snap.connectedSignal > 0) {
                    item.signalQuality = snap.connectedSignal;
                }
                foundConnected = true;
                break;
            }
        }
        if (!foundConnected) {
            WifiNetworkItem curItem;
            curItem.ssid = snap.connectedSsid;
            curItem.profileName = snap.connectedSsid;
            curItem.signalQuality = snap.connectedSignal > 0 ? snap.connectedSignal : 80;
            curItem.connected = true;
            curItem.secured = true;
            curItem.hasProfile = true;
            snap.networks.insert(snap.networks.begin(), std::move(curItem));
        }
    }

    // 物理网卡强权威校验：以 SystemAudio::QueryNetworkStatus().hasWifiAdapter 与 WlanEnumInterfaces 真实结果为准，
    // 无物理 Wi-Fi 网卡的纯有线台式机严禁误显 Wi-Fi！
    if (!netInfo.hasWifiAdapter && !wlanHasInterface) {
        snap.hasAdapter = false;
        snap.radioOn = false;
        snap.connected = false;
        snap.connectedSsid.clear();
        snap.connectedSignal = 0;
        snap.networks.clear();
        return snap;
    }

    snap.hasAdapter = true;
    if (inOptimisticWindow) {
        snap.radioOn = optimisticOn;
        if (!optimisticOn) {
            snap.connected = false;
            snap.connectedSsid.clear();
            snap.connectedSignal = 0;
            snap.networks.clear();
        }
    }
    return snap;
}

bool SystemControl::SetWifiRadioEnabled(bool on) {
    {
        std::lock_guard<std::mutex> lk(g_radioCacheMutex);
        g_wifiOptimisticOn = on;
        g_wifiOptimisticUntilMs = GetTickCount64() + kWifiOptimisticWindowMs;
    }
    return SetRadioState(wdr::RadioKind::WiFi, on);
}

bool SystemControl::TriggerWifiScan() {
    const auto& wlan = WlanApi();
    if (!wlan.ReadyBasic() || !wlan.scan) return false;
    HANDLE hClient = nullptr;
    DWORD curVer = 0;
    if (wlan.openHandle(2, nullptr, &curVer, &hClient) != ERROR_SUCCESS || !hClient) return false;
    bool ok = false;
    PWLAN_INTERFACE_INFO_LIST ifaceList = nullptr;
    if (wlan.enumInterfaces(hClient, nullptr, &ifaceList) == ERROR_SUCCESS && ifaceList) {
        if (const WLAN_INTERFACE_INFO* bestIface = SelectBestWlanInterface(ifaceList)) {
            ok = (wlan.scan(hClient, &bestIface->InterfaceGuid, nullptr, nullptr, nullptr) == ERROR_SUCCESS);
        }
        wlan.freeMemory(ifaceList);
    }
    wlan.closeHandle(hClient, nullptr);
    return ok;
}

bool SystemControl::ConnectWifiProfile(const std::wstring& ssid, const std::wstring& profileName,
                                       const std::wstring& optionalPassword,
                                       std::wstring* outError) {
    if (ssid.empty() && profileName.empty()) {
        if (outError) *outError = L"缺少有效的 Wi-Fi 网络名称";
        return false;
    }
    const auto& wlan = WlanApi();
    if (!wlan.ReadyBasic() || !wlan.connect) {
        if (outError) *outError = L"当前系统未安装或未启用 WLAN 服务";
        return false;
    }
    HANDLE hClient = nullptr;
    DWORD curVer = 0;
    if (wlan.openHandle(2, nullptr, &curVer, &hClient) != ERROR_SUCCESS || !hClient) {
        if (outError) *outError = L"无法打开系统 WLAN 客户端句柄";
        return false;
    }

    bool ok = false;
    PWLAN_INTERFACE_INFO_LIST ifaceList = nullptr;
    if (wlan.enumInterfaces(hClient, nullptr, &ifaceList) == ERROR_SUCCESS && ifaceList) {
        if (const WLAN_INTERFACE_INFO* bestIface = SelectBestWlanInterface(ifaceList)) {
            const GUID guid = bestIface->InterfaceGuid;
            std::wstring useProfile = profileName.empty() ? ssid : profileName;

            std::unordered_set<std::wstring> savedProfiles;
            PWLAN_PROFILE_INFO_LIST profList = nullptr;
            if (wlan.getProfileList &&
                wlan.getProfileList(hClient, &guid, nullptr, &profList) == ERROR_SUCCESS && profList) {
                for (DWORD i = 0; i < profList->dwNumberOfItems; ++i) {
                    savedProfiles.insert(profList->ProfileInfo[i].strProfileName);
                }
                wlan.freeMemory(profList);
            }

            const bool profileAlreadyExists = (!useProfile.empty() && savedProfiles.count(useProfile) > 0);
            bool needWriteProfile = false;
            bool allowOverwrite = false;

            if (!optionalPassword.empty()) {
                needWriteProfile = true;
                allowOverwrite = true;
            } else if (profileName.empty()) {
                if (profileAlreadyExists) {
                    // 已有保存的 Profile（可能为 WPA2/WPA3/企业加密）：直接复用，严禁以开放配置覆写！
                    needWriteProfile = false;
                } else {
                    // 检查扫描列表确认是否为加密网络；仅当明确扫描到开放网络或未发现加密记录且 Profile 不存在时才生成 open Profile
                    bool foundInScan = false;
                    bool scannedSecured = false;
                    PWLAN_AVAILABLE_NETWORK_LIST netList = nullptr;
                    if (wlan.getAvailableNetworkList &&
                        wlan.getAvailableNetworkList(
                            hClient, &guid, WLAN_AVAILABLE_NETWORK_INCLUDE_ALL_MANUAL_HIDDEN_PROFILES,
                            nullptr, &netList) == ERROR_SUCCESS &&
                        netList) {
                        for (DWORD i = 0; i < netList->dwNumberOfItems; ++i) {
                            const auto& n = netList->Network[i];
                            if (n.dot11Ssid.uSSIDLength == 0) continue;
                            const std::wstring nSsid = Utf8OrAnsiToWide(
                                reinterpret_cast<const char*>(n.dot11Ssid.ucSSID), n.dot11Ssid.uSSIDLength);
                            if (nSsid == ssid) {
                                foundInScan = true;
                                if (n.bSecurityEnabled != FALSE) {
                                    scannedSecured = true;
                                }
                            }
                        }
                        wlan.freeMemory(netList);
                    }
                    if (foundInScan && scannedSecured) {
                        if (outError) *outError = L"该 Wi-Fi 网络已启用安全加密，请输入密码后再连接";
                        LOG(L"SystemControl::ConnectWifiProfile blocked open profile overwrite for secured SSID=%s",
                            ssid.c_str());
                        wlan.freeMemory(ifaceList);
                        wlan.closeHandle(hClient, nullptr);
                        return false;
                    }
                    needWriteProfile = true;
                    allowOverwrite = false;  // 严禁覆写已有加密 Profile
                }
            }

            bool profileReady = true;
            if (needWriteProfile) {
                if (!wlan.setProfile) {
                    if (outError) *outError = L"系统 WLAN 组件不支持写入网络配置";
                    profileReady = false;
                } else {
                    const std::string ssidUtf8 = WideToUtf8Local(ssid);
                    const std::wstring hexSsid = BytesToHex(ssidUtf8);
                    const std::wstring escSsid = XmlEscape(ssid);
                    auto buildWifiXml = [&](const wchar_t* authAlgo, const wchar_t* encAlgo,
                                            bool withPassword) -> std::wstring {
                        if (withPassword) {
                            return L"<?xml version=\"1.0\"?>"
                                   L"<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">"
                                   L"<name>" + escSsid + L"</name>"
                                   L"<SSIDConfig><SSID><hex>" + hexSsid + L"</hex><name>" + escSsid +
                                   L"</name></SSID></SSIDConfig>"
                                   L"<connectionType>ESS</connectionType><connectionMode>auto</connectionMode>"
                                   L"<MSM><security><authEncryption>"
                                   L"<authentication>" + std::wstring(authAlgo) + L"</authentication>"
                                   L"<encryption>" + std::wstring(encAlgo) + L"</encryption>"
                                   L"<useOneX>false</useOneX></authEncryption>"
                                   L"<sharedKey><keyType>passPhrase</keyType><protected>false</protected>"
                                   L"<keyMaterial>" + XmlEscape(optionalPassword) +
                                   L"</keyMaterial></sharedKey></security></MSM></WLANProfile>";
                        }
                        return L"<?xml version=\"1.0\"?>"
                               L"<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">"
                               L"<name>" + escSsid + L"</name>"
                               L"<SSIDConfig><SSID><hex>" + hexSsid + L"</hex><name>" + escSsid +
                               L"</name></SSID></SSIDConfig>"
                               L"<connectionType>ESS</connectionType><connectionMode>manual</connectionMode>"
                               L"<MSM><security><authEncryption>"
                               L"<authentication>open</authentication><encryption>none</encryption>"
                               L"<useOneX>false</useOneX></authEncryption></security></MSM></WLANProfile>";
                    };

                    // UX-17：扫描当前 SSID 的认证协议，WPA3-SAE 路由器优先写 WPA3SAE（若驱动不支持则自动回退 WPA2PSK）
                    bool preferWpa3Sae = false;
                    if (!optionalPassword.empty() && wlan.getAvailableNetworkList) {
                        PWLAN_AVAILABLE_NETWORK_LIST authNetList = nullptr;
                        if (wlan.getAvailableNetworkList(
                                hClient, &guid, WLAN_AVAILABLE_NETWORK_INCLUDE_ALL_MANUAL_HIDDEN_PROFILES,
                                nullptr, &authNetList) == ERROR_SUCCESS &&
                            authNetList) {
                            for (DWORD i = 0; i < authNetList->dwNumberOfItems; ++i) {
                                const auto& n = authNetList->Network[i];
                                if (n.dot11Ssid.uSSIDLength == 0) continue;
                                const std::wstring nSsid = Utf8OrAnsiToWide(
                                    reinterpret_cast<const char*>(n.dot11Ssid.ucSSID), n.dot11Ssid.uSSIDLength);
                                if (nSsid == ssid) {
                                    // DOT11_AUTH_ALGO_WPA3_SAE = 9
                                    if (static_cast<int>(n.dot11DefaultAuthAlgorithm) == 9) {
                                        preferWpa3Sae = true;
                                    }
                                    break;
                                }
                            }
                            wlan.freeMemory(authNetList);
                        }
                    }

                    DWORD reasonCode = 0;
                    DWORD setRet = ERROR_INVALID_PARAMETER;
                    if (!optionalPassword.empty()) {
                        if (preferWpa3Sae) {
                            const std::wstring wpa3Xml = buildWifiXml(L"WPA3SAE", L"AES", true);
                            setRet = wlan.setProfile(
                                hClient, &guid, 0, wpa3Xml.c_str(), nullptr, allowOverwrite ? TRUE : FALSE, nullptr,
                                &reasonCode);
                        }
                        if (setRet != ERROR_SUCCESS) {
                            const std::wstring wpa2Xml = buildWifiXml(L"WPA2PSK", L"AES", true);
                            setRet = wlan.setProfile(
                                hClient, &guid, 0, wpa2Xml.c_str(), nullptr, allowOverwrite ? TRUE : FALSE, nullptr,
                                &reasonCode);
                        }
                    } else {
                        const std::wstring openXml = buildWifiXml(L"open", L"none", false);
                        setRet = wlan.setProfile(
                            hClient, &guid, 0, openXml.c_str(), nullptr, allowOverwrite ? TRUE : FALSE, nullptr,
                            &reasonCode);
                    }
                    if (setRet != ERROR_SUCCESS) {
                        if (outError) {
                            *outError = L"写入 Wi-Fi 配置失败（错误码 " + std::to_wstring(setRet) +
                                        L"，原因码 " + std::to_wstring(reasonCode) + L"）";
                        }
                        LOG(L"SystemControl::ConnectWifiProfile WlanSetProfile failed ssid=%s ret=%lu reason=%lu",
                            ssid.c_str(), setRet, reasonCode);
                        profileReady = false;
                    } else {
                        useProfile = ssid;
                    }
                }
            }

            if (profileReady) {
                WLAN_CONNECTION_PARAMETERS params{};
                params.wlanConnectionMode = wlan_connection_mode_profile;
                params.strProfile = useProfile.c_str();
                params.dot11BssType = dot11_BSS_type_any;
                const DWORD connRet = wlan.connect(hClient, &guid, &params, nullptr);
                ok = (connRet == ERROR_SUCCESS);
                if (!ok) {
                    if (outError) {
                        *outError = L"发起 Wi-Fi 连接失败（错误码 " + std::to_wstring(connRet) + L"）";
                    }
                    LOG(L"SystemControl::ConnectWifiProfile WlanConnect failed profile=%s ret=%lu",
                        useProfile.c_str(), connRet);
                }
            }
        } else if (outError) {
            *outError = L"未检测到可用的物理 Wi-Fi 无线网卡";
        }
        wlan.freeMemory(ifaceList);
    } else if (outError) {
        *outError = L"枚举系统无线网卡接口失败";
    }

    wlan.closeHandle(hClient, nullptr);
    return ok;
}

bool SystemControl::DisconnectWifi() {
    const auto& wlan = WlanApi();
    if (!wlan.ReadyBasic() || !wlan.disconnect) return false;
    HANDLE hClient = nullptr;
    DWORD curVer = 0;
    if (wlan.openHandle(2, nullptr, &curVer, &hClient) != ERROR_SUCCESS || !hClient) return false;
    bool ok = false;
    PWLAN_INTERFACE_INFO_LIST ifaceList = nullptr;
    if (wlan.enumInterfaces(hClient, nullptr, &ifaceList) == ERROR_SUCCESS && ifaceList) {
        if (const WLAN_INTERFACE_INFO* bestIface = SelectBestWlanInterface(ifaceList)) {
            ok = (wlan.disconnect(hClient, &bestIface->InterfaceGuid, nullptr) == ERROR_SUCCESS);
        }
        wlan.freeMemory(ifaceList);
    }
    wlan.closeHandle(hClient, nullptr);
    return ok;
}

// ---- 蓝牙（Classic BR/EDR + BLE 低功耗鼠标/键盘/耳机全量异步缓存枚举）----

void SystemControl::RequestBluetoothRefresh(HWND notifyHwnd, UINT notifyMsg) {
    RefreshRadioCacheAsync();
    RefreshBluetoothDevicesAsync(notifyHwnd, notifyMsg);
}

BluetoothStateSnapshot SystemControl::QueryBluetoothState() {
    BluetoothStateSnapshot snap;
    bool radioValid = false;
    QueryRadioState(wdr::RadioKind::Bluetooth, snap.hasAdapter, snap.radioOn, &radioValid);

    const ULONGLONG now = GetTickCount64();
    bool needRefresh = false;
    {
        std::lock_guard<std::mutex> lk(g_btDevCacheMutex);
        if (g_btDevCache.valid) {
            if (g_btDevCache.hasAdapter) snap.hasAdapter = true;
            snap.devices = g_btDevCache.devices;
            if (now - g_btDevCache.updatedMs > 1500) needRefresh = true;
        } else {
            needRefresh = true;
        }
    }
    if (needRefresh) {
        RefreshBluetoothDevicesAsync();
    }

    // 若首次 WinRT AEP 枚举尚未完成，仅垫底显示“已配对”列表，绝不读取 Classic 脏缓存 fConnected 伪造“已连接”！
    if (snap.devices.empty()) {
        BLUETOOTH_DEVICE_SEARCH_PARAMS sp{};
        sp.dwSize = sizeof(sp);
        sp.fReturnAuthenticated = TRUE;
        sp.fReturnRemembered = TRUE;
        sp.fReturnConnected = TRUE;
        sp.fReturnUnknown = FALSE;
        sp.fIssueInquiry = FALSE;
        sp.cTimeoutMultiplier = 0;

        BLUETOOTH_DEVICE_INFO info{};
        info.dwSize = sizeof(info);
        HBLUETOOTH_DEVICE_FIND hFind = BluetoothFindFirstDevice(&sp, &info);
        if (hFind) {
            snap.hasAdapter = true;
            do {
                BluetoothDeviceItem dev;
                dev.name = info.szName[0] ? info.szName : L"蓝牙设备";
                dev.address = info.Address.ullLong;
                dev.connected = false;  // 等 WinRT AEP / BluetoothDevice::ConnectionStatus 实时核验
                dev.remembered = (info.fRemembered != FALSE);
                dev.deviceKind = ClassifyBluetoothDevice(info.ulClassofDevice, dev.name);
                snap.devices.push_back(std::move(dev));
            } while (BluetoothFindNextDevice(hFind, &info));
            BluetoothFindDeviceClose(hFind);
        }
    }

    // 蓝牙总开关关闭时，所有设备强制归零为未连接，严禁反向覆写 snap.radioOn = true！
    if (radioValid && !snap.radioOn) {
        for (auto& dev : snap.devices) {
            dev.connected = false;
        }
    }

    for (const auto& dev : snap.devices) {
        if (dev.connected) {
            ++snap.connectedCount;
            if (snap.primaryConnectedName.empty()) snap.primaryConnectedName = dev.name;
        }
    }
    if (snap.connectedCount > 0) {
        snap.hasAdapter = true;
        if (!radioValid) snap.radioOn = true;
    }
    return snap;
}

bool SystemControl::SetBluetoothRadioEnabled(bool on) {
    return SetRadioState(wdr::RadioKind::Bluetooth, on);
}

namespace {

namespace wnc = winrt::Windows::Networking::Connectivity;
namespace wnno = winrt::Windows::Networking::NetworkOperators;

struct HotspotCache {
    HotspotStateSnapshot snap{};
    ULONGLONG updatedMs = 0;
    bool refreshing = false;
    bool toggling = false;
};

std::mutex g_hotspotMutex;
HotspotCache g_hotspotCache;

wnc::ConnectionProfile SelectHotspotConnectionProfile() {
    // TUN 代理模式下优先选择物理 Wi-Fi / 以太网 Profile，避免误选虚拟 TUN 网卡导致热点不可用
    const auto all = wnc::NetworkInformation::GetConnectionProfiles();
    wnc::ConnectionProfile physBest{nullptr};
    wnc::ConnectionProfile fallback{nullptr};
    if (all) {
        for (const auto& p : all) {
            if (!p) continue;
            if (!fallback) fallback = p;
            const std::wstring pname(p.ProfileName());
            const bool isVirt = IsLikelyVirtualProfileName(pname);
            const auto level = p.GetNetworkConnectivityLevel();
            if (!isVirt && level != wnc::NetworkConnectivityLevel::None) {
                if (p.IsWlanConnectionProfile()) return p;
                if (!physBest) physBest = p;
            }
        }
    }
    if (physBest) return physBest;
    auto inet = wnc::NetworkInformation::GetInternetConnectionProfile();
    if (inet) return inet;
    return fallback;
}

HotspotStateSnapshot ProbeHotspotStateSync() {
    HotspotStateSnapshot out;
    out.probed = true;
    try {
        auto profile = SelectHotspotConnectionProfile();
        if (!profile) {
            out.supported = false;
            out.statusText = L"未连接可共享网络";
            return out;
        }
        const auto cap = wnno::NetworkOperatorTetheringManager::GetTetheringCapabilityFromConnectionProfile(profile);
        auto mgr = wnno::NetworkOperatorTetheringManager::CreateFromConnectionProfile(profile);
        if (!mgr) {
            out.supported = false;
            out.statusText = L"热点服务不可用";
            return out;
        }
        const auto op = mgr.TetheringOperationalState();
        out.enabled = (op == wnno::TetheringOperationalState::On);
        out.transitioning = (op == wnno::TetheringOperationalState::InTransition);
        out.clientCount = out.enabled ? static_cast<int>(mgr.ClientCount()) : 0;
        out.supported = out.enabled || out.transitioning || (cap == wnno::TetheringCapability::Enabled);
        if (out.enabled) {
            out.statusText =
                out.clientCount > 0 ? (std::to_wstring(out.clientCount) + L" 台已连") : std::wstring(L"已开启");
        } else if (out.transitioning) {
            out.statusText = L"切换中";
        } else if (!out.supported) {
            out.statusText = (cap == wnno::TetheringCapability::DisabledByHardwareLimitation)
                                 ? L"无可用热点网卡"
                                 : L"系统暂不支持热点";
        } else {
            out.statusText = L"已关闭";
        }
    } catch (...) {
        out.supported = false;
        out.enabled = false;
        out.transitioning = false;
        out.statusText = L"系统暂不支持热点";
    }
    return out;
}

}  // namespace

HotspotStateSnapshot SystemControl::QueryHotspotState() {
    std::lock_guard<std::mutex> lk(g_hotspotMutex);
    return g_hotspotCache.snap;
}

void SystemControl::RequestHotspotRefresh(HWND notifyHwnd, UINT notifyMsg) {
    const ULONGLONG now = GetTickCount64();
    {
        std::lock_guard<std::mutex> lk(g_hotspotMutex);
        if (g_hotspotCache.refreshing || g_hotspotCache.toggling) return;
        if (g_hotspotCache.snap.probed && now - g_hotspotCache.updatedMs < 2000) return;
        g_hotspotCache.refreshing = true;
    }
    std::thread([notifyHwnd, notifyMsg]() {
        WinrtApartmentGuard guard(winrt::apartment_type::multi_threaded);
        HotspotStateSnapshot fresh = ProbeHotspotStateSync();
        {
            std::lock_guard<std::mutex> lk(g_hotspotMutex);
            if (!g_hotspotCache.toggling) {
                g_hotspotCache.snap = fresh;
                g_hotspotCache.updatedMs = GetTickCount64();
            }
            g_hotspotCache.refreshing = false;
        }
        if (notifyHwnd && IsWindow(notifyHwnd) && notifyMsg != 0) {
            PostMessageW(notifyHwnd, notifyMsg, 0, 0);
        }
    }).detach();
}

void SystemControl::SetHotspotEnabledAsync(bool enable, HWND notifyHwnd, UINT notifyMsg) {
    {
        std::lock_guard<std::mutex> lk(g_hotspotMutex);
        if (g_hotspotCache.toggling) return;
        g_hotspotCache.toggling = true;
        g_hotspotCache.snap.transitioning = true;
        g_hotspotCache.snap.statusText = enable ? L"开启中" : L"关闭中";
    }
    std::thread([enable, notifyHwnd, notifyMsg]() {
        WinrtApartmentGuard guard(winrt::apartment_type::multi_threaded);
        bool ok = false;
        std::wstring failHint;
        try {
            auto profile = SelectHotspotConnectionProfile();
            if (profile) {
                auto mgr = wnno::NetworkOperatorTetheringManager::CreateFromConnectionProfile(profile);
                if (mgr) {
                    const auto res = enable ? mgr.StartTetheringAsync().get() : mgr.StopTetheringAsync().get();
                    ok = (res.Status() == wnno::TetheringOperationStatus::Success);
                    if (!ok) {
                        failHint = res.AdditionalErrorMessage().empty()
                                       ? L"切换热点失败，请确认已开启 Wi-Fi"
                                       : std::wstring(res.AdditionalErrorMessage());
                    }
                }
            } else {
                failHint = L"未连接可共享网络";
            }
        } catch (...) {
            ok = false;
            failHint = L"无法直接切换，右键可打开系统热点设置";
        }
        HotspotStateSnapshot fresh = ProbeHotspotStateSync();
        if (!ok && !failHint.empty()) {
            fresh.statusText = failHint;
        }
        {
            std::lock_guard<std::mutex> lk(g_hotspotMutex);
            g_hotspotCache.snap = fresh;
            g_hotspotCache.updatedMs = GetTickCount64();
            g_hotspotCache.toggling = false;
        }
        if (notifyHwnd && IsWindow(notifyHwnd) && notifyMsg != 0) {
            PostMessageW(notifyHwnd, notifyMsg, ok ? 1 : 0, 1);
        }
    }).detach();
}

namespace {

void FindDesktopDefViewAndListView(HWND& outDefView, HWND& outListView) {
    outDefView = nullptr;
    outListView = nullptr;
    if (HWND progman = FindWindowW(L"Progman", nullptr)) {
        if (HWND defView = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr)) {
            if (HWND lv = FindWindowExW(defView, nullptr, L"SysListView32", nullptr)) {
                outDefView = defView;
                outListView = lv;
                return;
            }
        }
    }
    struct DesktopFindCtx {
        HWND defView = nullptr;
        HWND listView = nullptr;
    } ctx{};
    EnumWindows(
        [](HWND top, LPARAM lp) -> BOOL {
            wchar_t cls[32]{};
            if (GetClassNameW(top, cls, ARRAYSIZE(cls)) && wcscmp(cls, L"WorkerW") == 0) {
                if (HWND defView = FindWindowExW(top, nullptr, L"SHELLDLL_DefView", nullptr)) {
                    if (HWND lv = FindWindowExW(defView, nullptr, L"SysListView32", nullptr)) {
                        auto* c = reinterpret_cast<DesktopFindCtx*>(lp);
                        c->defView = defView;
                        c->listView = lv;
                        return FALSE;
                    }
                }
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    outDefView = ctx.defView;
    outListView = ctx.listView;
}

void PersistDesktopIconsRegistryState(bool hideIcons) {
    SHELLSTATEW ss{};
    ss.fHideIcons = hideIcons ? TRUE : FALSE;
    SHGetSetSettings(&ss, SSF_HIDEICONS, TRUE);

    HKEY hAdv = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced", 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &hAdv, nullptr) == ERROR_SUCCESS &&
        hAdv) {
        const DWORD val = hideIcons ? 1u : 0u;
        RegSetValueExW(hAdv, L"HideIcons", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
        RegCloseKey(hAdv);
    }
}

}  // namespace

bool SystemControl::AreDesktopIconsVisible() {
    HWND defView = nullptr;
    HWND lv = nullptr;
    FindDesktopDefViewAndListView(defView, lv);
    if (lv && IsWindow(lv)) {
        return IsWindowVisible(lv) != FALSE;
    }
    SHELLSTATEW ss{};
    SHGetSetSettings(&ss, SSF_HIDEICONS, FALSE);
    return !ss.fHideIcons;
}

bool SystemControl::IsDesktopShellReady() {
    HWND defView = nullptr;
    HWND lv = nullptr;
    FindDesktopDefViewAndListView(defView, lv);
    return defView && lv && IsWindow(defView) && IsWindow(lv);
}

bool SystemControl::SetDesktopIconsVisible(bool visible) {
    // 0. 隐藏前必须确认 Explorer 桌面壳(SysListView32 宿主)已就绪：开机阶段壳层未起来就强行隐藏，
    //    会导致桌面黑屏与右键菜单失效，这里直接返回 false 交给上层延迟重试。
    if (!visible && !IsDesktopShellReady()) return false;

    // 1. 先持久化写入 Windows Shell 状态与注册表 HideIcons，确保电脑重启 / Explorer 重启后状态不丢失！
    PersistDesktopIconsRegistryState(!visible);

    HWND defView = nullptr;
    HWND lv = nullptr;
    FindDesktopDefViewAndListView(defView, lv);
    if (!lv || !IsWindow(lv)) return false;

    // 2. 幂等同步当前实时桌面窗口：严禁盲目发送 0x7402 翻转！仅在当前可见性与目标不一致时才同步。
    const bool curVisible = (IsWindowVisible(lv) != FALSE);
    if (curVisible != visible) {
        if (defView && IsWindow(defView)) {
            DWORD_PTR res = 0;
            SendMessageTimeoutW(defView, WM_COMMAND, 0x7402, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 500, &res);
        }
        // 3. 严禁对 SysListView32 直接 ShowWindow(SW_HIDE)：会在部分系统上造成桌面黑屏与右键失效。
        //    隐藏只走官方 shell 切换（0x7402 + HideIcons 注册表）；仅在“恢复显示”时允许 SW_SHOW 兜底。
        if (visible && (IsWindowVisible(lv) == FALSE)) {
            ShowWindow(lv, SW_SHOW);
        }
    }
    return (IsWindowVisible(lv) != FALSE) == visible;
}

bool SystemControl::ToggleDesktopIcons() {
    const bool next = !AreDesktopIconsVisible();
    SetDesktopIconsVisible(next);
    return next;
}
