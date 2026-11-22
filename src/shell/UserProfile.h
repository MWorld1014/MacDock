#pragma once

#include <string>

#include "shell/IconExtractor.h"

struct UserAccountProfile {
    std::wstring displayName = L"Admin";
    std::wstring avatarPath;
    IconBitmap avatarBitmap;
};

namespace UserProfile {
// 读取当前 Windows 登录账户的显示名与真实头像位图（优先从系统 AccountPicture\<SID> 注册表获取高清头像）。
UserAccountProfile LoadCurrentUser();
}  // namespace UserProfile
