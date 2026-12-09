"""
教师端服务器 - 控制界面（支持系统托盘）
"""
import asyncio
import tkinter as tk
from tkinter import ttk, messagebox
import threading
from datetime import datetime
from typing import Dict
import sys
import os

# 添加父目录到路径
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from common.protocol import Message, MessageType, DEFAULT_PORT, HEARTBEAT_INTERVAL, TIMEOUT

# 系统托盘支持
try:
    import pystray
    from PIL import Image, ImageDraw
    TRAY_AVAILABLE = True
except ImportError:
    TRAY_AVAILABLE = False
    print("提示: 安装 pystray 和 pillow 可启用系统托盘功能")
    print("  pip install pystray pillow")


class ClientInfo:
    """客户端信息"""
    def __init__(self, client_id: str, name: str, addr: tuple):
        self.client_id = client_id
        self.name = name
        self.addr = addr
        self.connected_at = datetime.now()
        self.last_heartbeat = datetime.now()
        self.volume = 0.0
        self.muted = False
        self.writer = None


class TeacherServer:
    """教师端服务器"""
    
    def __init__(self):
        self.clients: Dict[str, ClientInfo] = {}
        self.server = None
        self.running = False
        self.loop = None
        self.on_client_update = None
        self.on_log = None
        # 保存全局设置状态
        self.global_settings = {
            "volume": None,  # None 表示未设置
            "muted": None    # None 表示未设置
        }
    
    async def start(self, host: str = "0.0.0.0", port: int = DEFAULT_PORT):
        """启动服务器"""
        self.running = True
        # 保存事件循环引用
        self.loop = asyncio.get_running_loop()
        self.server = await asyncio.start_server(
            self._handle_client, host, port
        )
        addr = self.server.sockets[0].getsockname()
        self._log(f"服务器已启动，监听地址: {addr[0]}:{addr[1]}")
        
        async with self.server:
            await self.server.serve_forever()
    
    async def _handle_client(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter):
        """处理客户端连接"""
        addr = writer.get_extra_info('peername')
        self._log(f"新的客户端连接: {addr}")
        
        client_info = None
        
        try:
            while self.running:
                try:
                    # 读取数据
                    data = await asyncio.wait_for(
                        reader.readline(),
                        timeout=TIMEOUT
                    )
                    
                    if not data:
                        break
                    
                    # 解析消息
                    message = Message.from_json(data.decode().strip())
                    client_info = await self._process_message(message, writer, addr, client_info)
                    
                    # 更新心跳时间
                    if client_info:
                        client_info.last_heartbeat = datetime.now()
                    
                except asyncio.TimeoutError:
                    if client_info:
                        self._log(f"客户端 [{client_info.name}] 心跳超时")
                    break
                except Exception as e:
                    self._log(f"处理消息时出错: {e}")
                    break
        
        except Exception as e:
            self._log(f"处理客户端连接时出错: {e}")
        
        finally:
            # 清理客户端
            if client_info and client_info.client_id in self.clients:
                client_name = client_info.name
                client_id = client_info.client_id
                del self.clients[client_id]
                self._update_client_list()
                self._log(f"客户端断开连接: {client_name} (ID: {client_id})")
            elif client_info:
                self._log(f"客户端连接结束 (未注册或已移除): {client_info.name}")
            else:
                self._log(f"客户端连接结束 (未注册): {addr}")
            
            try:
                writer.close()
                await writer.wait_closed()
            except Exception as e:
                self._log(f"关闭客户端连接时出错: {e}")
    
    async def _process_message(self, message: Message, writer: asyncio.StreamWriter, 
                               addr: tuple, client_info: ClientInfo) -> ClientInfo:
        """处理消息，返回更新后的 client_info"""
        if message.msg_type == MessageType.REGISTER.value:
            # 客户端注册
            client_id = message.data.get("client_id", str(addr))
            name = message.data.get("name", f"未知-{addr[0]}")
            
            client_info = ClientInfo(client_id, name, addr)
            client_info.writer = writer
            self.clients[client_id] = client_info
            
            # 发送确认
            ack = Message(
                msg_type=MessageType.REGISTER_ACK.value,
                data={"status": "ok", "message": "注册成功"}
            )
            await self._send_message(writer, ack)
            self._log(f"客户端注册成功: {name} ({addr[0]})")
            self._update_client_list()
            
            # 同步全局设置到新客户端
            await self._sync_settings_to_client(writer)
        
        elif message.msg_type == MessageType.HEARTBEAT.value:
            # 心跳消息 - 同时更新音量状态
            if client_info:
                client_info.volume = message.data.get("volume", 0)
                client_info.muted = message.data.get("muted", False)
                self._update_client_list()
            
            ack = Message(
                msg_type=MessageType.HEARTBEAT_ACK.value,
                data={}
            )
            await self._send_message(writer, ack)
        
        elif message.msg_type == MessageType.VOLUME_STATUS.value:
            # 音量状态更新
            if client_info:
                client_info.volume = message.data.get("volume", 0)
                client_info.muted = message.data.get("muted", False)
                self._update_client_list()
        
        return client_info
    
    async def _send_message(self, writer: asyncio.StreamWriter, message: Message):
        """发送消息"""
        try:
            data = message.to_json() + "\n"
            writer.write(data.encode())
            await writer.drain()
        except Exception as e:
            raise Exception(f"发送消息失败: {e}")
    
    async def send_command(self, client_id: str, msg_type: str, data: dict):
        """发送命令到指定客户端"""
        try:
            if client_id not in self.clients:
                return False
            
            client = self.clients[client_id]
            if not client.writer:
                return False
            
            # 检查writer是否已关闭
            if client.writer.is_closing():
                self._log(f"客户端 {client_id} 的连接正在关闭")
                return False
            
            message = Message(
                msg_type=msg_type,
                data=data,
                client_id=client_id
            )
            
            await self._send_message(client.writer, message)
            return True
        except Exception as e:
            self._log(f"发送命令到 {client_id} 失败: {e}")
            return False
    
    async def broadcast_command(self, msg_type: str, data: dict):
        """广播命令到所有客户端"""
        # 保存全局设置状态
        if msg_type == MessageType.MUTE.value:
            self.global_settings["muted"] = True
        elif msg_type == MessageType.UNMUTE.value:
            self.global_settings["muted"] = False
        elif msg_type == MessageType.SET_VOLUME.value:
            self.global_settings["volume"] = data.get("volume")
        
        # 使用客户端ID列表的副本，避免遍历过程中字典被修改
        client_ids = list(self.clients.keys())
        tasks = []
        for client_id in client_ids:
            tasks.append(self.send_command(client_id, msg_type, data))
        
        if tasks:
            results = await asyncio.gather(*tasks, return_exceptions=True)
            # 统计成功和失败
            success_count = sum(1 for r in results if r is True)
            if success_count < len(tasks):
                self._log(f"广播命令完成: {success_count}/{len(tasks)} 成功")
    
    async def _sync_settings_to_client(self, writer: asyncio.StreamWriter):
        """同步全局设置到指定客户端"""
        settings_to_sync = {}
        
        # 检查是否有音量设置
        if self.global_settings["volume"] is not None:
            settings_to_sync["volume"] = self.global_settings["volume"]
        
        # 检查是否有静音设置
        if self.global_settings["muted"] is not None:
            settings_to_sync["muted"] = self.global_settings["muted"]
        
        # 如果有设置需要同步，发送同步消息
        if settings_to_sync:
            sync_msg = Message(
                msg_type=MessageType.SYNC_SETTINGS.value,
                data=settings_to_sync
            )
            try:
                await self._send_message(writer, sync_msg)
                self._log(f"同步设置到客户端: {settings_to_sync}")
            except Exception as e:
                self._log(f"同步设置失败: {e}")
    
    def _log(self, message: str):
        """记录日志"""
        if self.on_log:
            self.on_log(message)
        else:
            print(f"[{datetime.now().strftime('%Y-%m-%d %H:%M:%S')}] {message}")
    
    def _update_client_list(self):
        """更新客户端列表"""
        if self.on_client_update:
            clients_data = []
            for client in self.clients.values():
                clients_data.append({
                    "id": client.client_id,
                    "name": client.name,
                    "addr": f"{client.addr[0]}:{client.addr[1]}",
                    "volume": client.volume,
                    "muted": client.muted
                })
            self.on_client_update(clients_data)
    
    def stop(self):
        """停止服务器"""
        self.running = False
        if self.server:
            self.server.close()


class TeacherGUI:
    """教师端图形界面"""
    
    def __init__(self):
        self.root = tk.Tk()
        self.root.title("教师端 - 声卡远程控制系统")
        self.root.geometry("1000x700")
        
        # 设置窗口图标（如果可用）
        try:
            self.root.iconbitmap(default='')  # 使用默认图标
        except:
            pass
        
        # 服务器实例
        self.server = TeacherServer()
        self.server.on_log = self._add_log
        self.server.on_client_update = self._update_client_table
        
        # 选中的客户端
        self.selected_clients = set()
        
        # 排序状态
        self.sort_column = None
        self.sort_reverse = False
        
        # 客户端数据缓存
        self.clients_data_cache = []
        
        # 创建界面
        self._create_ui()
        
        # 启动服务器线程
        self.server_thread = threading.Thread(target=self._run_server, daemon=True)
        self.server_thread.start()
        
        # 窗口关闭处理
        self.root.protocol("WM_DELETE_WINDOW", self._on_close)
        
        # 创建系统托盘图标
        self.tray_icon = None
        if TRAY_AVAILABLE:
            self.tray_icon = self._create_tray_icon()
        
        # 启动时自动最小化到托盘
        if self.tray_icon:
            self.root.after(100, self._minimize_to_tray)
    
    def _create_ui(self):
        """创建用户界面"""
        # 主框架
        main_frame = ttk.Frame(self.root, padding="10")
        main_frame.grid(row=0, column=0, sticky=(tk.W, tk.E, tk.N, tk.S))
        
        # 配置网格权重
        self.root.columnconfigure(0, weight=1)
        self.root.rowconfigure(0, weight=1)
        main_frame.columnconfigure(0, weight=1)
        main_frame.rowconfigure(2, weight=1)  # 客户端列表区域可扩展
        
        # 控制面板
        control_frame = ttk.LabelFrame(main_frame, text="控制面板", padding="10")
        control_frame.grid(row=0, column=0, sticky=(tk.W, tk.E), pady=(0, 10))
        control_frame.columnconfigure(5, weight=1)
        
        # 全部操作按钮
        ttk.Button(control_frame, text="全部静音", command=self._mute_all).grid(
            row=0, column=0, padx=5
        )
        ttk.Button(control_frame, text="全部取消静音", command=self._unmute_all).grid(
            row=0, column=1, padx=5
        )
        
        # 音量滑块
        ttk.Label(control_frame, text="设置音量:").grid(row=0, column=2, padx=(20, 5))
        self.volume_var = tk.IntVar(value=50)
        self.volume_display_var = tk.StringVar(value="50")
        volume_scale = ttk.Scale(
            control_frame, 
            from_=0, 
            to=100, 
            orient=tk.HORIZONTAL, 
            variable=self.volume_var,
            length=150,
            command=self._on_volume_changed
        )
        volume_scale.grid(row=0, column=3, padx=5)
        ttk.Label(control_frame, textvariable=self.volume_display_var, width=3).grid(row=0, column=4, padx=5)
        ttk.Button(control_frame, text="应用到全部", command=self._set_volume_all).grid(
            row=0, column=5, padx=5, sticky=tk.W
        )
        
        # 选中操作区域
        selected_frame = ttk.Frame(control_frame)
        selected_frame.grid(row=1, column=0, columnspan=6, sticky=(tk.W, tk.E), pady=(10, 0))
        
        ttk.Label(selected_frame, text="选中操作:").grid(row=0, column=0, padx=(0, 5))
        ttk.Button(selected_frame, text="静音", command=self._mute_selected).grid(
            row=0, column=1, padx=5
        )
        ttk.Button(selected_frame, text="取消静音", command=self._unmute_selected).grid(
            row=0, column=2, padx=5
        )
        ttk.Button(selected_frame, text="设置音量", command=self._set_volume_selected).grid(
            row=0, column=3, padx=5
        )
        ttk.Button(selected_frame, text="刷新列表", command=self._refresh_list).grid(
            row=0, column=4, padx=5
        )
        
        # 客户端列表
        list_frame = ttk.LabelFrame(main_frame, text="在线学生机", padding="10")
        list_frame.grid(row=2, column=0, sticky=(tk.W, tk.E, tk.N, tk.S), pady=(0, 10))
        list_frame.columnconfigure(0, weight=1)
        list_frame.rowconfigure(0, weight=1)
        
        # 创建表格
        columns = ("select", "name", "address", "volume", "status", "id")
        self.tree = ttk.Treeview(
            list_frame, 
            columns=columns, 
            show="headings",
            selectmode="browse"
        )
        
        # 设置列标题（添加排序功能）
        self.tree.heading("select", text="选择")
        self.tree.heading("name", text="计算机名 ▼", command=lambda: self._sort_by("name"))
        self.tree.heading("address", text="IP地址 ▼", command=lambda: self._sort_by("address"))
        self.tree.heading("volume", text="音量")
        self.tree.heading("status", text="状态")
        self.tree.heading("id", text="ID")
        
        self.tree.column("select", width=50, anchor=tk.CENTER)
        self.tree.column("name", width=200)
        self.tree.column("address", width=150)
        self.tree.column("volume", width=80, anchor=tk.CENTER)
        self.tree.column("status", width=80, anchor=tk.CENTER)
        self.tree.column("id", width=0, stretch=False)  # 隐藏ID列
        
        # 添加滚动条
        scrollbar = ttk.Scrollbar(list_frame, orient=tk.VERTICAL, command=self.tree.yview)
        self.tree.configure(yscrollcommand=scrollbar.set)
        
        self.tree.grid(row=0, column=0, sticky=(tk.W, tk.E, tk.N, tk.S))
        scrollbar.grid(row=0, column=1, sticky=(tk.N, tk.S))
        
        # 绑定点击事件
        self.tree.bind("<ButtonRelease-1>", self._on_tree_click)
        
        # 日志区域
        log_frame = ttk.LabelFrame(main_frame, text="系统日志", padding="10")
        log_frame.grid(row=3, column=0, sticky=(tk.W, tk.E), pady=(0, 10))
        log_frame.columnconfigure(0, weight=1)
        
        self.log_text = tk.Text(log_frame, height=6, wrap=tk.WORD)
        self.log_text.grid(row=0, column=0, sticky=(tk.W, tk.E))
        
        log_scrollbar = ttk.Scrollbar(log_frame, orient=tk.VERTICAL, command=self.log_text.yview)
        log_scrollbar.grid(row=0, column=1, sticky=(tk.N, tk.S))
        self.log_text.configure(yscrollcommand=log_scrollbar.set)
        self.log_text.config(state=tk.DISABLED)
        
        # 状态栏
        self.status_var = tk.StringVar(value="在线学生机: 0 台")
        status_bar = ttk.Label(main_frame, textvariable=self.status_var, relief=tk.SUNKEN)
        status_bar.grid(row=4, column=0, sticky=(tk.W, tk.E))
    
    def _run_server(self):
        """运行服务器"""
        asyncio.run(self.server.start())
    
    def _on_volume_changed(self, value):
        """音量滑块变化时更新显示"""
        try:
            # 将浮点数转换为整数显示
            int_value = int(float(value))
            self.volume_display_var.set(str(int_value))
        except:
            pass
    
    def _mute_all(self):
        """全部静音"""
        if self.server.loop:
            future = asyncio.run_coroutine_threadsafe(
                self.server.broadcast_command(MessageType.MUTE.value, {}),
                self.server.loop
            )
            try:
                future.result(timeout=10)
            except Exception as e:
                self._add_log(f"发送全部静音命令时出错: {e}")
    
    def _unmute_all(self):
        """全部取消静音"""
        if self.server.loop:
            future = asyncio.run_coroutine_threadsafe(
                self.server.broadcast_command(MessageType.UNMUTE.value, {}),
                self.server.loop
            )
            try:
                future.result(timeout=10)
            except Exception as e:
                self._add_log(f"发送全部取消静音命令时出错: {e}")
    
    def _set_volume_all(self):
        """设置全部音量"""
        volume = self.volume_var.get() / 100.0
        if self.server.loop:
            future = asyncio.run_coroutine_threadsafe(
                self.server.broadcast_command(
                    MessageType.SET_VOLUME.value, 
                    {"volume": volume}
                ),
                self.server.loop
            )
            try:
                future.result(timeout=10)
            except Exception as e:
                self._add_log(f"发送全部设置音量命令时出错: {e}")
    
    def _mute_selected(self):
        """选中静音"""
        # 过滤出在线的选中客户端
        online_selected = [cid for cid in self.selected_clients if cid in self.server.clients]
        
        if not online_selected:
            self._add_log("提示: 没有选中的在线客户端")
            return
        
        if self.server.loop:
            async def send_to_all():
                tasks = []
                for client_id in online_selected:
                    tasks.append(self.server.send_command(client_id, MessageType.MUTE.value, {}))
                if tasks:
                    results = await asyncio.gather(*tasks, return_exceptions=True)
                    success = sum(1 for r in results if r is True)
                    self._add_log(f"静音命令发送完成: {success}/{len(tasks)} 成功")
            
            future = asyncio.run_coroutine_threadsafe(send_to_all(), self.server.loop)
            try:
                future.result(timeout=10)
            except Exception as e:
                self._add_log(f"发送静音命令时出错: {e}")
    
    def _mute_selected(self):
        """选中静音"""
        # 过滤出在线的选中客户端
        online_selected = [cid for cid in self.selected_clients if cid in self.server.clients]
        
        if not online_selected:
            self._add_log("提示: 没有选中的在线客户端")
            return
        
        self._add_log(f"准备向 {len(online_selected)} 个客户端发送静音命令...")
        
        if self.server.loop:
            async def send_to_all():
                tasks = []
                for client_id in online_selected:
                    tasks.append(self.server.send_command(client_id, MessageType.MUTE.value, {}))
                if tasks:
                    results = await asyncio.gather(*tasks, return_exceptions=True)
                    success = sum(1 for r in results if r is True)
                    errors = [str(r) for r in results if r is not True and isinstance(r, Exception)]
                    self._add_log(f"静音命令发送完成: {success}/{len(tasks)} 成功")
                    if errors:
                        self._add_log(f"  错误详情: {errors[:3]}")
            
            # 使用非阻塞方式发送命令
            asyncio.run_coroutine_threadsafe(send_to_all(), self.server.loop)
            self._add_log("静音命令已发送")
    
    def _unmute_selected(self):
        """选中取消静音"""
        # 过滤出在线的选中客户端
        online_selected = [cid for cid in self.selected_clients if cid in self.server.clients]
        
        if not online_selected:
            self._add_log("提示: 没有选中的在线客户端")
            return
        
        self._add_log(f"准备向 {len(online_selected)} 个客户端发送取消静音命令...")
        
        if self.server.loop:
            async def send_to_all():
                tasks = []
                for client_id in online_selected:
                    tasks.append(self.server.send_command(client_id, MessageType.UNMUTE.value, {}))
                if tasks:
                    results = await asyncio.gather(*tasks, return_exceptions=True)
                    success = sum(1 for r in results if r is True)
                    errors = [str(r) for r in results if r is not True and isinstance(r, Exception)]
                    self._add_log(f"取消静音命令发送完成: {success}/{len(tasks)} 成功")
                    if errors:
                        self._add_log(f"  错误详情: {errors[:3]}")
            
            # 使用非阻塞方式发送命令
            asyncio.run_coroutine_threadsafe(send_to_all(), self.server.loop)
            self._add_log("取消静音命令已发送")
    
    def _set_volume_selected(self):
        """选中设置音量"""
        # 过滤出在线的选中客户端
        online_selected = [cid for cid in self.selected_clients if cid in self.server.clients]
        
        if not online_selected:
            self._add_log("提示: 没有选中的在线客户端")
            return
        
        volume = self.volume_var.get() / 100.0
        self._add_log(f"准备向 {len(online_selected)} 个客户端发送设置音量命令 (音量: {int(volume * 100)}%)...")
        
        if self.server.loop:
            async def send_to_all():
                tasks = []
                for client_id in online_selected:
                    tasks.append(self.server.send_command(
                        client_id, 
                        MessageType.SET_VOLUME.value, 
                        {"volume": volume}
                    ))
                if tasks:
                    results = await asyncio.gather(*tasks, return_exceptions=True)
                    success = sum(1 for r in results if r is True)
                    errors = [str(r) for r in results if r is not True and isinstance(r, Exception)]
                    self._add_log(f"设置音量命令发送完成: {success}/{len(tasks)} 成功")
                    if errors:
                        self._add_log(f"  错误详情: {errors[:3]}")
            
            # 使用非阻塞方式发送命令
            asyncio.run_coroutine_threadsafe(send_to_all(), self.server.loop)
            self._add_log("设置音量命令已发送")
    
    def _refresh_list(self):
        """刷新列表"""
        self.server._update_client_list()
        self._add_log("刷新客户端列表")
    
    def _create_tray_icon(self):
        """创建系统托盘图标 - 使用扬声器图标"""
        if not TRAY_AVAILABLE:
            return None
        
        # 创建图标 - 使用蓝色背景和扬声器图案
        width = 64
        height = 64
        image = Image.new('RGB', (width, height), color='#2196F3')  # 蓝色背景
        dc = ImageDraw.Draw(image)
        
        # 绘制扬声器图标（简化的几何图形）
        # 扬声器主体（梯形）
        speaker_color = 'white'
        # 左侧矩形（扬声器底部）
        dc.rectangle([12, 24, 24, 40], fill=speaker_color)
        # 右侧梯形（扬声器喇叭口）
        dc.polygon([(24, 16), (24, 48), (44, 56), (44, 8)], fill=speaker_color)
        # 添加声波线
        dc.arc([46, 20, 58, 44], start=300, end=60, fill=speaker_color, width=3)
        dc.arc([50, 16, 62, 48], start=300, end=60, fill=speaker_color, width=2)
        
        menu = pystray.Menu(
            pystray.MenuItem("显示主窗口", self._show_window),
            pystray.MenuItem("退出程序", self._exit_from_tray)
        )
        
        icon = pystray.Icon("teacher_server", image, "教师端服务器 - 声卡远程控制", menu)
        return icon
    
    def _minimize_to_tray(self):
        """最小化到系统托盘"""
        if self.tray_icon:
            self.root.withdraw()
            threading.Thread(target=self.tray_icon.run, daemon=True).start()
    
    def _show_window(self):
        """从托盘显示窗口"""
        self.root.deiconify()
        if self.tray_icon:
            self.tray_icon.stop()
            self.tray_icon = self._create_tray_icon()
    
    def _exit_from_tray(self):
        """从托盘退出"""
        self._on_exit()
    
    def _on_close(self):
        """关闭窗口 - 最小化到托盘而不是退出"""
        if self.tray_icon:
            # 有托盘图标，最小化到托盘
            self._minimize_to_tray()
        else:
            # 没有托盘图标，询问是否退出
            if messagebox.askokcancel("确认", "确定要退出教师端服务器吗？"):
                self.server.stop()
                self.root.destroy()
    
    def _on_exit(self):
        """真正退出程序"""
        if messagebox.askokcancel("确认", "确定要退出教师端服务器吗？"):
            self.server.stop()
            if self.tray_icon:
                self.tray_icon.stop()
            self.root.destroy()
    
    def _on_tree_click(self, event):
        """处理表格点击事件"""
        region = self.tree.identify_region(event.x, event.y)
        if region == "cell":
            column = self.tree.identify_column(event.x)
            item = self.tree.identify_row(event.y)
            
            if column == "#1":  # 选择列
                values = self.tree.item(item, "values")
                if values:
                    client_id = values[5]
                    if client_id in self.selected_clients:
                        self.selected_clients.remove(client_id)
                    else:
                        self.selected_clients.add(client_id)
                    self._update_client_table(self.clients_data_cache)
    
    def _sort_by(self, column):
        """按列排序"""
        if self.sort_column == column:
            self.sort_reverse = not self.sort_reverse
        else:
            self.sort_column = column
            self.sort_reverse = False
        
        # 更新表头显示
        for col in ("name", "address"):
            arrow = " ▼" if self.sort_reverse else " ▲"
            text = {"name": "计算机名", "address": "IP地址"}[col]
            if col == column:
                self.tree.heading(col, text=text + arrow, command=lambda c=col: self._sort_by(c))
            else:
                self.tree.heading(col, text=text + " ▼", command=lambda c=col: self._sort_by(c))
        
        self._do_update_table(self.clients_data_cache)
    
    def _update_client_table(self, clients_data):
        """更新客户端表格"""
        # 缓存数据用于排序
        self.clients_data_cache = clients_data
        self.root.after(0, lambda: self._do_update_table(clients_data))
    
    def _do_update_table(self, clients_data):
        """实际更新表格（在主线程）"""
        # 获取当前在线的客户端ID
        online_client_ids = {client["id"] for client in clients_data}
        
        # 清理已断开客户端的选中状态
        disconnected = self.selected_clients - online_client_ids
        if disconnected:
            self.selected_clients -= disconnected
        
        # 保存当前选择
        current_selection = self.selected_clients.copy()
        
        # 排序数据
        data_to_display = list(clients_data)
        if self.sort_column:
            if self.sort_column == "name":
                data_to_display.sort(key=lambda x: x.get("name", "").lower(), reverse=self.sort_reverse)
            elif self.sort_column == "address":
                # IP地址排序需要特殊处理
                def ip_key(x):
                    addr = x.get("addr", "")
                    try:
                        # 提取IP部分（去掉端口）
                        ip = addr.split(":")[0]
                        # 转换为整数列表用于排序
                        return [int(n) for n in ip.split(".")]
                    except:
                        return [0, 0, 0, 0]
                data_to_display.sort(key=ip_key, reverse=self.sort_reverse)
        
        # 清空表格
        for item in self.tree.get_children():
            self.tree.delete(item)
        
        # 添加数据
        for client in data_to_display:
            client_id = client["id"]
            select_mark = "✓" if client_id in current_selection else ""
            status = "静音" if client["muted"] else "正常"
            volume_percent = f"{int(client['volume'] * 100)}%"
            
            item = self.tree.insert(
                "", 
                tk.END, 
                values=(
                    select_mark,
                    client["name"],
                    client["addr"],
                    volume_percent,
                    status,
                    client_id
                )
            )
        
        # 更新状态栏
        self.status_var.set(f"在线学生机: {len(clients_data)} 台")
    
    def _add_log(self, message: str):
        """添加日志"""
        timestamp = datetime.now().strftime("%Y-%m-%d %H:%M:%S")
        log_msg = f"[{timestamp}] {message}"
        
        # 在主线程中更新UI
        def update():
            self.log_text.config(state=tk.NORMAL)
            self.log_text.insert(tk.END, log_msg + "\n")
            self.log_text.see(tk.END)
            self.log_text.config(state=tk.DISABLED)
        
        self.root.after(0, update)
    
    def run(self):
        """运行应用程序"""
        self.root.mainloop()


def main():
    """主函数"""
    app = TeacherGUI()
    app.run()


if __name__ == "__main__":
    main()
