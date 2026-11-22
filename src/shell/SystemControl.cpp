#include "pch.h"

#include <wbemidl.h>
#include <devpropdef.h>
#include <wlanapi.h>
#include <bluetoothapis.h>

#include "core/MathUtil.h"
#include "core/StringUtil.h"
#include "shell/SystemAudio.h"
#include "shell/SystemControl.h"

namespace {

namespace wdr = winrt::Windows::Devices::Radios;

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

bool QueryRadioState(wdr::RadioKind kind, bool& outHasAdapter, bool& outIsOn) {
    outHasAdapter = false;
    outIsOn = false;
    try {
        auto radios = wdr::Radio::GetRadiosAsync().get();
        for (const auto& r : radios) {
            if (r.Kind() == kind) {
                outHasAdapter = true;
                outIsOn = (r.State() == wdr::RadioState::On);
                return true;
            }
        }
    } catch (...) {
    }
    return false;
}

bool SetRadioState(wdr::RadioKind kind, bool on) {
    try {
        auto radios = wdr::Radio::GetRadiosAsync().get();
        bool ok = false;
        for (const auto& r : radios) {
            if (r.Kind() == kind) {
                auto status = r.SetStateAsync(on ? wdr::RadioState::On : wdr::RadioState::Off).get();
                if (status == wdr::RadioAccessStatus::Allowed) ok = true;
            }
        }
        return ok;
    } catch (...) {
        return false;
    }
}

int ClassifyBluetoothDevice(ULONG cod) {
    const ULONG major = (cod >> 8) & 0x1F;
    if (major == 4) return 0;  // Audio / Headphones / Speaker
    if (major == 5) return 1;  // Peripheral (Mouse / Keyboard)
    if (major == 2) return 2;  // Phone
    return 3;
}

}  // namespace

// ---- 显示器与亮度 ----

bool SystemControl::QueryHardwareBrightness(HMONITOR monitor, float& outLevel) {
    if (WmiGetBrightness(outLevel)) return true;
    return SystemAudio::GetBrightness(monitor, outLevel);
}

bool SystemControl::SetHardwareBrightness(HMONITOR monitor, float level) {
    const float clamped = mathx::Clamp(level, 0.0f, 1.0f);
    if (WmiSetBrightness(clamped)) return true;
    return SystemAudio::SetBrightness(monitor, clamped);
}

DisplayStateSnapshot SystemControl::QueryDisplayState(HMONITOR monitor) {
    DisplayStateSnapshot snap;
    snap.hardwareBrightnessSupported = QueryHardwareBrightness(monitor, snap.brightness);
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

bool SystemControl::SwitchDisplayMode(int width, int height, int refreshHz) {
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm)) return false;
    dm.dmPelsWidth = static_cast<DWORD>(width);
    dm.dmPelsHeight = static_cast<DWORD>(height);
    dm.dmDisplayFrequency = static_cast<DWORD>(refreshHz);
    dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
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

WifiStateSnapshot SystemControl::QueryWifiState() {
    WifiStateSnapshot snap;
    bool radioHas = false, radioOn = false;
    if (QueryRadioState(wdr::RadioKind::WiFi, radioHas, radioOn)) {
        snap.hasAdapter = radioHas;
        snap.radioOn = radioOn;
    }

    HANDLE hClient = nullptr;
    DWORD curVer = 0;
    if (WlanOpenHandle(2, nullptr, &curVer, &hClient) != ERROR_SUCCESS || !hClient) {
        return snap;
    }

    PWLAN_INTERFACE_INFO_LIST ifaceList = nullptr;
    if (WlanEnumInterfaces(hClient, nullptr, &ifaceList) == ERROR_SUCCESS && ifaceList) {
        if (ifaceList->dwNumberOfItems > 0) {
            snap.hasAdapter = true;
            const auto& iface = ifaceList->InterfaceInfo[0];
            if (!radioHas) {
                snap.radioOn = (iface.isState != wlan_interface_state_not_ready);
            }

            // 已知配置文件集合
            std::unordered_set<std::wstring> savedProfiles;
            PWLAN_PROFILE_INFO_LIST profList = nullptr;
            if (WlanGetProfileList(hClient, &iface.InterfaceGuid, nullptr, &profList) == ERROR_SUCCESS &&
                profList) {
                for (DWORD i = 0; i < profList->dwNumberOfItems; ++i) {
                    savedProfiles.insert(profList->ProfileInfo[i].strProfileName);
                }
                WlanFreeMemory(profList);
            }

            // 当前连接状态
            if (iface.isState == wlan_interface_state_connected) {
                DWORD connSize = 0;
                PWLAN_CONNECTION_ATTRIBUTES connAttr = nullptr;
                WLAN_OPCODE_VALUE_TYPE opType{};
                if (WlanQueryInterface(hClient, &iface.InterfaceGuid, wlan_intf_opcode_current_connection,
                                       nullptr, &connSize, reinterpret_cast<PVOID*>(&connAttr),
                                       &opType) == ERROR_SUCCESS &&
                    connAttr) {
                    const auto& d = connAttr->wlanAssociationAttributes.dot11Ssid;
                    snap.connectedSsid =
                        Utf8OrAnsiToWide(reinterpret_cast<const char*>(d.ucSSID), d.uSSIDLength);
                    snap.connectedSignal = static_cast<int>(connAttr->wlanAssociationAttributes.wlanSignalQuality);
                    snap.connected = !snap.connectedSsid.empty();
                    snap.radioOn = true;
                    WlanFreeMemory(connAttr);
                }
            }

            // 附近可用 Wi-Fi 列表（按 SSID 去重取最强信号）
            PWLAN_AVAILABLE_NETWORK_LIST netList = nullptr;
            if (WlanGetAvailableNetworkList(hClient, &iface.InterfaceGuid,
                                            WLAN_AVAILABLE_NETWORK_INCLUDE_ALL_MANUAL_HIDDEN_PROFILES,
                                            nullptr, &netList) == ERROR_SUCCESS &&
                netList) {
                std::unordered_map<std::wstring, WifiNetworkItem> dedup;
                for (DWORD i = 0; i < netList->dwNumberOfItems; ++i) {
                    const auto& n = netList->Network[i];
                    if (n.dot11Ssid.uSSIDLength == 0) continue;
                    std::wstring ssid = Utf8OrAnsiToWide(reinterpret_cast<const char*>(n.dot11Ssid.ucSSID),
                                                         n.dot11Ssid.uSSIDLength);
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
                WlanFreeMemory(netList);

                for (auto& [k, v] : dedup) snap.networks.push_back(std::move(v));
                std::sort(snap.networks.begin(), snap.networks.end(),
                          [](const WifiNetworkItem& a, const WifiNetworkItem& b) {
                              if (a.connected != b.connected) return a.connected > b.connected;
                              if (a.hasProfile != b.hasProfile) return a.hasProfile > b.hasProfile;
                              return a.signalQuality > b.signalQuality;
                          });
            }
        }
        WlanFreeMemory(ifaceList);
    }

    WlanCloseHandle(hClient, nullptr);
    return snap;
}

bool SystemControl::SetWifiRadioEnabled(bool on) {
    return SetRadioState(wdr::RadioKind::WiFi, on);
}

bool SystemControl::TriggerWifiScan() {
    HANDLE hClient = nullptr;
    DWORD curVer = 0;
    if (WlanOpenHandle(2, nullptr, &curVer, &hClient) != ERROR_SUCCESS || !hClient) return false;
    bool ok = false;
    PWLAN_INTERFACE_INFO_LIST ifaceList = nullptr;
    if (WlanEnumInterfaces(hClient, nullptr, &ifaceList) == ERROR_SUCCESS && ifaceList) {
        if (ifaceList->dwNumberOfItems > 0) {
            ok = (WlanScan(hClient, &ifaceList->InterfaceInfo[0].InterfaceGuid, nullptr, nullptr, nullptr) ==
                  ERROR_SUCCESS);
        }
        WlanFreeMemory(ifaceList);
    }
    WlanCloseHandle(hClient, nullptr);
    return ok;
}

bool SystemControl::ConnectWifiProfile(const std::wstring& ssid, const std::wstring& profileName,
                                       const std::wstring& optionalPassword) {
    if (ssid.empty() && profileName.empty()) return false;
    HANDLE hClient = nullptr;
    DWORD curVer = 0;
    if (WlanOpenHandle(2, nullptr, &curVer, &hClient) != ERROR_SUCCESS || !hClient) return false;

    bool ok = false;
    PWLAN_INTERFACE_INFO_LIST ifaceList = nullptr;
    if (WlanEnumInterfaces(hClient, nullptr, &ifaceList) == ERROR_SUCCESS && ifaceList) {
        if (ifaceList->dwNumberOfItems > 0) {
            const GUID guid = ifaceList->InterfaceInfo[0].InterfaceGuid;
            std::wstring useProfile = profileName.empty() ? ssid : profileName;

            // 若提供了密码（或开放网络首次连接），写入原生 WLAN Profile 后直连
            if (!optionalPassword.empty() || profileName.empty()) {
                const std::string ssidUtf8 = WideToUtf8Local(ssid);
                const std::wstring hexSsid = BytesToHex(ssidUtf8);
                const std::wstring escSsid = XmlEscape(ssid);
                std::wstring xml;
                if (!optionalPassword.empty()) {
                    xml = L"<?xml version=\"1.0\"?>"
                          L"<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">"
                          L"<name>" + escSsid + L"</name>"
                          L"<SSIDConfig><SSID><hex>" + hexSsid + L"</hex><name>" + escSsid +
                          L"</name></SSID></SSIDConfig>"
                          L"<connectionType>ESS</connectionType><connectionMode>auto</connectionMode>"
                          L"<MSM><security><authEncryption>"
                          L"<authentication>WPA2PSK</authentication><encryption>AES</encryption>"
                          L"<useOneX>false</useOneX></authEncryption>"
                          L"<sharedKey><keyType>passPhrase</keyType><protected>false</protected>"
                          L"<keyMaterial>" + XmlEscape(optionalPassword) +
                          L"</keyMaterial></sharedKey></security></MSM></WLANProfile>";
                } else {
                    xml = L"<?xml version=\"1.0\"?>"
                          L"<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">"
                          L"<name>" + escSsid + L"</name>"
                          L"<SSIDConfig><SSID><hex>" + hexSsid + L"</hex><name>" + escSsid +
                          L"</name></SSID></SSIDConfig>"
                          L"<connectionType>ESS</connectionType><connectionMode>manual</connectionMode>"
                          L"<MSM><security><authEncryption>"
                          L"<authentication>open</authentication><encryption>none</encryption>"
                          L"<useOneX>false</useOneX></authEncryption></security></MSM></WLANProfile>";
                }
                DWORD reasonCode = 0;
                WlanSetProfile(hClient, &guid, 0, xml.c_str(), nullptr, TRUE, nullptr, &reasonCode);
                useProfile = ssid;
            }

            WLAN_CONNECTION_PARAMETERS params{};
            params.wlanConnectionMode = wlan_connection_mode_profile;
            params.strProfile = useProfile.c_str();
            params.dot11BssType = dot11_BSS_type_any;
            ok = (WlanConnect(hClient, &guid, &params, nullptr) == ERROR_SUCCESS);
        }
        WlanFreeMemory(ifaceList);
    }

    WlanCloseHandle(hClient, nullptr);
    return ok;
}

bool SystemControl::DisconnectWifi() {
    HANDLE hClient = nullptr;
    DWORD curVer = 0;
    if (WlanOpenHandle(2, nullptr, &curVer, &hClient) != ERROR_SUCCESS || !hClient) return false;
    bool ok = false;
    PWLAN_INTERFACE_INFO_LIST ifaceList = nullptr;
    if (WlanEnumInterfaces(hClient, nullptr, &ifaceList) == ERROR_SUCCESS && ifaceList) {
        if (ifaceList->dwNumberOfItems > 0) {
            ok = (WlanDisconnect(hClient, &ifaceList->InterfaceInfo[0].InterfaceGuid, nullptr) ==
                  ERROR_SUCCESS);
        }
        WlanFreeMemory(ifaceList);
    }
    WlanCloseHandle(hClient, nullptr);
    return ok;
}

// ---- 蓝牙 ----

BluetoothStateSnapshot SystemControl::QueryBluetoothState() {
    BluetoothStateSnapshot snap;
    QueryRadioState(wdr::RadioKind::Bluetooth, snap.hasAdapter, snap.radioOn);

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
            dev.connected = (info.fConnected != FALSE);
            dev.remembered = (info.fRemembered != FALSE);
            dev.deviceKind = ClassifyBluetoothDevice(info.ulClassofDevice);
            if (dev.connected) {
                ++snap.connectedCount;
                if (snap.primaryConnectedName.empty()) snap.primaryConnectedName = dev.name;
            }
            snap.devices.push_back(std::move(dev));
        } while (BluetoothFindNextDevice(hFind, &info));
        BluetoothFindDeviceClose(hFind);

        std::sort(snap.devices.begin(), snap.devices.end(),
                  [](const BluetoothDeviceItem& a, const BluetoothDeviceItem& b) {
                      if (a.connected != b.connected) return a.connected > b.connected;
                      return a.name < b.name;
                  });
    }
    return snap;
}

bool SystemControl::SetBluetoothRadioEnabled(bool on) {
    return SetRadioState(wdr::RadioKind::Bluetooth, on);
}

namespace {

HWND FindDesktopListViewHwnd() {
    if (HWND progman = FindWindowW(L"Progman", nullptr)) {
        if (HWND defView = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr)) {
            if (HWND lv = FindWindowExW(defView, nullptr, L"SysListView32", nullptr)) return lv;
        }
    }
    HWND foundLv = nullptr;
    EnumWindows(
        [](HWND top, LPARAM lp) -> BOOL {
            wchar_t cls[32]{};
            if (GetClassNameW(top, cls, ARRAYSIZE(cls)) && wcscmp(cls, L"WorkerW") == 0) {
                if (HWND defView = FindWindowExW(top, nullptr, L"SHELLDLL_DefView", nullptr)) {
                    if (HWND lv = FindWindowExW(defView, nullptr, L"SysListView32", nullptr)) {
                        *reinterpret_cast<HWND*>(lp) = lv;
                        return FALSE;
                    }
                }
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&foundLv));
    return foundLv;
}

}  // namespace

bool SystemControl::AreDesktopIconsVisible() {
    HWND lv = FindDesktopListViewHwnd();
    return !lv || IsWindowVisible(lv) != FALSE;
}

bool SystemControl::SetDesktopIconsVisible(bool visible) {
    HWND lv = FindDesktopListViewHwnd();
    if (!lv) return false;
    ShowWindow(lv, visible ? SW_SHOW : SW_HIDE);
    return true;
}

bool SystemControl::ToggleDesktopIcons() {
    const bool next = !AreDesktopIconsVisible();
    SetDesktopIconsVisible(next);
    return next;
}
