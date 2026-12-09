#include "lock.h"
#include "audio.h"
#include "log.h"

#include <chrono>
#include <cmath>

namespace ac {

namespace {
    using namespace std::chrono;

    // 音量判定容差：0.015 ≈ 1.5%，避免驱动四舍五入导致的无意义重写
    constexpr float kVolumeTolerance = 0.015f;

    // 低于这个值就认为"设备音量是 0"。很多声卡在静音时会把音量报成 0，
    // 那是驱动行为而不是外部篡改，此时不能把目标值写回去，
    // 否则就是 0 <-> 目标值 的无限对冲（上一版 0/55 抖动就是这么来的）。
    constexpr float kSilentEpsilon = 0.004f;

    // 每次写入后等待驱动稳定的时间。
    // 有了变化通知 + "同一个值只纠正一次"的保护，这里不必等太久——
    // 等久了会把"学生拖完滑块到被打回"的时间拉长。
    constexpr int kSettleMs = 150;

    // 锁定期间的巡检间隔（没有变化通知时这就是反应时间）
    constexpr int kLockedIntervalMs = 150;
    constexpr int kFreeIntervalMs   = 600;
    // 静音已生效时的巡检间隔
    constexpr int kMutedIdleMs      = 120;

    int VolumeToPercent(float v) { return static_cast<int>(v * 100.0f + 0.5f); }
}

VolumeLock::~VolumeLock() { Stop(); }

void VolumeLock::Start() {
    if (started_.exchange(true)) return;
    stop_ = false;
    thread_ = std::thread([this]() { Loop(); });
}

void VolumeLock::Stop() {
    if (!started_.exchange(false)) return;
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

void VolumeLock::SetTarget(float volume, bool muted, bool locked, bool applyNow) {
    if (!(volume >= 0.0f)) volume = 0.0f;     // 同时过滤 NaN
    if (volume > 1.0f) volume = 1.0f;
    volume_ = volume;
    muted_  = muted;
    locked_ = locked;
    if (applyNow) pending_ = true;
    LogInfo("目标策略更新: 音量=%d%% 静音=%s 锁定=%s",
            VolumeToPercent(volume), muted ? "是" : "否", locked ? "是" : "否");
}

void VolumeLock::SetLocked(bool locked) {
    locked_ = locked;
    pending_ = true;
}

void VolumeLock::Unlock() {
    locked_ = false;
    pending_ = true;
    LogInfo("目标策略更新: 已解除锁定");
}

AudioState VolumeLock::Sample() const {
    AudioState s;
    s.volume = actVolume_.load();
    s.muted  = actMuted_.load();
    s.ready  = ready_.load();
    return s;
}

std::string VolumeLock::DeviceName() const {
    std::lock_guard<std::mutex> lk(nameMtx_);
    return deviceName_;
}

void VolumeLock::Loop() {
    AudioController audio;
    if (!audio.Init()) {
        LogWarn("锁定线程暂未取得音频设备，将持续重试");
    } else {
        std::lock_guard<std::mutex> lk(nameMtx_);
        deviceName_ = audio.DeviceName();
    }

    auto settleUntil = steady_clock::now();
    auto lastWarnAt  = steady_clock::now() - seconds(60);
    int  fightStreak = 0;

    // 静音策略（本文件最关键的一段）：
    //   1) 优先用"静音标志"表达静音：静音标志生效后不再反复写它，避免无意义的重写。
    //   2) 静音期间**依然守住音量**——学生把滑块拖到 93% 也要拉回目标值，
    //      否则一解除静音就是学生设定的音量，锁定等于没锁。
    //      唯一例外：设备读到的音量就是 0（很多声卡静音时把音量报成 0，
    //      那是驱动行为），此时不写，避免 0 <-> 目标值 无限对冲。
    //   3) 只有当 SetMute 连续下发 6 次仍读不到静音（驱动不支持静音标志）时，
    //      才降级为"音量归零"静音；降级期间会与外部软件抢音量，如实计入冲突次数。
    bool muteFallback = false;
    int  muteFails = 0;
    bool fallbackLogged = false;
    auto nextMuteCheck = steady_clock::now();
    fallback_ = false;

    // 同一个"外部写进来的值"只纠正一次。
    // 这样既能保证学生每次拖动都被打回目标值，又不会和下面两类东西形成无限对冲：
    //   · 步进声卡（目标 55% 只能表示成 50%，写多少次读回来都是 50%）
    //   · 周期性写同一个值的第三方软件（每 3 秒写一次 50%，我们也只纠正一次）
    float lastHandled = -1.0f;
    auto shouldCorrect = [&](float actual, float aim) -> bool {
        if (std::fabs(actual - aim) <= kVolumeTolerance) {
            lastHandled = -1.0f;              // 已经回到目标值，下次重新开始
            return false;
        }
        if (lastHandled >= 0.0f && std::fabs(actual - lastHandled) <= 0.006f) {
            return false;                     // 这个值已经纠正过了，设备没接受，别死磕
        }
        lastHandled = actual;
        return true;
    };

    // 诊断：这次纠正是"被变化通知唤醒"还是"轮询才发现"，以及差了多少毫秒。
    // -1 表示这台机器从来没收到过通知（驱动/会话不支持），只能靠轮询。
    int  correctionsLogged = 0;
    bool notifiedMissing = false;
    auto latencyMs = [&audio]() -> long long {
        unsigned long long t = audio.NotifyTick();
        if (!t) return -1;
        unsigned long long nowTick = ::GetTickCount64();
        return nowTick >= t ? static_cast<long long>(nowTick - t) : -1;
    };

    while (!stop_.load()) {
        try {
            const bool wantLocked = locked_.load();
            const bool applyNow   = pending_.exchange(false);
            const float target    = volume_.load();
            const bool  wantMute  = muted_.load();
            if (applyNow) lastHandled = -1.0f;   // 收到新指令：重新开始纠正

            // 默认设备可能被插拔耳机、虚拟声卡或管控软件换掉，每轮都校验一次
            audio.EnsureDefault();
            if (!audio.Ready()) audio.Init();

            AudioState st;
            if (audio.Ready()) {
                if (!audio.GetVolume(st.volume)) audio.GetVolume(st.volume);
                if (!audio.GetMute(st.muted))   audio.GetMute(st.muted);
                st.ready = audio.Ready();
            }
            ready_     = st.ready;
            actVolume_ = st.volume;
            actMuted_  = st.muted;

            const auto now = steady_clock::now();
            bool wrote = false;

            if (st.ready && (wantLocked || applyNow) && now >= settleUntil) {
                if (wantMute) {
                    if (applyNow) nextMuteCheck = now;   // 刚下指令：立刻校验一次

                    if (st.muted) {
                        // 静音标志已生效：不重复写静音标志，但**音量照样要守住**。
                        // 学生把滑块拖到 93% 也要在 300ms 内被拉回目标值，
                        // 否则解除静音后会直接变成学生设定的音量，锁定等于没锁。
                        //
                        // 唯一例外是设备读到的音量就是 0：不少声卡静音时会把音量报成 0，
                        // 那是驱动行为，写回目标值只会形成 0 <-> 目标 的无限对冲。
                        if (muteFallback) {
                            muteFallback = false;
                            fallback_ = false;
                            LogInfo("声卡静音标志已恢复可用，退出音量归零降级");
                        }
                        muteFails = 0;

                        if (st.volume > kSilentEpsilon && shouldCorrect(st.volume, target)) {
                            if (audio.SetVolume(target)) {
                                wrote = true;
                                fights_.fetch_add(1);
                                const long long age = latencyMs();
                                if (correctionsLogged < 5) {
                                    ++correctionsLogged;
                                    LogInfo("静音锁定：音量被改到 %d%%，已拉回 %d%%（%s，%lld ms）",
                                            VolumeToPercent(st.volume), VolumeToPercent(target),
                                            age >= 0 ? "变化通知触发" : "轮询发现", age);
                                }
                                if (age < 0 && !notifiedMissing) {
                                    notifiedMissing = true;
                                    LogWarn("本机从未收到音量变化通知（驱动或会话不支持），"
                                            "只能按 %d ms 轮询纠正", kMutedIdleMs);
                                }
                                if (now - lastWarnAt >= seconds(30)) {
                                    lastWarnAt = now;
                                    LogWarn("静音锁定期间音量被改到 %d%%，已拉回 %d%%。"
                                            "若有第三方音量软件（极域/厂商音效面板/旧版客户端仍在运行）"
                                            "请卸载或加入白名单",
                                            VolumeToPercent(st.volume), VolumeToPercent(target));
                                }
                            }
                        }
                    } else if (now >= nextMuteCheck) {
                        // 补发节奏：还没有生效时 300ms 一次，稳定后 3s 校验一次
                        nextMuteCheck = now + milliseconds(muteFails ? 300 : 3000);
                        if (audio.SetMute(true)) {
                            wrote = true;
                            ++muteFails;
                        }
                        if (muteFails >= 6 && !muteFallback) {
                            muteFallback = true;
                            fallback_ = true;
                            if (!fallbackLogged) {
                                fallbackLogged = true;
                                LogWarn("连续 6 次下发静音后仍读不到静音标志，"
                                        "该声卡改用音量归零方式静音（会与其它音量软件互相纠正）");
                            }
                        }
                    }

                    if (muteFallback && st.volume > kSilentEpsilon) {
                        if (audio.SetVolume(0.0f)) {
                            wrote = true;
                            fights_.fetch_add(1);
                            if (now - lastWarnAt >= seconds(30)) {
                                lastWarnAt = now;
                                LogWarn("静音期间音量被外部程序改到 %d%%，已重新归零。"
                                        "通常是有其它音量软件在运行（如极域电子教室、厂商音效面板、"
                                        "或另一个没退干净的旧版客户端）",
                                        VolumeToPercent(st.volume));
                            }
                        }
                    }
                } else {
                    if (st.muted) {
                        audio.SetMute(false);
                        wrote = true;
                    }
                    muteFails = 0;
                    // 从降级静音恢复：把目标音量写回去
                    if (muteFallback) {
                        muteFallback = false;
                        fallback_ = false;
                        if (st.volume < kSilentEpsilon || std::fabs(st.volume - target) > kVolumeTolerance) {
                            audio.SetVolume(target);
                            wrote = true;
                        }
                    } else if (shouldCorrect(st.volume, target)) {
                        if (audio.SetVolume(target)) {
                            wrote = true;
                            ++fightStreak;
                            fights_.fetch_add(1);
                            const long long age2 = latencyMs();
                            if (correctionsLogged < 5) {
                                ++correctionsLogged;
                                LogInfo("音量被改到 %d%%，已拉回 %d%%（%s，%lld ms）",
                                        VolumeToPercent(st.volume), VolumeToPercent(target),
                                        age2 >= 0 ? "变化通知触发" : "轮询发现", age2);
                            }
                            if (fightStreak == 5 && now - lastWarnAt >= seconds(30)) {
                                lastWarnAt = now;
                                LogWarn("检测到音量被外部反复修改（设备 %d%% / 目标 %d%%），已持续纠正；"
                                        "若有第三方音量软件请卸载或加入白名单",
                                        VolumeToPercent(st.volume), VolumeToPercent(target));
                            }
                        }
                    } else {
                        fightStreak = 0;
                    }
                }

                if (wrote) {
                    settleUntil = now + milliseconds(kSettleMs);
                    AudioState after;
                    if (audio.Ready()) {
                        audio.GetVolume(after.volume);
                        audio.GetMute(after.muted);
                        after.ready = true;
                    }
                    actVolume_ = after.volume;
                    actMuted_  = after.muted;
                }
            } else if (!wantLocked) {
                fightStreak = 0;
            }

            // 静音且静音标志已生效时不必高频写，但还要盯住音量有没有被拖动，
            // 所以保持 300ms 的兜底巡检；正常情况下靠变化通知即时唤醒，不受这里限制。
            int interval = (wantLocked || applyNow) ? kLockedIntervalMs : kFreeIntervalMs;
            if (wantMute && !muteFallback) interval = kMutedIdleMs;
            if (wrote) interval = 160;
            if (now < settleUntil) interval = static_cast<int>(duration_cast<milliseconds>(settleUntil - now).count()) + 40;

            // 小睡切片：锁定时 10ms（学生一拖滑块，最迟 10ms 内进入下一轮），
            // 未锁定时 60ms（没必要那么勤）。变化通知或新指令都会立刻打断睡眠。
            const int slice = wantLocked ? 10 : 60;
            for (int waited = 0; waited < interval && !stop_.load(); waited += slice) {
                if (audio.ConsumeDirty() || pending_.load()) break;
                std::this_thread::sleep_for(milliseconds(slice));
            }
        } catch (const std::exception& e) {
            LogError("锁定线程异常: %s", e.what());
            std::this_thread::sleep_for(milliseconds(500));
        } catch (...) {
            LogError("锁定线程未知异常");
            std::this_thread::sleep_for(milliseconds(500));
        }
    }

    audio.Close();
    ready_ = false;
}

} // namespace ac
