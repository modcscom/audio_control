// ---------------------------------------------------------------------------
//  config.h - 客户端配置（INI，另兼容旧版 config.json 的键名）
// ---------------------------------------------------------------------------
#pragma once

#include <string>

namespace ac {

struct AppConfig {
    std::string host = "127.0.0.1";
    int         port = 8888;
    std::string name;              // 空则使用计算机名
    bool        blockKeys = true;  // 锁定时拦截音量键
    float       defaultVolume = 0.5f;
    int         heartbeatSec = 3;
    int         logLevel = 1;      // 0=debug 1=info 2=warn 3=error
    bool        interactive = true;

    bool        guard = true;         // 启用守护进程互保（被结束后自动重启）
    bool        persistPolicy = true; // 锁定策略本地持久化（断网/重启仍生效）
    std::string exitPassword;         // 托盘退出密码（UTF-8）；留空表示禁止退出

    // 锁定期间自动关闭 Windows 系统音量弹窗（点任务栏扬声器图标、
    // 按音量键、Win+A 快速设置都会弹出它）。关掉之后学生连滑块都拖不到，
    // 从"抢写音量"变成"没有界面可写"。
    //   0 = 不拦（只抢写音量）
    //   1 = 按进程名/类名认定后关闭（默认，最稳）
    //   2 = 激进：连"置顶 + 无标题 + 小尺寸"的未知浮层一起关
    int         closeVolumeUi = 1;
};

// exe 所在目录（带结尾反斜杠）
std::wstring ExeDir();
std::wstring ConfigPath();
std::wstring LegacyConfigPath();
std::wstring LogDir();

// 读取配置；不存在时写出默认配置并返回 false（表示使用了默认值）
bool LoadConfig(AppConfig& cfg);
bool SaveConfig(const AppConfig& cfg);

// 宽字符路径文本读写（必须用宽字符 API，否则中文目录下会打开失败）
bool ReadTextFile(const std::wstring& path, std::string& out);
bool WriteTextFile(const std::wstring& path, const std::string& data);

} // namespace ac
