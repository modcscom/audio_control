#include "devctl.h"
#include "log.h"

#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <mmdeviceapi.h>

#include <cstdio>
#include <cstring>

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "cfgmgr32.lib")

namespace ac {

namespace {
    // "音频输入与输出"（AudioEndpoint）类 GUID
    const GUID kAudioEndpointClass = {
        0xc166523c, 0xfe0c, 0x4a94, { 0xa5, 0x86, 0xf1, 0xa8, 0x0c, 0xfb, 0xbf, 0x3e }
    };

    // "声音、视频和游戏控制器"（MEDIA）类 GUID
    const GUID kMediaClass = {
        0x4d36e96c, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 }
    };

    const wchar_t* kEndpointPrefix = L"SWD\\MMDEVAPI\\";

    std::string Fmt(const char* fmt, unsigned long a = 0, unsigned long b = 0) {
        char buf[256];
        std::snprintf(buf, sizeof(buf), fmt, a, b);
        return buf;
    }

    bool StartsWithNoCase(const std::wstring& s, const wchar_t* prefix) {
        const size_t n = std::wcslen(prefix);
        return s.size() >= n && _wcsnicmp(s.c_str(), prefix, n) == 0;
    }

    // 设备是否已处于期望状态。节点不存在时：启用视作无需处理，禁用视作未达成。
    bool IsDesired(const DevNodeState& s, bool enable) {
        if (!s.found) return enable;
        if (enable) return s.started && s.problem == 0;
        return s.disabled;
    }

    // 对已打开的 devinfo 下发一次属性变更（禁用/启用）
    void TrySetupApi(const std::wstring& instanceId, bool enable, DWORD scope, std::string& trace) {
        HDEVINFO set = ::SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
        if (set == INVALID_HANDLE_VALUE) {
            trace += Fmt("GetClassDevs err=%lu; ", ::GetLastError());
            return;
        }
        SP_DEVINFO_DATA did;
        ::ZeroMemory(&did, sizeof(did));
        did.cbSize = sizeof(did);
        if (!::SetupDiOpenDeviceInfoW(set, instanceId.c_str(), nullptr, 0, &did)) {
            trace += Fmt("OpenDeviceInfo err=%lu; ", ::GetLastError());
            ::SetupDiDestroyDeviceInfoList(set);
            return;
        }

        SP_PROPCHANGE_PARAMS pcp;
        ::ZeroMemory(&pcp, sizeof(pcp));
        pcp.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
        pcp.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
        pcp.StateChange = enable ? DICS_ENABLE : DICS_DISABLE;
        pcp.Scope = scope;
        pcp.HwProfile = 0;

        ::SetLastError(0);
        BOOL sp = ::SetupDiSetClassInstallParamsW(set, &did, &pcp.ClassInstallHeader, sizeof(pcp));
        DWORD e1 = ::GetLastError();
        ::SetLastError(0);
        BOOL call = sp ? ::SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, set, &did) : FALSE;
        DWORD e2 = ::GetLastError();

        SP_DEVINSTALL_PARAMS_W dip;
        ::ZeroMemory(&dip, sizeof(dip));
        dip.cbSize = sizeof(dip);
        BOOL gp = ::SetupDiGetDeviceInstallParamsW(set, &did, &dip);

        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "SetupAPI[scope=%lu]: set=%d(%lu) call=%d(%lu) flags=0x%lx needReboot=%d; ",
                      static_cast<unsigned long>(scope), static_cast<int>(sp), static_cast<unsigned long>(e1),
                      static_cast<int>(call), static_cast<unsigned long>(e2),
                      gp ? static_cast<unsigned long>(dip.Flags) : 0UL,
                      (gp && (dip.Flags & DI_NEEDREBOOT)) ? 1 : 0);
        trace += buf;
        ::SetupDiDestroyDeviceInfoList(set);
    }

    // 动态解析 CM_Disable_DevNode / CM_Enable_DevNode：
    // 这两个接口如果静态链接，导入表会挂到 SETUPAPI.dll 的转发导出上；旧系统
    // （如部分 Win7）上该转发导出不一定存在，进程会在启动时直接报“找不到入口点”，
    // 连降级静音都跑不起来。改为运行时从 cfgmgr32.dll 取，取不到就跳过这一步。
    typedef CONFIGRET(WINAPI* CmSetDevNodeFn)(DEVINST, ULONG);

    CmSetDevNodeFn ResolveDevNodeFn(const char* name) {
        static HMODULE cfg = ::LoadLibraryW(L"cfgmgr32.dll");
        if (cfg) {
            FARPROC p = ::GetProcAddress(cfg, name);
            if (p) return reinterpret_cast<CmSetDevNodeFn>(p);
        }
        static HMODULE setup = ::LoadLibraryW(L"setupapi.dll");
        if (setup) {
            FARPROC p = ::GetProcAddress(setup, name);
            if (p) return reinterpret_cast<CmSetDevNodeFn>(p);
        }
        return nullptr;
    }

    // 等设备状态收敛（PnP 状态切换是异步的，给一点时间）
    DevNodeState WaitDesired(const std::wstring& instanceId, bool enable, int timeoutMs) {
        const ULONGLONG deadline = ::GetTickCount64() + static_cast<ULONGLONG>(timeoutMs);
        DevNodeState s = QueryDevNodeState(instanceId);
        while (!IsDesired(s, enable) && ::GetTickCount64() < deadline) {
            ::Sleep(120);
            s = QueryDevNodeState(instanceId);
        }
        return s;
    }
}

bool IsProcessElevated() {
#ifdef AC_TEST_FORCE_NOT_ELEVATED
    // 仅测试构建：模拟普通用户权限，用来验证「禁用声卡」的降级静音保护
    return false;
#endif
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elev;
    DWORD len = 0;
    BOOL ok = ::GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &len);
    ::CloseHandle(token);
    return ok && elev.TokenIsElevated != 0;
}

RenderEndpointEnum EnumerateRenderEndpointNodes() {
    RenderEndpointEnum out;

    HDEVINFO set = ::SetupDiGetClassDevsW(&kAudioEndpointClass, nullptr, nullptr, DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) {
        out.error = Fmt("SetupDiGetClassDevs err=%lu", ::GetLastError());
        LogWarn("枚举音频端点失败: %s", out.error.c_str());
        return out;
    }
    out.ok = true;

    SP_DEVINFO_DATA did;
    ::ZeroMemory(&did, sizeof(did));
    did.cbSize = sizeof(did);
    for (DWORD i = 0; ::SetupDiEnumDeviceInfo(set, i, &did); ++i) {
        wchar_t buf[MAX_DEVICE_ID_LEN] = { 0 };
        if (!::SetupDiGetDeviceInstanceIdW(set, &did, buf, MAX_DEVICE_ID_LEN, nullptr)) continue;
        std::wstring inst(buf);
        if (!StartsWithNoCase(inst, kEndpointPrefix)) continue;

        // 端点 ID 形如 {0.0.0.00000000}.{guid}：第二段是数据流方向，0=播放 1=录音
        std::wstring ep = inst.substr(std::wcslen(kEndpointPrefix));
        if (ep.compare(0, 7, L"{0.0.0.") != 0) continue;

        EndpointNodeInfo info;
        info.instanceId = inst;
        info.state = QueryDevNodeState(inst);
        if (!info.state.found) {
            // SetupDi 枚举到的节点按说都找得到，兜底直接用 devinfo 里的 DevInst 再查一次
            ULONG status = 0, problem = 0;
            if (::CM_Get_DevNode_Status(&status, &problem, did.DevInst, 0) == CR_SUCCESS) {
                info.state.found = true;
                info.state.status = status;
                info.state.problem = problem;
                info.state.started = (status & DN_STARTED) != 0 && problem == 0;
                info.state.disabled = (problem == CM_PROB_DISABLED);
            }
        }
        info.parent = ParentInstanceId(inst);
        out.nodes.push_back(std::move(info));
    }
    ::SetupDiDestroyDeviceInfoList(set);
    return out;
}

std::vector<EndpointNodeInfo> ListRenderEndpointNodes() {
    return EnumerateRenderEndpointNodes().nodes;
}

std::vector<EndpointNodeInfo> ListMediaDevices() {
    std::vector<EndpointNodeInfo> out;

    HDEVINFO set = ::SetupDiGetClassDevsW(&kMediaClass, nullptr, nullptr, DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) {
        LogWarn("枚举声卡设备失败: %s", Fmt("GetClassDevs err=%lu", ::GetLastError()).c_str());
        return out;
    }

    SP_DEVINFO_DATA did;
    ::ZeroMemory(&did, sizeof(did));
    did.cbSize = sizeof(did);
    for (DWORD i = 0; ::SetupDiEnumDeviceInfo(set, i, &did); ++i) {
        wchar_t buf[MAX_DEVICE_ID_LEN] = { 0 };
        if (!::SetupDiGetDeviceInstanceIdW(set, &did, buf, MAX_DEVICE_ID_LEN, nullptr)) continue;
        std::wstring inst(buf);
        if (inst.empty()) continue;

        // 跳过并不存在的设备（幽灵节点 / 未安装成功的残余项）
        EndpointNodeInfo info;
        info.instanceId = inst;
        info.state = QueryDevNodeState(inst);
        if (!info.state.found) {
            ULONG status = 0, problem = 0;
            if (::CM_Get_DevNode_Status(&status, &problem, did.DevInst, 0) == CR_SUCCESS) {
                if (problem == CM_PROB_PHANTOM) continue;
                info.state.found = true;
                info.state.status = status;
                info.state.problem = problem;
                info.state.started = (status & DN_STARTED) != 0 && problem == 0;
                info.state.disabled = (problem == CM_PROB_DISABLED);
            } else {
                continue;
            }
        }
        info.parent = ParentInstanceId(inst);
        out.push_back(std::move(info));
    }
    ::SetupDiDestroyDeviceInfoList(set);
    return out;
}

std::vector<std::wstring> ActiveCoreAudioRenderEndpointIds() {
    std::vector<std::wstring> ids;
    HRESULT hrCo = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* en = nullptr;
    HRESULT hr = ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&en));
    if (SUCCEEDED(hr) && en) {
        IMMDeviceCollection* col = nullptr;
        if (SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col)) && col) {
            UINT count = 0;
            if (SUCCEEDED(col->GetCount(&count))) {
                for (UINT i = 0; i < count; ++i) {
                    IMMDevice* d = nullptr;
                    if (FAILED(col->Item(i, &d)) || !d) continue;
                    LPWSTR id = nullptr;
                    if (SUCCEEDED(d->GetId(&id)) && id) {
                        ids.push_back(id);
                        ::CoTaskMemFree(id);
                    }
                    d->Release();
                }
            }
            col->Release();
        }
        en->Release();
    }
    if (SUCCEEDED(hrCo)) ::CoUninitialize();
    return ids;
}

std::vector<std::wstring> StartedRenderEndpointIds() {
    std::vector<std::wstring> ids;
    for (const auto& n : ListRenderEndpointNodes()) {
        if (!n.state.started) continue;   // 已禁用/未启动的不算
        ids.push_back(n.instanceId.substr(std::wcslen(kEndpointPrefix)));
    }
    return ids;
}

std::wstring EndpointToInstanceId(const std::wstring& endpointId) {
    // 播放端点在设备树中的实例 ID 固定是 SWD\MMDEVAPI\<端点 ID>
    return std::wstring(kEndpointPrefix) + endpointId;
}

bool IsEndpointInstanceId(const std::wstring& instanceId) {
    return StartsWithNoCase(instanceId, kEndpointPrefix);
}

DevNodeState QueryDevNodeState(const std::wstring& instanceId) {
    DevNodeState out;
    DEVINST dev = 0;
    CONFIGRET cr = ::CM_Locate_DevNodeW(&dev, const_cast<DEVINSTID_W>(instanceId.c_str()),
                                        CM_LOCATE_DEVNODE_NORMAL);
    if (cr != CR_SUCCESS) return out;   // 节点不存在（被拔掉 / 随父设备移除）
    out.found = true;

    ULONG status = 0, problem = 0;
    cr = ::CM_Get_DevNode_Status(&status, &problem, dev, 0);
    if (cr != CR_SUCCESS) {
        // 节点在但取不到状态：当作未启动，交给上层重试
        return out;
    }
    out.status = status;
    out.problem = problem;
    out.started = (status & DN_STARTED) != 0 && problem == 0;
    out.disabled = (problem == CM_PROB_DISABLED);
    return out;
}

std::wstring ParentInstanceId(const std::wstring& instanceId) {
    DEVINST dev = 0;
    if (::CM_Locate_DevNodeW(&dev, const_cast<DEVINSTID_W>(instanceId.c_str()),
                             CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) {
        return L"";
    }
    DEVINST parent = 0;
    if (::CM_Get_Parent(&parent, dev, 0) != CR_SUCCESS) return L"";
    wchar_t buf[MAX_DEVICE_ID_LEN] = { 0 };
    if (::CM_Get_Device_IDW(parent, buf, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) return L"";
    return buf;
}

DevOpResult SetPnpDeviceEnabled(const std::wstring& instanceId, bool enable) {
    DevOpResult r;
#ifdef AC_TEST_FORCE_ENDPOINT_FAIL
    // 仅测试构建使用：模拟"端点节点禁用返回成功但状态不变"，用于验证上层的父设备兜底逻辑
    if (!enable && IsEndpointInstanceId(instanceId)) {
        r.info = "TEST 模拟端点禁用无效";
        return r;
    }
#endif
    if (!IsProcessElevated()) {
        r.info = "进程未以管理员权限运行";
        return r;
    }

    const DevNodeState before = QueryDevNodeState(instanceId);
    if (!before.found) {
        // 启用时节点已经不在（设备拔了 / 父设备移除）：没什么可恢复的
        r.ok = enable;
        r.info = enable ? "设备节点已不存在（无需恢复）" : "找不到设备节点";
        return r;
    }
    if (IsDesired(before, enable)) {
        r.ok = true;
        r.info = enable ? "设备已是启动状态" : "设备已是禁用状态";
        return r;
    }

    std::string trace;

    // 1) SetupAPI DIF_PROPERTYCHANGE，GLOBAL
    TrySetupApi(instanceId, enable, DICS_FLAG_GLOBAL, trace);
    DevNodeState s = WaitDesired(instanceId, enable, 700);
    if (IsDesired(s, enable)) {
        r.ok = true;
        r.changed = true;
        r.info = "SetupAPI(GLOBAL) 生效";
        return r;
    }

    // 2) SetupAPI CONFIGSPECIFIC（部分驱动只认配置档级变更）
    TrySetupApi(instanceId, enable, DICS_FLAG_CONFIGSPECIFIC, trace);
    s = WaitDesired(instanceId, enable, 700);
    if (IsDesired(s, enable)) {
        r.ok = true;
        r.changed = true;
        r.info = "SetupAPI(CONFIGSPECIFIC) 生效";
        return r;
    }

    // 3) CM_Disable_DevNode / CM_Enable_DevNode（pnputil 走的接口，绕开类安装器）
    {
        DEVINST dev = 0;
        CONFIGRET cr = ::CM_Locate_DevNodeW(&dev, const_cast<DEVINSTID_W>(instanceId.c_str()),
                                            CM_LOCATE_DEVNODE_NORMAL);
        if (cr == CR_SUCCESS) {
            if (enable) {
                CmSetDevNodeFn fn = ResolveDevNodeFn("CM_Enable_DevNode");
                if (fn) {
                    cr = fn(dev, 0);
                } else {
                    cr = CR_CALL_NOT_IMPLEMENTED;
                    trace += "CM_Enable 接口不可用; ";
                }
            } else {
                CmSetDevNodeFn fn = ResolveDevNodeFn("CM_Disable_DevNode");
                if (fn) {
                    cr = fn(dev, CM_DISABLE_ABSOLUTE | CM_DISABLE_PERSIST);
                    if (cr != CR_SUCCESS) cr = fn(dev, 0);   // Win7 等老系统不认 CM_DISABLE_PERSIST
                } else {
                    cr = CR_CALL_NOT_IMPLEMENTED;
                    trace += "CM_Disable 接口不可用; ";
                }
            }
        }
        trace += Fmt(enable ? "CM_Enable cr=%lu; " : "CM_Disable cr=%lu; ", static_cast<unsigned long>(cr));
        s = WaitDesired(instanceId, enable, 900);
        if (IsDesired(s, enable)) {
            r.ok = true;
            r.changed = true;
            r.info = "CM 接口生效";
            return r;
        }
    }

    // 4) 都没生效：把每一步的诊断带回去，写进日志/上报给教师端
    {
        char buf[256];
        std::snprintf(buf, sizeof(buf), "状态未变(status=0x%lx problem=%lu started=%d): ",
                      s.status, s.problem, s.started ? 1 : 0);
        r.info = std::string(buf) + trace;
    }
    return r;
}

} // namespace ac
