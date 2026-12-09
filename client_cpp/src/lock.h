// ---------------------------------------------------------------------------
//  lock.h - 音量锁定内核（唯一直接写音频设备的线程）
//
//  设计约束（重要）：
//   * 只有本线程持有 IAudioEndpointVolume 并调用 SetVolume/SetMute，
//     其它线程一律只改"期望值"，避免多线程互相覆盖造成 0% <-> 55% 抖动。
//   * 静音生效时绝不比对/改写音量数值。部分声卡驱动把"静音"实现为音量归零，
//     此时若还去比对音量就会一直被判定为"被篡改"，从而反复 55↔0。
//   * 每次写入后进入静默期（settle），等驱动稳定再做下一次判断。
//   * 对外的音量/静音状态由本线程采样后发布，业务层只读，不回写。
// ---------------------------------------------------------------------------
#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

namespace ac {

struct AudioState {
    float volume  = 0.0f;   // 设备实际音量 0.0 - 1.0
    bool  muted   = false;  // 设备实际静音
    bool  ready   = false;  // 音频端点可用
};

class VolumeLock {
public:
    VolumeLock() = default;
    ~VolumeLock();

    void Start();
    void Stop();

    // 设定期望状态。applyNow=false 时仅记录，不立刻强制（用于启动时同步初值）
    void SetTarget(float volume, bool muted, bool locked, bool applyNow = true);
    void SetLocked(bool locked);
    void Unlock();

    bool  IsLocked() const     { return locked_.load(); }
    float TargetVolume() const { return volume_.load(); }
    bool  TargetMuted() const  { return muted_.load(); }

    // close_volume_ui：锁定期间自动关闭 Windows 系统音量弹窗。
    //   0 = 不拦 / 1 = 按进程名·类名认定后关闭 / 2 = 激进模式
    // 必须在 Start() 之前设置（锁定线程会在这一轮里读它）。
    void SetCloseVolumeUi(int mode) { closeUi_ = mode; }
    int  CloseVolumeUiMode() const { return closeUi_.load(); }
    // 累计关掉了多少个音量弹窗（诊断用：能证明这条策略真的在生效）
    unsigned ClosedUiCount() const { return uiClosed_.load(); }

    // 最近一次采样的设备实际状态（由锁定线程发布）
    AudioState Sample() const;
    std::string DeviceName() const;
    // 锁定期间设备被外部改动的累计次数（诊断声卡驱动/第三方音量软件打架）
    unsigned FightCount() const { return fights_.load(); }
    // 是否已降级为"音量归零"式静音（说明该声卡读不到静音标志）
    bool MuteFallback() const { return fallback_.load(); }

private:
    void Loop();

    std::thread thread_;
    std::atomic<bool>  stop_{ false };
    std::atomic<bool>  started_{ false };
    std::atomic<bool>  locked_{ false };
    std::atomic<bool>  muted_{ false };
    std::atomic<float> volume_{ 0.5f };
    std::atomic<bool>  pending_{ false };   // 需要立刻应用一次

    std::atomic<float> actVolume_{ 0.0f };
    std::atomic<bool>  actMuted_{ false };
    std::atomic<bool>  ready_{ false };
    std::atomic<unsigned> fights_{ 0 };
    std::atomic<bool>  fallback_{ false };
    std::atomic<int>   closeUi_{ 1 };
    std::atomic<unsigned> uiClosed_{ 0 };

    mutable std::mutex nameMtx_;
    std::string deviceName_;
};

} // namespace ac
