// ---------------------------------------------------------------------------
//  kbhook.h - 音量键拦截（低级键盘钩子，需在交互式用户会话中运行）
// ---------------------------------------------------------------------------
#pragma once

#include <windows.h>
#include <atomic>
#include <thread>

namespace ac {

class KeyBlocker {
public:
    KeyBlocker() = default;
    ~KeyBlocker() { Stop(); }

    void Start();
    void Stop();
    void SetBlocked(bool blocked) { blocked_ = blocked; }
    bool IsBlocked() const { return blocked_.load(); }
    bool IsActive() const { return active_.load(); }

private:
    static LRESULT CALLBACK HookProc(int nCode, WPARAM wParam, LPARAM lParam);
    void Loop();

    std::thread          thread_;
    std::atomic<bool>    blocked_{ false };
    std::atomic<bool>    active_{ false };
    std::atomic<bool>    stop_{ false };
    std::atomic<DWORD>   threadId_{ 0 };
    static HHOOK         hook_;
};

} // namespace ac
