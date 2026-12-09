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
#include <functional>
#include <string>
#include <thread>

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
    bool LoadPolicyFile(float& volume, bool& muted, bool& locked);

    AppConfig cfg_;
    bool interactive_ = true;
    bool guardEnabled_ = false;   // 仅在托盘模式下由守护进程互保

    NetClient   net_;
    VolumeLock  lock_;
    KeyBlocker  keys_;

    std::thread       statusThread_;
    std::atomic<bool> stop_{ false };
    std::atomic<bool> blockKeys_{ true };

    std::function<void(const Snapshot&)> statusListener_;
};

} // namespace ac
