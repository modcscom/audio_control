#include "kbhook.h"
#include "log.h"

namespace ac {

namespace {
    KeyBlocker* g_self = nullptr;

    bool IsBlockedKey(DWORD vk) {
        return vk == VK_VOLUME_MUTE || vk == VK_VOLUME_UP || vk == VK_VOLUME_DOWN;
    }
}

HHOOK KeyBlocker::hook_ = nullptr;

void KeyBlocker::Start() {
    if (thread_.joinable()) return;
    stop_ = false;
    if (!g_self) g_self = this;
    thread_ = std::thread([this]() { Loop(); });
}

void KeyBlocker::Stop() {
    stop_ = true;
    DWORD tid = threadId_.load();
    if (tid) ::PostThreadMessageW(tid, WM_QUIT, 0, 0);
    if (thread_.joinable()) thread_.join();
    active_ = false;
}

LRESULT CALLBACK KeyBlocker::HookProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && g_self && g_self->blocked_.load()) {
        KBDLLHOOKSTRUCT* kb = reinterpret_cast<KBDLLHOOKSTRUCT*>(lParam);
        if (kb && IsBlockedKey(kb->vkCode)) {
            return 1;   // 吞掉音量键
        }
    }
    return ::CallNextHookEx(hook_, nCode, wParam, lParam);
}

void KeyBlocker::Loop() {
    threadId_ = ::GetCurrentThreadId();
    LogInfo("音量键拦截线程启动 (tid=%lu)", static_cast<unsigned long>(threadId_.load()));

    hook_ = ::SetWindowsHookExW(WH_KEYBOARD_LL, &KeyBlocker::HookProc, ::GetModuleHandleW(nullptr), 0);
    if (!hook_) {
        LogError("安装键盘钩子失败: %lu", ::GetLastError());
        return;
    }
    active_ = true;
    LogInfo("键盘钩子已安装，音量键拦截%s", blocked_.load() ? "生效" : "待命");

    MSG msg;
    while (!stop_.load() && ::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }

    if (hook_) {
        ::UnhookWindowsHookEx(hook_);
        hook_ = nullptr;
    }
    active_ = false;
    threadId_ = 0;
    LogInfo("音量键拦截线程退出");
}

} // namespace ac
