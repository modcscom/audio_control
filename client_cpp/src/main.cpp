// ---------------------------------------------------------------------------
//  main.cpp - 客户端入口（托盘模式 / 控制台调试模式 / 服务安装 / 守护进程）
// ---------------------------------------------------------------------------
#include "app.h"
#include "config.h"
#include "devctl.h"
#include "guard.h"
#include "log.h"
#include "service.h"
#include "tray.h"
#include "uiclose.h"

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <conio.h>
#include <cwctype>
#include <cstdio>
#include <string>
#include <vector>

#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propvarutil.h>
#include <tlhelp32.h>

#pragma comment(lib, "comctl32.lib")

namespace {

    std::wstring ToLower(std::wstring s) {
        for (auto& c : s) c = static_cast<wchar_t>(::towlower(c));
        return s;
    }

    bool HasArg(const std::wstring& args, const wchar_t* key) {
        return ToLower(args).find(key) != std::wstring::npos;
    }

    // 取一个整数参数：--watch 25 / --watch=25 都认，取不到就用默认值
    int IntArg(const std::wstring& args, const wchar_t* key, int defVal) {
        const std::wstring low = ToLower(args);
        const std::wstring k = ToLower(key);
        size_t p = low.find(k);
        if (p == std::wstring::npos) return defVal;
        p += k.size();
        while (p < low.size() && (low[p] == L' ' || low[p] == L'=' || low[p] == L'\t')) ++p;
        int v = 0;
        bool any = false;
        while (p < low.size() && low[p] >= L'0' && low[p] <= L'9') {
            v = v * 10 + static_cast<int>(low[p] - L'0');
            any = true;
            ++p;
        }
        return any ? v : defVal;
    }

    std::wstring Utf8ToWide(const std::string& s) {
        if (s.empty()) return L"";
        int n = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
        if (n <= 0) return L"";
        std::wstring out(static_cast<size_t>(n), L'\0');
        ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &out[0], n);
        out.resize(static_cast<size_t>(n - 1));
        return out;
    }

    void EnsureConsole() {
        if (!::AttachConsole(ATTACH_PARENT_PROCESS)) {
            ::AllocConsole();
        }
        FILE* f = nullptr;
        freopen_s(&f, "CONOUT$", "w", stdout);
        freopen_s(&f, "CONOUT$", "w", stderr);
        freopen_s(&f, "CONIN$", "r", stdin);
        ::SetConsoleTitleW(L"Audio Endpoint Host - Console");
        // 新部署的目录可能还没有 logs\，先建出来，否则体检报告/crash.txt 都写不进去
        ::CreateDirectoryW(ac::LogDir().c_str(), nullptr);
    }

    void SetDpiAware() {
        typedef BOOL(WINAPI* SetDpiFn)(HANDLE);
        HMODULE user32 = ::GetModuleHandleW(L"user32.dll");
        if (user32) {
            auto fn = reinterpret_cast<SetDpiFn>(::GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
            if (fn) {
                if (fn(reinterpret_cast<HANDLE>(-4))) return;   // PER_MONITOR_AWARE_V2
            }
        }
        ::SetProcessDPIAware();
    }

    // 崩溃时只写日志，不弹框（守护进程会立刻把客户端拉起来）
    LONG WINAPI CrashFilter(EXCEPTION_POINTERS* info) {
        wchar_t path[MAX_PATH] = { 0 };
        ::GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring p = path;
        size_t pos = p.find_last_of(L"\\/");
        p = (pos == std::wstring::npos ? std::wstring(L".") : p.substr(0, pos)) + L"\\logs\\crash.txt";
        SYSTEMTIME st;
        ::GetLocalTime(&st);
        FILE* f = nullptr;
        _wfopen_s(&f, p.c_str(), L"a, ccs=UTF-8");
        if (f) {
            std::fwprintf(f, L"[%04d-%02d-%02d %02d:%02d:%02d] 崩溃 code=0x%08X addr=%p thread=%lu\n",
                          st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                          info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : 0,
                          info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionAddress : nullptr,
                          ::GetCurrentThreadId());
            std::fclose(f);
        }
        return EXCEPTION_EXECUTE_HANDLER;
    }

    std::wstring BuildInfoText() {
        ac::App& app = ac::App::Get();
        auto s = app.GetSnapshot();
        wchar_t buf[320];
        // 托盘提示一律用英文：这行字学生把鼠标停在图标上就能看到，
        // 写成"已锁定/已静音"等于直接告诉他哪里能关。
        _snwprintf_s(buf, _TRUNCATE,
                     L"%s | %d%%%s%s%s | %s",
                     s.connected ? L"Connected" : L"Offline",
                     static_cast<int>(s.volume * 100 + 0.5f),
                     s.muted ? L" | Muted" : L"",
                     s.locked ? L" | Locked" : L"",
                     s.deviceDisabled ? L" | AudioOff" : L"",
                     s.audioReady ? L"Audio OK" : L"Audio N/A");
        return buf;
    }

    int RunTray(HINSTANCE hinst) {
        HANDLE mutex = ::CreateMutexW(nullptr, TRUE, L"Local\\AudioClientTrayMutex");
        if (mutex && ::GetLastError() == ERROR_ALREADY_EXISTS) {
            MessageBoxW(nullptr, L"Audio Endpoint Host is already running.",
                        L"Audio Endpoint Host", MB_ICONINFORMATION | MB_OK);
            return 0;
        }

        INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES };
        ::InitCommonControlsEx(&icc);
        SetDpiAware();

        ac::AppConfig cfg;
        ac::LoadConfig(cfg);
        ac::LogInit(ac::LogDir(), static_cast<ac::LogLevel>(cfg.logLevel));
        ac::LogInfo("==== 客户端（托盘模式）启动 ====");

        ac::App& app = ac::App::Get();
        ac::Tray tray;

        // 监听器必须在 Start 之前挂上，避免状态线程读到未初始化的回调
        app.SetStatusListener([&tray](const ac::App::Snapshot&) { tray.UpdateStatus(); });

        if (!tray.Create(hinst,
                         [&tray]() {
                             // 托盘"退出"：必须通过管理员密码校验
                             if (!tray.AskPassword()) return;
                             ac::LogWarn("管理员校验通过，客户端退出");
                             ac::App::Get().Stop();
                             ::PostQuitMessage(0);
                         },
                         []() { ac::App::Get().Reconnect(); },
                         []() {
                             std::wstring dir = ac::LogDir();
                             ::ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                         },
                         Utf8ToWide(cfg.exitPassword))) {
            MessageBoxW(nullptr, L"创建系统托盘图标失败，程序退出。", L"Audio Endpoint Host", MB_ICONERROR | MB_OK);
            return 1;
        }

        tray.SetInfoProvider([]() { return BuildInfoText(); });

        if (cfg.exitPassword.empty()) {
            ac::LogInfo("未设置退出密码：托盘退出已禁用");
        }

        app.Start(cfg, true, true);

        tray.Balloon(L"Audio Endpoint Host",
                     L"Service started.", NIIF_INFO);
        int rc = tray.Run();

        app.Stop();
        tray.Destroy();
        if (mutex) ::CloseHandle(mutex);
        return rc;
    }

    int RunConsole() {
        EnsureConsole();
        SetDpiAware();

        ac::AppConfig cfg;
        ac::LoadConfig(cfg);
        ac::LogInit(ac::LogDir(), ac::LogLevel::Debug);
        ac::LogInfo("==== 客户端（控制台模式）启动 ====");

        std::wprintf(L"服务器: %hs:%d  计算机名: %hs\n", cfg.host.c_str(), cfg.port, cfg.name.c_str());
        std::wprintf(L"按回车键退出...\n\n");

        ac::App& app = ac::App::Get();
        app.Start(cfg, true);

        while (!_kbhit()) {
            ::Sleep(2000);
            auto s = app.GetSnapshot();
            std::wprintf(L"[%s] 音量 %3d%%  静音:%s  锁定:%s  音量键拦截:%s\n",
                         s.connected ? L"在线" : L"离线",
                         static_cast<int>(s.volume * 100 + 0.5f),
                         s.muted ? L"是" : L"否",
                         s.locked ? L"是" : L"否",
                         s.keysBlocked ? L"是" : L"否");
        }
        while (_kbhit()) _getch();

        app.Stop();
        std::wprintf(L"已退出。\n");
        ::Sleep(600);
        return 0;
    }

    // --guard <pid>
    int RunGuardMode(const std::wstring& args) {
        size_t pos = ToLower(args).find(L"--guard");
        unsigned long pid = 0;
        if (pos != std::wstring::npos) {
            pid = static_cast<unsigned long>(::_wtoi(args.c_str() + pos + 7));
        }
        if (pid == 0) return 0;
        return ac::RunGuard(pid);
    }

    // --ensure：由计划任务定时调用，客户端没在跑就拉起（兜底防杀）
    int RunEnsureMode() {
        HANDLE m = ::OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\AudioClientTrayMutex");
        if (m) {
            ::CloseHandle(m);
            return 0;   // 已在运行
        }
        wchar_t path[MAX_PATH] = { 0 };
        ::GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring exe = path;
        size_t pos = exe.find_last_of(L"\\/");
        std::wstring dir = (pos == std::wstring::npos) ? L"." : exe.substr(0, pos);
        std::wstring cmd = L"\"" + exe + L"\"";
        STARTUPINFOW si = { 0 };
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi = { 0 };
        if (::CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, 0, nullptr,
                             dir.c_str(), &si, &pi)) {
            ac::LogInit(ac::LogDir(), ac::LogLevel::Info);
            ac::LogInfo("计划任务兜底：客户端未运行，已重新启动 (PID %lu)", pi.dwProcessId);
            ::CloseHandle(pi.hThread);
            ::CloseHandle(pi.hProcess);
        }
        return 0;
    }

    // --doctor：一次性体检。把"到底有几个播放设备、谁在改音量、有几个客户端实例"
    // 全部摊开，避免再靠猜。
    // 输出同时进控制台和 logs\doctor.txt（UTF-8），用户可以直接把文件发过来。
    std::wstring g_doc;

    void Doc(const wchar_t* fmt, ...) {
        wchar_t buf[1024];
        va_list ap;
        va_start(ap, fmt);
        _vsnwprintf_s(buf, _TRUNCATE, fmt, ap);
        va_end(ap);
        std::wprintf(L"%s", buf);
        g_doc += buf;
    }

    void DumpEndpoints() {
        HRESULT hrCo = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IMMDeviceEnumerator* en = nullptr;
        HRESULT hr = ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                        __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&en));
        if (FAILED(hr) || !en) {
            Doc(L"    枚举失败 hresult=0x%08X\n", static_cast<unsigned>(hr));
            if (SUCCEEDED(hrCo)) ::CoUninitialize();
            return;
        }

        LPWSTR defId = nullptr;
        IMMDevice* def = nullptr;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &def)) && def) {
            def->GetId(&defId);
        }

        IMMDeviceCollection* col = nullptr;
        if (FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col)) || !col) {
            Doc(L"    枚举播放设备失败\n");
        } else {
            UINT count = 0;
            col->GetCount(&count);
            if (count == 0) Doc(L"    没有活动的播放设备\n");
            for (UINT i = 0; i < count; ++i) {
                IMMDevice* d = nullptr;
                if (FAILED(col->Item(i, &d)) || !d) continue;

                LPWSTR id = nullptr;
                d->GetId(&id);
                bool isDefault = defId && id && wcscmp(defId, id) == 0;

                std::wstring name = L"(未知设备)";
                IPropertyStore* store = nullptr;
                if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &store)) && store) {
                    PROPVARIANT var;
                    ::PropVariantInit(&var);
                    if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &var)) &&
                        var.vt == VT_LPWSTR && var.pwszVal) {
                        name = var.pwszVal;
                    }
                    ::PropVariantClear(&var);
                    store->Release();
                }

                float vol = -1.0f;
                bool muted = false;
                bool haveVol = false;
                IAudioEndpointVolume* ep = nullptr;
                if (SUCCEEDED(d->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                          reinterpret_cast<void**>(&ep))) && ep) {
                    haveVol = SUCCEEDED(ep->GetMasterVolumeLevelScalar(&vol));
                    BOOL m = FALSE;
                    if (SUCCEEDED(ep->GetMute(&m))) muted = (m != FALSE);
                    ep->Release();
                }

                if (haveVol) {
                    Doc(L"    [%u] %s  音量 %d%%  静音 %s%s\n", i, name.c_str(),
                                 static_cast<int>(vol * 100 + 0.5f), muted ? L"是" : L"否",
                                 isDefault ? L"   <<< 默认设备（客户端控制的就是它）" : L"");
                } else {
                    Doc(L"    [%u] %s  音量读取失败%s\n", i, name.c_str(),
                                 isDefault ? L"   <<< 默认设备" : L"");
                }

                if (id) {
                    const std::wstring inst = ac::EndpointToInstanceId(id);
                    const ac::DevNodeState ns = ac::QueryDevNodeState(inst);
                    const std::wstring parent = ac::ParentInstanceId(inst);
                    Doc(L"        PnP 节点: %s\n", inst.c_str());
                    Doc(L"        节点状态: %s  problem=%lu  父设备: %s\n",
                        !ns.found ? L"不存在" : (ns.disabled ? L"已禁用" : (ns.started ? L"已启动" : L"未启动")),
                        ns.problem, parent.empty() ? L"(无)" : parent.c_str());
                }

                if (id) ::CoTaskMemFree(id);
                d->Release();
            }
            col->Release();
        }

        if (defId) ::CoTaskMemFree(defId);
        if (def) def->Release();
        en->Release();
        if (SUCCEEDED(hrCo)) ::CoUninitialize();
    }

    void DumpEndpointNodes() {
        // 不经过 Core Audio（它有进程内缓存），直接看 PnP 节点的真实状态
        const std::vector<ac::EndpointNodeInfo> nodes = ac::ListRenderEndpointNodes();
        if (nodes.empty()) {
            Doc(L"    没有任何播放端点节点（声卡已被禁用，或本机没有音频设备）\n");
            return;
        }
        for (size_t i = 0; i < nodes.size(); ++i) {
            const ac::EndpointNodeInfo& n = nodes[i];
            const wchar_t* st = n.state.disabled ? L"已禁用"
                              : (n.state.started ? L"已启动" : L"未启动");
            Doc(L"    [%u] %s\n", static_cast<unsigned>(i), n.instanceId.c_str());
            Doc(L"        状态: %s  problem=%lu  status=0x%lx\n", st, n.state.problem, n.state.status);
            if (!n.parent.empty()) Doc(L"        声卡设备: %s\n", n.parent.c_str());
        }
    }

    void DumpMediaDevices() {
        // 声卡设备（MEDIA 类）：v2.4.3 起"禁用声卡"禁用的就是它们
        const std::vector<ac::EndpointNodeInfo> media = ac::ListMediaDevices();
        if (media.empty()) {
            Doc(L"    没有任何声卡设备节点\n");
            return;
        }
        for (size_t i = 0; i < media.size(); ++i) {
            const ac::EndpointNodeInfo& n = media[i];
            const wchar_t* st = n.state.disabled ? L"已禁用"
                              : (n.state.started ? L"已启动" : L"未启动");
            Doc(L"    [%u] %s\n", static_cast<unsigned>(i), n.instanceId.c_str());
            Doc(L"        状态: %s  problem=%lu\n", st, n.state.problem);
        }
    }

    void DumpProcesses() {
        // 这些进程名都可能主动改本机音量，和我们抢控制权
        const wchar_t* suspects[] = {
            L"mythware", L"topdomain", L"studentmain", L"tdesktop", L"classroom",
            L"realtek", L"rtk", L"nahimic", L"waves", L"dolby",
            L"voicemeeter", L"vban", L"vbcable", L"python"
        };

        HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) {
            Doc(L"    无法枚举进程\n");
            return;
        }
        PROCESSENTRY32W pe;
        pe.dwSize = sizeof(pe);
        int clientCount = 0;
        int suspectCount = 0;
        if (::Process32FirstW(snap, &pe)) {
            do {
                std::wstring exe = pe.szExeFile;
                std::wstring low;
                for (auto c : exe) low.push_back(static_cast<wchar_t>(::towlower(c)));

                if (low == L"audioendpointhost.exe" || low == L"audioendpointhost32.exe") {
                    Doc(L"    [服务进程] %s  PID %lu\n", exe.c_str(), pe.th32ProcessID);
                    ++clientCount;
                    continue;
                }
                // 旧文件名：一旦还在跑，就有第二个写入者，必须卸掉
                if (low == L"ac_client.exe" || low == L"ac_client_x86.exe") {
                    Doc(L"    [旧版客户端] %s  PID %lu  !! 会与本程序抢音量，请卸载\n",
                                 exe.c_str(), pe.th32ProcessID);
                    ++suspectCount;
                    continue;
                }
                for (const wchar_t* s : suspects) {
                    if (low.find(s) != std::wstring::npos) {
                        Doc(L"    [可能抢音量] %s  PID %lu\n", exe.c_str(), pe.th32ProcessID);
                        ++suspectCount;
                        break;
                    }
                }
            } while (::Process32NextW(snap, &pe));
        }
        ::CloseHandle(snap);

        if (clientCount == 0) Doc(L"    没有本程序实例在跑\n");
        else if (clientCount > 1) {
            Doc(L"    !! 有 %d 个客户端实例同时在跑，它们会互相抢音量，这是 0/55 跳的直接原因\n",
                         clientCount);
        }
        if (suspectCount == 0) Doc(L"    未发现其它音量控制程序\n");
    }

    // 旧版 Python 客户端是用 nssm 注册成服务的，服务跑在 Session 0：
    // 它和托盘版不在同一个会话里，Local\ 互斥体拦不住它，两边会同时写同一个音频端点。
    // 这里把可疑服务直接列出来，省得靠猜。
    void DumpServices() {
        SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE);
        if (!scm) {
            Doc(L"    无法枚举服务（权限不足）\n");
            return;
        }

        DWORD needed = 0, count = 0, resume = 0;
        ::EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                                nullptr, 0, &needed, &count, &resume, nullptr);
        if (needed == 0) {
            ::CloseServiceHandle(scm);
            Doc(L"    枚举服务失败\n");
            return;
        }

        std::vector<BYTE> buf(needed + 8192);
        if (!::EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                                     buf.data(), static_cast<DWORD>(buf.size()),
                                     &needed, &count, &resume, nullptr)) {
            ::CloseServiceHandle(scm);
            Doc(L"    枚举服务失败\n");
            return;
        }

        auto items = reinterpret_cast<ENUM_SERVICE_STATUS_PROCESSW*>(buf.data());
        int found = 0;
        for (DWORD i = 0; i < count; ++i) {
            std::wstring name = items[i].lpServiceName ? items[i].lpServiceName : L"";
            std::wstring disp = items[i].lpDisplayName ? items[i].lpDisplayName : L"";

            std::wstring path;
            SC_HANDLE h = ::OpenServiceW(scm, name.c_str(), SERVICE_QUERY_CONFIG);
            if (h) {
                DWORD need2 = 0;
                ::QueryServiceConfigW(h, nullptr, 0, &need2);
                if (need2) {
                    std::vector<BYTE> cb(need2);
                    auto cfg = reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(cb.data());
                    if (::QueryServiceConfigW(h, cfg, need2, &need2) && cfg->lpBinaryPathName) {
                        path = cfg->lpBinaryPathName;
                    }
                }
                ::CloseServiceHandle(h);
            }
            // nssm 注册的服务，真正的程序路径在 Parameters\Application 里，
            // BinaryPathName 只是 nssm.exe 本身，不读这一项就会漏判。
            {
                std::wstring key = L"SYSTEM\\CurrentControlSet\\Services\\" + name + L"\\Parameters";
                wchar_t app[MAX_PATH * 2] = { 0 };
                DWORD sz = sizeof(app);
                if (::RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"Application",
                                   RRF_RT_REG_SZ, nullptr, app, &sz) == ERROR_SUCCESS) {
                    path += L" ";
                    path += app;
                }
            }

            std::wstring hay = ToLower(name + L" " + disp + L" " + path);
            bool hit = hay.find(L"audiocontrol")   != std::wstring::npos ||
                       hay.find(L"audio client")   != std::wstring::npos ||
                       hay.find(L"audiovolume")    != std::wstring::npos ||
                       hay.find(L"student_service")!= std::wstring::npos ||
                       hay.find(L"ac_client")      != std::wstring::npos ||
                       (hay.find(L"python")        != std::wstring::npos &&
                        hay.find(L"appdata")        != std::wstring::npos);
            if (!hit) continue;

            ++found;
            bool running = items[i].ServiceStatusProcess.dwCurrentState == SERVICE_RUNNING;
            Doc(L"    %s  [%s]  %s\n", name.c_str(), disp.c_str(),
                         running ? L"正在运行" : L"已停止");
            if (!path.empty()) Doc(L"        %s\n", path.c_str());
            if (running) {
                Doc(L"        !! 它会和本客户端同时写音量，先停掉并删除这个服务\n");
            }
        }
        ::CloseServiceHandle(scm);

        if (found == 0) Doc(L"    没有发现音量控制相关的服务\n");
    }

    // 判断"正在跑的进程是不是磁盘上这个新版本"。
    // 血泪教训：覆盖 exe 后没结束旧进程，再跑 install 脚本时新进程会因单实例
    // 互斥体立刻退出，磁盘上是 2.3.3、内存里还是 2.3.1 —— 于是"改什么都没好转"。
    // 这里用"进程启动时间 vs exe 最后修改时间"直接把这种情况戳穿。
    void DumpVersion() {
        Doc(L"    本程序版本  = v%hs\n", ac::AppVersion());
        Doc(L"    程序路径    = %s\n", (ac::ExeDir() + L"AudioEndpointHost.exe").c_str());

        FILETIME exeWrite = { 0, 0 };
        {
            const std::wstring exePath = ac::ExeDir() + L"AudioEndpointHost.exe";
            HANDLE f = ::CreateFileW(exePath.c_str(), GENERIC_READ,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (f == INVALID_HANDLE_VALUE) {
                f = ::CreateFileW((ac::ExeDir() + L"AudioEndpointHost32.exe").c_str(), GENERIC_READ,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            }
            if (f != INVALID_HANDLE_VALUE) {
                ::GetFileTime(f, nullptr, nullptr, &exeWrite);
                ::CloseHandle(f);
            }
        }

        HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) {
            Doc(L"    无法枚举进程\n");
            return;
        }
        PROCESSENTRY32W pe;
        pe.dwSize = sizeof(pe);
        int running = 0;
        if (::Process32FirstW(snap, &pe)) {
            do {
                const std::wstring exe = pe.szExeFile;
                const std::wstring low = ToLower(exe);
                if (low != L"audioendpointhost.exe" && low != L"audioendpointhost32.exe") continue;
                ++running;

                FILETIME created = { 0, 0 }, exited = { 0, 0 }, kernel = { 0, 0 }, user = { 0, 0 };
                DWORD sid = 0;
                std::wstring path;
                HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
                if (h) {
                    ::GetProcessTimes(h, &created, &exited, &kernel, &user);
                    wchar_t buf[MAX_PATH * 2] = { 0 };
                    DWORD len = MAX_PATH * 2;
                    if (::QueryFullProcessImageNameW(h, 0, buf, &len)) path.assign(buf, len);
                    ::CloseHandle(h);
                }
                ::ProcessIdToSessionId(pe.th32ProcessID, &sid);

                Doc(L"    [运行中] PID %lu  Session %lu  %s\n",
                    static_cast<unsigned long>(pe.th32ProcessID),
                    static_cast<unsigned long>(sid), path.c_str());

                if ((exeWrite.dwLowDateTime || exeWrite.dwHighDateTime) &&
                    ::CompareFileTime(&created, &exeWrite) < 0) {
                    Doc(L"        !! 这个进程启动得比 exe 文件还早 —— 它跑的仍是覆盖前的旧版本。\n");
                    Doc(L"           结束它再启动，新版本才会生效（重跑 install_autostart.bat 即可）。\n");
                } else {
                    Doc(L"        与磁盘上的版本一致（进程启动晚于 exe 修改时间）\n");
                }
            } while (::Process32NextW(snap, &pe));
        }
        ::CloseHandle(snap);
        if (running == 0) {
            Doc(L"    现在没有客户端进程在跑 —— 这种情况下锁定根本不会生效\n");
        }
    }

    // --restore-audio：卸载 / 修复前调用，把 ac_policy.dat 里记录的被禁用播放设备
    // 全部重新启用，避免卸载客户端后学生机仍然没有声音。
    int RunRestoreAudio() {
        EnsureConsole();
        ::SetConsoleOutputCP(CP_UTF8);
        const std::wstring path = ac::ExeDir() + L"ac_policy.dat";
        std::string text;
        if (!ac::ReadTextFile(path, text) || text.empty()) {
            std::wprintf(L"没有本地策略文件，无需恢复播放设备。\n");
            return 0;
        }
        tj::Value v;
        std::string err;
        if (!tj::Value::Parse(text, v, &err) || !v.IsObject()) {
            std::wprintf(L"策略文件无法解析：%hs\n", err.c_str());
            return 1;
        }
        int ok = 0, fail = 0;
        // device_ids 里存的是 PnP 实例 ID：v2.4.1 起是完整实例 ID（端点 SWD\MMDEVAPI\...
        // 或声卡设备 HDAUDIO\... / USB\...），旧版策略文件里是不带前缀的裸端点 ID，这里兼容两种。
        std::vector<std::wstring> insts;
        const tj::Value& ids = v["device_ids"];
        if (ids.IsArray()) {
            for (const auto& it : ids.arr) {
                std::string s = it.AsString();
                if (s.empty()) continue;
                int n = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
                if (n <= 0) continue;
                std::wstring w(static_cast<size_t>(n), L'\0');
                ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
                w.resize(static_cast<size_t>(n - 1));
                if (w.find(L'\\') == std::wstring::npos) w = ac::EndpointToInstanceId(w);
                insts.push_back(w);
            }
        }
        // 先恢复声卡设备（适配器），再恢复端点
        std::vector<std::wstring> order;
        for (const auto& w : insts) if (!ac::IsEndpointInstanceId(w)) order.push_back(w);
        for (const auto& w : insts) if (ac::IsEndpointInstanceId(w)) order.push_back(w);

        for (const auto& w : order) {
            ac::DevOpResult r = ac::SetPnpDeviceEnabled(w, true);
            if (r.ok) {
                ++ok;
                std::wprintf(L"已恢复: %s（%hs）\n", w.c_str(), r.info.c_str());
            } else {
                ++fail;
                std::wprintf(L"恢复失败: %s（%hs）\n", w.c_str(), r.info.c_str());
            }
        }
        v["device_disabled"] = tj::Value(false);
        v["device_ids"] = tj::Value::Array();
        ac::WriteTextFile(path, v.Dump());
        std::wprintf(L"恢复完成：成功 %d 个，失败 %d 个。\n", ok, fail);
        return fail == 0 ? 0 : 1;
    }

    int RunDoctor(bool noPause) {
        EnsureConsole();
        ::SetConsoleOutputCP(CP_UTF8);
        ::SetConsoleTitleW(L"Audio Endpoint Host - Diagnostics");

        ac::AppConfig cfg;
        ac::LoadConfig(cfg);

        Doc(L"================ 客户端体检 ================\n\n");

        // [0] 放在最前面：先确认"跑的是不是这个版本"，
        // 否则后面的每一节都可能是在诊断一个根本没在生效的程序。
        Doc(L"[0] 版本与运行实例\n");
        DumpVersion();
        Doc(L"\n");

        Doc(L"[1] 配置\n");
        Doc(L"    教师机      = %hs : %d\n", cfg.host.c_str(), cfg.port);
        Doc(L"    客户端名称  = %hs\n", cfg.name.c_str());
        Doc(L"    拦音量键 / 守护 / 策略持久化 = %s / %s / %s\n",
                     cfg.blockKeys ? L"开" : L"关", cfg.guard ? L"开" : L"关",
                     cfg.persistPolicy ? L"开" : L"关");
        Doc(L"    进程权限    = %s\n",
                     ac::IsProcessElevated() ? L"管理员（可禁用/恢复声卡）"
                                             : L"普通用户（禁用声卡不可用，请用管理员运行 install_autostart.bat）");
        Doc(L"\n");

        Doc(L"[2] 播放设备（重点：默认设备才是被控制的那个）\n");
        DumpEndpoints();
        Doc(L"    播放端点节点（PnP 真实状态，含已禁用）：\n");
        DumpEndpointNodes();
        Doc(L"    声卡设备（MEDIA 类，禁用声卡就是禁用它们）：\n");
        DumpMediaDevices();
        Doc(L"\n");

        Doc(L"[3] 进程与开机自启\n");
        DumpProcesses();
        DumpServices();
        Doc(L"\n");

        Doc(L"[4] 本地策略文件 ac_policy.dat\n");
        {
            std::string text;
            if (ac::ReadTextFile(ac::ExeDir() + L"ac_policy.dat", text) && !text.empty()) {
                int n = ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
                if (n > 0) {
                    std::wstring w(static_cast<size_t>(n), L'\0');
                    ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, &w[0], n);
                    w.resize(static_cast<size_t>(n - 1));
                    Doc(L"    %s\n", w.c_str());
                }
            } else {
                Doc(L"    不存在（还没下过锁定策略，或 persist_policy=0）\n");
            }
        }
        Doc(L"\n");

        Doc(L"[5] 日志\n");
        Doc(L"    %s\n", (ac::LogDir() + L"AudioEndpointHost.log").c_str());
        Doc(L"\n");

        Doc(L"[6] 系统音量弹窗（close_volume_ui）\n");
        {
            ac::AppConfig cfg;
            ac::LoadConfig(cfg);
            const wchar_t* meaning =
                cfg.closeVolumeUi == 0 ? L"不拦截，只抢写音量"
                : cfg.closeVolumeUi >= 2 ? L"激进模式：已知面板 + 置顶无标题小浮层都关"
                                         : L"锁定期间自动关闭识别出的音量面板（默认）";
            Doc(L"    close_volume_ui = %d（%s）\n", cfg.closeVolumeUi, meaning);
        }
        Doc(L"    查这台机器上音量面板到底长什么样：\n");
        Doc(L"      AudioEndpointHost.exe --probe-ui --watch 20\n");
        Doc(L"    然后点一下任务栏扬声器图标并拖动滑块，结果见 logs\\probe_ui.txt\n");
        Doc(L"    查播放设备清单（是不是拖了另一个设备）：\n");
        Doc(L"      AudioEndpointHost.exe --probe-audio\n");
        Doc(L"\n");

        Doc(L"如果 [2] 里“默认设备”的音量一直被别的程序改回去，\n");
        Doc(L"请在教师端关闭极域 / 厂商音效面板的“音量管控”，或把本客户端加进白名单。\n\n");

        // 落盘一份，方便直接发出去排查
        {
            int n = ::WideCharToMultiByte(CP_UTF8, 0, g_doc.c_str(), -1, nullptr, 0, nullptr, nullptr);
            if (n > 0) {
                std::string utf8(static_cast<size_t>(n), '\0');
                ::WideCharToMultiByte(CP_UTF8, 0, g_doc.c_str(), -1, &utf8[0], n, nullptr, nullptr);
                utf8.resize(static_cast<size_t>(n - 1));
                std::wstring path = ac::LogDir() + L"doctor.txt";
                if (ac::WriteTextFile(path, utf8)) {
                    Doc(L"体检结果已保存: %s\n", path.c_str());
                }
            }
        }

        if (!noPause) {
            std::wprintf(L"按回车键退出...\n");
            while (!_kbhit()) ::Sleep(100);
            while (_kbhit()) _getch();
        }
        return 0;
    }

} // namespace

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, LPWSTR lpCmdLine, int) {
    std::wstring args = lpCmdLine ? lpCmdLine : L"";
    ::SetUnhandledExceptionFilter(&CrashFilter);

    try {
        if (HasArg(args, L"--guard")) return RunGuardMode(args);
        if (HasArg(args, L"--ensure")) return RunEnsureMode();

        // --probe-ui：把当前所有可见顶层窗口列出来。
        //   --probe-ui            一次性快照（先点扬声器图标，再跑）
        //   --probe-ui --watch 20 观察模式：20 秒内窗口一出现/消失就记一条，
        //                         用户只要在这段时间里点一下扬声器图标即可。
        if (HasArg(args, L"--probe-ui")) {
            EnsureConsole();
            const int watchSec = HasArg(args, L"--watch")
                                     ? IntArg(args, L"--watch", 20) : 0;
            std::string text;
            std::wstring path;
            if (watchSec > 0) {
                std::wprintf(L"观察模式：接下来 %d 秒内，请点任务栏右下角的扬声器图标、\n"
                             L"拖动一下滑块，再关掉面板。窗口一出现就会被记下来。\n\n",
                             watchSec);
                text = ac::WatchTopLevelWindows(watchSec);
                path = ac::LogDir() + L"probe_ui.txt";
            } else {
                text = ac::ProbeTopLevelWindows();
                path = ac::LogDir() + L"probe_ui.txt";
            }
            std::wprintf(L"%s", Utf8ToWide(text).c_str());
            if (ac::WriteTextFile(path, text)) {
                std::wprintf(L"\n已保存: %s\n", path.c_str());
            }
            if (HasArg(args, L"--no-pause")) return 0;
            std::wprintf(L"按回车键退出...\n");
            while (!_kbhit()) ::Sleep(100);
            while (_kbhit()) _getch();
            return 0;
        }

        // --probe-audio：把所有播放设备（含非默认设备）的音量/静音列出来。
        // 排查"学生拖的是另一个设备"这种问题时用。
        if (HasArg(args, L"--probe-audio")) {
            EnsureConsole();
            g_doc.clear();
            Doc(L"播放设备清单（客户端锁定的是标了\"默认设备\"的那一个）\n");
            Doc(L"----------------------------------------------------------\n");
            DumpEndpoints();
            Doc(L"----------------------------------------------------------\n");
            Doc(L"如果学生拖滑块时音量变化发生在别的设备上，说明默认设备被换过，\n");
            Doc(L"把这份清单发回来即可定位。\n");
            const std::wstring wtext = g_doc;
            std::string text;
            {
                int n = ::WideCharToMultiByte(CP_UTF8, 0, wtext.c_str(), -1, nullptr, 0, nullptr, nullptr);
                if (n > 1) {
                    text.resize(static_cast<size_t>(n), '\0');
                    ::WideCharToMultiByte(CP_UTF8, 0, wtext.c_str(), -1, &text[0], n, nullptr, nullptr);
                    text.resize(static_cast<size_t>(n - 1));
                }
            }
            std::wprintf(L"%s", wtext.c_str());
            const std::wstring path = ac::LogDir() + L"probe_audio.txt";
            if (ac::WriteTextFile(path, text)) {
                std::wprintf(L"\n已保存: %s\n", path.c_str());
            }
            if (HasArg(args, L"--no-pause")) return 0;
            std::wprintf(L"按回车键退出...\n");
            while (!_kbhit()) ::Sleep(100);
            while (_kbhit()) _getch();
            return 0;
        }

        if (HasArg(args, L"--restore-audio")) return RunRestoreAudio();

        if (HasArg(args, L"--doctor")) return RunDoctor(HasArg(args, L"--no-pause"));

        if (HasArg(args, L"--install")) {
            EnsureConsole();
            std::wprintf(L"安装客户端服务...\n");
            int rc = ac::InstallService();
            std::wprintf(L"按回车键关闭...\n");
            while (!_kbhit()) ::Sleep(100);
            while (_kbhit()) _getch();
            return rc;
        }
        if (HasArg(args, L"--uninstall")) {
            EnsureConsole();
            std::wprintf(L"卸载客户端服务...\n");
            int rc = ac::UninstallService();
            std::wprintf(L"按回车键关闭...\n");
            while (!_kbhit()) ::Sleep(100);
            while (_kbhit()) _getch();
            return rc;
        }
        // 会接管音频的模式（托盘 / 服务 / 调试）共用同一个互斥体。
        // 否则"托盘一个 + 调试一个 + 旧版 Python 客户端一个"会同时写同一个音频端点，
        // 各自把音量拉回自己的目标值，表现就是音量在 0% 和 55% 之间一直跳。
        const bool wantService = HasArg(args, L"--service");
        const bool wantConsole = HasArg(args, L"--console");
        HANDLE audioOwner = ::CreateMutexW(nullptr, TRUE, L"Local\\AudioClientAudioOwner");
        if (audioOwner && ::GetLastError() == ERROR_ALREADY_EXISTS) {
            ::CloseHandle(audioOwner);
            audioOwner = nullptr;
            ac::LogInit(ac::LogDir(), ac::LogLevel::Info);
            ac::LogWarn("已有另一个客户端实例在控制本机音量，本次启动直接退出（%s 模式）",
                        wantService ? "服务" : (wantConsole ? "控制台" : "托盘"));
            if (!wantService) {
                ::MessageBoxW(nullptr,
                              L"An audio endpoint host is already running.\n\n"
                              L"Run uninstall_autostart.bat first if you need to switch modes.",
                              L"Audio Endpoint Host", MB_ICONINFORMATION | MB_OK);
            }
            return 0;
        }

        if (HasArg(args, L"--service")) return ac::RunService();
        if (HasArg(args, L"--console")) return RunConsole();

        return RunTray(hinst);
    } catch (const std::exception& e) {
        wchar_t path[MAX_PATH] = { 0 };
        ::GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring p = path;
        p = p.substr(0, p.find_last_of(L"\\/") + 1) + L"logs\\crash.txt";
        FILE* f = nullptr;
        _wfopen_s(&f, p.c_str(), L"a");
        if (f) {
            std::fprintf(f, "uncaught exception: %s\n", e.what());
            std::fclose(f);
        }
        ::MessageBoxW(nullptr, L"程序遇到未处理的异常，详情见 logs\\crash.txt", L"Audio Endpoint Host", MB_ICONERROR);
        return 2;
    } catch (...) {
        return 3;
    }
}
