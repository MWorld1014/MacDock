#include "pch.h"

#include "core/Log.h"
#include "shell/AutoStart.h"

namespace {

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kValueName[] = L"MacDock";

std::wstring CurrentExeQuoted() {
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, ARRAYSIZE(buf));
    if (len == 0 || len >= ARRAYSIZE(buf)) return {};
    return L"\"" + std::wstring(buf, len) + L"\"";
}

}  // namespace

bool AutoStart::IsEnabled() {
    wchar_t val[MAX_PATH * 2]{};
    DWORD bytes = sizeof(val);
    const LSTATUS st = RegGetValueW(HKEY_CURRENT_USER, kRunKey, kValueName, RRF_RT_REG_SZ, nullptr,
                                    val, &bytes);
    return st == ERROR_SUCCESS && val[0] != L'\0';
}

bool AutoStart::SetEnabled(bool enable) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                        nullptr) != ERROR_SUCCESS ||
        !key) {
        LOG(L"AutoStart: failed to open Run key");
        return false;
    }

    bool ok = false;
    if (enable) {
        const std::wstring cmd = CurrentExeQuoted();
        if (!cmd.empty()) {
            const DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
            ok = RegSetValueExW(key, kValueName, 0, REG_SZ,
                                reinterpret_cast<const BYTE*>(cmd.c_str()), bytes) == ERROR_SUCCESS;
        }
    } else {
        const LSTATUS st = RegDeleteValueW(key, kValueName);
        ok = (st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND);
    }

    RegCloseKey(key);
    return ok;
}
