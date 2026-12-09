#include "uiclose.h"
#include "log.h"

#include <windows.h>
#include <cstdio>
#include <string>
#include <vector>

namespace ac {

namespace {

    // -----------------------------------------------------------------------
    //  匹配策略（真机实测 + 保守兜底）
    //
    //  实测 Windows 10 22H2：点任务栏扬声器图标会把 SndVol.exe 拉起来，
    //  屏幕上那块竖条面板就是它的一个普通 #32770 对话框：
    //      class=#32770  size=84x343  WS_EX_TOPMOST=1  Z 序第 0 个
    //  也就是说——**靠类名根本认不出它**（#32770 是所有对话框的通用类名），
    //  唯一可靠的判据是"宿主进程是 SndVol.exe"。所以：
    //
    //    规则 1（首选）：可见顶层窗口 + 尺寸合理 + 进程是 SndVol.exe → 关掉
    //    规则 2（兜底）：Win11 等版本里音量浮层挂在系统外壳的 XAML 浮岛上，
    //                   这时才回退到"类名候选 + 外壳进程 + 标题黑名单"
    //
    //  为什么限制只扫 Z 序前 64 个窗口：EnumWindows 是按 Z 序返回的，
    //  音量面板是 TOPMOST，永远在最前面（实测 idx=0）。只扫前面一小截，
    //  就能把 OpenProcess 的次数从"几百次/100ms"降到"几十次/100ms"，
    //  锁定线程的开销可以忽略。
    // -----------------------------------------------------------------------

    constexpr int kMaxProbe = 64;      // 每轮最多检查多少个顶层窗口
    constexpr int kMinSide = 40;       // 小于这个尺寸的窗口不可能是音量面板
    constexpr int kMaxSide = 1400;     // 大于这个尺寸的多半是别的窗口

    // 外壳进程（规则 2 用）
    const wchar_t* kHostProcs[] = {
        L"ShellExperienceHost.exe",   // Win10 UWP 浮层宿主
        L"ShellHost.exe",             // Win11 宿主
        L"explorer.exe",              // 部分版本由资源管理器画
    };

    // XAML 浮层容器类名（包含匹配，大小写不敏感）
    const wchar_t* kClassParts[] = {
        L"Windows.UI.Core.CoreWindow",
        L"NativeHWNDHost",
        L"XamlExplorerHostIslandWindow",
        L"TopLevelWindowForOverflowXamlIsland",
        L"Shell_VolumeToast",
        L"VolumeOSD",
        L"VolumeFlyout",
    };

    // 这些窗口长得很像候选，但关掉会影响正常使用（开始菜单、通知中心…）
    const wchar_t* kTitleDeny[] = {
        L"Program Manager",
        L"开始",  L"Start",
        L"搜索",  L"Search",
        L"任务视图", L"Task View",
        L"通知",  L"Notification",
        L"操作中心", L"Action center",
        L"日历",  L"Calendar",
        L"小组件", L"Widgets",
        L"网络",  L"Network",
        L"输入",  L"Microsoft Text Input",
        L"任务栏", L"Taskbar",
    };

    std::wstring Lower(const std::wstring& s) {
        std::wstring out = s;
        for (auto& c : out) c = static_cast<wchar_t>(::towlower(c));
        return out;
    }

    bool ContainsNoCase(const std::wstring& hay, const wchar_t* needle) {
        if (hay.empty() || !needle) return false;
        return Lower(hay).find(Lower(needle)) != std::wstring::npos;
    }

    std::string WideToUtf8(const std::wstring& w) {
        if (w.empty()) return "";
        int n = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (n <= 1) return "";
        std::string out(static_cast<size_t>(n), '\0');
        ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &out[0], n, nullptr, nullptr);
        out.resize(static_cast<size_t>(n - 1));
        return out;
    }

    std::wstring GetClassNameStr(HWND h) {
        wchar_t buf[256] = { 0 };
        int n = ::GetClassNameW(h, buf, 255);
        return n > 0 ? std::wstring(buf, static_cast<size_t>(n)) : std::wstring();
    }

    std::wstring GetTitleStr(HWND h) {
        wchar_t buf[512] = { 0 };
        int n = ::GetWindowTextW(h, buf, 511);
        return n > 0 ? std::wstring(buf, static_cast<size_t>(n)) : std::wstring();
    }

    // pid -> 进程名 的小缓存。OpenProcess 不算贵但也不算便宜，
    // 每 100ms 扫一遍时缓存能省掉九成以上调用。
    struct PidName {
        DWORD        pid = 0;
        std::wstring name;
    };
    constexpr int kPidCacheMax = 32;
    PidName g_pidCache[kPidCacheMax];
    int     g_pidCacheN = 0;

    std::wstring ProcNameByPid(DWORD pid) {
        if (!pid) return L"";
        for (int i = 0; i < g_pidCacheN; ++i) {
            if (g_pidCache[i].pid == pid) return g_pidCache[i].name;
        }
        std::wstring name;
        HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (h) {
            wchar_t path[1024] = { 0 };
            DWORD len = 1024;
            if (::QueryFullProcessImageNameW(h, 0, path, &len)) {
                std::wstring full(path, static_cast<size_t>(len));
                size_t pos = full.find_last_of(L"\\/");
                name = (pos == std::wstring::npos) ? full : full.substr(pos + 1);
            }
            ::CloseHandle(h);
        }
        if (g_pidCacheN >= kPidCacheMax) g_pidCacheN = 0;   // 满了简单清空
        g_pidCache[g_pidCacheN].pid = pid;
        g_pidCache[g_pidCacheN].name = name;
        ++g_pidCacheN;
        return name;
    }

    // ---- 被我们挪走的窗口要记账，解除锁定时放回原位 ----------------------
    // 不放回去的话，万一外壳不重新定位，学生下课后点扬声器图标就再也看不到面板了。
    struct MovedRec {
        HWND  hwnd = nullptr;
        POINT pos = { 0, 0 };
    };
    constexpr int kMaxMoved = 16;
    MovedRec g_moved[kMaxMoved];
    int      g_movedCount = 0;

    void RememberMoved(HWND hwnd, POINT pos) {
        for (int i = 0; i < g_movedCount; ++i) {
            if (g_moved[i].hwnd == hwnd) { g_moved[i].pos = pos; return; }
        }
        if (g_movedCount >= kMaxMoved) {
            for (int i = 1; i < kMaxMoved; ++i) g_moved[i - 1] = g_moved[i];
            g_movedCount = kMaxMoved - 1;
        }
        g_moved[g_movedCount].hwnd = hwnd;
        g_moved[g_movedCount].pos = pos;
        ++g_movedCount;
    }

    struct WinInfo {
        HWND         hwnd = nullptr;
        DWORD        pid = 0;
        std::wstring cls;
        std::wstring title;
        std::wstring proc;
        RECT         rect = { 0, 0, 0, 0 };
        bool         volumeUi = false;   // 判定为音量界面
    };

    bool SizePlausible(const RECT& r) {
        const int w = r.right - r.left;
        const int h = r.bottom - r.top;
        return w >= kMinSide && h >= kMinSide && w <= kMaxSide && h <= kMaxSide;
    }

    bool TitleDenied(const std::wstring& title) {
        if (title.empty()) return false;        // 音量面板常常没有标题
        for (const wchar_t* d : kTitleDeny) {
            if (ContainsNoCase(title, d)) return true;
        }
        return false;
    }

    // 判定是不是"音量界面"
    bool IsVolumeUi(const std::wstring& proc, const std::wstring& cls, const std::wstring& title) {
        // 规则 1：音量应用本体。Win10 实测面板就是一个 #32770 对话框，
        //         只能靠进程名认，不能看类名。
        if (Lower(proc) == L"sndvol.exe") return true;

        // 规则 2：系统外壳里的 XAML 浮层（Win11 等）
        if (TitleDenied(title)) return false;
        bool clsOk = false;
        for (const wchar_t* part : kClassParts) {
            if (ContainsNoCase(cls, part)) { clsOk = true; break; }
        }
        if (!clsOk) return false;
        for (const wchar_t* host : kHostProcs) {
            if (Lower(proc) == Lower(host)) return true;
        }
        return false;
    }

    struct ScanCtx {
        std::vector<WinInfo>* out = nullptr;
        bool all = false;    // true = 全部收集（--probe-ui 用），不做音量判定
        int  inspected = 0;
    };

    BOOL CALLBACK EnumProc(HWND hwnd, LPARAM lp) {
        ScanCtx* ctx = reinterpret_cast<ScanCtx*>(lp);
        if (!ctx || !ctx->out) return TRUE;
        if (!::IsWindowVisible(hwnd)) return TRUE;
        // EnumWindows 按 Z 序返回，音量面板是 TOPMOST 且在最前面，
        // 前面一小截足够覆盖，后面的就不必再花 OpenProcess 了。
        if (!ctx->all && ctx->inspected >= kMaxProbe) return FALSE;
        ++ctx->inspected;

        WinInfo info;
        info.hwnd = hwnd;
        ::GetWindowRect(hwnd, &info.rect);
        if (info.rect.left <= -10000) return TRUE;     // 已经被我们挪出屏幕
        if (!ctx->all && !SizePlausible(info.rect)) return TRUE;

        ::GetWindowThreadProcessId(hwnd, &info.pid);
        if (info.pid == ::GetCurrentProcessId()) return TRUE;   // 绝不关自己
        info.proc = ProcNameByPid(info.pid);
        if (info.proc.empty()) return TRUE;

        info.cls = GetClassNameStr(hwnd);
        info.title = GetTitleStr(hwnd);
        info.volumeUi = IsVolumeUi(info.proc, info.cls, info.title);

        if (ctx->all || info.volumeUi) ctx->out->push_back(info);
        return TRUE;
    }

    void Collect(std::vector<WinInfo>& out, bool all) {
        out.clear();
        ScanCtx ctx;
        ctx.out = &out;
        ctx.all = all;
        ::EnumWindows(&EnumProc, reinterpret_cast<LPARAM>(&ctx));
    }

    void Describe(const WinInfo& w, std::string& utf8) {
        char buf[560];
        _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                    "process=%s class=%s size=%ldx%ld title=%s",
                    WideToUtf8(w.proc).c_str(), WideToUtf8(w.cls).c_str(),
                    static_cast<long>(w.rect.right - w.rect.left),
                    static_cast<long>(w.rect.bottom - w.rect.top),
                    WideToUtf8(w.title).c_str());
        utf8.assign(buf);
    }

} // namespace

bool UiHit::describe(std::string& utf8) {
    char buf[560];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                "process=%s class=%s size=%dx%d title=%s",
                WideToUtf8(proc).c_str(), WideToUtf8(cls).c_str(), w, h,
                WideToUtf8(title).c_str());
    utf8.assign(buf);
    return true;
}

int CloseVolumeUi(std::string* desc) {
    std::vector<WinInfo> wins;
    Collect(wins, false);
    if (wins.empty()) return 0;

    int closed = 0;
    for (auto& w : wins) {
        if (!w.volumeUi) continue;

        // 1) 先礼后兵：标准关闭消息。音量面板是普通 Win32 对话框（#32770），
        //    收到 WM_CLOSE 就会自己收起，SndVol.exe 通常也随之退出。
        ::PostMessageW(w.hwnd, WM_CLOSE, 0, 0);
        // 2) 兜底：UWP / XAML 浮层经常无视 WM_CLOSE（它由外壳统一管理），
        //    直接挪到屏幕外——学生看不到也点不到滑块，松手时自然提交不了任何值。
        POINT origin = { w.rect.left, w.rect.top };
        ::SetWindowPos(w.hwnd, nullptr, -32000, -32000, 0, 0,
                       SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        RememberMoved(w.hwnd, origin);

        ++closed;
        if (desc) Describe(w, *desc);
    }
    return closed;
}

void RestoreVolumeUi() {
    for (int i = 0; i < g_movedCount; ++i) {
        HWND h = g_moved[i].hwnd;
        if (!h || !::IsWindow(h)) continue;
        ::SetWindowPos(h, nullptr, g_moved[i].pos.x, g_moved[i].pos.y, 0, 0,
                       SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
    g_movedCount = 0;
}

std::string ProbeTopLevelWindows() {
    std::vector<WinInfo> wins;
    Collect(wins, true);

    std::string out;
    out += "疑似音量界面的可见顶层窗口（共 " + std::to_string(wins.size()) + " 个）\n";
    out += "命中规则：进程 = SndVol.exe，或 类名候选 + 外壳进程 + 标题不黑名单\n";
    out += "--------------------------------------------------------------------------\n";
    if (wins.empty()) out += "  （没有命中，此刻音量面板应该没开着）\n";
    int idx = 0;
    for (const auto& w : wins) {
        char line[760];
        _snprintf_s(line, sizeof(line), _TRUNCATE,
                    "%s[%02d] %-24s | %-40s | %4ldx%-4ld | %s\n",
                    w.volumeUi ? "*" : " ",
                    idx++,
                    WideToUtf8(w.proc).c_str(),
                    WideToUtf8(w.cls).c_str(),
                    static_cast<long>(w.rect.right - w.rect.left),
                    static_cast<long>(w.rect.bottom - w.rect.top),
                    WideToUtf8(w.title).c_str());
        out += line;
    }
    out += "--------------------------------------------------------------------------\n";
    out += "用法：先点任务栏扬声器图标把音量面板叫出来，再执行本命令。\n";
    out += "如果面板明明是开着的却显示\"没有命中\"，把这段发回来即可精确校准。\n";
    return out;
}

} // namespace ac
