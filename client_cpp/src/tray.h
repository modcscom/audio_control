// ---------------------------------------------------------------------------
//  tray.h - 系统托盘图标与菜单（退出需管理密码）
// ---------------------------------------------------------------------------
#pragma once

#include <windows.h>
#include <shellapi.h>
#include <functional>
#include <string>

namespace ac {

class Tray {
public:
    using Callback = std::function<void()>;
    using TextProvider = std::function<std::wstring()>;

    ~Tray() { Destroy(); }

    // exitPassword 为空表示禁止退出（只能由教师端解除锁定）
    bool Create(HINSTANCE hinst, Callback onExit, Callback onReconnect,
                Callback onOpenLogs, std::wstring exitPassword);
    void Destroy();

    void SetTooltip(const std::wstring& text);
    void SetInfoProvider(TextProvider provider) { infoProvider_ = std::move(provider); }
    void Balloon(const std::wstring& title, const std::wstring& text, DWORD flags = NIIF_INFO);
    void UpdateStatus();

    // 弹出密码框；校验通过返回 true
    bool AskPassword();

    int Run();
    void Quit();

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void ShowMenu();
    void HandleCommand(UINT id);
    void ApplyTooltip();
    bool AddIcon();
    void ScheduleAddIcon();

    HWND            hwnd_ = nullptr;
    HINSTANCE       hinst_ = nullptr;
    NOTIFYICONDATAW nid_{};
    HMENU           menu_ = nullptr;
    Callback        onExit_;
    Callback        onReconnect_;
    Callback        onOpenLogs_;
    TextProvider    infoProvider_;
    std::wstring    tooltip_ = L"Audio Endpoint Host - starting";
    std::wstring    exitPassword_;
    bool            added_ = false;
    bool            menuOpen_ = false;
    bool            pendingRefresh_ = false;
    ULONGLONG       lastMenuTick_ = 0;
    UINT            msgTaskbarCreated_ = 0;
    int             addAttempts_ = 0;

    static Tray* self_;
};

} // namespace ac
