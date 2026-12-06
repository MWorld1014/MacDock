#include "pch.h"

#include "shell/CompatRules.h"

#include <winrt/Windows.Data.Json.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <mutex>

#include "core/Log.h"
#include "core/StringUtil.h"
#include "shell/AppResolver.h"
#include "shell/WorkAreaLogic.h"

namespace {

using winrt::Windows::Data::Json::JsonArray;
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;
using winrt::Windows::Data::Json::JsonValueType;

std::wstring ToLowerTrim(std::wstring s) {
    while (!s.empty() && iswspace(s.front())) s.erase(s.begin());
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        else if (c == L'/') c = L'\\';
    }
    return s;
}

std::wstring ExtractFileNameLower(const std::wstring& pathOrName) {
    const std::wstring low = ToLowerTrim(pathOrName);
    const size_t pos = low.find_last_of(L'\\');
    return (pos == std::wstring::npos) ? low : low.substr(pos + 1);
}

bool MatchClassPattern(const std::wstring& clsLower, const std::wstring& patLower) {
    if (clsLower.empty() || patLower.empty()) return false;
    if (patLower == L"*") return true;
    const bool leadWild = patLower.front() == L'*';
    const bool trailWild = patLower.size() > 1 && patLower.back() == L'*';
    if (leadWild && trailWild) {
        const std::wstring inner = patLower.substr(1, patLower.size() - 2);
        return !inner.empty() && clsLower.find(inner) != std::wstring::npos;
    }
    if (leadWild) {
        const std::wstring suf = patLower.substr(1);
        return clsLower.size() >= suf.size() &&
               clsLower.compare(clsLower.size() - suf.size(), suf.size(), suf) == 0;
    }
    if (trailWild) {
        const std::wstring pre = patLower.substr(0, patLower.size() - 1);
        return clsLower.rfind(pre, 0) == 0;
    }
    return clsLower == patLower;
}

std::vector<CompatRuleEntry> BuiltinDefaultRules() {
    return {
        {L"qq_tim",
         {L"qq.exe", L"tim.exe"},
         {},
         {L"qq", L"tim"},
         /*bypassGenieMin=*/true,
         /*bypassGenieRestore=*/true,
         /*preferScRestore=*/false,
         /*ignoreFloating=*/false},
        {L"wechat_pc",
         {L"weixin.exe", L"wechat.exe"},
         {L"wechatmainwndforpc"},
         {L"wechat"},
         /*bypassGenieMin=*/false,
         /*bypassGenieRestore=*/true,
         /*preferScRestore=*/true,
         /*ignoreFloating=*/false},
        {L"pdd_merchant",
         {L"pddworkbench.exe", L"pddim.exe"},
         {L"mmui::mainwindow"},
         {L"pddworkbench"},
         /*bypassGenieMin=*/false,
         /*bypassGenieRestore=*/true,
         /*preferScRestore=*/true,
         /*ignoreFloating=*/false},
        {L"wps_office",
         {},
         {L"kso*", L"*wps*"},
         {L"wps"},
         /*bypassGenieMin=*/false,
         /*bypassGenieRestore=*/true,
         /*preferScRestore=*/false,
         /*ignoreFloating=*/false},
        {L"feishu_lark",
         {L"feishu.exe", L"lark.exe"},
         {},
         {L"feishu"},
         /*bypassGenieMin=*/false,
         /*bypassGenieRestore=*/true,
         /*preferScRestore=*/false,
         /*ignoreFloating=*/false},
        {L"chatgpt_desktop",
         {L"chatgpt.exe"},
         {},
         {L"chatgpt"},
         /*bypassGenieMin=*/false,
         /*bypassGenieRestore=*/true,
         /*preferScRestore=*/false,
         /*ignoreFloating=*/false},
        {L"tray_helper_ghosts",
         {},
         {L"*wxtrayiconmessagewindowclass*", L"orpheus_trayicon_window"},
         {},
         /*bypassGenieMin=*/true,
         /*bypassGenieRestore=*/true,
         /*preferScRestore=*/false,
         /*ignoreFloating=*/true},
    };
}

std::string SerializeRulesJson(const std::vector<CompatRuleEntry>& rules) {
    JsonObject root;
    root.Insert(L"schemaVersion", JsonValue::CreateNumberValue(1));
    JsonArray arr;
    for (const auto& r : rules) {
        JsonObject item;
        item.Insert(L"id", JsonValue::CreateStringValue(r.id));
        auto toJsonArr = [](const std::vector<std::wstring>& vec) {
            JsonArray a;
            for (const auto& s : vec) a.Append(JsonValue::CreateStringValue(s));
            return a;
        };
        item.Insert(L"exeNames", toJsonArr(r.exeNames));
        item.Insert(L"windowClasses", toJsonArr(r.windowClasses));
        item.Insert(L"appKeys", toJsonArr(r.appKeys));
        item.Insert(L"bypassGenieMinimize", JsonValue::CreateBooleanValue(r.bypassGenieMinimize));
        item.Insert(L"bypassGenieRestore", JsonValue::CreateBooleanValue(r.bypassGenieRestore));
        item.Insert(L"preferScRestore", JsonValue::CreateBooleanValue(r.preferScRestore));
        item.Insert(L"ignoreFloatingWindow", JsonValue::CreateBooleanValue(r.ignoreFloatingWindow));
        arr.Append(item);
    }
    root.Insert(L"rules", arr);
    return Str::ToUtf8(std::wstring(root.Stringify()));
}

bool ParseRulesJson(const std::string& rawUtf8, std::vector<CompatRuleEntry>& outOverlay) {
    outOverlay.clear();
    std::string clean = rawUtf8;
    if (clean.size() >= 3 && static_cast<uint8_t>(clean[0]) == 0xEF &&
        static_cast<uint8_t>(clean[1]) == 0xBB && static_cast<uint8_t>(clean[2]) == 0xBF) {
        clean.erase(0, 3);
    }
    if (clean.size() < 6) return false;

    JsonObject root{nullptr};
    if (!JsonObject::TryParse(Str::FromUtf8(clean), root) || root == nullptr) return false;
    if (!root.HasKey(L"rules")) return false;
    const auto rulesVal = root.Lookup(L"rules");
    if (rulesVal.ValueType() != JsonValueType::Array) return false;

    auto readStrVec = [](const JsonObject& obj, const wchar_t* key) {
        std::vector<std::wstring> out;
        if (!obj.HasKey(key)) return out;
        const auto v = obj.Lookup(key);
        if (v.ValueType() != JsonValueType::Array) return out;
        for (const auto& el : v.GetArray()) {
            if (el.ValueType() == JsonValueType::String) {
                std::wstring s = ToLowerTrim(std::wstring(el.GetString()));
                if (!s.empty()) out.push_back(std::move(s));
            }
        }
        return out;
    };
    auto readBool = [](const JsonObject& obj, const wchar_t* key, bool defVal) {
        if (!obj.HasKey(key)) return defVal;
        const auto v = obj.Lookup(key);
        return v.ValueType() == JsonValueType::Boolean ? v.GetBoolean() : defVal;
    };

    for (const auto& elem : rulesVal.GetArray()) {
        if (elem.ValueType() != JsonValueType::Object) continue;
        const JsonObject item = elem.GetObject();
        CompatRuleEntry e;
        if (item.HasKey(L"id") && item.Lookup(L"id").ValueType() == JsonValueType::String) {
            e.id = ToLowerTrim(std::wstring(item.Lookup(L"id").GetString()));
        }
        e.exeNames = readStrVec(item, L"exeNames");
        e.windowClasses = readStrVec(item, L"windowClasses");
        e.appKeys = readStrVec(item, L"appKeys");
        if (e.exeNames.empty() && e.windowClasses.empty() && e.appKeys.empty()) continue;
        e.bypassGenieMinimize = readBool(item, L"bypassGenieMinimize", false);
        e.bypassGenieRestore = readBool(item, L"bypassGenieRestore", false);
        e.preferScRestore = readBool(item, L"preferScRestore", false);
        e.ignoreFloatingWindow = readBool(item, L"ignoreFloatingWindow", false);
        outOverlay.push_back(std::move(e));
    }
    return true;
}

uint64_t QueryFileMtimeTicks(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return 0;
    return (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
           static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
}

struct State {
    std::mutex mu;
    bool initialized = false;
    std::wstring loadedPath;
    uint64_t lastMtime = 0;
    ULONGLONG lastStatTickMs = 0;
    std::vector<CompatRuleEntry> mergedRules;
};

State& GetState() {
    static State s;
    return s;
}

void ReloadUnderLock(State& st, const std::wstring& filePath) {
    std::vector<CompatRuleEntry> merged = BuiltinDefaultRules();

    uint64_t mtime = QueryFileMtimeTicks(filePath);
    if (mtime == 0) {
        // 首次启动落盘一份可读默认规则表，方便用户直接本地热改覆盖
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(filePath).parent_path(), ec);
        const std::string defaultJson = SerializeRulesJson(merged);
        std::ofstream ofs(std::filesystem::path(filePath), std::ios::binary | std::ios::trunc);
        if (ofs.is_open()) {
            ofs.write(defaultJson.data(), static_cast<std::streamsize>(defaultJson.size()));
            ofs.close();
            mtime = QueryFileMtimeTicks(filePath);
        }
    } else {
        std::ifstream ifs(std::filesystem::path(filePath), std::ios::binary);
        if (ifs.is_open()) {
            const std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            std::vector<CompatRuleEntry> overlay;
            if (ParseRulesJson(raw, overlay)) {
                for (auto& ov : overlay) {
                    bool replaced = false;
                    if (!ov.id.empty()) {
                        for (auto& base : merged) {
                            if (base.id == ov.id) {
                                base = std::move(ov);
                                replaced = true;
                                break;
                            }
                        }
                    }
                    if (!replaced) {
                        merged.push_back(std::move(ov));
                    }
                }
            }
        }
    }

    st.initialized = true;
    st.loadedPath = filePath;
    st.lastMtime = mtime;
    st.lastStatTickMs = GetTickCount64();
    st.mergedRules = std::move(merged);
}

}  // namespace

std::wstring CompatRules::RulesFilePath() {
    return Str::RoamingDataDir() + L"\\compat_rules.json";
}

void CompatRules::EnsureLoaded(bool forceReload) {
    auto& st = GetState();
    std::lock_guard<std::mutex> lk(st.mu);
    const std::wstring path = RulesFilePath();
    const ULONGLONG now = GetTickCount64();
    if (!forceReload && st.initialized && st.loadedPath == path) {
        if ((now - st.lastStatTickMs) < 3000ULL) return;
        st.lastStatTickMs = now;
        const uint64_t curMtime = QueryFileMtimeTicks(path);
        if (curMtime == st.lastMtime && curMtime != 0) return;
    }
    ReloadUnderLock(st, path);
}

bool CompatRules::ApplyRemoteJson(const std::string& utf8Json) {
    std::vector<CompatRuleEntry> parsed;
    if (!ParseRulesJson(utf8Json, parsed)) return false;

    const std::wstring path = RulesFilePath();
    const std::wstring tmpPath = path + L".tmp";
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    {
        std::ofstream ofs(std::filesystem::path(tmpPath), std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs.write(utf8Json.data(), static_cast<std::streamsize>(utf8Json.size()));
        if (!ofs.good()) return false;
    }
    if (!MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    EnsureLoaded(true);
    return true;
}

CompatDecision CompatRules::Evaluate(const std::wstring& exeNameOrPath,
                                     const std::wstring& windowClass,
                                     const std::wstring& appKey) {
    EnsureLoaded(false);
    const std::wstring exeLow = ExtractFileNameLower(exeNameOrPath);
    const std::wstring clsLow = ToLowerTrim(windowClass);
    const std::wstring keyLow = appKey.empty()
                                    ? (exeLow.empty() ? std::wstring{} : AppResolver::CanonicalAppKey(exeLow))
                                    : ToLowerTrim(appKey);

    CompatDecision out{};
    auto& st = GetState();
    std::lock_guard<std::mutex> lk(st.mu);
    for (const auto& r : st.mergedRules) {
        bool hit = false;
        if (!exeLow.empty()) {
            for (const auto& ex : r.exeNames) {
                if (exeLow == ex) {
                    hit = true;
                    break;
                }
            }
        }
        if (!hit && !clsLow.empty()) {
            for (const auto& pat : r.windowClasses) {
                if (MatchClassPattern(clsLow, pat)) {
                    hit = true;
                    break;
                }
            }
        }
        if (!hit && !keyLow.empty()) {
            for (const auto& ak : r.appKeys) {
                if (keyLow == ak) {
                    hit = true;
                    break;
                }
            }
        }
        if (hit) {
            out.matched = true;
            out.bypassGenieMinimize = out.bypassGenieMinimize || r.bypassGenieMinimize;
            out.bypassGenieRestore = out.bypassGenieRestore || r.bypassGenieRestore;
            out.preferScRestore = out.preferScRestore || r.preferScRestore;
            out.ignoreFloatingWindow = out.ignoreFloatingWindow || r.ignoreFloatingWindow;
        }
    }
    return out;
}

CompatDecision CompatRules::EvaluateHwnd(HWND hwnd, const std::wstring& appKey) {
    if (!hwnd || !IsWindow(hwnd)) return {};
    wchar_t cls[96]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    std::wstring exeName;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != 0) {
        exeName = workarea_logic::QueryProcessExeNameSafe(pid);
    }
    return Evaluate(exeName, cls, appKey);
}

void CompatRules::ResetForTesting() {
    auto& st = GetState();
    std::lock_guard<std::mutex> lk(st.mu);
    st.initialized = false;
    st.loadedPath.clear();
    st.lastMtime = 0;
    st.lastStatTickMs = 0;
    st.mergedRules.clear();
}
