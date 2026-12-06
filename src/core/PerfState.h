#pragma once

#include <atomic>
#include <cstdint>

namespace perf_state {

// 三级节流状态机（交互满帧态 / 静默零空转态 / 锁屏与全屏游戏后台冻结态）
enum class PowerTier : uint8_t {
    Interactive = 0,       // 交互态：鼠标悬停或弹簧动画播放中，跑满原生 60~240Hz，后台轮询主动让路
    SilentIdle = 1,        // 静默态：桌面静止无动画，主循环挂起于 MsgWaitForMultipleObjectsEx（CPU ~0.0%）
    FrozenBackground = 2,  // 冻结态：系统锁屏或全屏独占游戏进行中，冻结顶栏/小组件/收纳筐与重型遥测采样
};

inline std::atomic<bool>& UiAnimatingFlag() {
    static std::atomic<bool> s_animating{false};
    return s_animating;
}

inline std::atomic<bool>& SessionLockedFlag() {
    static std::atomic<bool> s_locked{false};
    return s_locked;
}

inline std::atomic<bool>& FullscreenOrGameFlag() {
    static std::atomic<bool> s_fullscreenOrGame{false};
    return s_fullscreenOrGame;
}

inline std::atomic<bool>& PowerSaverFlag() {
    static std::atomic<bool> s_powerSaver{false};
    return s_powerSaver;
}

inline void SetUiAnimating(bool active) {
    UiAnimatingFlag().store(active, std::memory_order_relaxed);
}

inline bool IsUiAnimating() {
    return UiAnimatingFlag().load(std::memory_order_relaxed);
}

inline void SetSessionLocked(bool locked) {
    SessionLockedFlag().store(locked, std::memory_order_relaxed);
}

inline bool IsSessionLocked() {
    return SessionLockedFlag().load(std::memory_order_relaxed);
}

inline void SetFullscreenOrGameActive(bool active) {
    FullscreenOrGameFlag().store(active, std::memory_order_relaxed);
}

inline bool IsFullscreenOrGameActive() {
    return FullscreenOrGameFlag().load(std::memory_order_relaxed);
}

inline void SetPowerSaverActive(bool active) {
    PowerSaverFlag().store(active, std::memory_order_relaxed);
}

inline bool IsPowerSaverActive() {
    return PowerSaverFlag().load(std::memory_order_relaxed);
}

inline PowerTier CurrentPowerTier() {
    if (IsSessionLocked() || IsFullscreenOrGameActive()) {
        return PowerTier::FrozenBackground;
    }
    if (IsUiAnimating()) {
        return PowerTier::Interactive;
    }
    return PowerTier::SilentIdle;
}

// 顶栏时钟/输入法/网速、小组件与桌面收纳筐后台定时器节流判定
inline bool ShouldSkipBackgroundTick() {
    return IsUiAnimating() || IsSessionLocked() || IsFullscreenOrGameActive();
}

// 重型硬件遥测（独显功耗/温度/进程级连接流量排行）暂停判定：覆盖锁屏、全屏游戏与系统省电模式
inline bool ShouldSkipHeavyTelemetry() {
    return IsSessionLocked() || IsFullscreenOrGameActive() || IsPowerSaverActive();
}

}  // namespace perf_state
