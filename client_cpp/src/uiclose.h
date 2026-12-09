// ---------------------------------------------------------------------------
//  uiclose.h - 关闭 Windows 系统音量弹窗（close_volume_ui）
//
//  背景：Windows 10/11 的音量面板是一个"浮层"，学生点任务栏扬声器图标、
//  按音量键、或从快速设置里都能把它叫出来。它内部缓存了一份音量值，
//  拖动松手时会把缓存值提交给音频驱动——即使我们 20ms 内就把设备值拉回来，
//  浮层自己显示的还是学生拖的那个数，看起来就像"锁定失效"。
//
//  本模块负责在锁定期间把这个浮层找出来并关掉，让学生的拖动直接落空。
//
//  实现说明（为什么不用 FindWindow 写死窗口类名）：
//  Windows 10 与 11 的浮层宿主进程和窗口类名并不一致，也不是公开 API，
//  这里用"进程名 + 类名候选 + 宿主进程白名单 + 标题黑名单 + 尺寸合理性"
//  多重过滤，尽量减少误伤（绝不能把开始菜单、通知中心、搜索框一起关掉）。
//  真机上如果没命中，用 --probe-ui --watch 把窗口事件录下来即可精确校准。
// ---------------------------------------------------------------------------
#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace ac {

// 一次顶层窗口快照。诊断与匹配共用这个结构，避免两套字段对不上。
struct UiWinSnapshot {
    HWND         hwnd = nullptr;
    unsigned     pid  = 0;
    std::wstring proc;          // 宿主进程名（不含路径）
    std::wstring cls;           // 窗口类名
    std::wstring title;         // 窗口标题
    int          w = 0, h = 0;  // 尺寸（像素）
    bool         topmost = false;
    bool         volumeUi = false;   // 本次判定为音量界面
};

// 音量弹窗的拦截强度
enum class UiCloseMode {
    Off = 0,     // 不拦
    Normal = 1,  // 进程名 / 类名候选命中才关（默认）
    Aggressive = 2,  // 额外把"置顶 + 无标题 + 小尺寸"的浮层也当音量面板关掉
};

// 采集当前可见顶层窗口。
//   all = true：全部窗口（诊断用，不受 Z 序/尺寸限制）
//   all = false：只返回被判定为音量界面的窗口（锁定期间高频调用，开销更小）
std::vector<UiWinSnapshot> SnapshotTopLevel(bool all, UiCloseMode mode = UiCloseMode::Normal);

// 扫描一次顶层窗口并关闭识别出的音量浮层。
// 返回本次关闭的窗口个数；desc 非空时写入最后一个被关窗口的描述（UTF-8）。
// 只应在锁定期间调用（每秒最多几次，别在未锁定时也跑来跑去）。
int CloseVolumeUi(UiCloseMode mode, std::string* desc = nullptr);

// 解除锁定时调用：把被挪出屏幕的浮层放回原位，
// 免得下课后学生点扬声器图标发现面板不见了。
void RestoreVolumeUi();

// 诊断（一次性）：把当前所有可见顶层窗口的 类名/进程/标题/尺寸 写成一段文本。
std::string ProbeTopLevelWindows();

// 诊断（观察模式）：连续观察 seconds 秒，记录"窗口出现/消失/尺寸变化"。
// 用户只要在观察期间点一下任务栏扬声器图标，就能抓到面板的真实身份。
std::string WatchTopLevelWindows(int seconds, int* cancelFlag = nullptr);

} // namespace ac
