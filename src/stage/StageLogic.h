#pragma once

#include <algorithm>
#include <cstdint>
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

// 台前调度拖放悬停切换状态机（纯逻辑，便于单元测试）：
// • 拖着文件/内容悬停在某张卡片上满 delayMs 后触发切换到该应用窗口
// • 切换完成后立即屏蔽原槽位新冒出的旧应用 key，避免光标未移开时来回乒乓切换
// • 移到另一张卡片或离开卡片区域后自动解除屏蔽
struct StageDragHoverLogic {
    static constexpr uint64_t kDefaultSwitchDelayMs = 420;
    static constexpr uint64_t kDefaultCooldownMs = 650;

    std::wstring hoverKey;
    uint64_t hoverStartMs = 0;
    std::wstring blockedKey;
    uint64_t cooldownUntilMs = 0;

    void Reset() {
        hoverKey.clear();
        hoverStartMs = 0;
        blockedKey.clear();
        cooldownUntilMs = 0;
    }

    std::wstring Update(const std::wstring& hitKey, uint64_t nowMs,
                        uint64_t delayMs = kDefaultSwitchDelayMs) {
        if (hitKey.empty()) {
            hoverKey.clear();
            hoverStartMs = 0;
            blockedKey.clear();
            return {};
        }

        if (!blockedKey.empty()) {
            if (hitKey == blockedKey) {
                hoverKey.clear();
                hoverStartMs = 0;
                return {};
            }
            blockedKey.clear();
        }

        if (nowMs < cooldownUntilMs) {
            hoverKey.clear();
            hoverStartMs = 0;
            return {};
        }

        if (hitKey != hoverKey) {
            hoverKey = hitKey;
            hoverStartMs = nowMs;
            return {};
        }

        if (nowMs >= hoverStartMs && (nowMs - hoverStartMs) >= delayMs) {
            std::wstring triggered = hoverKey;
            hoverKey.clear();
            hoverStartMs = 0;
            return triggered;
        }
        return {};
    }

    void MarkSwitched(const std::wstring& replacementKeyUnderCursor, uint64_t nowMs,
                      uint64_t cooldownMs = kDefaultCooldownMs) {
        hoverKey.clear();
        hoverStartMs = 0;
        blockedKey = replacementKeyUnderCursor;
        cooldownUntilMs = nowMs + cooldownMs;
    }

    float Progress(uint64_t nowMs, uint64_t delayMs = kDefaultSwitchDelayMs) const {
        if (hoverKey.empty() || delayMs == 0 || nowMs < hoverStartMs) return 0.0f;
        const uint64_t elapsed = nowMs - hoverStartMs;
        if (elapsed >= delayMs) return 1.0f;
        return static_cast<float>(elapsed) / static_cast<float>(delayMs);
    }
};
