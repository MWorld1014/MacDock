#pragma once

#include <windows.h>

#include <cwctype>
#include <filesystem>
#include <string>
#include <vector>

namespace game_logic {

inline std::wstring NormalizeLowerCopy(std::wstring s) {
    for (wchar_t& ch : s) {
        ch = static_cast<wchar_t>(towlower(ch));
    }
    return s;
}

inline std::wstring ExtractFileNameLower(const std::wstring& pathOrName) {
    if (pathOrName.empty()) return {};
    const size_t pos = pathOrName.find_last_of(L"\\/");
    return NormalizeLowerCopy((pos == std::wstring::npos) ? pathOrName : pathOrName.substr(pos + 1));
}

// 识别已知 PC 竞技/大型游戏核心渲染窗口类（多采用 WS_POPUP 无标题栏，遭反作弊剥离权限）
inline bool IsKnownGameWindowClass(const wchar_t* cls) {
    if (!cls || !cls[0]) return false;
    return wcscmp(cls, L"RiotWindowClass") == 0;
}

// 判定是否为英雄联盟（League of Legends）实际对局游戏窗口进程
inline bool IsLolGameExecutable(const std::wstring& exePathOrName) {
    return ExtractFileNameLower(exePathOrName) == L"league of legends.exe";
}

// 判定是否为英雄联盟大厅主页/登录客户端进程（兼容国服 TCLS Client.exe 与国际服 LeagueClientUx.exe）
inline bool IsLolClientExecutable(const std::wstring& exePathOrName) {
    const std::wstring low = NormalizeLowerCopy(exePathOrName);
    const std::wstring fn = ExtractFileNameLower(low);
    if (fn == L"leagueclientux.exe" || fn == L"leagueclient.exe") return true;
    if (fn == L"client.exe") {
        return low.find(L"\\tcls\\") != std::wstring::npos ||
               low.find(L"英雄联盟") != std::wstring::npos ||
               low.find(L"league of legends") != std::wstring::npos;
    }
    return false;
}

// 根据窗口类名与进程名综合判定是否属于英雄联盟对局窗口
inline bool IsLolGameWindowOrExe(const wchar_t* cls, const std::wstring& exePathOrName) {
    if (cls && wcscmp(cls, L"RiotWindowClass") == 0) return true;
    return IsLolGameExecutable(exePathOrName);
}

// 反作弊（Tencent ACE / Riot Vanguard）剥离进程路径仅余裸文件名 "League of Legends.exe" 时，
// 通过同机已获得的客户端进程路径（如 ...\LeagueClient\LeagueClientUx.exe 或 ...\TCLS\Client.exe）
// 推导出候选的对局程序完整路径（..\Game\League of Legends.exe / Game\League of Legends.exe）
inline std::vector<std::wstring> BuildSiblingLolGameExeCandidates(const std::wstring& clientExePath) {
    std::vector<std::wstring> out;
    if (clientExePath.empty()) return out;
    const size_t sl = clientExePath.find_last_of(L"\\/");
    if (sl == std::wstring::npos) return out;
    const std::wstring clientDir = clientExePath.substr(0, sl);
    out.push_back(clientDir + L"\\Game\\League of Legends.exe");
    const size_t parentSl = clientDir.find_last_of(L"\\/");
    if (parentSl != std::wstring::npos) {
        const std::wstring rootDir = clientDir.substr(0, parentSl);
        out.push_back(rootDir + L"\\Game\\League of Legends.exe");
        out.push_back(rootDir + L"\\League of Legends.exe");
    }
    out.push_back(clientDir + L"\\League of Legends.exe");
    return out;
}

// 解析英雄联盟同级客户端图标备用路径（当 LeagueClientUx.exe 无内嵌图标时回退同目录 LeagueClient.exe）
inline std::vector<std::wstring> BuildSiblingLolClientIconCandidates(const std::wstring& clientUxExePath) {
    std::vector<std::wstring> out;
    if (clientUxExePath.empty()) return out;
    const size_t sl = clientUxExePath.find_last_of(L"\\/");
    if (sl == std::wstring::npos) return out;
    const std::wstring dir = clientUxExePath.substr(0, sl);
    out.push_back(dir + L"\\LeagueClient.exe");
    const size_t parentSl = dir.find_last_of(L"\\/");
    if (parentSl != std::wstring::npos) {
        const std::wstring root = dir.substr(0, parentSl);
        out.push_back(root + L"\\LeagueClient\\LeagueClient.exe");
        out.push_back(root + L"\\Game\\League of Legends.exe");
    }
    return out;
}

}  // namespace game_logic
