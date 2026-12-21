#include "uiclose.h"
#include "log.h"

#include <cstdio>
#include <cstdlib>
#include <map>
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
    //    规则 3（激进，需 close_volume_ui=2）：置顶 + 无标题 + 小尺寸浮层。
    //                   给"进程名和类名都对不上"的机器兜底。
    //
    //  为什么限制只扫 Z 序前 64 个窗口：EnumWindows 是按 Z 序返回的，
    //  音量面板是 TOPMOST，永远在最前面（实测 idx=0）。只扫前面一小截，
    //  就能把 OpenProcess 的次数从"几百次/100ms"降到"几十次/100ms"，
    //  锁定线程的开销可以忽略。
    // -----------------------------------------------------------------------

    constexpr int kMaxProbe = 64;      // 每轮最多检查多少个顶层窗口
    constexpr int kMinSide = 40;       // 小于这个尺寸的不可能是音量浮层

    // 激进模式的尺寸上限：音量浮层是竖条，宽不过 600、高不过 800
    constexpr int kAggrMaxW = 600;
    constexpr int kAggrMaxH = 800;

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
        L"设置",  L"Settings",
        L"控制面板", L"Control Panel",
        L"声音",  L"Sound",
    };

    // 激进模式下也不许关的进程（都是系统外壳/输入相关）
    const wchar_t* kAggrProcDeny[] = {
        L"explorer.exe",
        L"TextInputHost.exe",
        L"ShellExperienceHost.exe",
        L"ShellHost.exe",
        L"StartMenuExperienceHost.exe",
        L"SearchApp.exe",
        L"SearchHost.exe",
        L"AudioEndpointHost.exe",
        L"AudioEndpointHost32.exe",
    };

    // 永远不能当成音量浮层关闭的窗口类（菜单、提示、输入法、桌面等）。
    // v2.4.4 的激进规则只看"置顶 + 无标题 + 小尺寸"，会把托盘右键菜单
    // （#32768）、MFC 小窗口（Afx:...）等一起关掉，表现为"菜单刚弹出就消失"。
    const wchar_t* kClassDeny[] = {
        L"#32768",                    // 弹出菜单（右键菜单/托盘菜单）
        L"#32769",                    // 桌面窗口
        L"tooltips_class32",          // 工具提示
        L"SysShadow",                 // 菜单/窗口阴影
        L"ComboLBox",                 // 下拉列表
        L"#43",                       // 拖拽提示
        L"IME",                       // 输入法候选窗
        L"MSCTFIME UI",
        L"GDI+ Hook Window Class",
        L"Afx:",                      // MFC 窗口
        L"WindowsForms",              // WinForms 窗口
        L"Chrome_WidgetWin",          // Chromium/Electron 窗口
        L"Mozilla",
        L"SunAwt",
        L"ConsoleWindowClass",
        L"Shell_TrayWnd",
        L"Shell_SecondaryTrayWnd",
        L"Progman",
        L"WorkerW",
    };

    // 激进模式兜底时，只有进程名/类名确实像音量界面的才关，避免误伤普通小窗口。
    const wchar_t* kAudioProcHints[] = {
        L"sndvol", L"volume", L"audio", L"sound", L"realtek", L"nahimic",
        L"waves", L"dolby", L"dts", L"sonic", L"cirrus", L"conexant", L"viaudio",
    };
    const wchar_t* kAudioClassHints[] = {
        L"volume", L"audio", L"sound", L"osd", L"flyout", L"toast",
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

    bool TitleDenied(const std::wstring& title) {
        if (title.empty()) return false;        // 音量面板常常没有标题
        for (const wchar_t* d : kTitleDeny) {
            if (ContainsNoCase(title, d)) return true;
        }
        return false;
    }

    bool ClassDenied(const std::wstring& cls) {
        if (cls.empty()) return false;
        const std::wstring low = Lower(cls);
        for (const wchar_t* d : kClassDeny) {
            if (low.find(Lower(d)) != std::wstring::npos) return true;
        }
        return false;
    }

    bool LooksLikeAudioUi(const std::wstring& proc, const std::wstring& cls) {
        const std::wstring p = Lower(proc);
        for (const wchar_t* h : kAudioProcHints) {
            if (p.find(h) != std::wstring::npos) return true;
        }
        const std::wstring c = Lower(cls);
        for (const wchar_t* h : kAudioClassHints) {
            if (c.find(h) != std::wstring::npos) return true;
        }
        return false;
    }

    // 判定是不是"音量界面"
    //   w/h 只用于激进模式的形状判断，**绝不能**用尺寸上限把候选整体过滤掉：
    //   Win10 的音量浮层挂在 ShellExperienceHost 的 XAML 宿主里，那个宿主窗口
    //   是全屏尺寸（实测同类 CoreWindow 是 1920x1080）。v2.3.2 就是被
    //   "尺寸必须 <= 1400" 这条过滤全挡掉的，所以 Win10 学生机上 close_volume_ui
    //   一次都没生效过。
    bool IsVolumeUi(const std::wstring& proc, const std::wstring& cls,
                    const std::wstring& title, int w, int h,
                    bool topmost, UiCloseMode mode) {
        if (mode == UiCloseMode::Off) return false;
        if (ClassDenied(cls)) return false;

        // 规则 1：音量应用本体。Win10 实测面板就是一个 #32770 对话框，
        //         只能靠进程名认，不能看类名。（音量合成器也一起关掉，
        //         锁定期间学生没必要开它。）
        if (Lower(proc) == L"sndvol.exe") return true;

        if (TitleDenied(title)) return false;

        // 规则 2：系统外壳里的 XAML 浮层（Win10 的音量/亮度浮层、Win11 的浮岛）。
        //         这类宿主窗口可能是全屏的，所以这里不看尺寸。
        bool clsOk = false;
        for (const wchar_t* part : kClassParts) {
            if (ContainsNoCase(cls, part)) { clsOk = true; break; }
        }
        if (clsOk && w >= kMinSide && h >= kMinSide) {
            for (const wchar_t* host : kHostProcs) {
                if (Lower(proc) == Lower(host)) return true;
            }
        }

        // 规则 3（激进）：置顶 + 无任何标题 + 小浮层，且进程名/类名确实
        // 像音频界面（音量/OEM 音效面板）。仅凭外观会误伤托盘菜单、
        // MFC 小窗口、输入法候选等，所以必须再过一道音频关键词校验。
        if (mode == UiCloseMode::Aggressive && topmost && title.empty()) {
            if (w <= kAggrMaxW && h <= kAggrMaxH && w >= kMinSide && h >= kMinSide) {
                for (const wchar_t* deny : kAggrProcDeny) {
                    if (Lower(proc) == Lower(deny)) return false;
                }
                if (!LooksLikeAudioUi(proc, cls)) return false;
                return true;
            }
        }
        return false;
    }

    // 关掉窗口之后还要处理"进程本身"。
    // SndVol.exe 关掉窗口后进程往往还留着，里面缓存着学生拖的那个音量值——
    // 下次再点扬声器图标，它把旧值直接画出来，看起来就是"锁定又失效了"。
    // 所以对确认为音量面板宿主的 SndVol.exe，关窗后直接结束进程，逼系统重新拉一个干净的。
    int g_killedPids[8] = { 0 };
    int g_killedCount = 0;

    bool KillProcessOnce(DWORD pid, const std::wstring& proc) {
        if (Lower(proc) != L"sndvol.exe") return false;
        for (int i = 0; i < g_killedCount; ++i) {
            if (g_killedPids[i] == static_cast<int>(pid)) return false;
        }
        HANDLE h = ::OpenProcess(PROCESS_TERMINATE, FALSE, pid);
        if (!h) return false;
        const bool ok = ::TerminateProcess(h, 0) != FALSE;
        ::CloseHandle(h);
        if (g_killedCount >= 8) g_killedCount = 0;
        g_killedPids[g_killedCount++] = static_cast<int>(pid);
        return ok;
    }

    struct ScanCtx {
        std::vector<UiWinSnapshot>* out = nullptr;
        bool all = false;    // true = 全部收集（探针用），不做音量判定
        UiCloseMode mode = UiCloseMode::Normal;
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

        RECT rc = { 0, 0, 0, 0 };
        ::GetWindowRect(hwnd, &rc);
        if (rc.left <= -10000) return TRUE;     // 已经被我们挪出屏幕
        const int w = rc.right - rc.left;
        const int h = rc.bottom - rc.top;

        DWORD pid = 0;
        ::GetWindowThreadProcessId(hwnd, &pid);
        if (pid == ::GetCurrentProcessId()) return TRUE;   // 绝不关自己
        std::wstring proc = ProcNameByPid(pid);
        if (proc.empty()) return TRUE;

        UiWinSnapshot info;
        info.hwnd = hwnd;
        info.pid  = pid;
        info.proc = proc;
        info.cls  = GetClassNameStr(hwnd);
        info.title = GetTitleStr(hwnd);
        info.w = w;
        info.h = h;
        info.topmost = (::GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        info.volumeUi = IsVolumeUi(proc, info.cls, info.title, w, h, info.topmost, ctx->mode);

        if (ctx->all || info.volumeUi) ctx->out->push_back(info);
        return TRUE;
    }

    void Describe(const UiWinSnapshot& w, std::string& utf8) {
        char buf[640];
        _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                    "process=%s class=%s size=%dx%d topmost=%d title=%s",
                    WideToUtf8(w.proc).c_str(), WideToUtf8(w.cls).c_str(),
                    w.w, w.h, w.topmost ? 1 : 0,
                    WideToUtf8(w.title).c_str());
        utf8.assign(buf);
    }

} // namespace

std::vector<UiWinSnapshot> SnapshotTopLevel(bool all, UiCloseMode mode) {
    std::vector<UiWinSnapshot> out;
    ScanCtx ctx;
    ctx.out = &out;
    ctx.all = all;
    ctx.mode = mode;
    ::EnumWindows(&EnumProc, reinterpret_cast<LPARAM>(&ctx));
    return out;
}

int CloseVolumeUi(UiCloseMode mode, std::string* desc) {
    if (mode == UiCloseMode::Off) return 0;
    std::vector<UiWinSnapshot> wins = SnapshotTopLevel(false, mode);

    int closed = 0;
    for (auto& w : wins) {
        if (!w.volumeUi) continue;

        // 1) 先礼后兵：标准关闭消息。音量面板是普通 Win32 对话框（#32770），
        //    收到 WM_CLOSE 就会自己收起。
        ::PostMessageW(w.hwnd, WM_CLOSE, 0, 0);
        // 2) XAML 浮层（Win10 的 ShellExperienceHost 那类）不吃 WM_CLOSE，
        //    但按 Esc / 让它失去激活都会自己收起。
        ::PostMessageW(w.hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
        ::PostMessageW(w.hwnd, WM_KEYUP, VK_ESCAPE, 0);
        // 3) 兜底：直接挪到屏幕外——学生看不到也点不到滑块，
        //    松手时自然提交不了任何值。全屏宿主窗口也照挪（它只存在于浮层
        //    显示期间，挪走等于收起），解锁时 RestoreVolumeUi 再放回去。
        POINT origin = { 0, 0 };
        RECT rc = { 0, 0, 0, 0 };
        if (::GetWindowRect(w.hwnd, &rc)) { origin.x = rc.left; origin.y = rc.top; }
        ::SetWindowPos(w.hwnd, nullptr, -32000, -32000, 0, 0,
                       SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        RememberMoved(w.hwnd, origin);
        // 4) 杀手锏：SndVol.exe 关窗后进程常常还活着，缓存着学生拖的值。
        //    直接结束它，下次打开一定是全新实例、读的是设备真实值。
        KillProcessOnce(w.pid, w.proc);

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
    g_killedCount = 0;
}

static void AppendLine(std::string& out, const UiWinSnapshot& w, bool hit,
                       const char* mark) {
    char line[900];
    _snprintf_s(line, sizeof(line), _TRUNCATE,
                "%s%s %-24s | %-40s | %4dx%-4d | top=%d | %s\n",
                hit ? "*" : " ",
                mark,
                WideToUtf8(w.proc).c_str(),
                WideToUtf8(w.cls).c_str(),
                w.w, w.h,
                w.topmost ? 1 : 0,
                WideToUtf8(w.title).c_str());
    out += line;
}

std::string ProbeTopLevelWindows() {
    std::vector<UiWinSnapshot> wins = SnapshotTopLevel(true, UiCloseMode::Normal);

    std::string out;
    out += "顶层可见窗口（共 " + std::to_string(wins.size()) + " 个，按 Z 序，0 在最前）\n";
    out += "命中规则：进程 = SndVol.exe，或 类名候选 + 外壳进程 + 标题不黑名单\n";
    out += "--------------------------------------------------------------------------\n";
    int idx = 0;
    bool anyHit = false;
    for (const auto& w : wins) {
        char mark[16];
        _snprintf_s(mark, sizeof(mark), _TRUNCATE, "[%02d]", idx++);
        if (w.volumeUi) {
            anyHit = true;
            char m2[24];
            _snprintf_s(m2, sizeof(m2), _TRUNCATE, "%s<<<命中", mark);
            AppendLine(out, w, true, m2);
        } else {
            AppendLine(out, w, false, mark);
        }
    }
    if (!anyHit) out += "  （没有命中——此刻音量面板应该没开着）\n";
    out += "--------------------------------------------------------------------------\n";
    out += "用法：先点任务栏扬声器图标把音量面板叫出来，再执行本命令。\n";
    out += "面板开着却显示\"没有命中\"时，改用 --probe-ui --watch 20 观察模式。\n";
    return out;
}

std::string WatchTopLevelWindows(int seconds, int* cancelFlag) {
    if (seconds <= 0) seconds = 15;
    std::string out;
    out += "==== 音量弹窗观察模式（" + std::to_string(seconds) + " 秒）====\n";
    out += "现在请：点任务栏右下角的扬声器图标，拖动一下滑块，再关掉面板。\n";
    out += "任何新出现/消失的顶层窗口都会被记下来。\n";
    out += "--------------------------------------------------------------------------\n";

    std::map<HWND, UiWinSnapshot> prev;
    for (auto& w : SnapshotTopLevel(true, UiCloseMode::Aggressive)) prev[w.hwnd] = w;

    const ULONGLONG t0 = ::GetTickCount64();
    while ((::GetTickCount64() - t0) < static_cast<ULONGLONG>(seconds) * 1000) {
        if (cancelFlag && *cancelFlag) break;
        ::Sleep(30);
        std::vector<UiWinSnapshot> now = SnapshotTopLevel(true, UiCloseMode::Aggressive);
        const ULONGLONG el = ::GetTickCount64() - t0;

        for (auto& w : now) {
            auto it = prev.find(w.hwnd);
            if (it == prev.end()) {
                char head[64];
                _snprintf_s(head, sizeof(head), _TRUNCATE, "+%5llums 出现", el);
                AppendLine(out, w, w.volumeUi, head);
            } else if (it->second.w != w.w || it->second.h != w.h) {
                char head[64];
                _snprintf_s(head, sizeof(head), _TRUNCATE, "~%5llums 尺寸变化", el);
                AppendLine(out, w, w.volumeUi, head);
            }
            prev[w.hwnd] = w;
        }
        for (auto it = prev.begin(); it != prev.end();) {
            bool still = false;
            for (auto& w : now) {
                if (w.hwnd == it->first) { still = true; break; }
            }
            if (!still) {
                char head[64];
                _snprintf_s(head, sizeof(head), _TRUNCATE, "-%5llums 消失", el);
                AppendLine(out, it->second, it->second.volumeUi, head);
                it = prev.erase(it);
            } else {
                ++it;
            }
        }
    }

    out += "--------------------------------------------------------------------------\n";
    out += "带 * 的就是当前 close_volume_ui 会关掉的窗口。\n";
    out += "如果音量面板出现了但没有 *，说明它的进程名/类名不是已知的那些，\n";
    out += "可以把 close_volume_ui 设成 2（激进模式）再试，或把这段发回来。\n";
    return out;
}

} // namespace ac
