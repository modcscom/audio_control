// ---------------------------------------------------------------------------
//  app.h - 客户端业务逻辑（连接、指令处理、状态上报、锁定联动）
// ---------------------------------------------------------------------------
#pragma once

// winsock2 必须先于 windows.h 包含
#include <winsock2.h>
#include <ws2tcpip.h>

#include "config.h"
#include "lock.h"
#include "kbhook.h"
#include "net.h"
#include "json.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ac {

// 编译进本 exe 的版本号（体检报告、启动日志、教师端都用它）
const char* AppVersion();

class App {
public:
    struct Snapshot {
        float volume = 0.0f;        // 锁定期间=目标值，否则=设备实际值
        bool  muted = false;
        bool  locked = false;
        bool  connected = false;
        bool  keysBlocked = false;
        bool  audioReady = false;
        // 设备实际值（永远来自采样），用于诊断"是否有第三方在改音量"
        float deviceVolume = 0.0f;
        bool  deviceMuted = false;
        bool  muteFallback = false;
        unsigned fights = 0;
        std::string device;
        // v2.4：禁用声卡（真正禁用播放设备）/ 禁止调节（强制锁定 + 关面板 + 拦键）
        bool  deviceDisabled = false;
        bool  adjustBlocked = false;
        bool  deviceAdmin = false;      // 客户端是否具备修改设备状态的权限
        std::string deviceError;        // 最近一次禁用/恢复失败的原因
    };

    static App& Get();

    // guard=true 时启用守护进程互保（仅托盘交互模式需要）
    bool Start(const AppConfig& cfg, bool interactive, bool guard = false);
    void Stop();
    void Reconnect();

    Snapshot GetSnapshot() const;
    const AppConfig& Config() const { return cfg_; }
    void SetStatusListener(std::function<void(const Snapshot&)> fn) { statusListener_ = std::move(fn); }

    // 是否为交互式（托盘）会话
    bool Interactive() const { return interactive_; }

private:
    App() = default;
    ~App() = default;
    App(const App&) = delete;
    App& operator=(const App&) = delete;

    void OnMessage(const tj::Value& msg);
    void OnConnection(bool connected);
    void HandleCommand(const std::string& type, const tj::Value& data);
    void StatusLoop();
    void SendRegister();
    void SendStatus();
    void SendHeartbeat();
    void PushSnapshot();

    tj::Value BuildRegisterData();
    Snapshot  BuildSnapshot(const AudioState& st) const;

    // 统一的策略入口：所有指令只改期望值，由锁定线程落地
    void SetPolicy(float volume, bool muted, bool locked, bool save);
    void SavePolicyFile();
    bool LoadPolicyFile(float& volume, bool& muted, bool& locked,
                        bool* adjustBlocked = nullptr, bool* deviceDisabled = nullptr,
                        std::vector<std::wstring>* deviceIds = nullptr);

    // 禁用/恢复声卡：期望状态在 deviceDisabled_，由状态线程按需落地。
    // 每次操作都会回查设备真实状态，端点禁不掉时退而禁用它的父设备（声卡适配器）。
    void ApplyDeviceState();
    // v2.4.2 降级保护：无法真正禁用设备（进程未提权 / PnP 全部失败）时，
    // 退而强制「音量 0% + 静音 + 锁定 + 拦音量键 + 关音量弹窗」，保证课堂一定无声。
    // 期间老师下发的策略会被暂存，解除禁用后原样恢复。
    void EngageSoftShield();
    void ReleaseSoftShield();
    void ForceShieldOutput();
    // 老师"请求的"策略（降级保护期间是暂存值，而不是被强制成的 0%/静音）
    float RequestedVolume() const;
    bool  RequestedMuted() const;
    bool  RequestedLocked() const;
    // 禁止调节：强制锁定 + 激进关闭音量弹窗 + 拦截音量键
    void SetAdjustBlocked(bool on);

    AppConfig cfg_;
    bool interactive_ = true;
    bool guardEnabled_ = false;   // 仅在托盘模式下由守护进程互保

    NetClient   net_;
    VolumeLock  lock_;
    KeyBlocker  keys_;

    std::thread       statusThread_;
    std::atomic<bool> stop_{ false };
    std::atomic<bool> blockKeys_{ true };

    // v2.4 新增状态
    std::atomic<bool> deviceDisabled_{ false };   // 期望：禁用声卡
    std::atomic<bool> deviceApplied_{ false };    // 实际：声卡已被禁用（用于上报/界面）
    std::atomic<bool> adjustBlocked_{ false };    // 期望：禁止调节
    std::atomic<bool> deviceAdmin_{ false };      // 是否已提权
    mutable std::mutex devMtx_;
    // 已被我们禁用（或尝试禁用）的 PnP 实例 ID：通常是播放端点 SWD\MMDEVAPI\...，
    // 端点禁不掉时是它的父设备（声卡适配器 HDAUDIO\... / USB\...）。持久化，用于恢复。
    std::vector<std::wstring> disabledEndpoints_;
    std::string deviceError_;                     // 最近一次设备操作错误（UTF-8）
    std::chrono::steady_clock::time_point deviceRetryAt_{};   // 失败退避：这之前不再重试
    std::atomic<bool> deviceKick_{ false };                   // 收到新指令：立刻清除退避，马上重试
    std::chrono::steady_clock::time_point restoreGraceUntil_{}; // 恢复父设备后，等子端点节点重新出现的宽限期

    // v2.4.2 降级静音保护（软禁用）。锁 devMtx_ 保护 *_ 这些字段
    std::atomic<bool> softShield_{ false };
    bool  shieldHas_ = false;        // 是否暂存了老师此前的策略
    float shieldVol_ = 0.0f;
    bool  shieldMuted_ = false;
    bool  shieldLocked_ = false;
    std::atomic<int>  deviceCmdSeq_{ 0 };    // 每次收到 disable_audio 自增，用于"同一指令只告警一次"
    int  deviceAdminWarnedSeq_ = -1;
    bool deviceAllOffLogged_ = false;        // "播放端点已全部停用"只记一次日志

    std::function<void(const Snapshot&)> statusListener_;
};

} // namespace ac
