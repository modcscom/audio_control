# 声卡远程控制系统

> **旧版（Python）客户端 —— 已被 `client_cpp/` 的 C++ 版取代。**
>
> 这个版本需要每台学生机装 Python 3.9+ 和 `pycaw`/`comtypes`，可被学生从任务管理器直接结束，
> 没有守护进程、没有策略落盘、托盘也拦不住退出。新部署请用 `client_cpp/dist/AudioEndpointHost.exe`
> （见 `client_cpp/README.md`）。本目录仅保留用于对比和应急回退。

## ⚠️ 已经用 nssm 装过服务的机器，必须先把服务卸掉

旧版部署方式是 `nssm install AudioControlStudent`，把 `student_service.py` 注册成 Windows 服务。
服务运行在 **Session 0**，新版托盘客户端运行在学生会话里，两者不在同一个会话，
`Local\` 命名互斥体互相看不见，于是**两台"客户端"同时写同一个音频端点**——
现象就是"教师端锁了静音，学生机还能拖音量"或"音量在 0 和 55 之间跳"。

先确认有没有：

```powershell
Get-CimInstance Win32_Service |
  Where-Object { $_.PathName -match 'nssm|student_service|python' } |
  Select-Object Name, State, StartMode, PathName | Format-List
```

再卸掉（管理员）：

```cmd
nssm stop  AudioControlStudent
nssm remove AudioControlStudent confirm
:: 没有 nssm 命令时
sc stop  AudioControlStudent
sc delete AudioControlStudent
```

服务名以上面查到的 `Name` 为准（不一定叫 `AudioControlStudent`）。
卸完重启，再跑新版 `AudioEndpointHost.exe --doctor` 的 `[3] 进程与开机自启` 段确认。

## ⚠️ `ModuleNotFoundError: No module named 'common'`

这是本版本最常见的启动失败，原因是**部署目录不完整**：

```
<根目录>/
├── common/
│   └── protocol.py        ← 必须存在
└── client/
    ├── student_service.py ← 从这里启动
    └── config.json
```

`student_service.py` 第 12 行会把**父目录**插进 `sys.path`，然后 `from common.protocol import ...`。
如果只拷了 `client\` 文件夹、父目录里没有 `common\`，就必然报这个错。

两种修法（任选）：

1. **补全目录**：把 `common\` 也拷过去，和 `client\` 保持同级。
2. **正确启动**：不要 `cd` 进 `client` 再 `python student_service.py`，
   而是在根目录执行 `python -m client.student_service`。
   `start_client.bat` 已经改成这个方式，并会先检查 `common\protocol.py` 是否存在、缺了就直说。

## 项目结构

```
声音控制/
├── common/                 # 共享模块
│   ├── __init__.py
│   └── protocol.py         # 通信协议定义
├── server/                 # 教师端（服务器）
│   ├── __init__.py
│   ├── teacher_server.py   # 教师端主程序
│   └── start_server.bat    # 启动脚本
├── client/                 # 学生端（客户端）
│   ├── __init__.py
│   ├── student_service.py  # 学生端服务程序
│   ├── audio_control.py    # 声卡控制模块
│   ├── volume_lock.py      # 音量锁定模块
│   ├── config.json         # 配置文件
│   ├── install_service.py  # 服务安装脚本
│   └── start_client.bat    # 测试启动脚本
└── requirements.txt        # 依赖列表
```

## 安装依赖

```bash
pip install -r requirements.txt
```
国内可以用下面的
pip install -r requirements.txt -i https://mirrors.aliyun.com/pypi/simple/ --trusted-host mirrors.aliyun.com
# 清华源（推荐）
pip install -r requirements.txt -i https://pypi.tuna.tsinghua.edu.cn/simple/ --trusted-host pypi.tuna.tsinghua.edu.cn

# 豆瓣源
pip install -r requirements.txt -i https://pypi.doubanio.com/simple/ --trusted-host pypi.doubanio.com
## 教师端使用

1. 进入 `server` 目录
2. 运行 `start_server.bat` 或 `python teacher_server.py`
3. 等待学生端连接
4. 使用界面控制学生机音量

## 学生端使用

### 方法一：服务方式（推荐）

1. 进入 `client` 目录
2. 修改 `config.json`，设置教师端IP地址
3. 以管理员身份运行 `install_service.py`
4. 选择 "1. 安装服务"
5. 服务将自动启动并设置为开机自启

### 方法二：测试方式

1. 在**根目录**运行 `python -m client.student_service`，或直接双击 `client\start_client.bat`
   （该 bat 会自动 `cd` 到根目录，并检查 `common\` 是否齐全）
2. 确认 `config.json` 里的 `server_host` 是教师机真实 IP（`127.0.0.1` 只会连自己，控制台永远看不到）

## 配置文件

`client/config.json`:
```json
{
    "server_host": "10.35.138.2",     // 教师端IP地址，必须改
    "server_port": 8888,              // 教师端端口
    "auto_start": true,               // 是否自动启动
    "reconnect_delay": 5,             // 重连延迟（秒）
    "max_reconnect_delay": 60         // 最大重连延迟（秒）
}
```

## 服务管理

```bash
# 查看服务状态
sc query AudioControlStudent

# 启动服务
net start AudioControlStudent

# 停止服务
net stop AudioControlStudent

# 删除服务
sc delete AudioControlStudent
```

## 日志查看

学生端日志保存在 `client/logs/` 目录下。

## 注意事项

1. 确保教师端和学生端在同一网络
2. 确保防火墙允许TCP端口8888通信
3. 学生端服务需要管理员权限才能控制声卡
