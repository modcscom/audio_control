#include "tray.h"
#include "resource.h"
#include "log.h"

#include <shellapi.h>

#pragma comment(lib, "shell32.lib")

namespace ac {

Tray* Tray::self_ = nullptr;

namespace {
    const UINT WM_TRAY_CALLBACK = WM_APP + 1;
    const UINT WM_TRAY_REFRESH  = WM_APP + 2;
    const UINT_PTR kTimerAddIcon = 1;
    const UINT ID_STATUS = 1001;
    const UINT ID_RECONNECT = 1002;
    const UINT ID_LOGS = 1003;
    const UINT ID_EXIT = 1004;

    std::wstring ExeDirForLog() {
        wchar_t path[MAX_PATH] = { 0 };
        ::GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring p = path;
        size_t pos = p.find_last_of(L"\\/");
        return pos == std::wstring::npos ? L"." : p.substr(0, pos);
    }

    // ---- 退出密码框（纯 Win32，无对话框资源依赖） ----
    namespace pwd {
        const wchar_t* kClass = L"AudioClientPwdWnd";
        const int ID_EDIT = 3001;
        const int ID_OK = 3002;
        const int ID_CANCEL = 3003;

        std::wstring g_expected;
        bool  g_accepted = false;
        HWND  g_edit = nullptr;

        LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
            switch (msg) {
            case WM_CREATE: {
                HINSTANCE hi = reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
                HWND label = ::CreateWindowExW(0, L"STATIC",
                    L"Exit will release audio control on this PC.\r\nAdministrator password:",
                    WS_CHILD | WS_VISIBLE | SS_LEFT, 18, 14, 330, 40, hwnd, nullptr, hi, nullptr);
                g_edit = ::CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
                    18, 60, 330, 26, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_EDIT)), hi, nullptr);
                HWND ok = ::CreateWindowExW(0, L"BUTTON", L"OK",
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                    168, 102, 80, 28, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_OK)), hi, nullptr);
                HWND cancel = ::CreateWindowExW(0, L"BUTTON", L"Cancel",
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                    258, 102, 80, 28, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_CANCEL)), hi, nullptr);

                HFONT font = reinterpret_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));
                HWND all[] = { label, g_edit, ok, cancel };
                for (HWND c : all) ::SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
                ::SetFocus(g_edit);
                return 0;
            }
            case WM_COMMAND: {
                int id = LOWORD(wp);
                if (id == ID_OK) {
                    wchar_t buf[256] = { 0 };
                    ::GetWindowTextW(g_edit, buf, 256);
                    if (g_expected == buf) {
                        g_accepted = true;
                        ::DestroyWindow(hwnd);
                    } else {
                        LogWarn("退出密码校验失败");
                        ::MessageBoxW(hwnd, L"Incorrect password.", L"Audio Endpoint Host", MB_ICONWARNING | MB_OK);
                        ::SetFocus(g_edit);
                        ::SendMessageW(g_edit, EM_SETSEL, 0, -1);
                    }
                    return 0;
                }
                if (id == ID_CANCEL) {
                    ::DestroyWindow(hwnd);
                    return 0;
                }
                break;
            }
            case WM_CLOSE:
                ::DestroyWindow(hwnd);
                return 0;
            default:
                break;
            }
            return ::DefWindowProcW(hwnd, msg, wp, lp);
        }
    }
}

bool Tray::Create(HINSTANCE hinst, Callback onExit, Callback onReconnect,
                  Callback onOpenLogs, std::wstring exitPassword) {
    hinst_ = hinst;
    onExit_ = std::move(onExit);
    onReconnect_ = std::move(onReconnect);
    onOpenLogs_ = std::move(onOpenLogs);
    exitPassword_ = std::move(exitPassword);
    self_ = this;

    const wchar_t* cls = L"AudioHostCls";
    WNDCLASSEXW wc = { 0 };
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &Tray::WndProc;
    wc.hInstance = hinst_;
    wc.lpszClassName = cls;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    if (!::RegisterClassExW(&wc) && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        LogError("注册托盘窗口类失败: %lu", ::GetLastError());
        return false;
    }

    // 用隐藏的顶层窗口，而不是 message-only 窗口（HWND_MESSAGE）。
    // message-only 窗口不是真正的前台候选，SetForegroundWindow() 会失败，
    // 菜单可能一弹出就失去激活/被系统收起；隐藏顶层窗口是托盘程序的标准做法。
    hwnd_ = ::CreateWindowExW(0, cls, L"AudioClientTray", WS_OVERLAPPED,
                              0, 0, 0, 0, nullptr, nullptr, hinst_, nullptr);
    if (!hwnd_) {
        LogError("创建托盘窗口失败: %lu", ::GetLastError());
        return false;
    }

    nid_ = { 0 };
    nid_.cbSize = sizeof(nid_);
    nid_.hWnd = hwnd_;
    nid_.uID = 1;
    nid_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    nid_.uCallbackMessage = WM_TRAY_CALLBACK;
    nid_.hIcon = static_cast<HICON>(::LoadImageW(hinst_, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                                                16, 16, LR_DEFAULTCOLOR));
    if (!nid_.hIcon) nid_.hIcon = ::LoadIconW(nullptr, IDI_APPLICATION);
    wcsncpy_s(nid_.szTip, tooltip_.c_str(), _TRUNCATE);

    // 登录计划任务可能比任务栏（explorer）更早启动，此时 Shell_NotifyIcon(NIM_ADD)
    // 会直接失败。这里不当作致命错误，而是定时重试，并监听 TaskbarCreated
    // （explorer 重启/任务栏重建时也要重新添加图标）。
    msgTaskbarCreated_ = ::RegisterWindowMessageW(L"TaskbarCreated");

    if (!AddIcon()) {
        DWORD err = ::GetLastError();
        addAttempts_ = 1;
        LogWarn("添加托盘图标失败（任务栏可能尚未就绪），将自动重试: %lu", err);
        ScheduleAddIcon();
    }

    menu_ = ::CreatePopupMenu();
    ::AppendMenuW(menu_, MF_STRING, ID_STATUS, L"查看运行状态");
    ::AppendMenuW(menu_, MF_STRING, ID_RECONNECT, L"重新连接服务器");
    ::AppendMenuW(menu_, MF_STRING, ID_LOGS, L"打开日志目录");
    ::AppendMenuW(menu_, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu_, MF_STRING, ID_EXIT,
                  exitPassword_.empty() ? L"退出（已禁用）" : L"退出");
    return true;
}

bool Tray::AddIcon() {
    if (added_ || !hwnd_) return added_;
    wcsncpy_s(nid_.szTip, tooltip_.c_str(), _TRUNCATE);
    nid_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    if (!::Shell_NotifyIconW(NIM_ADD, &nid_)) return false;
    nid_.uVersion = NOTIFYICON_VERSION_4;
    ::Shell_NotifyIconW(NIM_SETVERSION, &nid_);
    added_ = true;
    ::KillTimer(hwnd_, kTimerAddIcon);
    if (addAttempts_ > 0) {
        LogInfo("托盘图标已添加（重试 %d 次后成功）", addAttempts_);
    }
    return true;
}

void Tray::ScheduleAddIcon() {
    if (hwnd_) ::SetTimer(hwnd_, kTimerAddIcon, 1000, nullptr);
}

void Tray::Destroy() {
    if (hwnd_) ::KillTimer(hwnd_, kTimerAddIcon);
    if (added_) {
        ::Shell_NotifyIconW(NIM_DELETE, &nid_);
        added_ = false;
    }
    if (menu_) { ::DestroyMenu(menu_); menu_ = nullptr; }
    if (hwnd_) { ::DestroyWindow(hwnd_); hwnd_ = nullptr; }
    if (self_ == this) self_ = nullptr;
}

void Tray::ApplyTooltip() {
    if (!added_) return;
    wcsncpy_s(nid_.szTip, tooltip_.c_str(), _TRUNCATE);
    nid_.uFlags = NIF_TIP | NIF_SHOWTIP;
    ::Shell_NotifyIconW(NIM_MODIFY, &nid_);
}

void Tray::SetTooltip(const std::wstring& text) {
    // 文本没变就不必 NIM_MODIFY；菜单打开期间也不改图标，
    // 避免图标刷新把正在显示的菜单顶掉。
    if (text == tooltip_) return;
    tooltip_ = text;
    if (menuOpen_) {
        pendingRefresh_ = true;
        return;
    }
    ApplyTooltip();
}

void Tray::UpdateStatus() {
    if (hwnd_) ::PostMessageW(hwnd_, WM_TRAY_REFRESH, 0, 0);
}

void Tray::Balloon(const std::wstring& title, const std::wstring& text, DWORD flags) {
    if (!added_) return;
    NOTIFYICONDATAW n = nid_;
    n.uFlags = NIF_INFO;
    n.dwInfoFlags = flags;
    wcsncpy_s(n.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(n.szInfo, text.c_str(), _TRUNCATE);
    ::Shell_NotifyIconW(NIM_MODIFY, &n);
}

bool Tray::AskPassword() {
    if (exitPassword_.empty()) {
        Balloon(L"已禁止退出", L"本客户端已禁用退出，只能由教师端解除锁定。", NIIF_WARNING);
        return false;
    }

    static bool clsReady = false;
    if (!clsReady) {
        WNDCLASSEXW wc = { 0 };
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &pwd::Proc;
        wc.hInstance = hinst_;
        wc.lpszClassName = pwd::kClass;
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        if (!::RegisterClassExW(&wc) && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            LogError("注册密码窗口类失败: %lu", ::GetLastError());
            return false;
        }
        clsReady = true;
    }

    pwd::g_expected = exitPassword_;
    pwd::g_accepted = false;
    pwd::g_edit = nullptr;

    RECT work = { 0, 0, 800, 600 };
    ::SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int w = 380, h = 178;
    int x = work.left + ((work.right - work.left) - w) / 2;
    int y = work.top + ((work.bottom - work.top) - h) / 2;

    HWND dlg = ::CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_TOPMOST, pwd::kClass, L"退出确认",
                                 WS_POPUP | WS_CAPTION | WS_SYSMENU,
                                 x, y, w, h, nullptr, nullptr, hinst_, nullptr);
    if (!dlg) {
        LogError("创建退出密码框失败: %lu", ::GetLastError());
        return false;
    }

    ::ShowWindow(dlg, SW_SHOW);
    ::SetForegroundWindow(dlg);
    ::UpdateWindow(dlg);

    MSG msg;
    bool quitPosted = false;
    while (::IsWindow(dlg) && ::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_QUIT) {
            quitPosted = true;
            break;
        }
        if (!::IsDialogMessageW(dlg, &msg)) {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
        }
    }
    if (::IsWindow(dlg)) ::DestroyWindow(dlg);
    if (quitPosted) ::PostQuitMessage(0);
    return pwd::g_accepted;
}

void Tray::ShowMenu() {
    if (!menu_ || !hwnd_ || menuOpen_) return;
    // NOTIFYICON_VERSION_4 下右键会先后送 WM_RBUTTONUP / WM_CONTEXTMENU，
    // 两条都触发时只认第一条，避免菜单刚弹出就被第二次调用关掉。
    const ULONGLONG now = ::GetTickCount64();
    if (now - lastMenuTick_ < 300) return;
    lastMenuTick_ = now;

    if (infoProvider_) {
        std::wstring s = infoProvider_();
        std::wstring item = L"状态：" + s;
        ::ModifyMenuW(menu_, ID_STATUS, MF_BYCOMMAND | MF_STRING, ID_STATUS, item.c_str());
    }
    ::EnableMenuItem(menu_, ID_EXIT, MF_BYCOMMAND | (exitPassword_.empty() ? MF_GRAYED : MF_ENABLED));
    ::SetForegroundWindow(hwnd_);
    POINT pt;
    ::GetCursorPos(&pt);
    menuOpen_ = true;
    // TPM_RETURNCMD：直接拿到选中项，不依赖 WM_COMMAND 回传，
    // 菜单模态循环里也不会再重入 ShowMenu。
    const UINT cmd = static_cast<UINT>(::TrackPopupMenu(
        menu_, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_LEFTBUTTON,
        pt.x, pt.y, 0, hwnd_, nullptr));
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    menuOpen_ = false;
    if (pendingRefresh_) {
        pendingRefresh_ = false;
        ApplyTooltip();
    }
    if (cmd) HandleCommand(cmd);
}

void Tray::HandleCommand(UINT id) {
    switch (id) {
    case ID_STATUS:
        if (infoProvider_) Balloon(L"Audio Endpoint Host", infoProvider_(), NIIF_INFO);
        break;
    case ID_RECONNECT:
        if (onReconnect_) onReconnect_();
        break;
    case ID_LOGS:
        if (onOpenLogs_) {
            onOpenLogs_();
        } else {
            ::ShellExecuteW(nullptr, L"open", (ExeDirForLog() + L"\\logs").c_str(),
                            nullptr, nullptr, SW_SHOWNORMAL);
        }
        break;
    case ID_EXIT:
        if (exitPassword_.empty()) {
            Balloon(L"已禁止退出", L"本客户端已禁用退出，只能由教师端解除锁定。", NIIF_WARNING);
        } else if (onExit_) {
            onExit_();
        }
        break;
    default:
        break;
    }
}

LRESULT CALLBACK Tray::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Tray* self = self_;
    if (self && self->msgTaskbarCreated_ && msg == self->msgTaskbarCreated_) {
        // explorer 重启或任务栏重建：旧图标已消失，重新添加。
        LogInfo("检测到任务栏已创建/重建，重新添加托盘图标");
        self->added_ = false;
        self->addAttempts_ = 0;
        if (!self->AddIcon()) self->ScheduleAddIcon();
        return 0;
    }
    switch (msg) {
    case WM_TIMER:
        if (self && wp == kTimerAddIcon) {
            if (self->AddIcon()) return 0;
            self->addAttempts_++;
            if (self->addAttempts_ <= 5 || self->addAttempts_ % 30 == 0) {
                LogWarn("添加托盘图标仍失败（第 %d 次重试），任务栏可能尚未就绪",
                        self->addAttempts_);
            }
            return 0;
        }
        break;

    case WM_TRAY_CALLBACK:
        if (!self) break;
        switch (LOWORD(lp)) {
        case WM_LBUTTONDBLCLK:
            if (self->infoProvider_) {
                self->Balloon(L"Audio Endpoint Host", self->infoProvider_(), NIIF_INFO);
            }
            break;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:
            self->ShowMenu();
            break;
        default:
            break;
        }
        return 0;

    case WM_COMMAND:
        if (!self) break;
        self->HandleCommand(LOWORD(wp));
        return 0;

    case WM_TRAY_REFRESH:
        if (self) {
            if (self->menuOpen_) {
                self->pendingRefresh_ = true;
            } else if (self->infoProvider_) {
                self->SetTooltip(self->infoProvider_());
            }
        }
        return 0;

    case WM_QUERYENDSESSION:
        return TRUE;
    case WM_ENDSESSION:
        if (wp && self && self->onExit_) self->onExit_();
        return 0;

    case WM_CLOSE:
        // 关键：忽略外部 WM_CLOSE（任务管理器"结束任务"、其它程序的关闭请求），
        // 只有托盘菜单通过密码校验后才会真正退出。
        return 0;

    case WM_DESTROY:
        ::PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
}

int Tray::Run() {
    MSG msg;
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void Tray::Quit() {
    ::PostQuitMessage(0);
}

} // namespace ac
