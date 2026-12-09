// ---------------------------------------------------------------------------
//  net.h - TCP 长连接客户端（行分隔 JSON，自动重连）
// ---------------------------------------------------------------------------
#pragma once

#include "json.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace ac {

class NetClient {
public:
    using MessageHandler = std::function<void(const tj::Value&)>;
    using StateHandler   = std::function<void(bool connected)>;

    NetClient() = default;
    ~NetClient() { Stop(); }

    NetClient(const NetClient&) = delete;
    NetClient& operator=(const NetClient&) = delete;

    void Start(const std::string& host, int port, MessageHandler onMessage, StateHandler onState);
    void Stop();
    bool Send(const tj::Value& message);
    bool IsConnected() const { return connected_.load(); }
    std::string PeerIp() const;

private:
    void Loop();
    bool ConnectOnce(unsigned long long& outSock);
    void CloseSocket();

    std::string    host_;
    int            port_ = 0;
    MessageHandler onMessage_;
    StateHandler   onState_;
    std::thread    thread_;
    std::mutex     lifecycleMtx_;
    std::mutex     sendMtx_;
    std::mutex     sockMtx_ = {};
    std::atomic<bool>               stop_{ false };
    std::atomic<bool>               connected_{ false };
    std::atomic<unsigned long long> sock_{ 0 };
    std::string    peerIp_;
};

} // namespace ac
