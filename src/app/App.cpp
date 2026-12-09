#include "pch.h"

#include "app/App.h"
#include "app/Config.h"
#include "core/Log.h"
#include "core/PerfState.h"
#include "core/StringUtil.h"
#include "shell/IconCache.h"

int App::Run(HINSTANCE hInst) {
    Log::Init(Str::LocalDataDir() + L"\\logs");
    IconCache::Init(Str::LocalDataDir() + L"\\cache");
    LOG(L"MacDock starting...");

    m_clock.Initialize();
    const DockConfig cfg = DockConfig::LoadOrCreateDefault();
    m_dock.Create(hInst, cfg, [this]() { m_animating = true; });
    // 首启 / 升级后自动浮现 5 步新手引导（按 onboardingSeenVersion 判定；跳过/完成后写回当前版本）。
    m_dock.ShowOnboardingIfNeeded();

    double lastTime = m_clock.Now();
    MSG msg{};

    // 轻量动画脉冲性能遥测（0 额外系统调用，仅在连续动画 >= 12 帧结束后每 5 秒最多输出 1 行摘要至 macdock.log）
    struct PerfBurst {
        bool active = false;
        double startSec = 0.0;
        double lastLogSec = -10.0;
        double lastSlowMsgLogSec = -10.0;
        int frames = 0;
        int slow20 = 0;
        int timeouts = 0;
        int fallbacks = 0;
        int timerPaced = 0;
        double maxFrameMs = 0.0;
        double maxPumpMs = 0.0;
        double maxStepMs = 0.0;
        double maxFlushMs = 0.0;
        double maxWaitMs = 0.0;

        void Reset(double nowSec) {
            active = true;
            startSec = nowSec;
            frames = 0;
            slow20 = 0;
            timeouts = 0;
            fallbacks = 0;
            timerPaced = 0;
            maxFrameMs = 0.0;
            maxPumpMs = 0.0;
            maxStepMs = 0.0;
            maxFlushMs = 0.0;
            maxWaitMs = 0.0;
        }

        void NoteSlowMsg(double nowSec, const MSG& m, double durMs) {
            if ((nowSec - lastSlowMsgLogSec) < 2.0) return;
            lastSlowMsgLogSec = nowSec;
            wchar_t cls[64]{};
            if (m.hwnd) GetClassNameW(m.hwnd, cls, ARRAYSIZE(cls));
            LOG(L"SlowMsg: cls=%s msg=0x%04X wp=0x%IX lp=0x%IX dur=%.1fms",
                cls[0] ? cls : L"(null)", m.message, static_cast<size_t>(m.wParam),
                static_cast<size_t>(m.lParam), durMs);
        }

        void FlushLogIfReady(double nowSec, int targetHz) {
            if (!active) return;
            active = false;
            if (frames < 12) return;
            const double dur = std::max(0.001, nowSec - startSec);
            if ((nowSec - lastLogSec) < 5.0) return;
            lastLogSec = nowSec;
            const double avgFps = static_cast<double>(frames) / dur;
            LOG(L"FramePerf: frames=%d avgFps=%.1f targetHz=%d maxFrameMs=%.1f maxStepMs=%.1f maxPumpMs=%.1f "
                L"maxFlushMs=%.1f maxWaitMs=%.1f slow20=%d timeouts=%d fallback=%d timerPaced=%d",
                frames, avgFps, targetHz, maxFrameMs, maxStepMs, maxPumpMs, maxFlushMs, maxWaitMs, slow20,
                timeouts, fallbacks, timerPaced);
        }
    } perf;

    // 仅排空 >= WM_USER 的消息（含 CoreMessaging DispatcherQueue 隐式提交消息），
    // 确保本帧 Composition 改动在 VSync 截止前送达 DWM，同时绝不夹带 WM_TIMER / WM_PAINT / WM_MOUSEMOVE 抢占帧预算！
    auto flushCompositionCommit = [&]() {
        for (int i = 0; i < 16; ++i) {
            if (!PeekMessageW(&msg, nullptr, WM_USER, 0xFFFF, PM_REMOVE)) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    };

    // 动画态受限消息泵：单帧最多派发 32 条或 2.5ms，并合并同窗口连续 WM_MOUSEMOVE（1000Hz 高回报率鼠标零阻塞）
    auto pumpActiveMessages = [&](double startSec) -> bool {
        for (int dispatched = 0; dispatched < 32; ++dispatched) {
            if (!PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) break;
            if (msg.message == WM_QUIT) return false;
            if (msg.message == WM_MOUSEMOVE) {
                MSG peekNext{};
                if (PeekMessageW(&peekNext, msg.hwnd, WM_MOUSEMOVE, WM_MOUSEMOVE, PM_NOREMOVE)) {
                    continue;
                }
            }
            const double mStart = m_clock.Now();
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            const double mEnd = m_clock.Now();
            const double mDurMs = (mEnd - mStart) * 1000.0;
            if (mDurMs >= 15.0) {
                perf.NoteSlowMsg(mEnd, msg, mDurMs);
            }
            if (dispatched >= 4 && (mEnd - startSec) >= 0.0025) {
                break;
            }
        }
        return true;
    };

    while (true) {
        if (m_animating) {
            perf_state::SetUiAnimating(true);
            const double frameStart = m_clock.Now();
            if (!perf.active) {
                perf.Reset(frameStart);
                m_clock.ResetBurstDeadline(frameStart);
            }
            m_clock.TouchBoostActivity(frameStart);

            if (!pumpActiveMessages(frameStart)) {
                perf_state::SetUiAnimating(false);
                m_clock.SetHighRefreshBoost(false);
                return static_cast<int>(msg.wParam);
            }
            const double afterPump = m_clock.Now();

            // 钳制 dt（最多 50ms），避免调试断点或系统休眠恢复后物理积分突变。
            const float dt = static_cast<float>(std::clamp(afterPump - lastTime, 0.0001, 0.050));
            lastTime = afterPump;

            m_animating = m_dock.Step(dt);
            const double afterStep = m_clock.Now();

            flushCompositionCommit();
            const double afterFlush = m_clock.Now();

            FrameClock::WaitResult wr{};
            if (m_animating) {
                wr = m_clock.WaitForNextFrame();
            }
            const double afterWait = m_clock.Now();

            const double pumpMs = (afterPump - frameStart) * 1000.0;
            const double stepMs = (afterStep - afterPump) * 1000.0;
            const double flushMs = (afterFlush - afterStep) * 1000.0;
            const double waitMs = (afterWait - afterFlush) * 1000.0;
            const double frameMs = (afterWait - frameStart) * 1000.0;
            ++perf.frames;
            if (frameMs > 20.0) ++perf.slow20;
            if (wr.timedOut) ++perf.timeouts;
            if (wr.usedFallback) ++perf.fallbacks;
            if (wr.usedTimerPacing) ++perf.timerPaced;
            if (pumpMs > perf.maxPumpMs) perf.maxPumpMs = pumpMs;
            if (stepMs > perf.maxStepMs) perf.maxStepMs = stepMs;
            if (flushMs > perf.maxFlushMs) perf.maxFlushMs = flushMs;
            if (waitMs > perf.maxWaitMs) perf.maxWaitMs = waitMs;
            if (frameMs > perf.maxFrameMs) perf.maxFrameMs = frameMs;

            if (!m_animating) {
                perf_state::SetUiAnimating(false);
                perf.FlushLogIfReady(afterWait, m_clock.TargetRefreshHz());
            }
        } else {
            perf_state::SetUiAnimating(false);
            const double idleNow = m_clock.Now();
            perf.FlushLogIfReady(idleNow, m_clock.TargetRefreshHz());
            m_clock.ReleaseBoostIfIdle(idleNow);
            // 所有弹簧均已静止：阻塞在消息队列与 GPU 设备移除事件上（仅在 2s 高刷冷却期内带超时以平滑释放 Boost），空载 CPU 占用 0%。
            HANDLE devEvent = m_dock.DeviceRemovedEvent();
            if (devEvent) {
                const DWORD waitTimeout = m_clock.RemainingBoostHoldMs(idleNow);
                const DWORD waitRes = MsgWaitForMultipleObjectsEx(
                    1, &devEvent, waitTimeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                if (waitRes == WAIT_TIMEOUT) {
                    m_clock.ReleaseBoostIfIdle(m_clock.Now());
                    lastTime = m_clock.Now();
                    continue;
                }
                if (waitRes == WAIT_FAILED) {
                    Sleep(16);
                    lastTime = m_clock.Now();
                    continue;
                }
                if (waitRes == WAIT_OBJECT_0) {
                    ResetEvent(devEvent);
                    m_dock.HandleDeviceLost();
                    lastTime = m_clock.Now();
                    continue;
                }
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    if (msg.message == WM_QUIT) {
                        m_clock.SetHighRefreshBoost(false);
                        return static_cast<int>(msg.wParam);
                    }
                    if (msg.message == WM_MOUSEMOVE) {
                        MSG peekNext{};
                        if (PeekMessageW(&peekNext, msg.hwnd, WM_MOUSEMOVE, WM_MOUSEMOVE, PM_NOREMOVE)) {
                            continue;
                        }
                    }
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                    // 一旦唤醒动画，立刻跳出空闲排空进入首帧渲染，绝不被后续排队的后台定时器阻塞首帧！
                    if (m_animating) break;
                }
            } else {
                const BOOL res = GetMessageW(&msg, nullptr, 0, 0);
                if (res <= 0) {
                    m_clock.SetHighRefreshBoost(false);
                    return res == 0 ? static_cast<int>(msg.wParam) : 1;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }

            lastTime = m_clock.Now();
            if (m_animating) {
                // 唤醒瞬间立即保持高刷时钟并推进首帧 + 同步提交至 DWM，杜绝首帧滞后与双步抖动
                perf_state::SetUiAnimating(true);
                perf.Reset(lastTime);
                m_clock.ResetBurstDeadline(lastTime);
                m_clock.TouchBoostActivity(lastTime);
                m_animating = m_dock.Step(1.0f / 240.0f);
                flushCompositionCommit();
                if (m_animating) {
                    m_clock.WaitForNextFrame();
                } else {
                    perf_state::SetUiAnimating(false);
                }
            }
        }
    }
}
