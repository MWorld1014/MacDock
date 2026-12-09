#include "pch.h"

#include "core/Log.h"
#include "core/StringUtil.h"
#include "shell/StartMenuShortcut.h"

namespace start_menu_shortcut {
namespace {

constexpr wchar_t kDescription[] = L"打开 MacDock 偏好设置";

std::wstring SelfExePath() {
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0 || n >= buf.size()) return {};
    buf.resize(n);
    return buf;
}

bool LoadShortcut(const std::wstring& path, std::wstring& target, std::wstring& args,
                  std::wstring& desc) {
    winrt::com_ptr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, link.put_void()))) {
        return false;
    }
    winrt::com_ptr<IPersistFile> file;
    if (FAILED(link->QueryInterface(IID_PPV_ARGS(file.put())))) return false;
    if (FAILED(file->Load(path.c_str(), STGM_READ))) return false;
    wchar_t t[4096]{};
    if (FAILED(link->GetPath(t, static_cast<int>(ARRAYSIZE(t)), nullptr, 0))) return false;
    target = t;
    wchar_t a[1024]{};
    link->GetArguments(a, static_cast<int>(ARRAYSIZE(a)));
    args = a;
    wchar_t d[512]{};
    link->GetDescription(d, static_cast<int>(ARRAYSIZE(d)));
    desc = d;
    return true;
}

// 判断一个同名快捷方式是否由本程序创建：参数必须一致，且描述或目标程序名对得上。
// 这样既能修正旧安装路径留下的 .lnk，也不会覆盖用户自建的同名项。
bool IsOurs(const std::wstring& target, const std::wstring& args, const std::wstring& desc) {
    if (args != kArguments) return false;
    if (desc == kDescription) return true;
    const wchar_t* fileName = PathFindFileNameW(target.c_str());
    return fileName && _wcsicmp(fileName, L"MacDock.exe") == 0;
}

}  // namespace

std::wstring ShortcutPath() {
    const std::wstring dir = Str::KnownFolder(FOLDERID_Programs);
    if (dir.empty()) return {};
    return dir + L"\\" + kShortcutFileName;
}

void Ensure(bool enabled) {
    const std::wstring path = ShortcutPath();
    if (path.empty()) return;

    const bool exists = GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
    std::wstring target, args, desc;
    const bool ours = exists && LoadShortcut(path, target, args, desc) && IsOurs(target, args, desc);

    if (!enabled) {
        if (ours && !DeleteFileW(path.c_str())) {
            LOG(L"Start menu settings shortcut not removable: %s", path.c_str());
        }
        return;
    }

    const std::wstring self = SelfExePath();
    if (self.empty()) return;
    // 已正确指向本程序：不必重写，避免每次启动多做一次磁盘写。
    if (ours && _wcsicmp(target.c_str(), self.c_str()) == 0) return;
    // 同名项指向别处：视为用户自建，绝不覆盖。
    if (exists && !ours) return;

    SHCreateDirectoryExW(nullptr, Str::KnownFolder(FOLDERID_Programs).c_str(), nullptr);

    winrt::com_ptr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, link.put_void()))) {
        LOG(L"Start menu settings shortcut: CoCreateInstance failed.");
        return;
    }
    link->SetPath(self.c_str());
    link->SetArguments(kArguments);
    link->SetDescription(kDescription);
    link->SetIconLocation(self.c_str(), 0);

    winrt::com_ptr<IPersistFile> file;
    if (FAILED(link->QueryInterface(IID_PPV_ARGS(file.put()))) ||
        FAILED(file->Save(path.c_str(), TRUE))) {
        LOG(L"Start menu settings shortcut not saved: %s", path.c_str());
        return;
    }
    LOG(L"Start menu settings shortcut created: %s", path.c_str());
}

void Remove() { Ensure(false); }

}  // namespace start_menu_shortcut