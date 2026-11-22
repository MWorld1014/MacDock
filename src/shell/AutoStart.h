#pragma once

namespace AutoStart {

// 查询当前用户是否已配置开机自启（HKCU\Software\Microsoft\Windows\CurrentVersion\Run）。
bool IsEnabled();

// 开启或关闭开机自动启动，返回操作是否成功。
bool SetEnabled(bool enable);

}  // namespace AutoStart
