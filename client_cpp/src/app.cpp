#include "app.h"
#include "audio.h"
#include "guard.h"
#include "log.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winternl.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

namespace ac {

namespace {
    const char* kVersion = "2.3.3";

    std::string WideToUtf8(const std::wstring& w) {
        if (w.empty()) return "";
        int n = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (n <= 0) return "";
        std::string out(static_cast<size_t>(n), '\0');
        ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &out[0], n, nullptr, nullptr);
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
    bool  restored = cfg_.persistPolicy && LoadPolicyFile(savedVol, savedMuted, savedLocked) && savedLocked;
    if (restored) {
        lock_.SetTarget(savedVol, savedMuted, true, false);
        LogWarn("已恢复上次的锁定策略: 音量=%d%% 静音=%s（离线也保持锁定）",
                Pct(savedVol), savedMuted ? "是" : "否");
    } else {
        // 初次运行不改写学生机现有音量
        lock_.SetTarget(devVol, devMuted, false, false);
    }
    keys_.SetBlocked(blockKeys_.load() && lock_.IsLocked());

    // close_volume_ui：锁定时自动关掉系统音量弹窗，必须在 Start() 之前设好
    lock_.SetCloseVolumeUi(cfg_.closeVolumeUi);
    if (cfg_.closeVolumeUi == 0) {
        LogInfo("close_volume_ui=0：只抢写音量，不关闭系统音量弹窗");
    } else if (cfg_.closeVolumeUi >= 2) {
        LogInfo("已启用 close_volume_ui=2（激进模式）：锁定期间除已知音量面板外，"
                "置顶且无标题的小浮层也会被关掉");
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
    if (s.locked) {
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
    d.Set("volume", tj::Value(static_cast<double>(s.volume)));
    d.Set("muted", tj::Value(s.muted));
    d.Set("locked", tj::Value(s.locked));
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
    Snapshot prev;

    while (!stop_.load()) {
        auto now = steady_clock::now();

        if (net_.IsConnected() &&
            duration_cast<seconds>(now - lastHeartbeat).count() >= cfg_.heartbeatSec) {
            lastHeartbeat = now;
            SendHeartbeat();
        }

        if (duration_cast<milliseconds>(now - lastPush).count() >= 700) {
            lastPush = now;
            Snapshot cur = GetSnapshot();
            if (cur.volume != prev.volume || cur.muted != prev.muted ||
                cur.locked != prev.locked || cur.connected != prev.connected ||
                cur.keysBlocked != prev.keysBlocked || cur.audioReady != prev.audioReady) {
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
    lock_.SetTarget(volume, muted, locked);
    keys_.SetBlocked(blockKeys_.load() && locked);
    if (save) SavePolicyFile();
    SendStatus();
    PushSnapshot();
}

void App::SavePolicyFile() {
    if (!cfg_.persistPolicy) return;
    tj::Value v = tj::Value::Object();
    double vv = std::round(static_cast<double>(lock_.TargetVolume()) * 1000.0) / 1000.0;
    v.Set("volume", tj::Value(vv));
    v.Set("muted", tj::Value(lock_.TargetMuted()));
    v.Set("locked", tj::Value(lock_.IsLocked()));
    v.Set("block_keys", tj::Value(blockKeys_.load()));
    v.Set("version", tj::Value(kVersion));

    WriteTextFile(PolicyPath(), v.Dump());
}

bool App::LoadPolicyFile(float& volume, bool& muted, bool& locked) {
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
    return true;
}

void App::HandleCommand(const std::string& type, const tj::Value& data) {
    if (type == "set_volume") {
        float v = Clamp01(data["volume"].AsNumber(-1.0));
        if (data["volume"].IsNull()) return;
        // 只改音量，不擅自改动静音状态（避免教师端静音被误解除）
        SetPolicy(v, lock_.TargetMuted(), true, true);
        LogInfo("收到指令：设置音量 %d%%", Pct(v));

    } else if (type == "mute") {
        SetPolicy(lock_.TargetVolume(), true, true, true);
        LogInfo("收到指令：静音");

    } else if (type == "unmute") {
        SetPolicy(lock_.TargetVolume(), false, true, true);
        LogInfo("收到指令：取消静音");

    } else if (type == "lock") {
        SetPolicy(lock_.TargetVolume(), lock_.TargetMuted(), true, true);
        LogInfo("收到指令：锁定音量（%d%%%s）", Pct(lock_.TargetVolume()),
                lock_.TargetMuted() ? " 静音" : "");

    } else if (type == "unlock") {
        lock_.Unlock();
        keys_.SetBlocked(false);
        SavePolicyFile();
        LogInfo("收到指令：解除锁定");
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

        float v = hasVolume ? Clamp01(data["volume"].AsNumber(0.5)) : lock_.TargetVolume();
        bool  m = hasMuted ? data["muted"].AsBool(false) : lock_.TargetMuted();

        // 防御"静音 + 音量 0%"这种矛盾策略：它多半是服务器 policy 被历史脏数据污染，
        // 或者教师在静音状态下拖了滑杆。直接照做会让本机变成"静音且音量 0"，
        // 之后一取消静音就是无声，看起来像客户端坏了。这里保留原有音量。
        if (m && v <= 0.005f && lock_.TargetVolume() > 0.005f) {
            LogWarn("服务器下发的策略是“静音 + 音量 0%%”，已忽略音量值，保留 %d%%",
                    Pct(lock_.TargetVolume()));
            v = lock_.TargetVolume();
        }

        LogInfo("同步服务器策略: 音量=%d%% 静音=%s 锁定=%s",
                Pct(v), m ? "是" : "否", locked ? "是" : "否");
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
