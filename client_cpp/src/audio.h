// ---------------------------------------------------------------------------
//  audio.h - Windows Core Audio 主音量控制（每个线程持有独立实例）
// ---------------------------------------------------------------------------
#pragma once

#include <windows.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <atomic>
#include <string>

namespace ac {

// 除了自己轮询，还订阅 Windows 的音量变化通知（IAudioEndpointVolumeCallback）。
// 学生拖滑块、按音量键、第三方软件改音量都会立刻回调，锁定线程随即被唤醒，
// 反应时间从"一个轮询周期"降到几十毫秒。
class AudioController : public IAudioEndpointVolumeCallback {
public:
    AudioController() = default;
    ~AudioController() { Close(); }

    AudioController(const AudioController&) = delete;
    AudioController& operator=(const AudioController&) = delete;

    // 在调用线程初始化 COM 并获取默认播放设备的音量接口
    bool Init();
    void Close();
    // 设备切换 / 接口失效时重新获取
    bool Refresh();
    // 每轮巡检调用：默认播放设备变了（插拔耳机、Voicemeeter/虚拟声卡切换、
    // 极域等软件改默认设备）就跟着切过去。不跟随的话我们会一直去写一个
    // 已经不出声的旧端点，而任务栏显示的是新端点，看起来就像音量在乱跳。
    bool EnsureDefault();

    bool GetVolume(float& volume);   // 0.0 - 1.0
    bool SetVolume(float volume);
    bool GetMute(bool& muted);
    bool SetMute(bool muted);

    const std::string& DeviceName() const { return deviceName_; }
    bool Ready() const { return endpoint_ != nullptr; }

    // 自上次调用以来设备音量/静音是否被改动过（含我们自己的写入）。
    // 锁定线程用它把"睡满一个巡检周期"改成"事件一到就醒"。
    bool ConsumeDirty() { return dirty_.exchange(false); }

    // 最近一次变化通知的时间（GetTickCount64）。0 表示从来没有收到过通知
    // ——那说明这台机器的驱动/会话不下发通知，只能靠轮询。
    unsigned long long NotifyTick() const { return notifyTick_.load(); }
    bool NotifyRegistered() const { return registered_.load(); }

    // ---- IUnknown / IAudioEndpointVolumeCallback ----
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override;
    ULONG   STDMETHODCALLTYPE AddRef() override;
    ULONG   STDMETHODCALLTYPE Release() override;
    HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA data) override;

private:
    bool Acquire();
    void ReleaseEndpoint();   // 注意别和 IUnknown::Release 重名

    IMMDeviceEnumerator*  enumerator_ = nullptr;
    IAudioEndpointVolume* endpoint_   = nullptr;
    bool                  comInited_ = false;
    std::atomic<bool>     dirty_{ false };
    std::atomic<bool>     registered_{ false };
    std::atomic<unsigned long long> notifyTick_{ 0 };
    std::atomic<long>     refs_{ 1 };   // 对象由调用方持有，这里只用于 COM 引用计数
    bool                  acquireWarned_ = false;  // 无设备时只告警一次，避免禁用声卡期间刷屏
    std::wstring          deviceId_;    // 当前控制的端点 ID
    std::string           deviceName_;
};

} // namespace ac
