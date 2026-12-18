#include "lock.h"
#include "audio.h"
#include "log.h"
#include "uiclose.h"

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

    // close_volume_ui 的扫描间隔。
    // 100ms 是折中：再快没有意义（学生按下扬声器图标到面板画出来就要这么久），
    // 再慢会让面板在屏幕上停留得肉眼可见。
    constexpr int kUiScanMs = 100;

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
    auto lastReadWarnAt = steady_clock::now() - seconds(60);
    int  fightStreak = 0;

    // 锁定期间的"强制复写"节奏。
    // 为什么需要：Windows 的音量面板（尤其 Win10 的 XAML 浮层）会缓存一份
    // 音量值，我们按通知纠正的那一次可能被它松手时的补提交盖掉。而"读回来
    // 的值看着已经是目标值、学生重新打开面板却还是他拖的那个数"这种玄学
    // 现象，只靠回读判断是查不出来的。既然锁定期间设备本来就该等于目标值，
    // 那就干脆定时无条件重写一遍——设备上永远是老师要的值。
    constexpr int kForceWriteMs = 1000;
    auto nextForceWrite = steady_clock::now();
    unsigned forceWrites = 0;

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

    // 纠正重试策略。
    // 反面教材：v2.3.0 写成"同一个值只纠正一次"，结果 Windows 音量弹窗在松手后
    // 又把学生的值提交了一遍，我们只写过一次就被它盖掉，而且此后再也不重试 ——
    // 表现就是"日志说已拉回 0%，实际还是学生拖的值"。
    // 现在改成：同一个异常值最多连续纠正 10 次（约 1.5 秒，足够等弹窗松手/关闭），
    // 之后歇 12 秒再来一轮；既保证最终一定被拉回，又不会和步进声卡形成无限对冲。
    struct Retry {
        float value = -1.0f;
        int   tries = 0;
        steady_clock::time_point until{};
        bool  warned = false;
    } retry;
    constexpr int kMaxCorrectTries = 10;
    constexpr int kRetryRestSeconds = 12;

    auto shouldCorrect = [&](float actual, float aim) -> bool {
        if (std::fabs(actual - aim) <= kVolumeTolerance) {
            retry = Retry{};                    // 已回到目标值，下一次重新计数
            return false;
        }
        const auto tickNow = steady_clock::now();
        const bool sameValue = retry.value >= 0.0f &&
                               std::fabs(actual - retry.value) <= 0.006f;
        if (!sameValue || tickNow > retry.until) {
            retry = Retry{};
            retry.value = actual;
            retry.until = tickNow + seconds(kRetryRestSeconds);
        }
        if (retry.tries >= kMaxCorrectTries) return false;
        ++retry.tries;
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

    // close_volume_ui 的记账
    auto lastUiScan = steady_clock::now() - seconds(2);
    int  uiClosedLogs = 0;
    bool uiArmed = false;      // 上一轮是否处于"拦截音量弹窗"状态（用于解锁时收尾）

    // 没有可用播放设备时（例如教师端「禁用声卡」期间）不要每 150ms 重建一次 COM 接口，
    // 每 2 秒重试一次即可；设备恢复后下一轮就会重新拿到端点。
    auto nextAudioRetry = steady_clock::now();

    while (!stop_.load()) {
        try {
            const bool wantLocked = locked_.load();
            const bool applyNow   = pending_.exchange(false);
            const float target    = volume_.load();
            const bool  wantMute  = muted_.load();
            if (applyNow) retry = Retry{};       // 收到新指令：重新开始纠正

            // 默认设备可能被插拔耳机、虚拟声卡或管控软件换掉，每轮都校验一次
            if (audio.Ready()) {
                audio.EnsureDefault();
            } else if (steady_clock::now() >= nextAudioRetry) {
                if (!audio.Init()) {
                    nextAudioRetry = steady_clock::now() + seconds(2);
                }
            }

            // ---- close_volume_ui：锁定期间把系统音量弹窗直接关掉 --------------
            // 为什么需要它：Windows 的音量面板内部缓存了一份音量值，学生拖动
            // 松手时会把它提交给驱动。我们能在 20ms 内把设备值拉回来，但面板
            // 自己显示的还是学生拖的数——关上再打开，看到的仍是那个值，观感上
            // 就是"锁定失效了"。与其和它抢写，不如让它根本打不开。
            //
            // 放在读设备状态之前：先关掉面板，下面这一轮读到的就是面板收起后
            // 的真实值，必要时当轮就能纠正，不用再多等一个周期。
            const UiCloseMode uiMode = static_cast<UiCloseMode>(closeUi_.load());
            if (uiMode != UiCloseMode::Off && wantLocked) {
                const auto scanNow = steady_clock::now();
                if (scanNow - lastUiScan >= milliseconds(kUiScanMs)) {
                    lastUiScan = scanNow;
                    std::string hit;
                    const int n = CloseVolumeUi(uiMode, &hit);
                    if (n > 0) {
                        uiClosed_.fetch_add(static_cast<unsigned>(n));
                        if (uiClosedLogs < 5) {
                            ++uiClosedLogs;
                            LogInfo("已关闭系统音量弹窗（%d 个）：%s", n, hit.c_str());
                        } else if (uiClosedLogs == 5) {
                            ++uiClosedLogs;   // 之后不再刷屏
                            LogInfo("已关闭系统音量弹窗：后续同类日志不再重复，"
                                    "累计次数见教师端状态上报");
                        }
                    }
                }
                uiArmed = true;
            } else if (uiArmed) {
                uiArmed = false;
                RestoreVolumeUi();     // 把挪出屏幕的浮层放回原位，下课还能正常用
                LogInfo("已解除锁定：不再关闭系统音量弹窗");
            }

            AudioState st;
            bool readOk = false;
            const auto now = steady_clock::now();
            if (audio.Ready()) {
                float v = 0.0f;
                bool  m = false;
                const bool okV = audio.GetVolume(v);
                const bool okM = audio.GetMute(m);
                if (okV) st.volume = v;
                if (okM) st.muted  = m;
                st.ready = audio.Ready();
                readOk = okV;
                // 读失败绝不能当成"设备音量为 0"！
                // 旧代码 `if (!GetVolume(v)) GetVolume(v);` 读失败时 v 保持 0，
                // 后面 `st.volume > kSilentEpsilon` 就判定成"驱动静音报了 0"，
                // 于是永远不去纠正——设备被学生拖到 93%，我们却认为它是 0。
                // 现在读失败明确标成"这次状态不可用"，并让下面的盲写接管。
                if (!okV) {
                    st.ready = false;
                    if (now - lastReadWarnAt >= seconds(30)) {
                        lastReadWarnAt = now;
                        LogWarn("读取设备音量失败（GetMasterVolumeLevelScalar 返回错误），"
                                "锁定期间将按固定节奏盲写目标值");
                    }
                }
            }
            ready_     = st.ready;
            actVolume_ = st.volume;
            actMuted_  = st.muted;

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
                    // 写下去不一定生效：音量弹窗松手后可能又提交一次学生的值。
                    // 如实记录，避免日志写着"已拉回"而设备其实没动（v2.3.0 就吃过这个亏）。
                    if (wantLocked && after.ready && after.volume > kSilentEpsilon &&
                        std::fabs(after.volume - target) > kVolumeTolerance && !retry.warned) {
                        retry.warned = true;
                        LogWarn("写入 %d%% 未生效（设备仍为 %d%%），正在重试；"
                                "多半是系统音量弹窗或第三方软件在抢写",
                                VolumeToPercent(target), VolumeToPercent(after.volume));
                    }
                }
            } else if (!wantLocked) {
                fightStreak = 0;
            }

            // 强制复写兜底（见上面 kForceWriteMs 的说明）。
            // 只在锁定期间做，且避开静音时驱动把音量报 0 的情况。
            if (wantLocked && now >= nextForceWrite && now >= settleUntil) {
                nextForceWrite = now + milliseconds(kForceWriteMs);
                const float aim = muteFallback ? 0.0f : target;
                const bool driverMuteZero = wantMute && st.ready && st.volume <= kSilentEpsilon;
                if (!driverMuteZero && audio.SetVolume(aim)) {
                    wrote = true;
                    ++forceWrites;
                    if (forceWrites == 3) {
                        LogInfo("锁定期间启用强制复写：每 %d ms 把目标值重新写一遍"
                                "（防止面板缓存覆盖回读结果）", kForceWriteMs);
                    }
                }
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
