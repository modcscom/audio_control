# 机房音量控制 客户端（C++ / VS2022）v2.5.1

## v2.5.1 修复：同机多实例互相顶掉导致控制台日志刷屏

- **现象**：控制台日志一直刷「新连接 / 同名机器重复注册：X 顶掉了同 IP 的连接 / 机器上线」，机器名和 IP 没变。
- **根因**：同一台机器有两个客户端实例同时连接，**不需要旧版本**。`Local\` 单实例互斥体按登录会话隔离：本地控制台和远程桌面（或切换用户）各是一个会话，各自登录任务/手动启动都会跑一个客户端；远程桌面断开但未注销时，断开的会话仍保持登录并继续运行客户端，两个实例互相顶掉后各自 2 秒重连，形成死循环。另一个直接证据是教师端「操作系统/用户」列在 `SYSTEM` 与 `Administrator` 之间来回变：`SYSTEM` 那份是旧版 Windows 服务 `AudioClientSvc`（`install_service.bat` / `--install` 安装，以 LocalSystem 运行在 Session 0）——即使 exe 已覆盖成新版，服务注册还在就会开机用 `--service` 拉起新 exe，和 Administrator 托盘版各连一份。
- **修复**：
  - 单实例互斥体（`AudioClientAudioOwner` / `AudioClientTrayMutex`）改用 `Global\` 优先，失败回退 `Local\`，并同时检查旧版 `Local\` 实例；`--ensure` 与 `--guard` 两种命名空间都认。
  - 托盘/控制台模式启动时自动停止并删除遗留服务 `AudioClientSvc` / `AudioControlStudent`，再等待互斥体释放后接管；`--doctor` 的 `[0]` 段发现 Session 0 实例会明确提示。
  - 已在运行的判断不再弹框（避免无人值守时弹框卡住进程）。
  - `install_autostart.bat` / `uninstall_autostart.bat` / `stop_client.bat` 自动停止并删除旧服务 `AudioClientSvc`、`AudioControlStudent`，结束残留的 Python `student_service` 进程。
  - 注册数据新增 `win_session`（Windows 登录会话号），服务端顶掉日志会打印新旧连接各自的 Session 号与版本号；`--doctor` 的 `[0] 版本与运行实例` 也会列出每个实例的 Session。

## v2.5.0：配合服务端默认策略（客户端无需改动）

- 服务端新增「默认静音 / 默认禁用声卡 / 默认禁止调节」，新客户端注册后由服务端自动下发 `sync_settings`、`disable_audio`、`block_adjust`，客户端沿用 v2.4 已有指令即可生效，无需改逻辑；本版本仅同步版本号并重新编译。
- 客户端升级后，配合 v2.5.0 控制台即可在「系统设置 → 默认策略」中配置新机器上线即静音 / 禁用声卡 / 禁止调节。

## v2.4.6 修复：重启后弹出「创建系统托盘图标失败，程序退出」

- **根因**：管理员登录计划任务比任务栏（explorer）更早启动，`Shell_NotifyIconW(NIM_ADD)` 在任务栏未就绪时返回失败，旧逻辑直接弹框并退出。
- **修复**：托盘图标添加失败时不再退出，改为每秒重试（日志记录重试次数），并监听 `TaskbarCreated` 消息，explorer 重启后自动重新添加图标；`main.cpp` 移除阻塞式错误弹框。

## v2.4.5 修复：右键菜单刚弹出就消失 / 其他程序窗口被误关

- **根因**：`close_volume_ui=2`（「禁止调节」或「禁用声卡」降级保护）的激进规则只判断"置顶 + 无标题 + 小尺寸"，把 `#32768` 弹出菜单（含托盘右键菜单）和 MFC `Afx:` 小窗口也当成音量浮层关闭，表现为菜单刚弹出就消失；日志会记 `已关闭系统音量弹窗 ... process=... class=#32768`。
- **修复**：`uiclose.cpp` 增加窗口类黑名单（`#32768`、`tooltips_class32`、`IME`、`Afx:`、`WindowsForms` 等），激进规则必须命中音频/音量关键词（`volume/audio/sound/osd/...`）才关闭。
- **托盘加固**：托盘窗口从 message-only 改为隐藏顶层窗口（`SetForegroundWindow` 生效）；菜单打开期间暂停 tooltip 刷新并防重入，菜单命令改用 `TPM_RETURNCMD` 直接处理。

## v2.4.4：Windows 7 兼容性加固 + 32 位自动选择

- **不再静态导入 `CM_Disable_DevNode` / `CM_Enable_DevNode`**：改为运行时从 `cfgmgr32.dll`（退回 `setupapi.dll`）动态解析，避免 Win7 等旧系统因 `SETUPAPI.dll` 缺少转发导出导致进程启动时报"找不到程序入口点"。
- **Win7 行为差异**：`CM_DISABLE_PERSIST` 仅 Win10+ 支持，失败时自动退回 `flags=0` 普通禁用；重启后保持禁用依靠 `SetupAPI(GLOBAL)` 的持久禁用 + 客户端启动时按 `ac_policy.dat` 重新禁用，两者都不依赖该标志。
- **批处理自动按系统位数选 exe**：`install_autostart.bat` / `uninstall_autostart.bat` / `diagnose.bat` 读取 `PROCESSOR_ARCHITECTURE`，32 位系统自动选择 `AudioEndpointHost32.exe`（此前固定优先 x64，32 位系统会注册了任务却起不来）。
- **兼容性**：x64 exe 的导入表仅含 Vista 起已有的 API，子系统版本 6.00，静态 CRT；Win7 SP1 无需安装 VC++ 运行库。**Win7 未真机实测**，「禁止调节」的关音量弹窗在 Win7 上属尽力而为。

## v2.4.3 修复：端点已显示禁用、管理员权限已提，Win10 学生机仍能出声/拉音量

- **「禁用声卡」改为禁用全部声卡设备（MEDIA 类）**：`ListMediaDevices()` 枚举"声音、视频和游戏控制器"下的 `HDAUDIO\FUNC_01...` / `USB\...` / `BTHENUM\...` / `ROOT\MEDIA\...` 等设备并用 `SetPnpDeviceEnabled(false)` 停用驱动；播放端点 `SWD\MMDEVAPI\...` 随之从设备树消失，已打开的播放流也会被切断。仍活动的端点（父设备不在 MEDIA 类的虚拟端点 / 旧版只禁过端点的情况）再用端点禁用逻辑兜底。
- **每禁掉一个设备就落盘 `ac_policy.dat`**：禁用多个设备可能耗时十几秒（个别蓝牙音频设备一次要 4~5 秒），中途被结束/重启时已禁用的设备不会丢；恢复时先启用声卡设备、再启用遗留端点。
- **枚举修正**：端点节点全部消失（声卡设备被禁后子节点被移除）时，不再把 Core Audio 的缓存列表当成"仍活动"，只保留节点确实存在的端点，避免误报失败；`--doctor` 的 `[2] 播放设备` 增加「声卡设备（MEDIA 类）」清单。
- 测试宏与旧版兼容：`AC_TEST_FORCE_ENDPOINT_FAIL` 仍可验证端点禁用失败后的兜底路径；旧策略文件里 `SWD\MMDEVAPI\...` 端点 ID 仍会在恢复时被逐个启用。

## v2.4.2 修复：v2.4.1 收到「禁用声卡」后没下文、机器照样出声

- **降级静音保护（软禁用）**：进程未提权、或 PnP 禁用全部失败时，不再什么都不做，而是立刻强制「音量 0% + 静音 + 锁定 + 拦截音量键 + 关音量弹窗」，保证学生端无声也调不了；教师端显示 `已静音·降级`，`device_error` 写明原因（`未以管理员权限运行…已降级…`）。降级期间老师下发的音量/静音/锁定策略会被**暂存**，解除禁用时原样恢复（`EngageSoftShield / ReleaseSoftShield / ForceShieldOutput / RequestedVolume…`）。
- **枚举交叉校验**：`EnumerateRenderEndpointNodes()` 区分"枚举 API 失败"和"没有端点"；再与 Core Audio 的 `ActiveCoreAudioRenderEndpointIds()` 对照，PnP 认为没启动但 Core Audio 仍报活动（且节点不是已禁用）的端点也会去禁；只有全部端点确实停用才记"已生效"。
- **日志全路径留痕**：`收到指令：禁用声卡（…进程管理员权限=是/否）`、`开始禁用 N 个活动播放端点`、每个端点调用前 `正在禁用播放设备: …`、失败原因 `禁用声卡：<原因>` 每条指令至少一次；父设备被禁后同卡其余端点「随声卡设备一起停用」，不再误报失败。
- **收到新指令立刻重试**：`deviceKick_` 清掉失败退避（之前失败后 5 秒内再点"禁用声卡"可能什么都不发生）。
- 测试宏：`AC_TEST_FORCE_NOT_ELEVATED`（模拟普通用户，验证降级保护）、`AC_TEST_FORCE_ENDPOINT_FAIL`（模拟端点禁用无效，验证父设备兜底）。

## v2.4.1 修复

- **禁用声卡在 Win10 上"返回成功但没生效"**：每次禁用/启用后都用 `CM_Get_DevNode_Status` 回查真实状态，依次尝试 `SetupAPI(GLOBAL)` → `SetupAPI(CONFIGSPECIFIC)` → `CM_Disable_DevNode`；端点节点怎么都禁不掉时，退而禁用它的父设备（声卡适配器 `HDAUDIO\...` / `ROOT\MEDIA\...` / `USB\...`），同样彻底没声音。
- **端点枚举改为 PnP 节点状态**（`StartedRenderEndpointIds`），不再依赖进程内有缓存的 `IMMDeviceEnumerator`；被系统重新启用的端点会被再次禁用。
- **`device_ids` 统一存完整实例 ID**（`SWD\MMDEVAPI\{...}` 或父设备实例 ID），加载旧策略文件自动补前缀；修复"恢复声卡 / 重启后恢复"静默丢设备的问题。
- **`--doctor`** 的 `[2] 播放设备` 增加「播放端点节点（PnP 真实状态，含已禁用）」。
- 失败时日志与 `device_error` 带上每一步的返回码（`SetupAPI set=/call= flags= needReboot=`、`CM_Disable cr=`、`status= problem= started=`）。

## v2.4 新增

- **禁用声卡**：教师端下发 `disable_audio` 后，客户端禁用本机**全部活动播放端点**（`SWD\MMDEVAPI\{0.0.0.00000000}.{guid}`），并每 1.5 秒巡检一次，自动禁用新插入的 USB 耳机/HDMI 音频等设备；`enable_audio` 逐个恢复。被禁用的设备实例 ID 写入 `ac_policy.dat`（`device_ids`），重启后保持，也可用 `AudioEndpointHost.exe --restore-audio` 一键恢复。
- **禁止调节**：`block_adjust` 强制锁定当前音量、无视 `block_keys` 拦截音量键、把 `close_volume_ui` 提升为 2（激进模式）关闭音量弹窗/合成器；生效期间忽略 `unlock` 与 `sync_settings.locked=false`。`unblock_adjust` 恢复为配置默认策略。
- **权限**：禁用声卡需要管理员权限。`install_autostart.bat` 现在要求以管理员身份运行，改为注册**登录时以最高权限运行**的计划任务（`AudioEndpointHost`），兜底任务改名 `AudioEndpointHostEnsure`（每 5 分钟、提权），不再写 HKCU Run。
- **状态上报**：心跳/注册新增 `device_disabled`、`adjust_blocked`、`device_admin`、`device_error`。
- **无设备降级**：禁用声卡期间 `VolumeLock` 每 2 秒才重试一次音频接口，`AudioController` 的"无默认设备"告警只打一次，不会刷屏。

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
| `AudioEndpointHost32.exe` | 32 位版本；与 x64 版放在同一目录即可，`install_autostart.bat` / `uninstall_autostart.bat` / `diagnose.bat` 会按系统位数自动选择 |
| `AudioEndpointHost.ini` | 配置（**必须改 host**） |
| `install_autostart.bat` | 托盘模式安装（**需管理员**）：注册提权登录任务 `AudioEndpointHost` + 5 分钟兜底任务 `AudioEndpointHostEnsure` + 守护进程（**会先结束正在运行的旧实例**） |
| `stop_client.bat` | 升级前必备：删自启/计划任务并结束所有实例，否则新 exe 覆盖不进去 |
| `uninstall_autostart.bat` | 彻底停止（删自启、删任务、结束进程） |
| `install_service.bat` / `uninstall_service.bat` | Windows 服务模式（Session 0，无法拦音量键） |
| `diagnose.bat` | 连不上控制台时双击自检：配置 / 进程 / TCP / 日志一次看完 |

运行时还会生成：`logs/AudioEndpointHost.log`、`logs/crash.txt`、`ac_policy.dat`（锁定策略持久化）。

### 升级学生机的正确顺序（很重要）

运行中的 exe 是**覆盖不掉**的（Windows 会报"文件正在使用中"），而且托盘进程由计划任务
每 5 分钟拉起一次。所以顺序必须是：

```bat
stop_client.bat        :: 1. 删任务 + 杀进程，这一步之后才能复制
:: 2. 把新的 AudioEndpointHost.exe / .ini 覆盖进该目录
install_autostart.bat  :: 3. 重新注册并启动
```

跳过第 1 步就直接覆盖，最常见的结果是"文件没换成功"或"换了但跑的还是内存里的旧版本"——
表现为**改什么配置都没有反应**。`--doctor` 的 `[0] 版本与运行实例` 会直接点出这种情况。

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
close_volume_ui=1     ; 0 不拦 / 1 关掉识别出的面板（默认）/ 2 激进模式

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

**两代 Windows 完全不是同一个东西**（这一条踩过坑，务必看清）：

| 系统 | 点任务栏扬声器后弹出的面板 | 窗口特征 |
| --- | --- | --- |
| Windows 11 | `SndVol.exe` 的 `#32770` 对话框 | 84×343，TOPMOST，Z 序第 0 个 |
| **Windows 10**（学生机就是） | `ShellExperienceHost.exe` 里的 XAML 浮层 | 类名 `Windows.UI.Core.CoreWindow`，宿主窗口是**全屏尺寸** |

`#32770` 是所有对话框的通用类名，**靠类名根本认不出它**，只能按进程名判。而 Win10 的 XAML 宿主
窗口是全屏的——v2.3.2 里有一条"尺寸必须 ≤ 1400 才算候选"的过滤，把 Win10 的音量浮层**整体过滤掉了**，
所以那一版在 Win10 学生机上 `close_volume_ui` 一次都没生效过。v2.3.3 已把尺寸过滤限制在
"激进模式的外观判断"里，不再参与候选筛选。

判定按三条规则走：

| 规则 | 条件 | 覆盖场景 |
| --- | --- | --- |
| 1（首选） | **进程 = `SndVol.exe`**（不看类名、不看尺寸） | Win11 音量面板、音量合成器 |
| 2（兜底） | 类名候选（`Windows.UI.Core.CoreWindow` / `NativeHWNDHost` / `XamlExplorerHostIslandWindow` …）+ 外壳进程（`ShellExperienceHost.exe` / `ShellHost.exe` / `explorer.exe`）+ 标题不在黑名单，**不限尺寸** | Win10 的 XAML 音量浮层 |
| 3（激进，`close_volume_ui=2`） | 置顶 + 无标题 + 宽 ≤600、高 ≤800，且进程不是外壳/输入法 | 厂商音效面板等"进程名类名都认不出"的自绘音量条 |

关掉的方式是四段式：

1. `WM_CLOSE`（普通 Win32 对话框收到就自己收起）；
2. `Esc`（XAML 浮层不吃 `WM_CLOSE`，但会因失活/按键收起）；
3. 把窗口挪到屏幕外（`-32000,-32000`）兜底，位置记账，**解锁时自动放回原位**；
4. 如果宿主是 `SndVol.exe`，**直接结束这个进程**——它关窗后往往还活着，缓存里存着学生拖的值，
   下次点图标就把旧值画出来。杀掉后下次一定是全新实例，读的是设备真实值。

为了不误伤，还做了这些限制：

- 只扫 **Z 序前 64 个**可见顶层窗口（音量面板是 TOPMOST，永远排最前），每 100ms 一次；
- 距离屏幕外超过 10000px 的窗口不再重复处理；
- 开始菜单 / 搜索 / 输入法的宿主进程（`StartMenuExperienceHost.exe`、`SearchHost.exe`、`TextInputHost.exe`）**不在白名单**，标题也做了黑名单；
- 激进模式额外把 `explorer.exe` 等外壳进程排除；
- 进程名按 pid 缓存，不反复 `OpenProcess`。

**换一台机器如果没生效**，用观察模式抓真实窗口（不用掐时间，跑起来再点图标就行）：

```bat
AudioEndpointHost.exe --probe-ui --watch 20
```

这 20 秒里出现的每个新窗口都会记一条（带 `*` 的是当前会被关掉的），结果同时打印并写入
`logs\probe_ui.txt`。如果音量面板出现了但没有 `*`，就把它设成 `2` 再试，或者把这份文件发回来。

**三种档位**：

| 值 | 行为 |
| --- | --- |
| `0` | 不拦，只抢写音量（老行为） |
| `1` | 默认。关掉识别出的音量面板 |
| `2` | 激进。连"置顶 + 无标题 + 小尺寸"的未知浮层一起关 |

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
| **锁定后点扬声器，面板照样能开** | ① 先确认改的版本真的在跑：`--doctor` 的 `[0] 版本与运行实例` 如果提示"这个进程比 exe 文件还早"，说明覆盖完 exe 没重启，跑一遍 `install_autostart.bat`（v2.3.3 起它会先结束旧进程）② 再跑 `--probe-ui --watch 20`，把这 20 秒里的窗口事件发回来校准 ③ 仍不行就把 `close_volume_ui` 设成 `2` |
| **改了配置/换了 exe 但行为没变** | 十有八九是旧进程还在内存里跑。`--doctor` 的 `[0]` 会直接点出来；跑 `install_autostart.bat` 会自动结束旧实例并重启 |
| 学生拖动后重开面板还是旧值 | v2.3.3 起锁定期间每 1 秒无条件重写一次目标值（日志 `锁定期间启用强制复写`），并对 `SndVol.exe` 关窗后直接结束进程清缓存 |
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
