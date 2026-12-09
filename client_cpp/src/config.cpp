#include "config.h"
#include "json.h"
#include "log.h"

#include <windows.h>
#include <map>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace ac {

std::wstring ExeDir() {
    wchar_t path[MAX_PATH] = { 0 };
    ::GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p = path;
    size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return L".\\";
    return p.substr(0, pos + 1);
}

std::wstring ConfigPath() { return ExeDir() + L"AudioEndpointHost.ini"; }
// 旧版文件名：升级时只换了 exe，配置文件还是 ac_client.ini，得能继续读到
std::wstring LegacyConfigPath() { return ExeDir() + L"ac_client.ini"; }
std::wstring LogDir()     { return ExeDir() + L"logs\\"; }

bool ReadTextFile(const std::wstring& path, std::string& out) {
    out.clear();
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return false;
    char buf[8192];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    std::fclose(f);
    return true;
}

bool WriteTextFile(const std::wstring& path, const std::string& data) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return false;
    size_t written = data.empty() ? 0 : std::fwrite(data.data(), 1, data.size(), f);
    std::fclose(f);
    return written == data.size();
}

namespace {

    std::string Trim(const std::string& s) {
        size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return "";
        size_t b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    }

    std::map<std::string, std::string> ReadIni(const std::wstring& wpath) {
        std::map<std::string, std::string> kv;
        std::string text;
        if (!ReadTextFile(wpath, text) || text.empty()) return kv;
        std::string line, section;
        size_t pos = 0;
        while (pos <= text.size()) {
            size_t nl = text.find('\n', pos);
            if (nl == std::string::npos) nl = text.size();
            line = text.substr(pos, nl - pos);
            pos = nl + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::string t = Trim(line);
            if (t.empty() || t[0] == ';' || t[0] == '#') continue;
            if (t.front() == '[' && t.back() == ']') {
                section = Trim(t.substr(1, t.size() - 2));
                continue;
            }
            size_t eq = t.find('=');
            if (eq == std::string::npos) continue;
            std::string key = Trim(t.substr(0, eq));
            std::string val = Trim(t.substr(eq + 1));
            kv[(section.empty() ? "" : section + ".") + key] = val;
        }
        return kv;
    }

    std::string Get(const std::map<std::string, std::string>& kv, const std::string& key, const std::string& def) {
        auto it = kv.find(key);
        return it == kv.end() ? def : it->second;
    }

    bool ParseBool(const std::string& s, bool def) {
        if (s == "1" || s == "true" || s == "yes" || s == "on") return true;
        if (s == "0" || s == "false" || s == "no" || s == "off") return false;
        return def;
    }

    std::string WideToUtf8(const std::wstring& w) {
        if (w.empty()) return "";
        int n = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (n <= 0) return "";
        std::string out(static_cast<size_t>(n), '\0');
        ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &out[0], n, nullptr, nullptr);
        out.resize(static_cast<size_t>(n - 1));
        return out;
    }
}

bool LoadConfig(AppConfig& cfg) {
    std::wstring wpath = ConfigPath();
    {
        // 升级兼容：没有新名字的 ini 就退回读旧的 ac_client.ini
        std::string probe;
        if (!ReadTextFile(wpath, probe)) {
            std::wstring legacy = LegacyConfigPath();
            if (ReadTextFile(legacy, probe)) wpath = legacy;
        }
    }
    std::string path = WideToUtf8(wpath);

    wchar_t nameBuf[256] = { 0 };
    DWORD nameLen = 256;
    ::GetComputerNameW(nameBuf, &nameLen);
    char nameUtf8[512] = { 0 };
    ::WideCharToMultiByte(CP_UTF8, 0, nameBuf, -1, nameUtf8, sizeof(nameUtf8), nullptr, nullptr);
    cfg.name = nameUtf8;

    // 1) 优先 ac_client.ini
    auto kv = ReadIni(wpath);
    bool found = !kv.empty();
    if (found) {
        cfg.host = Get(kv, "server.host", cfg.host);
        cfg.port = std::atoi(Get(kv, "server.port", "8888").c_str());
        cfg.heartbeatSec = std::atoi(Get(kv, "server.heartbeat", "3").c_str());
        std::string n = Get(kv, "client.name", "");
        if (!n.empty()) cfg.name = n;
        cfg.blockKeys = ParseBool(Get(kv, "client.block_keys", "1"), true);
        cfg.defaultVolume = static_cast<float>(std::atof(Get(kv, "client.default_volume", "0.5").c_str()));
        cfg.guard = ParseBool(Get(kv, "client.guard", "1"), true);
        cfg.persistPolicy = ParseBool(Get(kv, "client.persist_policy", "1"), true);
        // close_volume_ui: 0=关 1=按名关闭 2=激进模式。
        // 老配置里写 "true"/"false" 也要认，所以先试数字，失败再按布尔解析。
        {
            const std::string raw = Get(kv, "client.close_volume_ui", "1");
            int mode = std::atoi(raw.c_str());
            if (mode == 0 && raw.find_first_of("0123456789") == std::string::npos) {
                mode = ParseBool(raw, true) ? 1 : 0;    // "true"/"false"/"on"/"off"
            }
            if (mode < 0) mode = 0;
            if (mode > 2) mode = 2;
            cfg.closeVolumeUi = mode;
        }
        cfg.exitPassword = Get(kv, "security.exit_password", cfg.exitPassword);
        cfg.logLevel = std::atoi(Get(kv, "log.level", "1").c_str());
    } else {
        // 2) 兼容旧版 client/config.json
        std::wstring wjson = ExeDir() + L"config.json";
        std::string jtext;
        if (ReadTextFile(wjson, jtext) && !jtext.empty()) {
            tj::Value v;
            std::string err;
            if (tj::Value::Parse(jtext, v, &err)) {
                if (v.Has("server_host")) cfg.host = v["server_host"].AsString(cfg.host);
                if (v.Has("server_port")) cfg.port = v["server_port"].AsInt(cfg.port);
                found = true;
                LogInfo("已从旧版 config.json 读取服务器地址");
            } else {
                LogWarn("config.json 解析失败: %s", err.c_str());
            }
        }
    }

    if (cfg.heartbeatSec < 1) cfg.heartbeatSec = 3;
    if (cfg.heartbeatSec > 60) cfg.heartbeatSec = 60;
    if (cfg.defaultVolume < 0.0f) cfg.defaultVolume = 0.0f;
    if (cfg.defaultVolume > 1.0f) cfg.defaultVolume = 1.0f;

    if (!found) {
        SaveConfig(cfg);
        LogInfo("未找到配置文件，已生成默认 %s", path.c_str());
    }
    return found;
}

bool SaveConfig(const AppConfig& cfg) {
    std::ostringstream out;
    out << "; Audio Endpoint Host - configuration\r\n"
        << "; Restart the service after editing\r\n\r\n"
        << "[server]\r\n"
        << "host=" << cfg.host << "\r\n"
        << "port=" << cfg.port << "\r\n"
        << "heartbeat=" << cfg.heartbeatSec << "\r\n\r\n"
        << "[client]\r\n"
        << "name=" << cfg.name << "\r\n"
        << "block_keys=" << (cfg.blockKeys ? 1 : 0) << "\r\n"
        << "default_volume=" << cfg.defaultVolume << "\r\n"
        << "; auto restart after being killed (1 on / 0 off)\r\n"
        << "guard=" << (cfg.guard ? 1 : 0) << "\r\n"
        << "; persist state across restart / network loss\r\n"
        << "persist_policy=" << (cfg.persistPolicy ? 1 : 0) << "\r\n"
        << "; close the Windows volume flyout while volume is locked\r\n"
        << "; 0 = off, 1 = close recognised flyouts, 2 = aggressive\r\n"
        << "close_volume_ui=" << cfg.closeVolumeUi << "\r\n\r\n"
        << "[security]\r\n"
        << "; exit password; empty = exit disabled\r\n"
        << "exit_password=" << cfg.exitPassword << "\r\n\r\n"
        << "[log]\r\n"
        << "level=" << cfg.logLevel << "\r\n";
    return WriteTextFile(ConfigPath(), out.str());
}

} // namespace ac
