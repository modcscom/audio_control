#include "net.h"
#include "log.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <chrono>

#pragma comment(lib, "ws2_32.lib")

namespace ac {

namespace {
    bool g_wsaDone = false;

    void EnsureWsa() {
        if (!g_wsaDone) {
            WSADATA wd;
            if (::WSAStartup(MAKEWORD(2, 2), &wd) == 0) g_wsaDone = true;
        }
    }

    void SleepInterruptible(std::atomic<bool>& stop, int ms) {
        int step = 100;
        for (int passed = 0; passed < ms && !stop.load(); passed += step) {
            std::this_thread::sleep_for(std::chrono::milliseconds(step));
        }
    }
}

void NetClient::Start(const std::string& host, int port, MessageHandler onMessage, StateHandler onState) {
    Stop();
    std::lock_guard<std::mutex> lk(lifecycleMtx_);
    EnsureWsa();
    host_ = host;
    port_ = port;
    onMessage_ = std::move(onMessage);
    onState_ = std::move(onState);
    stop_ = false;
    thread_ = std::thread([this]() { Loop(); });
}

void NetClient::Stop() {
    {
        std::lock_guard<std::mutex> lk(lifecycleMtx_);
        stop_ = true;
        CloseSocket();
        if (thread_.joinable()) thread_.join();
        connected_ = false;
    }
}

std::string NetClient::PeerIp() const {
    std::lock_guard<std::mutex> lk(const_cast<std::mutex&>(sockMtx_));
    return peerIp_;
}

void NetClient::CloseSocket() {
    unsigned long long s = sock_.exchange(0);
    if (s != 0) {
        ::shutdown(static_cast<SOCKET>(s), SD_BOTH);
        ::closesocket(static_cast<SOCKET>(s));
    }
}

bool NetClient::Send(const tj::Value& message) {
    if (!connected_.load()) return false;
    std::string payload;
    message.DumpTo(payload);
    payload += '\n';

    std::lock_guard<std::mutex> lk(sendMtx_);
    unsigned long long s = sock_.load();
    if (s == 0) return false;
    SOCKET sock = static_cast<SOCKET>(s);

    const char* p = payload.data();
    int left = static_cast<int>(payload.size());
    while (left > 0) {
        int n = ::send(sock, p, left, 0);
        if (n <= 0) {
            LogWarn("发送失败 (WSA=%d)", ::WSAGetLastError());
            return false;
        }
        p += n;
        left -= n;
    }
    return true;
}

bool NetClient::ConnectOnce(unsigned long long& outSock) {
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;

    BOOL nodelay = TRUE;
    ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

    sockaddr_in addr = { 0 };
    addr.sin_family = AF_INET;
    addr.sin_port = ::htons(static_cast<u_short>(port_));
    if (::InetPtonA(AF_INET, host_.c_str(), &addr.sin_addr) != 1) {
        addrinfo hints = { 0 };
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* res = nullptr;
        if (::getaddrinfo(host_.c_str(), nullptr, &hints, &res) != 0 || !res) {
            ::closesocket(s);
            return false;
        }
        addr.sin_addr = reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr;
        ::freeaddrinfo(res);
    }

    // 非阻塞连接 + 3 秒超时，避免教师端不在线时长时间阻塞
    u_long nonblocking = 1;
    ::ioctlsocket(s, FIONBIO, &nonblocking);

    bool ok = false;
    if (::connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
        ok = true;
    } else {
        int err = ::WSAGetLastError();
        if (err == WSAEWOULDBLOCK) {
            fd_set wf, ef;
            FD_ZERO(&wf); FD_SET(s, &wf);
            FD_ZERO(&ef); FD_SET(s, &ef);
            timeval tv{ 3, 0 };
            int r = ::select(0, nullptr, &wf, &ef, &tv);
            if (r > 0 && FD_ISSET(s, &wf)) {
                int soErr = 0;
                int len = sizeof(soErr);
                ::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &len);
                ok = (soErr == 0);
            }
        }
    }

    if (!ok) {
        ::closesocket(s);
        return false;
    }

    nonblocking = 0;
    ::ioctlsocket(s, FIONBIO, &nonblocking);

    // 关闭 Nagle 后设置 5 秒收发超时，异常链路能及时感知
    int timeoutMs = 15000;
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));

    peerIp_ = std::string();
    char ipbuf[64] = { 0 };
    ::InetNtopA(AF_INET, &addr.sin_addr, ipbuf, sizeof(ipbuf));
    peerIp_ = ipbuf;
    outSock = static_cast<unsigned long long>(s);
    return true;
}

void NetClient::Loop() {
    int backoff = 2;
    std::string buf;
    buf.reserve(8192);

    while (!stop_.load()) {
        unsigned long long s = 0;
        std::string ip = host_ + ":" + std::to_string(port_);
        LogInfo("正在连接服务器 %s ...", ip.c_str());

        if (!ConnectOnce(s)) {
            LogWarn("连接失败，%d 秒后重试", backoff);
            SleepInterruptible(stop_, backoff * 1000);
            backoff = backoff >= 60 ? 60 : backoff * 2;
            continue;
        }

        {
            std::lock_guard<std::mutex> lk(sockMtx_);
            peerIp_ = ip;
        }
        sock_ = s;
        connected_ = true;
        backoff = 2;
        buf.clear();
        LogInfo("已连接到服务器 %s", ip.c_str());
        if (onState_) onState_(true);

        SOCKET sock = static_cast<SOCKET>(s);
        char chunk[4096];
        bool alive = true;

        while (alive && !stop_.load()) {
            fd_set rf;
            FD_ZERO(&rf);
            FD_SET(sock, &rf);
            timeval tv{ 0, 300000 };   // 300ms，便于及时响应 Stop
            int r = ::select(0, &rf, nullptr, nullptr, &tv);
            if (r < 0) { alive = false; break; }
            if (r == 0) continue;

            int n = ::recv(sock, chunk, sizeof(chunk), 0);
            if (n <= 0) {
                if (n < 0) LogWarn("接收失败 (WSA=%d)", ::WSAGetLastError());
                alive = false;
                break;
            }
            buf.append(chunk, n);

            size_t pos;
            while ((pos = buf.find('\n')) != std::string::npos) {
                std::string line = buf.substr(0, pos);
                buf.erase(0, pos + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) continue;

                tj::Value msg;
                std::string err;
                if (!tj::Value::Parse(line, msg, &err)) {
                    LogWarn("收到无法解析的消息: %s", err.c_str());
                    continue;
                }
                if (onMessage_) {
                    try {
                        onMessage_(msg);
                    } catch (const std::exception& e) {
                        LogError("处理消息异常: %s", e.what());
                    } catch (...) {
                        LogError("处理消息异常: 未知错误");
                    }
                }
            }
            if (buf.size() > 1024 * 512) {
                LogWarn("接收缓冲区超限，已清空");
                buf.clear();
            }
        }

        connected_ = false;
        if (onState_) onState_(false);
        CloseSocket();
        LogWarn("与服务器的连接已断开");
        if (!stop_.load()) {
            SleepInterruptible(stop_, backoff * 1000);
            backoff = backoff >= 60 ? 60 : backoff * 2;
        }
    }
    connected_ = false;
    LogInfo("网络线程退出");
}

} // namespace ac
