#include "audio.h"
#include "log.h"

#include <functiondiscoverykeys_devpkey.h>
#include <propvarutil.h>

#pragma comment(lib, "ole32.lib")

namespace ac {

HRESULT AudioController::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioEndpointVolumeCallback)) {
        *ppv = static_cast<IAudioEndpointVolumeCallback*>(this);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

ULONG AudioController::AddRef() {
    return static_cast<ULONG>(++refs_);
}

ULONG AudioController::Release() {
    // 对象由锁定线程持有（栈/成员变量），这里只递减计数，绝不 delete。
    // 真正的注销在 Close() 里做，保证端点不会回调到一个已析构的对象。
    long n = --refs_;
    return static_cast<ULONG>(n < 0 ? 0 : n);
}

HRESULT AudioController::OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA) {
    // 在 Core Audio 的线程池线程里被调用：只置个标志，绝不在这里写设备。
    notifyTick_.store(::GetTickCount64());
    dirty_.store(true);
    return S_OK;
}

bool AudioController::Init() {
    if (!comInited_) {
        HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(hr)) {
            comInited_ = true;
        } else if (hr == RPC_E_CHANGED_MODE) {
            // 该线程已用其它套间模型初始化，继续使用即可
            comInited_ = false;
        } else {
            LogError("CoInitializeEx failed: 0x%08X", static_cast<unsigned>(hr));
            return false;
        }
    }
    if (!enumerator_) {
        HRESULT hr = ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                        __uuidof(IMMDeviceEnumerator),
                                        reinterpret_cast<void**>(&enumerator_));
        if (FAILED(hr) || !enumerator_) {
            LogError("CoCreateInstance(MMDeviceEnumerator) failed: 0x%08X", static_cast<unsigned>(hr));
            return false;
        }
    }
    return Acquire();
}

bool AudioController::Acquire() {
    ReleaseEndpoint();
    if (!enumerator_) return false;

    IMMDevice* device = nullptr;
    HRESULT hr = enumerator_->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(hr) || !device) {
        // 没有可用播放设备是正常状态（例如教师端"禁用声卡"期间），只告警一次
        if (!acquireWarned_) {
            acquireWarned_ = true;
            LogWarn("GetDefaultAudioEndpoint failed: 0x%08X（可能没有可用播放设备，将等待设备恢复）",
                    static_cast<unsigned>(hr));
        }
        return false;
    }
    acquireWarned_ = false;

    hr = device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                          reinterpret_cast<void**>(&endpoint_));
    if (FAILED(hr) || !endpoint_) {
        LogError("Activate(IAudioEndpointVolume) failed: 0x%08X", static_cast<unsigned>(hr));
        device->Release();
        return false;
    }

    // 记住端点 ID，用于每轮巡检判断"默认设备是否被换掉了"
    deviceId_.clear();
    {
        LPWSTR id = nullptr;
        if (SUCCEEDED(device->GetId(&id)) && id) {
            deviceId_ = id;
            ::CoTaskMemFree(id);
        }
    }

    // 读取设备友好名，便于日志排查
    deviceName_.clear();
    IPropertyStore* store = nullptr;
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store)) && store) {
        PROPVARIANT var;
        ::PropVariantInit(&var);
        if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &var)) && var.vt == VT_LPWSTR && var.pwszVal) {
            char buf[512] = { 0 };
            ::WideCharToMultiByte(CP_UTF8, 0, var.pwszVal, -1, buf, sizeof(buf), nullptr, nullptr);
            deviceName_ = buf;
        }
        ::PropVariantClear(&var);
        store->Release();
    }
    device->Release();

    LogInfo("音频设备已就绪: %s", deviceName_.empty() ? "(默认设备)" : deviceName_.c_str());

    // 订阅音量/静音变化通知：学生一拖滑块就能立刻被感知，不必等下一次轮询。
    HRESULT reg = endpoint_->RegisterControlChangeNotify(this);
    if (FAILED(reg)) {
        registered_.store(false);
        LogWarn("订阅音量变化通知失败 0x%08x，改用轮询（反应会慢到几百毫秒）",
                static_cast<unsigned>(reg));
    } else {
        registered_.store(true);
        LogInfo("已订阅音量变化通知（事件驱动，反应约 20ms）");
    }
    return true;
}

void AudioController::ReleaseEndpoint() {
    if (endpoint_) {
        // 必须先注销再释放：否则端点可能回调到一个已经不存在的对象
        endpoint_->UnregisterControlChangeNotify(this);
        endpoint_->Release();
        endpoint_ = nullptr;
    }
    registered_.store(false);
    dirty_.store(false);
}

void AudioController::Close() {
    ReleaseEndpoint();
    if (enumerator_) {
        enumerator_->Release();
        enumerator_ = nullptr;
    }
    if (comInited_) {
        ::CoUninitialize();
        comInited_ = false;
    }
}

bool AudioController::Refresh() {
    if (!enumerator_ && !Init()) return false;
    if (enumerator_) {
        ReleaseEndpoint();
        return Acquire();
    }
    return false;
}

bool AudioController::EnsureDefault() {
    if (!enumerator_) return false;
    // 端点尚未取得时不在这里反复 Acquire：交给锁定线程按节流节奏调用 Init()
    if (!endpoint_) return false;

    IMMDevice* device = nullptr;
    HRESULT hr = enumerator_->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(hr) || !device) return endpoint_ != nullptr;   // 暂时没有默认设备：保持现状

    bool same = false;
    LPWSTR id = nullptr;
    if (SUCCEEDED(device->GetId(&id)) && id) {
        same = !deviceId_.empty() && deviceId_ == id;
        ::CoTaskMemFree(id);
    }
    device->Release();

    if (same) return true;
    LogInfo("默认播放设备已变化，切换到新的端点");
    return Refresh();
}

bool AudioController::GetVolume(float& volume) {
    if (!endpoint_) return false;
    float v = 0.0f;
    HRESULT hr = endpoint_->GetMasterVolumeLevelScalar(&v);
    if (FAILED(hr)) {
        if (Refresh() && endpoint_) hr = endpoint_->GetMasterVolumeLevelScalar(&v);
    }
    if (FAILED(hr)) return false;
    volume = v;
    return true;
}

bool AudioController::SetVolume(float volume) {
    if (volume < 0.0f) volume = 0.0f;
    if (volume > 1.0f) volume = 1.0f;
    if (!endpoint_) return false;
    HRESULT hr = endpoint_->SetMasterVolumeLevelScalar(volume, nullptr);
    if (FAILED(hr)) {
        if (Refresh() && endpoint_) hr = endpoint_->SetMasterVolumeLevelScalar(volume, nullptr);
    }
    if (FAILED(hr)) {
        LogError("SetMasterVolumeLevelScalar(%.2f) failed: 0x%08X", volume, static_cast<unsigned>(hr));
        return false;
    }
    return true;
}

bool AudioController::GetMute(bool& muted) {
    if (!endpoint_) return false;
    BOOL m = FALSE;
    HRESULT hr = endpoint_->GetMute(&m);
    if (FAILED(hr)) {
        if (Refresh() && endpoint_) hr = endpoint_->GetMute(&m);
    }
    if (FAILED(hr)) return false;
    muted = (m != FALSE);
    return true;
}

bool AudioController::SetMute(bool muted) {
    if (!endpoint_) return false;
    HRESULT hr = endpoint_->SetMute(muted ? TRUE : FALSE, nullptr);
    if (FAILED(hr)) {
        if (Refresh() && endpoint_) hr = endpoint_->SetMute(muted ? TRUE : FALSE, nullptr);
    }
    if (FAILED(hr)) {
        LogError("SetMute(%d) failed: 0x%08X", muted ? 1 : 0, static_cast<unsigned>(hr));
        return false;
    }
    return true;
}

} // namespace ac
