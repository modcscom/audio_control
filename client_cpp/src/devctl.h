// ---------------------------------------------------------------------------
//  devctl.h - 禁用 / 恢复声卡（播放端点设备节点）
//
//  原理：Windows 的每个播放设备在设备管理器里都是一个 PnP 设备节点
//  （实例 ID 形如 SWD\MMDEVAPI\{0.0.0.00000000}.{guid}，与 Core Audio 的
//  端点 ID 一一对应）。对节点下发 DIF_PROPERTYCHANGE / DICS_DISABLE，
//  等价于在设备管理器里点"禁用设备"：系统里不再有任何播放端点，学生完全没声音，
//  任务栏音量图标消失、音量面板也打不开。
//
//  v2.4.1：部分机型上 SetupDiCallClassInstaller 会"返回成功但状态没变"，
//  所以每次操作后都用 CM_Get_DevNode_Status 回查真实状态；SetupAPI 不生效时
//  依次退到 CM_Disable_DevNode / CM_Enable_DevNode。都不行由上层改禁父设备
//  （真正的声卡适配器，如 HDAUDIO\... / USB\VID_...）。
//
//  需要管理员权限（客户端由计划任务以最高权限启动，见 install_autostart.bat）。
//  禁用状态保存在 PnP 注册表里，重启后依然保持，直到教师端下发恢复。
// ---------------------------------------------------------------------------
#pragma once

#include <string>
#include <vector>

namespace ac {

// 当前进程是否已提权（管理员 / SYSTEM）
bool IsProcessElevated();

// 当前处于"已启动"状态的播放端点，返回 Core Audio 端点 ID（{0.0.0.xxxx}.{guid}）。
// 直接查 PnP 设备节点状态，不用 IMMDeviceEnumerator：后者在进程内有缓存，
// 刚禁用/刚恢复时列表会滞后，导致"禁了又以为没禁"或"恢复了又没认出来"。
std::vector<std::wstring> StartedRenderEndpointIds();

// 端点 ID -> PnP 设备实例 ID（SWD\MMDEVAPI\<端点 ID>）
std::wstring EndpointToInstanceId(const std::wstring& endpointId);

// 实例 ID 是否为播放/录音端点节点（SWD\MMDEVAPI\ 开头）
bool IsEndpointInstanceId(const std::wstring& instanceId);

struct DevNodeState {
    bool found = false;            // 设备节点是否存在
    bool started = false;          // 是否已启动（正在工作）
    bool disabled = false;         // 是否被禁用（problem = CM_PROB_DISABLED）
    unsigned long status = 0;      // CM_Get_DevNode_Status 的 status
    unsigned long problem = 0;     // CM_Get_DevNode_Status 的 problem
};

// 查询设备节点真实状态
DevNodeState QueryDevNodeState(const std::wstring& instanceId);

// 父设备实例 ID（端点 -> 声卡适配器）；找不到返回空串
std::wstring ParentInstanceId(const std::wstring& instanceId);

struct EndpointNodeInfo {
    std::wstring instanceId;   // SWD\MMDEVAPI\{0.0.0.xxxx}.{guid}
    DevNodeState state;
    std::wstring parent;       // 声卡适配器实例 ID（如 HDAUDIO\... / USB\...）
};

// 本机所有播放端点节点（含已禁用/未启动的），按 PnP 真实状态。--doctor 诊断用。
std::vector<EndpointNodeInfo> ListRenderEndpointNodes();

// v2.4.3：声卡设备（"声音、视频和游戏控制器" MEDIA 类，如 HDAUDIO\FUNC_01... /
// USB\VID_...&MI_00 / BTHENUM\... / ROOT\MEDIA\...）的 PnP 节点列表（含已禁用/未启动）。
// 实测部分 Win10 机型上只禁用播放端点 SWD\MMDEVAPI\... 会出现"PnP 状态已是禁用，
// 但驱动仍在跑、声音照样出、音量还能拉"；真正切断声音必须禁用这些声卡设备本身。
std::vector<EndpointNodeInfo> ListMediaDevices();

// 一次枚举的完整结果：ok=false 表示枚举 API 本身失败（不是"本机没有播放设备"）。
// v2.4.2：旧代码把"枚举不到"和"已经全部禁用"混为一谈，会静默报成功。
struct RenderEndpointEnum {
    std::vector<EndpointNodeInfo> nodes;
    bool ok = false;
    std::string error;
};
RenderEndpointEnum EnumerateRenderEndpointNodes();

// Core Audio（IMMDeviceEnumerator）当前列出的活动播放端点 ID（{0.0.0.xxxx}.{guid}）。
// 只用于和 PnP 状态交叉校验 / 枚举失败时兜底；它有进程内缓存，不能单独作为"是否已禁用"的依据。
std::vector<std::wstring> ActiveCoreAudioRenderEndpointIds();

struct DevOpResult {
    bool ok = false;        // 目标状态是否达成（禁用=已停用；启用=已启动或节点已不存在）
    bool changed = false;   // 本次调用是否真的改变了设备状态
    std::string info;       // 诊断说明（UTF-8）：用了哪种方式 / 每一步的返回码
};

// 启用 / 禁用一个 PnP 设备节点。内部会多种方式尝试并回查状态确认真的生效。
// 注意：启用时若节点已不存在（设备被拔掉/随父设备移除）返回 ok=true。
DevOpResult SetPnpDeviceEnabled(const std::wstring& instanceId, bool enable);

} // namespace ac
