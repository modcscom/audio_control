#include "app.h"
#include "audio.h"
#include "devctl.h"
#include "guard.h"
#include "log.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winternl.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <fstream>
#include <sstream>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

namespace ac {

namespace {
    const char* kVersion = "2.5.1";

    std::string WideToUtf8(const std::wstring& w) {
        if (w.empty()) return "";
        int n = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (n <= 0) return "";
        std::string out(static_cast<size_t>(n), '\0');
        ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &out[0], n, nullptr, nullptr);
        out.resize(static_cast<size_t>(n - 1));
        return out;
    }

    std::wstring Utf8ToWide(const std::string& s) {
        if (s.empty()) return L"";
        int n = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
        if (n <= 0) return L"";
        std::wstring out(static_cast<size_t>(n), L'\0');
        ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &out[0], n);
        out.resize(static_cast<size_t>(n - 1));
        return out;
    }

    std::string OsName() {
        typedef LONG(WINAPI* RtlGetVersionFn)(PRTL_OSVERSIONINFOW);
        HMODULE nt = ::GetModuleHandleW(L"ntdll.dll");
        RTL_OSVERSIONINFOW vi = { 0 };
        vi.dwOSVersionInfoSize = sizeof(vi);
        if (nt) {
            auto fn = reinterpret_cast<RtlGetVersionFn>(::GetProcAddress(nt, "RtlGetVersion"));
            if (fn) fn(&vi);
        }
        const char* family = "Windows";
        if (vi.dwMajorVersion == 10 && vi.dwBuildNumber >= 22000) family = "Windows 11";
        else if (vi.dwMajorVersion == 10) family = "Windows 10";
        else if (vi.dwMajorVersion == 6 && vi.dwMinorVersion == 1) family = "Windows 7";

        char buf[128];
        std::snprintf(buf, sizeof(buf), "%s %lu.%lu.%lu", family,
                      vi.dwMajorVersion, vi.dwMinorVersion, vi.dwBuildNumber);
        return buf;
    }

    std::string UserName() {
        wchar_t name[256] = { 0 };
        DWORD len = 256;
        if (!::GetUserNameW(name, &len)) return "";
        return WideToUtf8(name);
    }

    std::string LocalIp() {
        char host[256] = { 0 };
        if (::gethostname(host, sizeof(host)) != 0) return "";
        addrinfo hints = { 0 };
        hints.ai_family = AF_INET;
        addrinfo* res = nullptr;
        if (::getaddrinfo(host, nullptr, &hints, &res) != 0 || !res) return "";
        char ip[64] = { 0 };
        sockaddr_in* sa = reinterpret_cast<sockaddr_in*>(res->ai_addr);
        ::InetNtopA(AF_INET, &sa->sin_addr, ip, sizeof(ip));
        ::freeaddrinfo(res);
        return ip;
    }

    float Clamp01(double v) {
        if (v > 1.0) v /= 100.0;          // 兼容 0-100 表示法
        if (!(v >= 0.0)) return 0.0f;     // 过滤 NaN / 负数
        if (v > 1.0) return 1.0f;
        return static_cast<float>(v);
    }

    std::wstring PolicyPath() { return ExeDir() + L"ac_policy.dat"; }

    int Pct(float v) { return static_cast<int>(v * 100.0f + 0.5f); }

    bool ContainsId(const std::vector<std::wstring>& v, const std::wstring& id) {
        for (const auto& x : v) {
            if (_wcsicmp(x.c_str(), id.c_str()) == 0) return true;
        }
        return false;
    }

    // 返回 true 表示确实新增了
    bool EnsureId(std::vector<std::wstring>& v, const std::wstring& id) {
        if (ContainsId(v, id)) return false;
        v.push_back(id);
        return true;
    }

    void RemoveId(std::vector<std::wstring>& v, const std::wstring& id) {
        for (auto it = v.begin(); it != v.end();) {
            if (_wcsicmp(it->c_str(), id.c_str()) == 0) it = v.erase(it);
            else ++it;
        }
    }
}

App& App::Get() {
    static App instance;
    return instance;
}

bool App::Start(const AppConfig& cfg, bool interactive, bool guard) {
    cfg_ = cfg;
    interactive_ = interactive;
    guardEnabled_ = guard && cfg.guard;
    blockKeys_ = cfg.blockKeys;
    stop_ = false;

    LogInfo("客户端启动 v%s | 服务器 %s:%d | 名称 %s | %s%s",
            kVersion, cfg_.host.c_str(), cfg_.port, cfg_.name.c_str(),
            interactive ? "交互模式" : "服务模式", guard ? " + 守护" : "");

    // 禁用声卡需要管理员权限：客户端由计划任务以最高权限启动时才能生效
    deviceAdmin_ = IsProcessElevated();
    LogInfo("进程权限: %s", deviceAdmin_.load() ? "管理员（可禁用/恢复声卡）"
                                               : "普通用户（无法禁用声卡，请用管理员运行 install_autostart.bat）");

    // Session 0 是服务会话：Core Audio 的端点变化通知在那里通常收不到，
    // 也拦不住音量键。提前说清楚，免得后面拿"反应慢"当 bug 查。
    {
        DWORD sid = 0;
        if (::ProcessIdToSessionId(::GetCurrentProcessId(), &sid)) {
            LogInfo("运行会话: Session %lu", static_cast<unsigned long>(sid));
            if (sid == 0) {
                LogWarn("当前运行在 Session 0（服务模式）：可能收不到音量变化通知，"
                        "反应会退化为轮询；也无法拦截音量键。学生机请用托盘模式 install_autostart.bat");
            }
        }
    }

    // 1) 读取设备当前状态，作为未锁定时的初始值
    float devVol = cfg.defaultVolume;
    bool  devMuted = false;
    {
        AudioController probe;
        if (probe.Init()) {
            float v = 0.5f;
            bool  m = false;
            if (probe.GetVolume(v)) devVol = v;
            if (probe.GetMute(m))   devMuted = m;
            probe.Close();
            LogInfo("当前设备音量 %d%%，静音=%s", Pct(devVol), devMuted ? "是" : "否");
        } else {
            LogWarn("启动时未能初始化音频设备，将持续重试");
        }
    }

    // 2) 恢复上次的锁定策略：被杀掉 / 断网重启后仍然保持课堂纪律
    float savedVol = 0.0f;
    bool  savedMuted = false;
    bool  savedLocked = false;
    bool  savedAdjust = false;
    bool  savedDeviceOff = false;
    std::vector<std::wstring> savedIds;
    const bool havePolicy = cfg_.persistPolicy &&
        LoadPolicyFile(savedVol, savedMuted, savedLocked, &savedAdjust, &savedDeviceOff, &savedIds);
    if (havePolicy) {
        adjustBlocked_ = savedAdjust;
        deviceDisabled_ = savedDeviceOff;
        {
            std::lock_guard<std::mutex> lk(devMtx_);
            disabledEndpoints_ = savedIds;
        }
        if (savedAdjust) {
            LogWarn("已恢复上次的「禁止调节」状态（强制锁定 + 关闭音量弹窗 + 拦截音量键）");
        }
        if (savedDeviceOff) {
            LogWarn("已恢复上次的「禁用声卡」状态（已记录 %d 个被禁用设备，将继续禁用新出现的播放设备）",
                    static_cast<int>(savedIds.size()));
        }
    }
    bool restored = havePolicy && (savedLocked || savedAdjust);
    if (restored) {
        lock_.SetTarget(savedVol, savedMuted, true, false);
        LogWarn("已恢复上次的锁定策略: 音量=%d%% 静音=%s（离线也保持锁定）",
                Pct(savedVol), savedMuted ? "是" : "否");
    } else {
        // 初次运行不改写学生机现有音量
        lock_.SetTarget(devVol, devMuted, false, false);
    }
    keys_.SetBlocked((blockKeys_.load() || adjustBlocked_.load()) && lock_.IsLocked());

    // close_volume_ui：锁定时自动关掉系统音量弹窗，必须在 Start() 之前设好
    const int uiMode = adjustBlocked_.load() ? 2 : cfg_.closeVolumeUi;
    lock_.SetCloseVolumeUi(uiMode);
    if (uiMode == 0) {
        LogInfo("close_volume_ui=0：只抢写音量，不关闭系统音量弹窗");
    } else if (uiMode >= 2) {
        LogInfo("已启用 close_volume_ui=2（激进模式）：锁定期间除已知音量面板外，"
                "置顶且无标题的音频小浮层也会被关掉");
    } else {
        LogInfo("已启用 close_volume_ui：锁定期间系统音量弹窗会被自动关闭");
    }

    lock_.Start();
    if (interactive_) {
        // 键盘钩子需要交互式桌面会话，服务模式（Session 0）无法拦截用户按键
        keys_.Start();
    }

    net_.Start(cfg_.host, cfg_.port,
               [this](const tj::Value& msg) { OnMessage(msg); },
               [this](bool connected) { OnConnection(connected); });

    statusThread_ = std::thread([this]() { StatusLoop(); });

    if (guardEnabled_) EnsureGuardProcess();
    return true;}

void App::Stop() {
    if (stop_.exchange(true)) return;
    LogInfo("客户端正在停止...");
    SignalGuardStop();     // 合法退出，通知守护进程不要再拉起
    keys_.Stop();
    lock_.Stop();
    net_.Stop();
    if (statusThread_.joinable()) statusThread_.join();
    LogInfo("客户端已停止");
}

void App::Reconnect() {
    LogInfo("手动触发重新连接");
    NetClient* net = &net_;
    std::string host = cfg_.host;
    int port = cfg_.port;
    std::thread([net, host, port, this]() {
        net->Stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        net->Start(host, port,
                   [this](const tj::Value& msg) { OnMessage(msg); },
                   [this](bool connected) { OnConnection(connected); });
    }).detach();
}

App::Snapshot App::BuildSnapshot(const AudioState& st) const {
    Snapshot s;
    s.audioReady = st.ready;
    s.locked = lock_.IsLocked();
    s.connected = net_.IsConnected();
    s.keysBlocked = keys_.IsBlocked();
    // 锁定期间一律上报"目标值"，不暴露设备在静音/驱动差异下抖动出来的中间值，
    // 这样教师端看到的永远是稳定状态，不会出现 0% ↔ 55% 反复跳。
    if (softShield_.load()) {
        // 降级静音保护期间：上报老师暂存的请求策略（和"真正禁用设备"时看到的一致），
        // 而不是被强制成的 0%/静音——否则教师端滑杆会突然跳到 0，解除后又「回不去」。
        s.volume = RequestedVolume();
        s.muted = RequestedMuted();
    } else if (s.locked) {
        s.volume = lock_.TargetVolume();
        s.muted = lock_.TargetMuted();
    } else {
        s.volume = st.volume;
        s.muted = st.muted;
    }
    s.device = lock_.DeviceName();
    // 设备真实值单独带出去：教师端可以把"目标 55% / 设备 0%"的差异直接显示出来，
    // 一眼看出有没有第三方音量软件在跟我们抢。
    s.deviceVolume = st.volume;
    s.deviceMuted = st.muted;
    s.muteFallback = lock_.MuteFallback();
    s.fights = lock_.FightCount();
    s.deviceDisabled = deviceApplied_.load();
    s.adjustBlocked = adjustBlocked_.load();
    s.deviceAdmin = deviceAdmin_.load();
    {
        std::lock_guard<std::mutex> lk(devMtx_);
        s.deviceError = deviceError_;
    }
    return s;
}

App::Snapshot App::GetSnapshot() const {
    return BuildSnapshot(lock_.Sample());
}

void App::PushSnapshot() {
    if (!statusListener_) return;
    statusListener_(BuildSnapshot(lock_.Sample()));
}

tj::Value App::BuildRegisterData() {
    tj::Value d = tj::Value::Object();
    AudioState st = lock_.Sample();
    Snapshot s = BuildSnapshot(st);
    d.Set("client_id", tj::Value(cfg_.name));
    d.Set("name", tj::Value(cfg_.name));
    d.Set("os", tj::Value(OsName()));
    d.Set("user", tj::Value(UserName()));
    d.Set("ip", tj::Value(LocalIp()));
    d.Set("version", tj::Value(kVersion));
    d.Set("session", tj::Value(interactive_ ? "interactive" : "service"));
    // Windows 登录会话号：同机多会话（本地控制台 + 远程桌面/切换用户）时，
    // 教师端日志能直接看出两个连接分别来自哪个 Session
    {
        DWORD sid = 0;
        if (::ProcessIdToSessionId(::GetCurrentProcessId(), &sid)) {
            d.Set("win_session", tj::Value(static_cast<int>(sid)));
        }
    }
    d.Set("volume", tj::Value(static_cast<double>(s.volume)));
    d.Set("muted", tj::Value(s.muted));
    d.Set("locked", tj::Value(s.locked));
    d.Set("device_disabled", tj::Value(s.deviceDisabled));
    d.Set("adjust_blocked", tj::Value(s.adjustBlocked));
    d.Set("device_admin", tj::Value(s.deviceAdmin));
    d.Set("device_error", tj::Value(s.deviceError));
    return d;
}

void App::OnConnection(bool connected) {
    if (connected) {
        SendRegister();
        SendStatus();
    } else {
        LogWarn("连接已断开，等待自动重连");
    }
    PushSnapshot();
}

void App::SendRegister() {
    tj::Value msg = tj::Value::Object();
    msg.Set("msg_type", tj::Value("register"));
    msg.Set("data", BuildRegisterData());
    net_.Send(msg);
    LogInfo("已发送注册信息: %s", cfg_.name.c_str());
}

void App::SendStatus() {
    Snapshot s = GetSnapshot();
    tj::Value msg = tj::Value::Object();
    tj::Value d = tj::Value::Object();
    d.Set("volume", tj::Value(static_cast<double>(s.volume)));
    d.Set("muted", tj::Value(s.muted));
    d.Set("locked", tj::Value(s.locked));
    d.Set("device_volume", tj::Value(static_cast<double>(s.deviceVolume)));
    d.Set("device_muted", tj::Value(s.deviceMuted));
    d.Set("mute_fallback", tj::Value(s.muteFallback));
    d.Set("device_disabled", tj::Value(s.deviceDisabled));
    d.Set("adjust_blocked", tj::Value(s.adjustBlocked));
    d.Set("device_admin", tj::Value(s.deviceAdmin));
    d.Set("device_error", tj::Value(s.deviceError));
    msg.Set("msg_type", tj::Value("volume_status"));
    msg.Set("data", d);
    net_.Send(msg);
}

void App::SendHeartbeat() {
    Snapshot s = GetSnapshot();
    tj::Value msg = tj::Value::Object();
    tj::Value d = tj::Value::Object();
    d.Set("volume", tj::Value(static_cast<double>(s.volume)));
    d.Set("muted", tj::Value(s.muted));
    d.Set("locked", tj::Value(s.locked));
    d.Set("device_volume", tj::Value(static_cast<double>(s.deviceVolume)));
    d.Set("device_muted", tj::Value(s.deviceMuted));
    d.Set("mute_fallback", tj::Value(s.muteFallback));
    d.Set("keys_blocked", tj::Value(s.keysBlocked));
    d.Set("fights", tj::Value(static_cast<int>(lock_.FightCount())));
    d.Set("ui_closed", tj::Value(static_cast<int>(lock_.ClosedUiCount())));
    d.Set("device_disabled", tj::Value(s.deviceDisabled));
    d.Set("adjust_blocked", tj::Value(s.adjustBlocked));
    d.Set("device_admin", tj::Value(s.deviceAdmin));
    d.Set("device_error", tj::Value(s.deviceError));
    msg.Set("msg_type", tj::Value("heartbeat"));
    msg.Set("data", d);
    net_.Send(msg);
}

void App::StatusLoop() {
    LogInfo("状态巡检线程启动（每 200ms 采样，每 %d 秒心跳）", cfg_.heartbeatSec);
    using namespace std::chrono;
    auto lastHeartbeat = steady_clock::now();
    auto lastPush = lastHeartbeat;
    auto lastGuard = lastHeartbeat;
    auto lastDeviceCheck = lastHeartbeat;
    Snapshot prev;

    while (!stop_.load()) {
        auto now = steady_clock::now();

        if (net_.IsConnected() &&
            duration_cast<seconds>(now - lastHeartbeat).count() >= cfg_.heartbeatSec) {
            lastHeartbeat = now;
            SendHeartbeat();
        }

        // 禁用/恢复声卡的状态收敛：处理新插入的设备、失败重试、把期望状态落地
        if (duration_cast<milliseconds>(now - lastDeviceCheck).count() >= 1500) {
            lastDeviceCheck = now;
            ApplyDeviceState();
        }

        if (duration_cast<milliseconds>(now - lastPush).count() >= 700) {
            lastPush = now;
            Snapshot cur = GetSnapshot();
            if (cur.volume != prev.volume || cur.muted != prev.muted ||
                cur.locked != prev.locked || cur.connected != prev.connected ||
                cur.keysBlocked != prev.keysBlocked || cur.audioReady != prev.audioReady ||
                cur.deviceDisabled != prev.deviceDisabled ||
                cur.adjustBlocked != prev.adjustBlocked ||
                cur.deviceError != prev.deviceError) {
                prev = cur;
                PushSnapshot();
            }
        }

        if (guardEnabled_ &&
            duration_cast<seconds>(now - lastGuard).count() >= 5) {
            lastGuard = now;
            EnsureGuardProcess();
        }

        for (int i = 0; i < 4 && !stop_.load(); ++i) {
            std::this_thread::sleep_for(milliseconds(50));
        }
    }
    LogInfo("状态巡检线程退出");
}

// ---------------------------------------------------------------------------
// 策略：所有下发指令只更新期望值，由锁定线程统一落地
// ---------------------------------------------------------------------------

void App::SetPolicy(float volume, bool muted, bool locked, bool save) {
    if (!(volume >= 0.0f)) volume = 0.0f;
    if (volume > 1.0f) volume = 1.0f;
    if (softShield_.load()) {
        // 「禁用声卡」降级保护期间：只记住老师的最新策略，实际输出永远是 0% + 静音 + 锁定
        {
            std::lock_guard<std::mutex> lk(devMtx_);
            shieldVol_ = volume;
            shieldMuted_ = muted;
            shieldLocked_ = locked;
            shieldHas_ = true;
        }
        volume = 0.0f;
        muted = true;
        locked = true;
    }
    lock_.SetTarget(volume, muted, locked);
    // 禁止调节 / 降级静音开启时，即使配置里 block_keys=0 也强制拦截音量键
    keys_.SetBlocked((blockKeys_.load() || adjustBlocked_.load() || softShield_.load()) && locked);
    if (save) SavePolicyFile();
    SendStatus();
    PushSnapshot();
}

// 直接写死"无声"输出，不经过 SetPolicy 的暂存逻辑（供 EngageSoftShield 内部使用）
void App::ForceShieldOutput() {
    lock_.SetTarget(0.0f, true, true, true);
    keys_.SetBlocked(true);
    SavePolicyFile();
    SendStatus();
    PushSnapshot();
}

void App::EngageSoftShield() {
    if (!softShield_.exchange(true)) {
        {
            std::lock_guard<std::mutex> lk(devMtx_);
            if (!shieldHas_) {
                shieldVol_ = lock_.TargetVolume();
                shieldMuted_ = lock_.TargetMuted();
                shieldLocked_ = lock_.IsLocked();
                shieldHas_ = true;
            }
        }
        lock_.SetCloseVolumeUi(2);
        LogWarn("已启用「禁用声卡」降级保护：音量强制 0%% + 静音 + 锁定（拦音量键、关音量弹窗），"
                "解除禁用后自动恢复之前的音量策略");
    }
    ForceShieldOutput();
}

void App::ReleaseSoftShield() {
    if (!softShield_.exchange(false)) return;
    float v = 0.0f;
    bool m = false, l = false;
    {
        std::lock_guard<std::mutex> lk(devMtx_);
        v = shieldHas_ ? shieldVol_ : lock_.TargetVolume();
        m = shieldHas_ ? shieldMuted_ : lock_.TargetMuted();
        l = shieldHas_ ? shieldLocked_ : lock_.IsLocked();
        shieldHas_ = false;
    }
    lock_.SetCloseVolumeUi(adjustBlocked_.load() ? 2 : cfg_.closeVolumeUi);
    LogWarn("已解除「禁用声卡」降级保护，恢复之前的策略：音量=%d%% 静音=%s 锁定=%s",
            Pct(v), m ? "是" : "否", l ? "是" : "否");
    // 注意：上面已经先把 softShield_ 清掉了，这里的 SetPolicy 不会再被拦截
    SetPolicy(v, m, l, true);
    if (!l) {
        lock_.Unlock();
        SavePolicyFile();
    }
}

float App::RequestedVolume() const {
    if (softShield_.load()) {
        std::lock_guard<std::mutex> lk(devMtx_);
        if (shieldHas_) return shieldVol_;
    }
    return lock_.TargetVolume();
}

bool App::RequestedMuted() const {
    if (softShield_.load()) {
        std::lock_guard<std::mutex> lk(devMtx_);
        if (shieldHas_) return shieldMuted_;
    }
    return lock_.TargetMuted();
}

bool App::RequestedLocked() const {
    if (softShield_.load()) {
        std::lock_guard<std::mutex> lk(devMtx_);
        if (shieldHas_) return shieldLocked_;
    }
    return lock_.IsLocked();
}

void App::SetAdjustBlocked(bool on) {
    adjustBlocked_ = on;
    if (on) {
        // 禁止调节 = 锁定音量 + 激进关闭音量弹窗/合成器 + 拦截音量键
        lock_.SetCloseVolumeUi(2);
        LogWarn("已开启「禁止调节」：强制锁定音量、拦截音量键、关闭系统音量弹窗/合成器");
        SetPolicy(RequestedVolume(), RequestedMuted(), true, true);
    } else {
        lock_.SetCloseVolumeUi(softShield_.load() ? 2 : cfg_.closeVolumeUi);
        LogWarn("已解除「禁止调节」，恢复客户端默认的弹窗/按键策略");
        keys_.SetBlocked((blockKeys_.load() || softShield_.load()) && lock_.IsLocked());
        SavePolicyFile();
        SendStatus();
        PushSnapshot();
    }
}

void App::ApplyDeviceState() {
    const bool wantDisabled = deviceDisabled_.load();
    const auto now = std::chrono::steady_clock::now();
    if (deviceKick_.exchange(false)) {
        deviceRetryAt_ = std::chrono::steady_clock::time_point{};
    }

    // 当前真正还在工作的播放端点：PnP 节点状态 + Core Audio 交叉校验。
    // 注意不能用带缓存的 IMMDeviceEnumerator 列表单独判定（v2.4.1 因此翻过车）。
    auto activeEndpoints = [this]() -> std::vector<std::wstring> {
        std::vector<std::wstring> active;
        RenderEndpointEnum e = EnumerateRenderEndpointNodes();
        std::vector<std::wstring> ca = ActiveCoreAudioRenderEndpointIds();
        if (!e.ok) {
            LogWarn("PnP 枚举播放端点失败（%s），改用 Core Audio 列出的 %d 个活动端点",
                    e.error.c_str(), static_cast<int>(ca.size()));
            return ca;
        }
        if (e.nodes.empty()) {
            // 端点节点都不在设备树里（例如声卡设备已被禁用、子节点随之移除）。
            // Core Audio 可能有缓存仍报活动：只保留节点确实还存在的，避免对已移除的端点误报失败。
            for (const auto& id : ca) {
                if (QueryDevNodeState(EndpointToInstanceId(id)).found) active.push_back(id);
            }
            return active;
        }
        const size_t plen = std::wcslen(L"SWD\\MMDEVAPI\\");
        for (const auto& n : e.nodes) {
            if (n.state.started) {
                active.push_back(n.instanceId.substr(plen));
                continue;
            }
            if (n.state.disabled) continue;   // 确实已被禁用
            // 节点在、没启动、也不是"已禁用"（状态异常）：若 Core Audio 仍报告它活动，照样处理
            std::wstring ep = n.instanceId.substr(plen);
            if (ContainsId(ca, ep)) {
                active.push_back(ep);
                LogInfo("端点 %s 的 PnP 状态异常（found=%d started=%d disabled=%d problem=%lu），"
                        "但 Core Audio 仍报告活动，一并禁用",
                        WideToUtf8(ep).c_str(), n.state.found ? 1 : 0, n.state.started ? 1 : 0,
                        n.state.disabled ? 1 : 0, n.state.problem);
            }
        }
        return active;
    };

    if (wantDisabled) {
        if (!deviceAdmin_.load()) {
            // 没提权就禁不了 PnP 设备：退而启用降级保护（强制 0% + 静音 + 锁定），
            // 保证学生一样没声音、也调不了；原因写进 deviceError 让教师端看到。
            EngageSoftShield();
            const std::string msg = "客户端未以管理员权限运行：无法真正禁用播放设备，已降级为强制静音+锁定音量"
                                    "（要彻底禁用请以管理员身份运行 install_autostart.bat 重新安装自启）";
            bool firstWarn = false;
            {
                std::lock_guard<std::mutex> lk(devMtx_);
                if (deviceError_ != msg) {
                    deviceError_ = msg;
                    firstWarn = true;
                }
            }
            const int seq = deviceCmdSeq_.load();
            if (firstWarn || deviceAdminWarnedSeq_ != seq) {
                deviceAdminWarnedSeq_ = seq;
                LogWarn("禁用声卡：%s", msg.c_str());
            }
            deviceApplied_ = true;
            deviceRetryAt_ = std::chrono::steady_clock::time_point{};
            return;
        }
        // 失败后不要每 1.5 秒刷一次 PnP：退避 5 秒再重试
        if (now < deviceRetryAt_) return;

        // 仍处于"已启动"的播放端点才是没禁掉的（以 PnP 节点状态为准）。
        // 同时用 Core Audio 做交叉校验：旧版在个别 Win10 机器上 PnP 枚举/状态判定拿不到
        // "已启动"端点，结果把"没找到"当成"全禁完了"，静默报告成功。
        // ---- 1) 声卡设备（MEDIA 类，如 HDAUDIO\FUNC_01... / USB\... / BTHENUM\...）----
        // v2.4.3：真正切断声音靠禁用它们。实测部分 Win10 机型上只禁用播放端点
        // SWD\MMDEVAPI\... 会出现"PnP 状态已是禁用，但驱动仍在工作、声音照样出、
        // 音量还能拉"（学生机日志 2026-12-18），因为音频引擎/流并没有随端点节点停掉。
        std::vector<std::wstring> mediaStarted;
        for (const auto& m : ListMediaDevices()) {
            if (m.state.started) mediaStarted.push_back(m.instanceId);
        }
        std::vector<std::wstring> active = activeEndpoints();
        if (mediaStarted.empty() && active.empty()) {
            bool report = false;
            {
                std::lock_guard<std::mutex> lk(devMtx_);
                if (!deviceError_.empty()) {
                    deviceError_.clear();
                    report = true;
                }
            }
            if (report || !deviceAllOffLogged_) {
                deviceAllOffLogged_ = true;
                LogInfo("声卡设备与播放端点已全部停用，声卡禁用已生效");
            }
            deviceApplied_ = true;
            deviceRetryAt_ = std::chrono::steady_clock::time_point{};
            return;
        }

        std::vector<std::wstring> list;
        {
            std::lock_guard<std::mutex> lk(devMtx_);
            list = disabledEndpoints_;
        }

        bool anyFail = false;
        bool changed = false;
        std::string lastErr;

        // 每禁掉一个设备就立刻落盘：禁用多个设备可能耗时十几秒（个别蓝牙设备一次要 4~5 秒），
        // 中途若客户端被结束/重启，已禁用的设备必须已经记录在 ac_policy.dat 里，否则无法恢复。
        auto persistList = [this](const std::vector<std::wstring>& cur) {
            {
                std::lock_guard<std::mutex> lk(devMtx_);
                disabledEndpoints_ = cur;
            }
            SavePolicyFile();
        };

        if (!mediaStarted.empty()) {
            LogInfo("开始禁用 %d 个声卡设备（管理员权限已具备）", static_cast<int>(mediaStarted.size()));
        }
        for (const auto& id : mediaStarted) {
            const bool wasListed = ContainsId(list, id);
            // 先记一行再调 API：若某个机型的驱动把禁用调用卡死，日志能看出卡在哪个设备上
            LogInfo("正在禁用声卡设备: %s", WideToUtf8(id).c_str());
            DevOpResult r = SetPnpDeviceEnabled(id, false);
            if (r.ok) {
                if (EnsureId(list, id)) { changed = true; persistList(list); }
                if (r.changed) {
                    LogWarn("已禁用声卡设备: %s（%s）", WideToUtf8(id).c_str(), r.info.c_str());
                } else if (wasListed) {
                    LogWarn("声卡设备被系统重新启用，已再次禁用: %s（%s）",
                            WideToUtf8(id).c_str(), r.info.c_str());
                }
            } else {
                anyFail = true;
                lastErr = "声卡设备 " + WideToUtf8(id) + " 禁用失败：" + r.info;
            }
        }

        // ---- 2) 声卡设备停用后仍活动的播放端点 ----
        // 个别虚拟端点的父设备可能不在 MEDIA 类，或旧版只禁过端点；用原来的端点禁用逻辑收尾。
        active = activeEndpoints();
        if (!active.empty()) {
            bool anyFailEp = false;
            std::string lastErrEp;
            // 先一次性查好每个端点所属的声卡设备：禁用过程中父设备一旦被停用，
            // 同一声卡下的其他端点节点会立刻从设备树消失，事后就查不到它们的父设备了。
            std::vector<std::wstring> parentOfActive;
            parentOfActive.reserve(active.size());
            for (const auto& ep : active) parentOfActive.push_back(ParentInstanceId(EndpointToInstanceId(ep)));

            LogInfo("仍有 %d 个活动播放端点，开始逐个禁用", static_cast<int>(active.size()));
            for (size_t ai = 0; ai < active.size(); ++ai) {
                const std::wstring& ep = active[ai];
                // 统一用完整实例 ID（SWD\MMDEVAPI\{...}）记录：恢复时 IsEndpointInstanceId /
                // CM_Locate_DevNode 都按实例 ID 处理，混用裸端点 ID 会静默丢设备。
                const std::wstring inst = EndpointToInstanceId(ep);
                const bool wasListed = ContainsId(list, inst);
                LogInfo("正在禁用播放设备: %s", WideToUtf8(ep).c_str());
                DevOpResult r = SetPnpDeviceEnabled(inst, false);
                if (r.ok) {
                    if (EnsureId(list, inst)) { changed = true; persistList(list); }
                    if (r.changed) {
                        LogWarn("已禁用播放设备: %s（%s）", WideToUtf8(ep).c_str(), r.info.c_str());
                    } else if (wasListed) {
                        LogWarn("播放设备被系统重新启用，已再次禁用: %s（%s）",
                                WideToUtf8(ep).c_str(), r.info.c_str());
                    }
                    continue;
                }

                // 端点节点禁不掉：退而禁用它所属的声卡设备，效果同样是彻底没声音。
                const std::wstring parent = parentOfActive[ai];
                if (!QueryDevNodeState(inst).found) {
                    LogInfo("播放端点 %s 已随声卡设备一起停用（节点已从设备树移除，%s）",
                            WideToUtf8(ep).c_str(), r.info.c_str());
                    continue;
                }
                if (!parent.empty() && !IsEndpointInstanceId(parent)) {
                    DevNodeState pst = QueryDevNodeState(parent);
                    if (pst.found && pst.disabled) {
                        RemoveId(list, inst);
                        if (EnsureId(list, parent)) changed = true;
                        persistList(list);
                        LogInfo("播放端点 %s 已随声卡设备 %s 一起停用（%s）",
                                WideToUtf8(ep).c_str(), WideToUtf8(parent).c_str(), r.info.c_str());
                        continue;
                    }
                    DevOpResult pr = SetPnpDeviceEnabled(parent, false);
                    if (pr.ok) {
                        RemoveId(list, inst);
                        if (EnsureId(list, parent)) changed = true;
                        persistList(list);
                        LogWarn("播放端点无法单独禁用（%s），已改禁其声卡设备: %s（%s）",
                                r.info.c_str(), WideToUtf8(parent).c_str(), pr.info.c_str());
                        changed = true;
                        continue;
                    }
                    anyFailEp = true;
                    lastErrEp = "端点 " + WideToUtf8(ep) + " 禁用失败：" + r.info +
                                "；改禁声卡设备 " + WideToUtf8(parent) + " 也失败：" + pr.info;
                } else {
                    anyFailEp = true;
                    lastErrEp = "端点 " + WideToUtf8(ep) + " 禁用失败：" + r.info;
                }
            }
            if (anyFailEp) {
                anyFail = true;
                lastErr = lastErr.empty() ? lastErrEp : (lastErr + "；" + lastErrEp);
            }
        }

        {
            std::lock_guard<std::mutex> lk(devMtx_);
            if (changed) disabledEndpoints_ = list;
            if (anyFail) {
                if (deviceError_ != lastErr) {
                    deviceError_ = lastErr;
                    LogWarn("禁用声卡失败: %s", lastErr.c_str());
                }
            } else if (!deviceError_.empty()) {
                deviceError_.clear();
            }
        }
        // 注意：必须先更新 disabledEndpoints_ 再落盘，否则 ac_policy.dat 里的 device_ids 是空的
        if (changed) SavePolicyFile();
        if (anyFail) {
            // PnP 没禁干净：叠加降级静音保护，双保险保证没声音；错误原因保留上报给教师端
            EngageSoftShield();
        }
        deviceAllOffLogged_ = false;
        deviceApplied_ = true;   // 无论 PnP 禁用成功还是已进入降级保护，学生端此时都已无声
        deviceRetryAt_ = anyFail ? now + std::chrono::seconds(5)
                                 : std::chrono::steady_clock::time_point{};
        return;
    }

    // ---------------- 恢复：把记录在案的设备节点逐个启用 ----------------
    // 先解除降级静音保护（若启用过），把老师此前的音量策略恢复回来；
    // 被 PnP 禁用的设备在下面逐个启用后即可正常出声。
    ReleaseSoftShield();
    deviceAllOffLogged_ = false;
    std::vector<std::wstring> list;
    {
        std::lock_guard<std::mutex> lk(devMtx_);
        list = disabledEndpoints_;
    }
    deviceRetryAt_ = std::chrono::steady_clock::time_point{};
    if (list.empty()) {
        std::lock_guard<std::mutex> lk(devMtx_);
        if (!deviceError_.empty()) deviceError_.clear();
        deviceApplied_ = false;
        return;
    }

    // 先恢复声卡设备（适配器），再恢复端点：父设备还禁用着时，子端点节点可能根本不在
    std::vector<std::wstring> order;
    for (const auto& id : list) if (!IsEndpointInstanceId(id)) order.push_back(id);
    for (const auto& id : list) if (IsEndpointInstanceId(id)) order.push_back(id);

    bool anyFail = false;
    bool anyChanged = false;
    std::string lastErr;
    std::vector<std::wstring> left;

    for (const auto& id : order) {
        const bool isEp = IsEndpointInstanceId(id);
        if (isEp && now < restoreGraceUntil_ && !QueryDevNodeState(id).found) {
            // 父设备刚恢复，子端点节点还没重新枚举出来：留到下一轮再恢复
            left.push_back(id);
            continue;
        }
        DevOpResult r = SetPnpDeviceEnabled(id, true);
        if (r.ok) {
            if (r.changed) {
                anyChanged = true;
                if (!isEp) restoreGraceUntil_ = now + std::chrono::seconds(6);
                LogWarn("已恢复播放设备: %s（%s）", WideToUtf8(id).c_str(), r.info.c_str());
            } else {
                // 比如节点已不存在（设备拔掉了），说清楚为什么没做动作，免得静默丢设备
                LogInfo("无需恢复: %s（%s）", WideToUtf8(id).c_str(), r.info.c_str());
            }
        } else {
            left.push_back(id);
            anyFail = true;
            lastErr = "恢复 " + WideToUtf8(id) + " 失败：" + r.info;
        }
    }

    {
        std::lock_guard<std::mutex> lk(devMtx_);
        disabledEndpoints_ = left;
        if (anyFail) {
            if (deviceError_ != lastErr) {
                deviceError_ = lastErr;
                LogWarn("恢复声卡失败: %s", lastErr.c_str());
            }
        } else if (!deviceError_.empty()) {
            deviceError_.clear();
        }
    }
    if (anyChanged || left.size() != list.size()) SavePolicyFile();
    deviceApplied_ = false;
}

void App::SavePolicyFile() {
    if (!cfg_.persistPolicy) return;
    tj::Value v = tj::Value::Object();
    // 降级保护期间存"老师请求的"策略：重启后解除禁用仍能恢复到原来的音量
    double vv = std::round(static_cast<double>(RequestedVolume()) * 1000.0) / 1000.0;
    v.Set("volume", tj::Value(vv));
    v.Set("muted", tj::Value(RequestedMuted()));
    v.Set("locked", tj::Value(RequestedLocked()));
    v.Set("block_keys", tj::Value(blockKeys_.load()));
    v.Set("adjust_blocked", tj::Value(adjustBlocked_.load()));
    v.Set("device_disabled", tj::Value(deviceDisabled_.load()));
    tj::Value ids = tj::Value::Array();
    {
        std::lock_guard<std::mutex> lk(devMtx_);
        for (const auto& ep : disabledEndpoints_) ids.arr.push_back(tj::Value(WideToUtf8(ep)));
    }
    v.Set("device_ids", ids);
    v.Set("version", tj::Value(kVersion));

    WriteTextFile(PolicyPath(), v.Dump());
}

bool App::LoadPolicyFile(float& volume, bool& muted, bool& locked,
                         bool* adjustBlocked, bool* deviceDisabled,
                         std::vector<std::wstring>* deviceIds) {
    std::string text;
    if (!ReadTextFile(PolicyPath(), text) || text.empty()) return false;
    tj::Value v;
    std::string err;
    if (!tj::Value::Parse(text, v, &err) || !v.IsObject()) {
        LogWarn("本地策略文件损坏，已忽略: %s", err.c_str());
        return false;
    }
    double vol = v["volume"].AsNumber(0.5);
    if (vol > 1.0) vol /= 100.0;
    if (!(vol >= 0.0)) vol = 0.0;
    if (vol > 1.0) vol = 1.0;
    volume = static_cast<float>(vol);
    muted = v["muted"].AsBool(false);
    locked = v["locked"].AsBool(false);
    if (adjustBlocked) *adjustBlocked = v["adjust_blocked"].AsBool(false);
    if (deviceDisabled) *deviceDisabled = v["device_disabled"].AsBool(false);
    if (deviceIds) {
        deviceIds->clear();
        const tj::Value& ids = v["device_ids"];
        if (ids.IsArray()) {
            for (const auto& it : ids.arr) {
                std::string s = it.AsString();
                if (s.empty()) continue;
                std::wstring w = Utf8ToWide(s);
                // 兼容 v2.4.0 策略文件里存的裸端点 ID（{0.0.0.xxxx}.{guid}）
                if (w.find(L'\\') == std::wstring::npos) w = EndpointToInstanceId(w);
                deviceIds->push_back(w);
            }
        }
    }
    return true;
}

void App::HandleCommand(const std::string& type, const tj::Value& data) {
    if (type == "set_volume") {
        float v = Clamp01(data["volume"].AsNumber(-1.0));
        if (data["volume"].IsNull()) return;
        // 只改音量，不擅自改动静音状态（避免教师端静音被误解除）
        SetPolicy(v, RequestedMuted(), true, true);
        LogInfo("收到指令：设置音量 %d%%", Pct(v));

    } else if (type == "mute") {
        SetPolicy(RequestedVolume(), true, true, true);
        LogInfo("收到指令：静音");

    } else if (type == "unmute") {
        SetPolicy(RequestedVolume(), false, true, true);
        LogInfo("收到指令：取消静音");

    } else if (type == "lock") {
        SetPolicy(RequestedVolume(), RequestedMuted(), true, true);
        LogInfo("收到指令：锁定音量（%d%%%s）", Pct(RequestedVolume()),
                RequestedMuted() ? " 静音" : "");

    } else if (type == "unlock") {
        if (adjustBlocked_.load() || softShield_.load()) {
            // 「禁止调节」或「禁用声卡」降级保护生效期间不允许解除锁定
            LogWarn("「禁止调节 / 禁用声卡」生效期间，忽略解除锁定指令");
            SetPolicy(RequestedVolume(), RequestedMuted(), true, true);
            return;
        }
        lock_.Unlock();
        keys_.SetBlocked(false);
        SavePolicyFile();
        LogInfo("收到指令：解除锁定");
        SendStatus();
        PushSnapshot();

    } else if (type == "block_adjust") {
        LogWarn("收到指令：禁止调节音量");
        SetAdjustBlocked(true);

    } else if (type == "unblock_adjust") {
        LogWarn("收到指令：恢复调节音量");
        SetAdjustBlocked(false);

    } else if (type == "disable_audio") {
        deviceDisabled_ = true;
        deviceCmdSeq_.fetch_add(1);
        deviceKick_ = true;
        LogWarn("收到指令：禁用声卡（将禁用本机全部播放设备；进程管理员权限=%s）",
                deviceAdmin_.load() ? "是" : "否");
        if (!deviceAdmin_.load()) {
            // 不等状态线程：立即先把降级静音保护打上，杜绝"指令收到后到下一轮巡检之间还在响"
            EngageSoftShield();
        }
        SavePolicyFile();
        SendStatus();
        PushSnapshot();

    } else if (type == "enable_audio") {
        deviceDisabled_ = false;
        deviceKick_ = true;
        LogWarn("收到指令：恢复声卡（解除设备禁用%s）",
                softShield_.load() ? "并解除降级静音保护" : "");
        SavePolicyFile();
        SendStatus();
        PushSnapshot();

    } else if (type == "sync_settings") {
        bool hasVolume = data.Has("volume") && !data["volume"].IsNull();
        bool hasMuted  = data.Has("muted") && !data["muted"].IsNull();
        bool locked = data.Has("locked") ? data["locked"].AsBool(true) : true;

        if (data.Has("block_keys")) {
            blockKeys_ = data["block_keys"].AsBool(true);
            LogInfo("服务器设置：锁定时拦截音量键 = %s", blockKeys_.load() ? "是" : "否");
        }

        float v = hasVolume ? Clamp01(data["volume"].AsNumber(0.5)) : RequestedVolume();
        bool  m = hasMuted ? data["muted"].AsBool(false) : RequestedMuted();

        // 防御"静音 + 音量 0%"这种矛盾策略：它多半是服务器 policy 被历史脏数据污染，
        // 或者教师在静音状态下拖了滑杆。直接照做会让本机变成"静音且音量 0"，
        // 之后一取消静音就是无声，看起来像客户端坏了。这里保留原有音量。
        if (m && v <= 0.005f && RequestedVolume() > 0.005f) {
            LogWarn("服务器下发的策略是“静音 + 音量 0%%”，已忽略音量值，保留 %d%%",
                    Pct(RequestedVolume()));
            v = RequestedVolume();
        }

        LogInfo("同步服务器策略: 音量=%d%% 静音=%s 锁定=%s",
                Pct(v), m ? "是" : "否", locked ? "是" : "否");
        if (!locked && (adjustBlocked_.load() || softShield_.load())) {
            locked = true;
            LogInfo("「禁止调节 / 禁用声卡」生效中，保持锁定");
        }
        SetPolicy(v, m, locked, true);
        if (!locked) {
            lock_.Unlock();
            SavePolicyFile();
        }

    } else if (type == "get_status") {
        SendStatus();

    } else if (type == "ping") {
        SendHeartbeat();

    } else if (type == "disconnect") {
        LogWarn("服务器要求断开连接");

    } else if (type == "register_ack") {
    } else {
        LogDebug("忽略未知指令: %s", type.c_str());
    }
}

void App::OnMessage(const tj::Value& msg) {
    std::string type = msg["msg_type"].AsString();
    tj::Value data = msg["data"];
    if (type.empty()) return;

    if (type == "register_ack") {
        LogInfo("服务器已确认注册: %s", data["message"].AsString("ok").c_str());
    } else if (type == "heartbeat_ack") {
        // 无需处理
    } else if (type == "volume_status") {
        // 服务器回显状态，忽略
    } else {
        HandleCommand(type, data);
    }
}

const char* AppVersion() { return kVersion; }

} // namespace ac
