#pragma once

#include <string>
#include <string_view>

// 开始菜单「MacDock 偏好设置」快捷方式：给偏好设置提供一个不依赖 Dock / 菜单栏的系统级入口。
// 启动台会扫描开始菜单里的 .lnk，因此这个快捷方式也会自动出现在启动台列表中。
namespace start_menu_shortcut {

inline constexpr const wchar_t* kShortcutFileName = L"MacDock 偏好设置.lnk";
inline constexpr const wchar_t* kArguments = L"--settings";
inline constexpr const wchar_t* kOpenSettingsMessageName = L"MacDockOpenSettingsMessage";
inline constexpr const wchar_t* kOpenSettingsEnvVar = L"MACDOCK_OPEN_SETTINGS";

// 命令行是否要求直接打开偏好设置（--settings）。纯函数，便于单元测试。
inline bool IsOpenSettingsCommandLine(std::wstring_view cmdLine) {
    return cmdLine.find(L"--settings") != std::wstring_view::npos;
}

// 快捷方式完整路径（%APPDATA%\Microsoft\Windows\Start Menu\Programs\MacDock 偏好设置.lnk）。
std::wstring ShortcutPath();

// 创建或修正快捷方式；enabled=false 时删除本程序创建的那一个。
// 只覆盖「目标为本程序且参数为 --settings」的同名项，绝不覆盖用户自建的同名快捷方式。
void Ensure(bool enabled);

// 删除本程序创建的快捷方式（若同名项指向别处则保留）。
void Remove();

}  // namespace start_menu_shortcut