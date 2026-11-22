#pragma once

#include <algorithm>
#include <string>
#include <unordered_set>
#include <vector>

// 纯逻辑状态机（无 UI/WinRT 依赖，便于单元测试）：
// 管理台前调度当前舞台应用集合、分组切换与 Shift+点击多应用同屏合并。
struct StageSelectionLogic {
    std::vector<std::wstring> activeKeys;
    std::vector<std::wstring> recentOrder;

    void SyncRunningKeys(const std::vector<std::wstring>& runningKeys, const std::wstring& foregroundKey) {
        std::unordered_set<std::wstring> alive(runningKeys.begin(), runningKeys.end());

        activeKeys.erase(std::remove_if(activeKeys.begin(), activeKeys.end(),
                                        [&](const std::wstring& k) { return alive.count(k) == 0; }),
                         activeKeys.end());
        recentOrder.erase(std::remove_if(recentOrder.begin(), recentOrder.end(),
                                         [&](const std::wstring& k) { return alive.count(k) == 0; }),
                          recentOrder.end());

        for (const auto& k : runningKeys) {
            if (std::find(recentOrder.begin(), recentOrder.end(), k) == recentOrder.end()) {
                recentOrder.push_back(k);
            }
        }

        if (!foregroundKey.empty() && alive.count(foregroundKey) > 0) {
            if (!IsActive(foregroundKey)) {
                ActivateGroup(foregroundKey, false);
            }
        } else if (activeKeys.empty() && !recentOrder.empty()) {
            activeKeys.push_back(recentOrder.front());
        }
    }

    void ActivateGroup(const std::wstring& targetKey, bool merge) {
        if (targetKey.empty()) return;
        if (merge) {
            if (!IsActive(targetKey)) activeKeys.push_back(targetKey);
        } else {
            activeKeys.clear();
            activeKeys.push_back(targetKey);
        }
        recentOrder.erase(std::remove(recentOrder.begin(), recentOrder.end(), targetKey), recentOrder.end());
        recentOrder.insert(recentOrder.begin(), targetKey);
    }

    bool IsActive(const std::wstring& key) const {
        return std::find(activeKeys.begin(), activeKeys.end(), key) != activeKeys.end();
    }

    std::vector<std::wstring> InactiveGroups(int maxGroups) const {
        std::vector<std::wstring> out;
        const int limit = std::clamp(maxGroups, 1, 8);
        for (const auto& k : recentOrder) {
            if (!IsActive(k)) {
                out.push_back(k);
                if (static_cast<int>(out.size()) >= limit) break;
            }
        }
        return out;
    }
};
