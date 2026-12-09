#include "log.h"

#include <windows.h>
#include <mutex>
#include <cstdio>
#include <ctime>
#include <sys/stat.h>
#include <io.h>
#include <fcntl.h>
#include <share.h>

namespace ac {

namespace {
    std::mutex  g_mtx;
    FILE*       g_file = nullptr;
    LogLevel    g_min = LogLevel::Info;
    std::wstring g_path;
    long        g_written = 0;
    const long  kRotateBytes = 2 * 1024 * 1024;

    const char* LevelName(LogLevel lv) {
        switch (lv) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO ";
        case LogLevel::Warn:  return "WARN ";
        case LogLevel::Error: return "ERROR";
        }
        return "INFO ";
    }

    bool FileExists(const std::wstring& p) {
        struct _stat64 st;
        return _wstat64(p.c_str(), &st) == 0;
    }

    void EnsureOpenLocked() {
        if (g_file || g_path.empty()) return;
        // 使用 _wsopen_s + _SH_DENYNO：运行期间其它进程（记事本 / 支持工具）也能读取日志
        int fd = -1;
        if (_wsopen_s(&fd, g_path.c_str(), _O_APPEND | _O_CREAT | _O_WRONLY | _O_BINARY,
                      _SH_DENYNO, _S_IREAD | _S_IWRITE) == 0 && fd >= 0) {
            g_file = _fdopen(fd, "ab");
        }
        if (g_file) {
            // 仅在文件为空时写 UTF-8 BOM：守护进程与客户端共用同一日志，
            // 用 ftell 在追加模式下不可靠，会往文件中间插 BOM。
            long long size = _filelengthi64(_fileno(g_file));
            if (size == 0) {
                const unsigned char bom[3] = { 0xEF, 0xBB, 0xBF };
                std::fwrite(bom, 1, 3, g_file);
            }
        }
    }
}

void LogInit(const std::wstring& logDir, LogLevel minLevel) {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_min = minLevel;
    std::wstring dir = logDir;
    if (!dir.empty() && dir.back() != L'\\') dir += L'\\';
    ::CreateDirectoryW(dir.c_str(), nullptr);
    g_path = dir + L"AudioEndpointHost.log";
}

void LogShutdown() {
    std::lock_guard<std::mutex> lk(g_mtx);
    if (g_file) { std::fclose(g_file); g_file = nullptr; }
}

void LogSetMinLevel(LogLevel lv) {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_min = lv;
}

void LogWriteV(LogLevel lv, const char* fmt, va_list ap) {
    if (static_cast<int>(lv) < static_cast<int>(g_min)) return;

    char body[2048];
    _vsnprintf_s(body, sizeof(body), _TRUNCATE, fmt, ap);

    SYSTEMTIME st;
    ::GetLocalTime(&st);
    char line[2304];
    _snprintf_s(line, sizeof(line), _TRUNCATE, "[%04d-%02d-%02d %02d:%02d:%02d.%03d] [%s] %s\n",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
        LevelName(lv), body);

    OutputDebugStringA(line);

    std::lock_guard<std::mutex> lk(g_mtx);
    if (g_written > kRotateBytes && g_file) {
        std::fclose(g_file);
        g_file = nullptr;
        std::wstring old = g_path + L".1";
        ::DeleteFileW(old.c_str());
        ::MoveFileW(g_path.c_str(), old.c_str());
        g_written = 0;
    }
    EnsureOpenLocked();
    if (g_file) {
        std::fwrite(line, 1, std::strlen(line), g_file);
        std::fflush(g_file);
        g_written += static_cast<long>(std::strlen(line));
    }
}

void LogWrite(LogLevel lv, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogWriteV(lv, fmt, ap);
    va_end(ap);
}

void LogDebug(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogWriteV(LogLevel::Debug, fmt, ap);
    va_end(ap);
}

void LogInfo(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogWriteV(LogLevel::Info, fmt, ap);
    va_end(ap);
}

void LogWarn(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogWriteV(LogLevel::Warn, fmt, ap);
    va_end(ap);
}

void LogError(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogWriteV(LogLevel::Error, fmt, ap);
    va_end(ap);
}

void LogWriteW(LogLevel lv, const wchar_t* fmt, ...) {
    wchar_t wbuf[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(wbuf, 2048, _TRUNCATE, fmt, ap);
    va_end(ap);

    char utf8[6144];
    int n = ::WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, utf8, sizeof(utf8), nullptr, nullptr);
    if (n > 0) LogWrite(lv, "%s", utf8);
}

} // namespace ac
