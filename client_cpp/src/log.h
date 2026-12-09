// ---------------------------------------------------------------------------
//  log.h - 轻量线程安全日志（文件 + OutputDebugString）
// ---------------------------------------------------------------------------
#pragma once

#include <string>
#include <cstdarg>

namespace ac {

enum class LogLevel { Debug = 0, Info = 1, Warn = 2, Error = 3 };

void LogInit(const std::wstring& logDir, LogLevel minLevel = LogLevel::Info);
void LogShutdown();
void LogSetMinLevel(LogLevel lv);
void LogWrite(LogLevel lv, const char* fmt, ...);
void LogWriteW(LogLevel lv, const wchar_t* fmt, ...);

void LogDebug(const char* fmt, ...);
void LogInfo(const char* fmt, ...);
void LogWarn(const char* fmt, ...);
void LogError(const char* fmt, ...);

} // namespace ac
