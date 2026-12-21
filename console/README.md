# 教师端 Web 控制台 v2.5.1

零第三方依赖的常驻服务：**8888** 端口对接客户端，**8080** 端口提供管理界面与 SSE 实时推送。
v2.1 起控制台需要登录，未登录访问任何页面都会跳转到登录页。

## v2.5.1

- 同名机器顶掉日志区分「同一台机器有多个客户端实例（同 IP）」与「两台机器重名（不同 IP）」，并打印新旧连接各自的 Windows Session 号与客户端版本，便于直接确认是本地控制台 + 远程桌面多会话，还是旧服务（用户列显示 `SYSTEM`）导致；同一 client_name 的顶掉告警 5 秒限流，避免多实例互顶时刷屏。

## v2.5.0

- **默认策略新增三项**：系统设置 → 默认策略新增「连接后默认静音」「连接后默认禁用声卡」「连接后默认禁止调节」，写入 `policy.muted / policy.device_disabled / policy.adjust_blocked` 并持久化到 `settings.json`。新客户端 `register` 后自动下发 `sync_settings` + `disable_audio` + `block_adjust`；`/api/apply`（保存并下发）也会把这三项同步到在线机器；单机 / 批量 / 全局指令会同步更新默认值。
- **修复 50 台客户端时 Web 端卡死**：状态推送节流合并（不再被高频心跳饿死）、SSE 订阅队列满时丢旧保新（不再静默摘掉浏览器订阅）、本机 IP 启动时缓存（不再每次快照做 DNS）、前端只渲染当前视图并节流状态 / 日志渲染、表格状态单元格缓存。

## v2.4.6

客户端修复：重启登录后托盘图标创建失败导致客户端退出（登录计划任务早于任务栏就绪）。教师端无需改动，升级学生机客户端即可。

## v2.4.5

客户端修复：开启「禁止调节」或「禁用声卡」降级保护后，关闭音量弹窗的激进模式会误关 `#32768` 弹出菜单（表现为托盘右键菜单刚弹出就消失）；教师端无需改动，升级学生机客户端即可。

## v2.4 新增：禁用声卡 / 禁止调节

- 机器卡片、机器列表每台机器新增两个开关按钮：**禁声卡 / 恢复声卡**、**禁调 / 恢复调节**；机器列表批量栏与监控台全局区也各有一组「全部禁用声卡 / 全部恢复声卡 / 全部禁止调节 / 全部恢复调节」。
- 对应指令：`disable_audio`、`enable_audio`、`block_adjust`、`unblock_adjust`（均走 `POST /api/cmd`，`ids` 为空表示全部在线机器）。
- 客户端在 `register` / `heartbeat` / `volume_status` 中上报 `device_disabled`、`adjust_blocked`、`device_admin`、`device_error`，界面据此显示徽标、状态标签（声卡已禁用 / 已静音·降级 / 禁调中 / 声卡操作失败）并在声卡禁用时置灰音量滑杆。`已静音·降级` 表示客户端没有管理员权限（或 PnP 禁用失败）而进入的强制静音保护，悬浮提示里有原因。
- v2.5.0 起这两个开关纳入服务器默认策略（`policy.device_disabled` / `policy.adjust_blocked`），可在「系统设置 → 默认策略」配置新机器连接后自动生效，单机 / 全局指令也会同步更新默认值；同时状态持久化在客户端 `ac_policy.dat`，客户端重连后自动恢复上报。
- `stats` 新增 `device_disabled`、`adjust_blocked` 计数；`/api/export.csv` 新增「声卡」「音量调节」两列。

## 一、首次运行

```bat
start_console.bat
```

或手动：

```bat
python console_server.py                        :: 默认 0.0.0.0:8888 + 8080
python console_server.py --web-port 80          :: 只改界面端口
python console_server.py --host 127.0.0.1       :: 只允许本机访问（最高安全性）
```

启动后控制台会打印：

```
==============================================================
  机房音量控制 教师端 v2.1.0
  客户端端口 : 8888
  控制台地址 : http://127.0.0.1:8080
  管理员账号 : admin
  初始密码   : admin123  ← 请登录后在【系统设置 → 账户安全】中修改
==============================================================
```

浏览器打开 `http://<教师机IP>:8080/` → 自动跳到 `/login`。

| 项 | 值 |
| --- | --- |
| 初始账号 | `admin` |
| 初始密码 | `admin123` |
| 登录有效期 | 12 小时（滑动不续期，超时需重新登录） |
| 密码要求 | 至少 6 位 |

> 初始密码写在源码里是为了开箱可用，**部署后第一件事就是改掉**。只要还在用初始密码，
> 顶栏账号旁会一直闪一个红色「默认密码」徽标（点击直接跳改密），
> 系统设置页的账户安全区也有一条黄色告警，改密后两处同时消失。

## 二、密码与鉴权

### 改密码

登录 → **系统设置 → 账户安全** → 填「原密码 / 新密码 / 确认新密码」→ 保存。

改密成功后：**所有已登录的会话立即失效**（包括当前浏览器），服务端会为你重新签发一个
新 Cookie，所以当前页面不会掉线，但教师机以外开着的浏览器需要重新登录。

### 忘记密码怎么重置

在教师机上停掉控制台，然后：

```bat
python console_server.py --set-password 新的密码
```

会直接改写 `settings.json` 里的 `auth.hash` 并退出，不启动服务。重启控制台即可用新密码登录。

### 实现细节

| 环节 | 做法 |
| --- | --- |
| 密码存储 | PBKDF2-HMAC-SHA256，120000 次迭代，16 字节随机 salt；`settings.json` 中只存 base64(salt) 与 base64(hash)，不存明文 |
| 比对 | `hmac.compare_digest`，账号与密码都做恒定时间比较，避免时序侧信道 |
| 会话 | 32 字节 `secrets.token_urlsafe` 随机 token，仅存内存（重启后全部失效），过期时间 12 小时 |
| Cookie | `HttpOnly` + `SameSite=Lax` + `Path=/`，JS 拿不到 token，防 XSS 窃取 |
| 登录限流 | 同一 IP 5 分钟内失败 8 次 → 返回 `429 尝试次数过多，请 5 分钟后再试`，成功登录清零 |
| 失败延迟 | 密码错误时强制 `sleep 0.4s` 再返回，抑制暴力破解速率 |
| 未登录拦截 | 页面请求 → `302 /login?next=<原地址>`；`/api/*` → `401 {"code":"auth"}`，前端收到即跳登录页 |
| 免登录白名单 | 仅 `/login`、`/login.html`、`/assets/*`、`/favicon.ico`、`/api/version`、`POST /api/login` |

### settings.json 里的 auth 字段

```json
{
  "policy": { "volume": 0.55, "muted": true, "locked": true },
  "options": { "auto_sync": true, "block_keys": true },
  "auth": {
    "user": "admin",
    "salt": "……base64……",
    "hash": "……base64……",
    "iterations": 120000,
    "default": false
  },
  "client_port": 8888,
  "web_port": 8080
}
```

`default: true` 表示仍是初始密码，界面据此显示告警。**不要手工编辑 hash**，
改密走界面或 `--set-password`；手改出错会回退到初始密码并标记 `default: true`。
`settings.json` 落盘采用 `.tmp` 写入再 `os.replace`，断电不会写坏。

## 三、为什么 Web 关了还能控制

- 控制指令由本进程通过 TCP 长连接下发给客户端，与浏览器是否打开无关。
- 客户端收到指令后在**本地**维持锁定（`ac_policy.dat` 落盘 + 守护进程互保），
  即使控制台关闭、教师机关机、学生机断网重启，锁定也不会自动放开。
- 本进程把当前策略写入 `settings.json`，新机器注册时按 `auto_sync` 自动下发。

## 四、文件

| 文件 | 说明 |
| --- | --- |
| `console_server.py` | 服务实现（TCP 协议 + HTTP + SSE + 鉴权），单文件零依赖 |
| `settings.json` | 策略、选项、鉴权、端口持久化（首次运行自动生成） |
| `console.log` | 运行日志（>2MB 自动轮转为 `.log.1`） |
| `web/index.html` | 管理界面主页面 |
| `web/login.html` | 独立登录页（错误抖动、显示/隐藏密码） |
| `web/assets/app.js` | 前端逻辑：鉴权、SSE、表格渲染、批量操作 |
| `web/assets/app.css` | 主题变量、深浅色、组件样式 |
| `tools/demo_clients.py` | 模拟学生机，联调 / 演示用 |
| `tools/selftest.py` | 一键自检：起服务 → 登录 → 模拟上线 → 截图 → 校验鉴权 |
| `install_service.bat` | 注册开机自启（计划任务 `AudioVolumeConsole`，SYSTEM；实际注册由同目录 `install_service.ps1` 完成并自检） |
| `install_service.ps1` | 用 PowerShell 注册计划任务：无 72 小时运行上限、崩溃自动重启、指定工作目录 |
| `diagnose_service.bat` | 一键排查自启失败：任务状态/上次结果、进程、端口、`console.log` 末尾 |
| `uninstall_service.bat` | 删除上述计划任务 |
| `open_firewall.bat` | 放行 TCP 8888 与 8080 |

## 五、HTTP 接口

`🔒` = 需要登录（无有效会话返回 401）。

| 方法与路径 | 鉴权 | 说明 |
| --- | --- | --- |
| `GET /api/version` | 公开 | 服务版本号，可用于探测器/健康检查 |
| `POST /api/login` | 公开 | `{user, password}` → 成功下发 HttpOnly Cookie |
| `GET /login` `/login.html` | 公开 | 登录页静态文件 |
| `POST /api/logout` | 🔒 | 吊销当前会话并清 Cookie |
| `GET /api/me` | 🔒 | `{user, default_password}`，前端启动时校验会话 |
| `POST /api/password` | 🔒 | `{old, new}` → 改密并吊销全部会话 |
| `GET /api/state` | 🔒 | 完整快照：统计、策略、机器列表、版本 |
| `GET /api/events` | 🔒 | SSE：`state` 与 `log` 事件实时推送，15s 心跳 |
| `GET /api/logs` | 🔒 | 最近日志（最多 600 条） |
| `POST /api/cmd` | 🔒 | `{action, ids, volume}`，`ids` 为空表示全部在线机器 |
| `POST /api/settings` | 🔒 | `{volume, muted, locked, auto_sync, block_keys}` |
| `POST /api/apply` | 🔒 | 把当前策略同步到所有在线机器 |
| `GET /api/export.csv` | 🔒 | 导出在线机器清单（UTF-8 BOM，Excel 直接打开） |

`action` 取值：`mute`、`unmute`、`set_volume`、`lock`、`unlock`、`sync`、`disable_audio`、`enable_audio`、`block_adjust`、`unblock_adjust`。

> `set_volume` **不会**隐式取消静音——静音中调音量只改"解除静音后回到多少"，
> 屏幕上的静音状态不变。这是 v2.1 修掉"取消静音后音量变 0"的关键约定。

脚本调用示例（带 Cookie）：

```bat
curl -c cookie.txt -X POST http://127.0.0.1:8080/api/login ^
     -H "Content-Type: application/json" -d "{\"user\":\"admin\",\"password\":\"admin123\"}"

curl -b cookie.txt -X POST http://127.0.0.1:8080/api/cmd ^
     -H "Content-Type: application/json" -d "{\"action\":\"mute\"}"
```

## 六、界面功能

- **监控台**：4 项统计、机器卡片（实时音量滑杆 / 静音 / 锁定 / 冲突次数）、全局音量、全部静音与恢复
- **机器列表**：搜索、按状态筛选、按名称/IP/音量排序、多选批量操作、CSV 导出
- **运行日志**：实时滚动、级别筛选、清空
- **系统设置**：默认音量、新机自动同步、锁定时拦截音量键、操作二次确认、**账户安全（改密）**
- 顶栏显示当前账号与「默认密码」标记，右侧一键退出登录
- 深色 / 浅色主题，快捷键 `/` 聚焦搜索、`Esc` 关闭弹窗

页面支持 `?static=1`（只取一次状态，供截图）与 `?theme=dark`（指定主题）。
机器上线提示做了合并：≤2 台逐台提示，更多时只提示「N 台机器已上线」，避免刷屏。

### 服务器端兜底

v2.1 的 `_apply_reported()` 会处理旧客户端的行为差异：某些驱动在静音时会把音量上报成 0，
此时若服务器策略里记着 `volume=0.55`，就用策略值覆盖上报值。这样界面不会出现
「静音 + 0%」与「静音 + 55%」来回跳，看到的数值是稳定的。

客户端还会额外上报 `device_volume` / `device_muted`（设备真实值）、`mute_fallback`（是否已降级为音量归零）、
`fights`（被外部改动次数）。当设备值与目标值相差超过 5% 时（**静音状态下也算**），界面状态标签会变成红色
「设备 X%」，提示有程序在动音量——这是排查"音量一直跳"最直接的线索。

`fights` 每次增加都会写一条服务器日志：

```
14:22:07 [WARN ] A-01 高一(1)班 音量被外部改动 3 次，已自动拉回 55%
```

同一台机器 8 秒内只记一条（合并次数），不会刷屏。机器卡片的状态标签也会带上「· 干扰 N」，
表示这台机器被学生或第三方软件拖过多少次、都被客户端打回去了。

同名机器重复注册时（例如同一台机器跑了两个客户端），日志会打
`同名机器重复注册：xxx（IP）顶掉了 IP 的连接`，不再静默顶掉。

## 七、自检

```bat
python tools/selftest.py
```

会做这些事（用独立端口，且**不会破坏线上配置**）：

1. 把现有 `settings.json` 备份到临时目录（结束后原样还原），用干净的初始密码起一份服务，
   监听 `18080`（界面）与 `18888`（客户端）
2. 拉起 `tools/demo_clients.py` 模拟 12 台学生机上线
3. 用 Playwright 驱动本机 Chrome（`C:\Program Files\Google\Chrome\Application\chrome.exe`）：
   校验未登录跳转 → 错误密码提示 → 登录 → 遍历监控台/机器列表/日志/设置 → 改密 →
   校验「默认密码」徽标消失 → 退出登录 → 校验会话失效
4. 输出 6 张截图到 `build/shots/`：`login` / `dashboard` / `machines` / `logs` / `settings` / `dashboard-dark`
5. 断言鉴权链路的 HTTP 码（302 / 401 / 200 / 403 / 429）

停止服务 → 杀掉模拟客户端 → 删除测试生成的 `settings.json`，把备份还原回去。

依赖 `playwright`（仅自检需要，服务本身不需要）。若提示 `No module named 'playwright'`，
换成装过 playwright 的解释器运行，例如
`C:\Users\Administrator\.workbuddy\binaries\python\versions\3.13.12\python.exe tools/selftest.py`。

## 八、部署

1. 教师机设固定内网 IP（如 `10.35.138.2`），学生机 `AudioEndpointHost.ini` 的 `server_host` 指向它。
2. 管理员运行 `open_firewall.bat`，放行 TCP 8888（客户端）与 8080（控制台）。
3. 管理员运行 `install_service.bat`，注册开机自启，改用 `pythonw.exe` 无窗口运行。
4. 控制台目录需有写权限（保存 `settings.json` 与日志）。
5. 同一台机器只能跑一个实例（重复启动会端口占用报错）。
6. 只想让本机访问界面时加 `--host 127.0.0.1`，学生机就连不上 8080 了（8888 同端口一起变，
   此时需要客户端也指向 127.0.0.1，实际只适合单机演示）。

### 从 2.0 升级（例如已在运行的 `http://10.35.138.2:8080/`）

1. **停服务**：教师机上 `schtasks /End /TN "AudioVolumeConsole"`，或直接在任务管理器结束 `pythonw.exe`。
   顺手把正在访问 8080 的浏览器标签全部关掉（旧页面不会自己跳登录页）。
2. **备份**：把原 `console\` 整个复制一份，重点是 `settings.json`（策略与端口）。
3. **覆盖**：用新的 `console\` 覆盖过去（`console_server.py`、`web\`、`tools\`）。
   保留旧的 `settings.json` 可以继承策略；但**旧文件里没有 `auth` 字段，服务会补上初始密码**
   ——所以升级后同样是 `admin / admin123`，请立刻改密。
   若想彻底重置（包括策略），直接删掉 `settings.json` 让服务重新生成。
4. **清浏览器缓存**：`Ctrl+F5`。旧版 `app.js` 没有 401 跳转逻辑，缓存住会出现白屏。
5. **重启服务**：`install_service.bat`（或 `start_console.bat` 前台观察日志）。
6. **验证**：`http://10.35.138.2:8080/` 应跳到登录页 → 登录 → 监控台能看到学生机 → 改密。
7. **学生机**：用新的 `client_cpp\dist\` 覆盖 `AudioEndpointHost.exe` / `AudioEndpointHost.ini`，先跑
   `uninstall_autostart.bat` 再跑 `install_autostart.bat`（重装守护与计划任务）。

## 九、常见问题

**浏览器一直显示「正在连接…」**
- 服务没起或端口被占用，看 `console.log` 末尾。
- 开了系统代理时，把 `127.0.0.1` 与教师机内网 IP 加入代理例外。
- 控制台在另一个标签页登录过又退出了，Cookie 已清，刷新即可。

**登录后立刻被踢回登录页**
- 浏览器禁用了 Cookie，或用了"无痕 + 阻止第三方 Cookie"的严格模式。
- 通过 nginx 反代时没透传 `Cookie` 头，或反代路径不是 `/`（`Cookie Path=/` 会失效）。

**提示 429 尝试次数过多**
- 5 分钟内失败 8 次的保护。等 5 分钟，或重启服务清空内存里的失败计数。

**改了密码但界面仍显示「默认密码」**
- 说明改密没成功（看 `console.log` 是否有 `管理员密码已修改`）。改密要求原密码正确，
  且 `settings.json` 可写；目录只读会导致落盘失败。

**机器上线后马上离线**
- 客户端心跳超时（90s 无数据）会断开；检查网络与客户端 `logs\` 日志。

**「锁定时拦截音量键」不生效**
- 客户端必须是**托盘模式**（`RunTray`）。`--console` 前台模式不装键盘钩子，
  Windows 服务（Session 0）也无法拦用户桌面的音量键。

**服务器重启后控制台没有自动启动**
- 先运行 `diagnose_service.bat`（管理员），看第 2 节的 `State`、`LastRunTime`、`LastTaskResult`：
  - 任务不存在 → 当时 `install_service.bat` 没以管理员身份运行成功，重跑即可。
  - `LastRunTime` 为空 / 早于本次开机 → 开机触发器没触发（任务被禁用或被安全软件拦截）。
  - `0x1` / `0x2` / `0x80070002` → SYSTEM 找不到 `pythonw.exe` 或 `console_server.py`
    （Python 装在移动过/未挂载的盘、或磁盘尚未就绪），重跑 `install_service.bat` 重新解析路径。
  - `0x80070005` → 目录/磁盘权限不足（如 E: 为网络映射盘、BitLocker 未自动解锁、EFS 加密）。
  - `0x41301` 且端口未监听 → 进程启动了但内部报错，看 `console.log` 末尾的 `[FATAL]` 行
    （v2.3 起启动异常会落盘，旧版 `pythonw` 下异常是静默消失的）。
- 旧版 `install_service.bat` 用 `schtasks /Create` 注册，有三个坑：`pythonw.exe` 取自当前用户 PATH；
  任务默认带 **72 小时运行上限**（跑满 3 天被任务计划程序杀掉）；工作目录为空（`System32`）。
  新版改由 `install_service.ps1` 注册并立即自检。
