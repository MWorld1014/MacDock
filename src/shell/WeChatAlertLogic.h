#pragma once

#include <cstdint>

namespace wechat_alert_logic {

// 微信托盘真实闪烁检测器（严格区分「免打扰会话静默红点单次变图」与「非免打扰新消息托盘交替闪烁」）：
// • 微信对标记了「消息免打扰」的群聊/联系人收到消息时：不播放提示音、不弹 Toast、不闪任务栏，
//   仅将托盘图标静态替换为带小红点的单帧图标（哈希仅发生 1 次单向变化 H0 -> H1，之后保持静止）。
// • 微信对允许提醒的会话（或群内 @我）收到消息时：托盘图标以 ~450ms 周期在两帧之间往复闪烁（Ha <-> Hb），
//   短时间窗口内会出现 >= 3 次哈希跳变且伴随历史帧重现（往复交替）。
struct TrayFlashDetector {
    uint64_t lastHash = 0;
    uint64_t prevHash = 0;
    uint64_t windowStartMs = 0;
    uint64_t lastEdgeMs = 0;
    uint64_t lastAlertMs = 0;
    int edgeCount = 0;
    bool sawAlternation = false;
    bool baselineReady = false;

    void Reset() {
        lastHash = 0;
        prevHash = 0;
        windowStartMs = 0;
        lastEdgeMs = 0;
        lastAlertMs = 0;
        edgeCount = 0;
        sawAlternation = false;
        baselineReady = false;
    }

    // 微信处于前台时仅刷新基线并清空闪烁累计，不触发提醒
    void SyncForegroundBaseline(uint64_t hash) {
        if (hash != 0) {
            lastHash = hash;
            prevHash = 0;
            baselineReady = true;
        }
        edgeCount = 0;
        sawAlternation = false;
        windowStartMs = 0;
        lastEdgeMs = 0;
    }

    // 后台采样一次托盘快照哈希；仅当确认发生真实高频往复闪烁（连续 >=3 次跳变、相邻跳变间隔 <= maxEdgeGapMs 且出现交替帧）时返回 true
    bool ObserveBackgroundHash(uint64_t hash, uint64_t nowMs, uint64_t windowMs = 4800,
                               uint64_t cooldownMs = 3600, uint64_t maxEdgeGapMs = 1800) {
        if (hash == 0) return false;
        if (!baselineReady || lastHash == 0) {
            lastHash = hash;
            prevHash = 0;
            baselineReady = true;
            return false;
        }
        if (hash == lastHash) {
            if (edgeCount > 0 &&
                ((nowMs > lastEdgeMs && (nowMs - lastEdgeMs) > maxEdgeGapMs) ||
                 (nowMs > windowStartMs && (nowMs - windowStartMs) > windowMs))) {
                edgeCount = 0;
                sawAlternation = false;
                prevHash = 0;
            }
            return false;
        }

        // 检测到托盘图标像素哈希跳变：若距上次跳变已超过 maxEdgeGapMs，说明前一次是孤立静态红点变化而非连续闪烁
        const bool staleSequence =
            (edgeCount == 0) ||
            (nowMs > lastEdgeMs && (nowMs - lastEdgeMs) > maxEdgeGapMs) ||
            (nowMs > windowStartMs && (nowMs - windowStartMs) > windowMs);
        if (staleSequence) {
            windowStartMs = nowMs;
            lastEdgeMs = nowMs;
            edgeCount = 1;
            sawAlternation = false;
        } else {
            lastEdgeMs = nowMs;
            ++edgeCount;
            if (hash == prevHash) {
                sawAlternation = true;
            }
        }
        prevHash = lastHash;
        lastHash = hash;

        if (edgeCount >= 3 && sawAlternation) {
            edgeCount = 0;
            sawAlternation = false;
            windowStartMs = nowMs;
            if (lastAlertMs == 0 || (nowMs >= lastAlertMs && (nowMs - lastAlertMs) >= cooldownMs)) {
                lastAlertMs = nowMs;
                return true;
            }
        }
        return false;
    }
};

struct WeChatSignalInputs {
    bool fgIsWeChat = false;
    int prevTitleBadge = 0;
    int curTitleBadge = 0;
    bool visibleToastPopup = false;   // 仅真实可见的 ToastWnd / WeChatNotifyWndForPC
    bool trayIconFlashing = false;    // 经 TrayFlashDetector 确认的往复闪烁（排除单次免打扰静默红点）
    uint64_t nowMs = 0;
    uint64_t lastNotifyMs = 0;
};

// 纯逻辑判定：严格遵循微信自身提醒策略（仅在标题未读数新增、可见通知横幅弹出或托盘真实闪烁时提醒；隐藏浮窗与单次静默红点绝不误报）
inline bool ShouldTriggerWeChatAlert(const WeChatSignalInputs& in) {
    if (in.fgIsWeChat) return false;
    if (in.lastNotifyMs != 0 && in.nowMs >= in.lastNotifyMs && (in.nowMs - in.lastNotifyMs) <= 1800) {
        return false;
    }
    const bool badgeIncreased = (in.curTitleBadge > in.prevTitleBadge) && (in.curTitleBadge > 0);
    const bool toastAllowed =
        in.visibleToastPopup &&
        (in.lastNotifyMs == 0 || (in.nowMs >= in.lastNotifyMs && (in.nowMs - in.lastNotifyMs) > 4500));
    return badgeIncreased || in.trayIconFlashing || toastAllowed;
}

}  // namespace wechat_alert_logic
