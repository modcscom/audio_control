# 机房音量控制 客户端（C++ / VS2022）v2.3.2

## 编译

**Visual Studio 2022**：打开 `AudioClient.sln`，选择 `x64 | Release`，生成。

命令行（不依赖 vcvars，脚本会自己拼 INCLUDE/LIB/PATH）：

```bash
python build.py x64 Release
python build.py x86 Release
```

产物：`build/x64/Release/AudioEndpointHost.exe`、`build/x86/Release/AudioEndpointHost.exe`（静态链接 CRT，学生机无需安装运行库）。

## 发布目录 dist/

| 文件 | 说明 |
| --- | --- |
| `AudioEndpointHost.exe` | x64 主程序（托盘 / 服务 / 守护 三合一） |
| `AudioEndpointHost32.exe` | 32 位版本，改名为 `AudioEndpointHost.exe` 后使用 |
| `AudioEndpointHost.ini` | 配置（**必须改 host**） |
| `install_autostart.bat` | 托盘模式安装：注册表自启 + 计划任务兜底 + 守护进程 |
| `uninstall_autostart.bat` | 彻底停止（删自启、删任务、结束进程） |
| `install_service.bat` / `uninstall_service.bat` | Windows 服务模式（Session 0，无法拦音量键） |
| `diagnose.bat` | 连不上控制台时双击自检：配置 / 进程 / TCP / 日志一次看完 |

运行时还会生成：`logs/AudioEndpointHost.log`、`logs/crash.txt`、`ac_policy.dat`（锁定策略持久化）。

## 进程名（为什么叫 AudioEndpointHost）

任务管理器里显示的就是文件名。旧名 `ac_client.exe` 一眼就是"客户端"，学生很容易搜到并结束进程。
现在统一改成 **`AudioEndpointHost.exe`**，配套的窗口标题、托盘气泡、托盘退出密码框、日志文件名全部为英文
（`Audio Endpoint Host` / `logs/AudioEndpointHost.log`），看起来就是一个音频端点宿主进程。

- **任务管理器「进程」页显示的是版本资源里的 `FileDescription`，不是文件名**。只改 exe 名字不够，
  `res/app.rc` 里的 `FileDescription` / `ProductName` / `InternalName` / `OriginalFilename` 也必须一起改，
  否则任务管理器照样显示旧名字（v2.3.1 已全部改成 `Audio Endpoint Host`）。
- **想换成别的名字**：直接把 `AudioEndpointHost.exe` 重命名即可，守护进程按自身路径重启，不依赖文件名。
  若改成别的名字，把 `install_autostart.bat` 里的 `set "EXE=%~dp0..."` 两行一起改掉，并同步改 `res/app.rc`。
- **升级兼容**：`AudioEndpointHost.ini` 不存在时会自动退回读旧的 `ac_client.ini`，只换 exe 也能跑。
- **旧名残留检测**：`--doctor` 的 `[3] 进程与开机自启` 会把还在跑的 `ac_client.exe` 标成
  `[旧版客户端] !! 会与本程序抢音量，请卸载`，并把旧任务 `AudioClientGuard` 一并列出。

## 配置项

```ini
[server]
host=192.168.1.10     ; 教师机 IP
port=8888
heartbeat=3           ; 心跳间隔（秒）

[client]
name=                 ; 留空使用计算机名
block_keys=1          ; 锁定时拦截音量键
default_volume=0.5    ; 仅首次运行参考值（不会主动改学生机音量）
guard=1               ; 守护进程互保
persist_policy=1      ; 锁定策略落盘，断网/重启后仍生效
close_volume_ui=1     ; 锁定期间自动关闭系统音量弹窗（1 开 / 0 只抢写音量）

[security]
exit_password=        ; 托盘退出密码；留空 = 禁止退出

[log]
level=1               ; 0 调试 1 信息 2 警告 3 错误
```

## 强制控制是怎么做的

1. **单一写者**：只有锁定线程持有 `IAudioEndpointVolume`，其余线程只改期望值 → 不会出现多线程互相覆盖。
2. **静音期间照样守音量**：静音标志生效后不再反复写它，但**音量依然盯住**——学生把滑块拖到 93%，300ms 内必被拉回教师设定的 55%，日志写 `静音锁定期间音量被改到 93%，已拉回 55%`。
   唯一例外：设备读到的音量本来就是 0（很多声卡静音时把音量报成 0，那是驱动行为，不是有人篡改），这时不写，避免 0 ↔ 目标值无限对冲——那正是上一版 0/55 抖动的来源。
   只有连续下发 6 次 `SetMute` 仍读不到静音（驱动真不支持）时，才降级为"音量归零"，并在日志里写明。
3. **跟随默认播放设备**：每轮巡检比对当前默认端点 ID，插拔耳机 / Voicemeeter 切换 / 管控软件改默认设备时自动切过去。不跟随的话会一直去写一个已经不出声的旧端点，任务栏显示的却是新端点，看起来就像音量在乱跳。
4. **同名实例只允许一个**：托盘 / 服务 / `--console` 共用 `Local\AudioClientAudioOwner` 互斥体，第二个实例直接退出并提示。避免"托盘一个 + 调试一个"同时抢同一个端点。
5. **策略落盘**：每次策略变更写 `ac_policy.dat`，客户端被杀、断网、重启后启动即恢复锁定（日志里会打 `已恢复上次的锁定策略`）。
6. **防退出**：
   - 托盘"退出"需要 `exit_password`；留空则菜单项置灰、直接禁用。
   - 忽略 `WM_CLOSE`（任务管理器的"结束任务"不再能直接关掉）。
7. **防被杀**：`--guard <pid>` 守护进程监视客户端，结束后约 2 秒重启；客户端每 5 秒反向检查守护进程，被杀则重新拉起；计划任务每 5 分钟 `--ensure` 兜底。
8. **崩溃留证**：`SetUnhandledExceptionFilter` 写 `logs/crash.txt`，不弹阻塞对话框，守护进程立即拉起。

## close_volume_ui：把系统音量弹窗直接关掉

**为什么需要**：Windows 的音量面板自己缓存了一份音量值，学生拖动松手时它会把这个值提交给驱动。
我们能在 20ms 内把设备值拉回来，但面板显示的还是他拖的那个数——关掉再打开，看到的仍是那个值，
观感上就是"锁定失效"。与其和它抢写，不如让它根本打不开。

**实测（Windows 10 22H2）**：点任务栏扬声器图标，系统会把 **`SndVol.exe`** 拉起来，
屏幕上那块竖条面板就是它的一个普通 `#32770` 对话框：

```
process=SndVol.exe  class=#32770  size=84x343  WS_EX_TOPMOST=1  Z 序第 0 个
```

`#32770` 是所有对话框的通用类名，**靠类名根本认不出它**，所以判定按两条规则走：

| 规则 | 条件 | 覆盖场景 |
| --- | --- | --- |
| 1（首选） | 可见顶层窗口 + 尺寸合理 + **进程 = `SndVol.exe`** | Win10/11 的音量面板、音量合成器 |
| 2（兜底） | 类名候选（`Windows.UI.Core.CoreWindow` / `NativeHWNDHost` / `XamlExplorerHostIslandWindow` …）+ 外壳进程（`ShellExperienceHost.exe` / `ShellHost.exe` / `explorer.exe`）+ 标题不在黑名单 | Win11 等把浮层挂在系统外壳 XAML 浮岛上的版本 |

关掉的方式是两段式：先 `WM_CLOSE`（音量面板是普通 Win32 对话框，收到就自己收起），
再把窗口挪到屏幕外（`-32000,-32000`）兜底——UWP 浮层经常无视 `WM_CLOSE`。
窗口位置会记账，**解除锁定时自动放回原位**，下课学生照样能正常调音量。

为了不误伤，还做了这些限制：

- 只扫 **Z 序前 64 个**可见顶层窗口（音量面板是 TOPMOST，永远排最前，实测下标 0），每 100ms 一次；
- 距离屏幕外超过 10000px 的窗口不再重复处理；
- 开始菜单 / 搜索 / 通知中心 / 输入法的宿主进程（`StartMenuExperienceHost.exe`、`SearchHost.exe`、`TextInputHost.exe`）**不在白名单**，标题也做了黑名单；
- 进程名按 pid 缓存，不反复 `OpenProcess`。

实测效果：锁定后点扬声器图标，面板**一次都没露出来**（关闭发生在 10ms 采样间隔之内）；
未锁定时面板正常停留，不打扰。

**换一台机器如果没生效**，用诊断命令把真实窗口抓出来：

```bat
:: 先点任务栏扬声器图标把音量面板叫出来，再执行
AudioEndpointHost.exe --probe-ui
```

结果会打印在控制台并写入 `logs\probe_ui.txt`，`*` 标记的就是当前判定为音量界面的窗口。
把它发回来就能按实际类名校准（`src/uiclose.cpp` 顶部的三张表）。

想关掉这个行为：`close_volume_ui=0`，退回"只抢写音量"。日志会写
`已启用 close_volume_ui：锁定期间系统音量弹窗会被自动关闭` / `close_volume_ui=0：只抢写音量，不关闭系统音量弹窗`。

## 状态上报约定

锁定状态下 `volume` / `muted` 上报的是**目标值**（教师设定），不是设备实时值，所以教师端永远不会看到 0% ↔ 55% 抖动。

同时额外上报设备真实值，用于诊断：

| 字段 | 含义 |
| --- | --- |
| `volume` / `muted` | 锁定期间=目标值，未锁定=设备值。界面显示用这个 |
| `device_volume` / `device_muted` | 永远是设备采样值 |
| `mute_fallback` | 该声卡是否已降级为"音量归零"式静音 |
| `fights` | 锁定期间设备被外部改动的累计次数 |
| `ui_closed` | 累计被自动关闭的系统音量弹窗个数（`close_volume_ui` 生效证据） |

教师端在 `device_volume` 与 `volume` 差超过 5% 且未静音时，会把状态标签变成红色「设备 X%」，
鼠标悬停提示"有别的程序在改音量"——这就是第三方音频软件在抢控制权的直接证据。

## 体检（连不上 / 音量乱跳时先跑这个）

```bat
AudioEndpointHost.exe --doctor
```

依次打印：配置、**所有播放设备**（含哪个是默认、各自音量与静音）、进程（客户端实例数、疑似抢音量的软件）、
本地策略文件、日志路径。结果同时写入 `logs\doctor.txt`，可以直接把这个文件发出来排查。

`diagnose.bat` 会在第 6 步自动调用它并显示报告。

## 反应时间

学生动手到被纠正的实际耗时（本机 Realtek，10ms 粒度采样）：

| 动作 | 耗时 |
| --- | --- |
| 拖动任务栏/系统设置的音量滑块 | **18–25ms** 被打回目标值，静音状态保持 |
| 点任务栏扬声器图标（`close_volume_ui=1`） | 面板根本显示不出来；关掉弹窗本身约 100ms 内完成 |
| 按键盘音量键 / 媒体键 | 键盘钩子直接吞掉，音量根本不变化（`block_keys=1` 且已锁定时） |
| 第三方软件改音量 | 同上，走变化通知，~20ms 内被改回 |
| 声卡不支持变化通知（极少） | 退化为轮询，最迟 300ms 打回 |
| 教师端界面刷新 | 客户端 200ms 采样一次并推送，所以界面上的「设备 X%」警示可能根本来不及出现；能留下来的是「干扰 N」计数和服务器日志 |

实现方式：`IAudioEndpointVolume::RegisterControlChangeNotify` 订阅端点变化，回调里只置一个脏标志，
锁定线程以小睡切片（锁定时 10ms）等待，收到标志立刻进入下一轮纠正——不靠轮询碰运气。
回调绝不直接写设备（那是 Core Audio 的线程池线程，重入写会死锁）。

日志会写清每次纠正是哪条路径触发的，用来判断有没有真的走事件：

```
[INFO ] 已订阅音量变化通知（事件驱动，反应约 20ms）
[INFO ] 静音锁定：音量被改到 93%，已拉回 55%（变化通知触发，0 ms）
```

如果出现下面两行，说明这台机器的驱动/会话不下发通知，只能按 120ms 轮询纠正（约 150~300ms）：

```
[WARN ] 订阅音量变化通知失败 0x8007xxxx，改用轮询（反应会慢到几百毫秒）
[WARN ] 本机从未收到音量变化通知（驱动或会话不支持），只能按 120 ms 轮询纠正
```

另外启动日志会打印 `运行会话: Session N`。**Session 0 就是服务模式**，那里通常收不到通知、也拦不住音量键，
日志会额外警告——学生机请用托盘模式（`install_autostart.bat`）。

## 排查

| 现象 | 查什么 |
| --- | --- |
| 连不上教师端 | `diagnose.bat`；日志里的 `服务器 x.x.x.x:8888`；确认 ini 的 host 与端口、防火墙 |
| **音量在 0% 和 55% 之间跳** | ① `--doctor` 看进程里是否多于 1 个 `AudioEndpointHost.exe`（多实例互相抢）② 是否还有旧版 Python 客户端/服务在跑 ③ 是否装了 Voicemeeter / 极域，并按下一节处理 |
| **静音锁定了，学生还能拖音量** | 用本轮及以后的 `AudioEndpointHost.exe`（旧版静音时完全不写音量）。`--doctor` 的 `[3] 进程与开机自启` 会列出残留的旧服务——`Local\` 互斥体只在本会话生效，Session 0 里的旧服务拦不住 |
| 音量仍被学生改 | 日志 `检测到音量被外部反复修改` / `静音锁定期间音量被改到`——多为第三方音量软件/驱动 |
| **点扬声器图标面板一闪就没 / 根本打不开** | 这是 `close_volume_ui=1` 的正常行为（锁定期间本该如此）。想让它的音量面板能开，设 `close_volume_ui=0` |
| **锁定后点扬声器，面板照样能开** | 这台机器的音量面板宿主进程/类名不在白名单。先开面板再跑 `--probe-ui`，把 `logs\probe_ui.txt` 发回来校准 |
| 静音无效 | 日志 `连续 6 次下发静音后仍读不到静音标志` |
| 客户端反复重启 | 看 `logs/crash.txt` 的异常码；守护进程会持续拉起 |
| 想彻底停掉 | 管理员运行 `uninstall_autostart.bat`（会删计划任务并结束所有进程） |

## 和极域 / 虚拟声卡的冲突

机房常见组合是"极域电子教室 + Voicemeeter"，两者都会动音量：

- **极域 v6** 自带音量管控，会周期性把音量写回它的值。它只改音量、不碰静音标志，所以两边最终会被本客户端纠正回教师设定值，
  但日志里会持续出现 `静音锁定期间音量被改到 X%，已拉回 Y%`。要彻底安静，就在极域教师端关掉"音量控制/静音"，
  或把 `AudioEndpointHost.exe` 加进白名单。
- **Voicemeeter** 会创建多个虚拟端点并可能自动切换默认播放设备。客户端现在会跟随默认设备，
  但如果课堂需要的是"物理扬声器"，请在 Voicemeeter 里固定默认设备，避免时不时切到虚拟端点。

## 旧版 Python 客户端（nssm 服务）必须先卸掉

旧版是用 `nssm` 把 `client\student_service.py` 注册成 Windows 服务的。它跑在 **Session 0**，
而托盘版跑在学生会话里——两者不在同一个会话，`Local\` 命名互斥体拦不住对方，
结果就是两个进程同时写同一个音频端点：一个静音、一个改音量，表现就是"锁了静音还能拖音量 / 数值乱跳"。

先查有没有：

```powershell
Get-CimInstance Win32_Service |
  Where-Object { $_.PathName -match 'nssm|student_service|python' } |
  Select-Object Name, State, StartMode, PathName | Format-List
```

看到旧服务后卸掉（**管理员** PowerShell / cmd）：

```cmd
:: nssm 还在的话（推荐，会顺带清理注册表里的配置）
nssm stop  AudioControlStudent
nssm remove AudioControlStudent confirm

:: 没有 nssm 命令时用 sc
sc stop  AudioControlStudent
sc delete AudioControlStudent
```

服务名不一定叫 `AudioControlStudent`，以上面 `Get-CimInstance` 查到的 `Name` 为准。
卸完重启一次，再跑 `AudioEndpointHost.exe --doctor`，`[3] 进程与开机自启` 里应该显示"没有发现音量控制相关的服务"。
