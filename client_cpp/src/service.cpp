#include "app.h"
#include "service.h"
#include "config.h"
#include "log.h"

#include <cstdio>
#include <string>

namespace ac {

const wchar_t* kServiceName = L"AudioClientSvc";

namespace {
    SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
    SERVICE_STATUS        g_status = { 0 };
    HANDLE                g_stopEvent = nullptr;

    void ReportStatus(DWORD state, DWORD exitCode = NO_ERROR, DWORD waitHint = 3000) {
        if (!g_statusHandle) return;
        g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
        g_status.dwCurrentState = state;
        g_status.dwWin32ExitCode = exitCode;
        g_status.dwWaitHint = waitHint;
        g_status.dwControlsAccepted = (state == SERVICE_START_PENDING) ? 0 : SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
        static DWORD checkpoint = 1;
        g_status.dwCheckPoint = (state == SERVICE_RUNNING || state == SERVICE_STOPPED) ? 0 : checkpoint++;
        ::SetServiceStatus(g_statusHandle, &g_status);
    }

    DWORD WINAPI ServiceCtrlHandler(DWORD control, DWORD, void*, void*) {
        switch (control) {
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_SHUTDOWN:
            ReportStatus(SERVICE_STOP_PENDING, NO_ERROR, 5000);
            if (g_stopEvent) ::SetEvent(g_stopEvent);
            return NO_ERROR;
        case SERVICE_CONTROL_INTERROGATE:
            ::SetServiceStatus(g_statusHandle, &g_status);
            return NO_ERROR;
        default:
            return ERROR_CALL_NOT_IMPLEMENTED;
        }
    }

    DWORD WINAPI ServiceWorker(LPVOID) {
        AppConfig cfg;
        LoadConfig(cfg);
        LogInit(LogDir(), static_cast<LogLevel>(cfg.logLevel));
        LogInfo("==== 客户端服务启动 ====");

        App& app = App::Get();
        app.Start(cfg, false);

        ReportStatus(SERVICE_RUNNING);
        ::WaitForSingleObject(g_stopEvent, INFINITE);

        LogInfo("收到停止信号，正在退出");
        app.Stop();
        LogShutdown();
        ReportStatus(SERVICE_STOPPED);
        return 0;
    }

    void WINAPI ServiceMain(DWORD, LPWSTR*) {
        g_statusHandle = ::RegisterServiceCtrlHandlerExW(kServiceName, ServiceCtrlHandler, nullptr);
        if (!g_statusHandle) return;

        ReportStatus(SERVICE_START_PENDING, NO_ERROR, 8000);
        g_stopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!g_stopEvent) {
            ReportStatus(SERVICE_STOPPED, ::GetLastError());
            return;
        }

        HANDLE th = ::CreateThread(nullptr, 0, ServiceWorker, nullptr, 0, nullptr);
        if (th) ::CloseHandle(th);
    }

    std::wstring ExePath() {
        wchar_t path[MAX_PATH] = { 0 };
        ::GetModuleFileNameW(nullptr, path, MAX_PATH);
        return path;
    }
}

int InstallService() {
    std::wstring exe = ExePath();
    std::wstring binPath = L"\"" + exe + L"\" --service";

    SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        std::wprintf(L"打开服务管理器失败: %lu\n", ::GetLastError());
        return 1;
    }

    SC_HANDLE svc = ::CreateServiceW(
        scm, kServiceName, L"Audio Endpoint Host",
        SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
        binPath.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);

    if (!svc) {
        DWORD err = ::GetLastError();
        if (err == ERROR_SERVICE_EXISTS) {
            svc = ::OpenServiceW(scm, kServiceName, SERVICE_ALL_ACCESS);
            if (svc) {
                ::ChangeServiceConfigW(svc, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE,
                                       binPath.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
                std::wprintf(L"服务已存在，已更新可执行路径。\n");
            }
        } else {
            std::wprintf(L"创建服务失败: %lu\n", err);
            ::CloseServiceHandle(scm);
            return 1;
        }
    }

    if (!svc) {
        ::CloseServiceHandle(scm);
        return 1;
    }

    SERVICE_DESCRIPTIONW desc = { 0 };
    desc.lpDescription = const_cast<LPWSTR>(L"接收教师端指令并锁定本机音量，开机自动运行。");
    ::ChangeServiceConfig2W(svc, SERVICE_CONFIG_DESCRIPTION, &desc);

    SERVICE_DELAYED_AUTO_START_INFO delayed = { TRUE };
    ::ChangeServiceConfig2W(svc, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &delayed);

    SC_ACTION actions[3] = {
        { SC_ACTION_RESTART, 5000 },
        { SC_ACTION_RESTART, 10000 },
        { SC_ACTION_RESTART, 30000 }
    };
    SERVICE_FAILURE_ACTIONSW fa = { 0 };
    fa.dwResetPeriod = 3600;
    fa.cActions = 3;
    fa.lpsaActions = actions;
    ::ChangeServiceConfig2W(svc, SERVICE_CONFIG_FAILURE_ACTIONS, &fa);

    if (!::StartServiceW(svc, 0, nullptr)) {
        DWORD err = ::GetLastError();
        if (err != ERROR_SERVICE_ALREADY_RUNNING) {
            std::wprintf(L"服务已安装，但启动失败: %lu（可在 services.msc 中手动启动）\n", err);
        } else {
            std::wprintf(L"服务已安装并在运行。\n");
        }
    } else {
        std::wprintf(L"服务安装成功并已启动。\n");
    }

    ::CloseServiceHandle(svc);
    ::CloseServiceHandle(scm);
    std::wprintf(L"服务名: %s\n", kServiceName);
    return 0;
}

int UninstallService() {
    SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        std::wprintf(L"打开服务管理器失败: %lu\n", ::GetLastError());
        return 1;
    }
    SC_HANDLE svc = ::OpenServiceW(scm, kServiceName, SERVICE_STOP | DELETE | SERVICE_QUERY_STATUS);
    if (!svc) {
        std::wprintf(L"未找到服务 %s\n", kServiceName);
        ::CloseServiceHandle(scm);
        return 1;
    }

    SERVICE_STATUS st = { 0 };
    if (::ControlService(svc, SERVICE_CONTROL_STOP, &st)) {
        std::wprintf(L"正在停止服务...\n");
        ::Sleep(1200);
    }
    if (::DeleteService(svc)) {
        std::wprintf(L"服务已卸载。\n");
    } else {
        std::wprintf(L"卸载失败: %lu\n", ::GetLastError());
    }
    ::CloseServiceHandle(svc);
    ::CloseServiceHandle(scm);
    return 0;
}

int RunService() {
    SERVICE_TABLE_ENTRYW table[] = {
        { const_cast<LPWSTR>(kServiceName), ServiceMain },
        { nullptr, nullptr }
    };
    if (!::StartServiceCtrlDispatcherW(table)) {
        return static_cast<int>(::GetLastError());
    }
    return 0;
}

} // namespace ac
