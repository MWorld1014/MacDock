#pragma once

namespace AutoStart {

// 查询当前用户是否已配置开机自启（优先校验 \MacDockAutoStart 计划任务，回退校验 HKCU Run 及 StartupApproved 状态）。
bool IsEnabled(bool forceRefresh = false);

// 开启或关闭开机自动启动，返回操作是否成功。
bool SetEnabled(bool enable);

}  // namespace AutoStart
