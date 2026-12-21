// ---------------------------------------------------------------------------
//  guard.cpp - 守护进程：客户端被结束后自动拉起（与学生机上的"手动退出"对抗）
//
//  互保机制：
//   * 托盘客户端启动后拉起一个 --guard <pid> 守护进程
//   * 守护进程监视客户端进程句柄，客户端消失（被结束/崩溃）后立即重启
//   * 客户端每 5 秒检查守护进程是否还在，被结束后重新拉起
//   * 客户端合法退出（密码校验通过）时置位命名事件，守护进程不再拉起
// ---------------------------------------------------------------------------
#include "guard.h"
#include "config.h"
#include "log.h"

#include <windows.h>
#include <cstdio>
#include <string>

namespace ac {

namespace {
    const wchar_t* kGuardMutex = L"Local\\AudioClientGuardMutex";
    const wchar_t* kGuardStop  = L"Local\\AudioClientGuardStop";
    const wchar_t* kTrayMutexG = L"Global\\AudioClientTrayMutex";
    const wchar_t* kTrayMutexL = L"Local\\AudioClientTrayMutex";

    std::wstring SelfPath() {
        wchar_t path[MAX_PATH] = { 0 };
        DWORD n = ::GetModuleFileNameW(nullptr, path, MAX_PATH);
        if (n == 0) return L"";
        return std::wstring(path, n);
    }

    bool TrayAlive() {
        // 新版托盘用 Global\，旧版用 Local\：两种都要认，否则守护进程会误判并重复拉起
        for (const wchar_t* n : { kTrayMutexG, kTrayMutexL }) {
            HANDLE h = ::OpenMutexW(SYNCHRONIZE, FALSE, n);
            if (h) {
                ::CloseHandle(h);
                return true;
            }
            if (::GetLastError() == ERROR_ACCESS_DENIED) return true;
        }
        return false;
    }

    void RelaunchClient() {
        if (TrayAlive()) {
            LogInfo("守护：客户端仍在运行，无需拉起");
            return;
        }
        std::wstring exe = SelfPath();
        if (exe.empty()) return;
        size_t pos = exe.find_last_of(L"\\/");
        std::wstring dir = (pos == std::wstring::npos) ? L"." : exe.substr(0, pos);
        std::wstring cmdline = L"\"" + exe + L"\"";

        STARTUPINFOW si = { 0 };
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi = { 0 };
        std::wstring mutableCmd = cmdline;
        BOOL ok = ::CreateProcessW(exe.c_str(), &mutableCmd[0], nullptr, nullptr, FALSE,
                                   0, nullptr, dir.c_str(), &si, &pi);
        if (ok) {
            LogInfo("守护：已重新启动客户端 (PID %lu)", pi.dwProcessId);
            ::CloseHandle(pi.hThread);
            ::CloseHandle(pi.hProcess);
        } else {
            LogError("守护：重新启动客户端失败 (err=%lu)", ::GetLastError());
        }
    }
}

int RunGuard(unsigned long parentPid) {
    HANDLE guardMutex = ::CreateMutexW(nullptr, TRUE, kGuardMutex);
    if (!guardMutex) return 0;
    if (::GetLastError() == ERROR_ALREADY_EXISTS) {
        ::CloseHandle(guardMutex);
        return 0;   // 已有守护进程在跑
    }

    HANDLE stopEvt = ::CreateEventW(nullptr, TRUE, FALSE, kGuardStop);
    if (stopEvt) ::ResetEvent(stopEvt);

    LogInit(LogDir(), LogLevel::Info);
    LogInfo("==== 守护进程启动，监视客户端 PID %lu ====", parentPid);

    HANDLE proc = ::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(parentPid));
    if (!proc) {
        LogWarn("守护进程无法打开目标进程 %lu（可能已退出），本次不监视",
                parentPid);
        if (stopEvt) ::CloseHandle(stopEvt);
        ::CloseHandle(guardMutex);
        return 0;
    }

    HANDLE waits[2] = { proc, stopEvt };
    DWORD  count = stopEvt ? 2 : 1;
    bool   relaunch = false;

    for (;;) {
        DWORD r = ::WaitForMultipleObjects(count, waits, FALSE, 1500);
        if (r == WAIT_OBJECT_0 + 1) {
            LogInfo("守护：收到停止通知，正常退出");
            break;
        }
        if (r == WAIT_OBJECT_0) {
            ::Sleep(700);   // 给客户端一点时间走完退出流程
            if (stopEvt && ::WaitForSingleObject(stopEvt, 0) == WAIT_OBJECT_0) {
                LogInfo("守护：客户端正常退出，不再拉起");
                break;
            }
            relaunch = true;
            break;
        }
    }

    ::CloseHandle(proc);
    if (stopEvt) ::CloseHandle(stopEvt);

    // 先释放守护互斥体，新客户端才能检测到"守护不存在"并重新拉起一个
    ::CloseHandle(guardMutex);

    if (relaunch) {
        LogWarn("守护：检测到客户端被结束，正在重新启动");
        RelaunchClient();
        ::Sleep(2500);
    }
    return 0;
}

void EnsureGuardProcess() {
    HANDLE h = ::OpenMutexW(SYNCHRONIZE, FALSE, kGuardMutex);
    if (h) {
        ::CloseHandle(h);
        return;
    }

    std::wstring exe = SelfPath();
    if (exe.empty()) return;
    size_t pos = exe.find_last_of(L"\\/");
    std::wstring dir = (pos == std::wstring::npos) ? L"." : exe.substr(0, pos);

    wchar_t argbuf[64] = { 0 };
    _snwprintf_s(argbuf, _TRUNCATE, L"--guard %lu", static_cast<unsigned long>(::GetCurrentProcessId()));
    std::wstring cmdline = L"\"" + exe + L"\" " + argbuf;

    STARTUPINFOW si = { 0 };
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = { 0 };
    std::wstring mutableCmd = cmdline;
    if (::CreateProcessW(exe.c_str(), &mutableCmd[0], nullptr, nullptr, FALSE,
                         0, nullptr, dir.c_str(), &si, &pi)) {
        LogInfo("已启动守护进程 (PID %lu)", pi.dwProcessId);
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
    }
}

void SignalGuardStop() {
    HANDLE h = ::CreateEventW(nullptr, TRUE, FALSE, kGuardStop);
    if (h) {
        ::SetEvent(h);
        ::CloseHandle(h);
    }
}

} // namespace ac
