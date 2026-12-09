// ---------------------------------------------------------------------------
//  service.h - Windows 服务安装 / 卸载 / 服务入口
// ---------------------------------------------------------------------------
#pragma once

#include <windows.h>

namespace ac {

extern const wchar_t* kServiceName;

int InstallService();
int UninstallService();
int RunService();          // 由 SCM 启动，内部调用 StartServiceCtrlDispatcher

} // namespace ac
