"""
学生端服务 - 作为Windows服务运行
"""
import asyncio
import socket
import sys
import os
import threading
from datetime import datetime

# 添加父目录到路径
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from common.protocol import Message, MessageType, DEFAULT_PORT, HEARTBEAT_INTERVAL
from client.audio_control import get_audio_controller
from client.volume_lock import get_volume_lock
from client.input_lock import get_input_lock


class StudentService:
    """学生端服务"""
    
    def __init__(self, server_host: str = "127.0.0.1", server_port: int = DEFAULT_PORT):
        self.server_host = server_host
        self.server_port = server_port
        self.client_id = socket.gethostname()
        self.running = False
        self.reader = None
        self.writer = None
        self.loop = None
        self.reconnect_delay = 5  # 初始重连延迟（秒）
        self.max_reconnect_delay = 300  # 最大重连延迟（5分钟）
        
        # 初始化音频控制器（预初始化COM）
        self._init_audio()
    
    def _init_audio(self):
        """预初始化音频系统"""
        try:
            # 初始化COM并获取音频接口
            from comtypes import CoInitialize
            CoInitialize()
            
            audio = get_audio_controller()
            if audio:
                print(f"[Audio] 音频系统预初始化成功")
        except Exception as e:
            print(f"[Audio] 音频系统预初始化失败: {e}")
    
    def _log(self, message: str):
        """记录日志"""
        timestamp = datetime.now().strftime("%Y-%m-%d %H:%M:%S")
        log_msg = f"[{timestamp}] {message}"
        print(log_msg)
        # 同时写入日志文件
        try:
            log_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "logs")
            os.makedirs(log_dir, exist_ok=True)
            log_file = os.path.join(log_dir, "student_service.log")
            with open(log_file, "a", encoding="utf-8") as f:
                f.write(log_msg + "\n")
        except:
            pass
    
    async def connect(self):
        """连接到服务器（带自动重连）"""
        while True:
            try:
                await self._try_connect()
                # 如果连接成功并正常运行，退出循环
                break
            except Exception as e:
                self._log(f"连接错误: {e}")
                self._log(f"{self.reconnect_delay}秒后重试...")
                await asyncio.sleep(self.reconnect_delay)
                # 增加重连延迟（指数退避）
                self.reconnect_delay = min(self.reconnect_delay * 2, self.max_reconnect_delay)
    
    async def _try_connect(self):
        """尝试连接到服务器"""
        self._log(f"正在连接到服务器: {self.server_host}:{self.server_port}")
        
        self.reader, self.writer = await asyncio.open_connection(
            self.server_host, self.server_port
        )
        
        self._log("已连接到服务器")
        
        # 发送注册消息
        register_msg = Message(
            msg_type=MessageType.REGISTER.value,
            data={"client_id": self.client_id, "name": self.client_id}
        )
        await self._send_message(register_msg)
        
        # 重置重连延迟
        self.reconnect_delay = 5
        
        # 启动心跳和消息处理
        self.running = True
        self.loop = asyncio.get_running_loop()
        
        heartbeat_task = asyncio.create_task(self._heartbeat_loop())
        receive_task = asyncio.create_task(self._receive_loop())
        
        # 等待任意一个任务完成（通常是接收循环出错）
        done, pending = await asyncio.wait(
            [heartbeat_task, receive_task],
            return_when=asyncio.FIRST_COMPLETED
        )
        
        # 检查已完成的任务
        for task in done:
            try:
                task.result()
            except asyncio.CancelledError:
                pass
            except Exception as e:
                self._log(f"任务异常: {e}")
                import traceback
                self._log(f"异常详情: {traceback.format_exc()[:500]}")
        
        # 取消剩余任务
        for task in pending:
            task.cancel()
            try:
                await task
            except asyncio.CancelledError:
                pass
        
        self.running = False
        self._log("与服务器的连接已断开")
    
    async def _send_message(self, message: Message):
        """发送消息"""
        data = message.to_json() + "\n"
        self.writer.write(data.encode())
        await self.writer.drain()
    
    async def _receive_loop(self):
        """接收消息循环"""
        try:
            while self.running:
                data = await self.reader.readline()
                if not data:
                    break
                
                try:
                    message = Message.from_json(data.decode().strip())
                    # 使用 create_task 处理消息，不阻塞接收循环
                    asyncio.create_task(self._process_message_safe(message))
                except Exception as e:
                    self._log(f"解析消息时出错: {e}")
        except asyncio.CancelledError:
            pass
        except Exception as e:
            self._log(f"接收消息错误: {e}")
    
    async def _process_message_safe(self, message: Message):
        """安全地处理消息（捕获所有异常）"""
        try:
            await self._process_message(message)
        except Exception as e:
            self._log(f"处理消息时发生未捕获的异常: {e}")
            import traceback
            self._log(f"异常详情: {traceback.format_exc()}")
    
    async def _process_message(self, message: Message):
        """处理消息（异步，不阻塞）"""
        if message.msg_type == MessageType.REGISTER_ACK.value:
            self._log(f"注册成功: {message.data.get('message', '')}")
        
        elif message.msg_type == MessageType.HEARTBEAT_ACK.value:
            pass  # 心跳确认，无需处理
        
        elif message.msg_type == MessageType.MUTE.value:
            self._log("收到命令: 静音")
            # 在线程池中执行，避免阻塞事件循环
            try:
                loop = asyncio.get_running_loop()
                await loop.run_in_executor(None, self._apply_mute, True)
                self._log("静音执行成功并已锁定")
            except Exception as e:
                self._log(f"静音执行失败: {e}")
        
        elif message.msg_type == MessageType.UNMUTE.value:
            self._log("收到命令: 取消静音")
            # 在线程池中执行，避免阻塞事件循环
            try:
                loop = asyncio.get_running_loop()
                await loop.run_in_executor(None, self._apply_mute, False)
                self._log("取消静音执行成功并已锁定")
            except Exception as e:
                self._log(f"取消静音执行失败: {e}")
        
        elif message.msg_type == MessageType.SET_VOLUME.value:
            volume = message.data.get("volume", 0.5)
            self._log(f"收到命令: 设置音量为 {int(volume * 100)}%")
            # 在线程池中执行，避免阻塞事件循环
            try:
                loop = asyncio.get_running_loop()
                await loop.run_in_executor(None, self._apply_volume, volume)
                self._log("设置音量执行成功并已锁定")
            except Exception as e:
                self._log(f"设置音量执行失败: {e}")
        
        elif message.msg_type == MessageType.GET_VOLUME.value:
            pass
        
        elif message.msg_type == MessageType.SYNC_SETTINGS.value:
            # 同步服务器设置
            self._log("收到设置同步命令")
            volume = message.data.get("volume")
            muted = message.data.get("muted")
            
            try:
                loop = asyncio.get_running_loop()
                await loop.run_in_executor(None, self._apply_sync_settings, volume, muted)
                if volume is not None:
                    self._log(f"同步音量设置为 {int(volume * 100)}%")
                if muted is not None:
                    self._log(f"同步静音状态: {'已静音' if muted else '未静音'}")
                self._log("设置同步完成并已锁定")
            except Exception as e:
                self._log(f"同步设置执行失败: {e}")
    
    def _apply_mute(self, mute: bool):
        """在线程中执行静音/取消静音"""
        try:
            self._log(f"[Thread] 开始执行{'静音' if mute else '取消静音'}操作...")
            
            # 先获取音频控制器
            audio = get_audio_controller()
            self._log(f"[Thread] 获取音频控制器成功")
            
            # 执行实际的静音/取消静音操作
            if mute:
                audio.mute()
                self._log(f"[Thread] 音频静音操作完成")
                
                # 禁用音量键
                get_input_lock().lock()
                self._log(f"[Thread] 音量键已禁用")
            else:
                audio.unmute()
                self._log(f"[Thread] 音频取消静音操作完成")
                
                # 启用音量键
                get_input_lock().unlock()
                self._log(f"[Thread] 音量键已启用")
            
            # 然后设置锁定（锁定会在后台持续监控）
            get_volume_lock().lock(mute=mute)
            self._log(f"[Thread] 音量锁定设置完成")
            
            # 立即发送状态更新给服务器
            self._send_status_update()
            
        except Exception as e:
            self._log(f"[Thread] 执行静音操作失败: {e}")
            import traceback
            self._log(f"[Thread] 异常详情: {traceback.format_exc()}")
            raise
    
    def _send_status_update(self):
        """发送状态更新给服务器"""
        try:
            audio = get_audio_controller()
            volume = audio.get_volume()
            muted = audio.is_muted()
            
            # 使用主事件循环发送消息
            if self.loop and self.writer:
                future = asyncio.run_coroutine_threadsafe(
                    self._send_volume_status(volume, muted),
                    self.loop
                )
                # 不等待结果，避免阻塞
        except Exception as e:
            self._log(f"发送状态更新失败: {e}")
    
    async def _send_volume_status(self, volume: float, muted: bool):
        """异步发送音量状态"""
        try:
            status_msg = Message(
                msg_type=MessageType.VOLUME_STATUS.value,
                data={"volume": volume, "muted": muted}
            )
            await self._send_message(status_msg)
            self._log(f"状态更新已发送: 音量={int(volume*100)}%, 静音={muted}")
        except Exception as e:
            self._log(f"发送音量状态失败: {e}")
    
    def _apply_volume(self, volume: float):
        """在线程中执行设置音量"""
        try:
            self._log(f"[Thread] 开始执行设置音量操作: {volume}")
            
            audio = get_audio_controller()
            
            # 如果音量大于0，同时取消静音
            if volume > 0:
                audio.unmute()
                self._log(f"[Thread] 音量大于0，已取消静音")
            
            audio.set_volume(volume)
            self._log(f"[Thread] 音频设置音量操作完成")
            
            # 锁定音量（如果音量>0，不锁定静音状态）
            if volume > 0:
                get_volume_lock().lock(volume=volume, mute=False)
            else:
                get_volume_lock().lock(volume=volume)
            self._log(f"[Thread] 音量锁定设置完成")
            
            # 立即发送状态更新给服务器
            self._send_status_update()
        except Exception as e:
            self._log(f"[Thread] 执行设置音量操作失败: {e}")
            import traceback
            self._log(f"[Thread] 异常详情: {traceback.format_exc()}")
            raise
    
    def _apply_sync_settings(self, volume: float, muted: bool):
        """在线程中执行同步设置"""
        try:
            self._log(f"[Thread] 开始执行同步设置: volume={volume}, muted={muted}")
            
            audio = get_audio_controller()
            
            # 如果音量大于0且服务器没有指定静音状态，自动取消静音
            if volume is not None and volume > 0 and muted is None:
                muted = False
                audio.unmute()
                self._log(f"[Thread] 音量大于0，自动取消静音")
            
            if muted is not None:
                if muted:
                    audio.mute()
                    self._log(f"[Thread] 音频静音操作完成")
                    
                    # 禁用音量键
                    get_input_lock().lock()
                    self._log(f"[Thread] 音量键已禁用")
                else:
                    audio.unmute()
                    self._log(f"[Thread] 音频取消静音操作完成")
                    
                    # 启用音量键
                    get_input_lock().unlock()
                    self._log(f"[Thread] 音量键已启用")
            
            if volume is not None:
                audio.set_volume(volume)
                self._log(f"[Thread] 音频设置音量操作完成")
            
            get_volume_lock().lock(volume=volume, mute=muted)
            self._log(f"[Thread] 音量锁定设置完成")
            
            # 立即发送状态更新给服务器
            self._send_status_update()
        except Exception as e:
            self._log(f"[Thread] 执行同步设置操作失败: {e}")
            import traceback
            self._log(f"[Thread] 异常详情: {traceback.format_exc()}")
            raise
    
    async def _heartbeat_loop(self):
        """心跳循环 - 使用独立任务发送，不受其他操作影响"""
        try:
            while self.running:
                await asyncio.sleep(HEARTBEAT_INTERVAL)
                
                if not self.running:
                    break
                
                # 使用 create_task 发送心跳，不阻塞主循环
                asyncio.create_task(self._send_heartbeat())
        except asyncio.CancelledError:
            pass
        except Exception as e:
            self._log(f"心跳循环出错: {e}")
    
    async def _send_heartbeat(self):
        """发送心跳 - 独立任务"""
        try:
            # 获取当前音量状态
            audio = get_audio_controller()
            volume = audio.get_master_volume()
            muted = audio.is_muted()
            
            # 发送心跳
            heartbeat_msg = Message(
                msg_type=MessageType.HEARTBEAT.value,
                data={"volume": volume, "muted": muted}
            )
            await self._send_message(heartbeat_msg)
        except Exception as e:
            self._log(f"发送心跳失败: {e}")
    
    def stop(self):
        """停止服务"""
        self.running = False
        if self.writer:
            self.writer.close()


def load_config():
    """加载配置文件 - 从 config.json 读取"""
    config_file = os.path.join(os.path.dirname(os.path.abspath(__file__)), "config.json")
    
    host = "127.0.0.1"
    port = DEFAULT_PORT
    
    if os.path.exists(config_file):
        try:
            import json
            with open(config_file, "r", encoding="utf-8") as f:
                config = json.load(f)
                host = config.get("server_host", host)
                port = config.get("server_port", port)
                print(f"[Config] 从配置文件读取: host={host}, port={port}")
        except Exception as e:
            print(f"[Config] 读取配置文件失败: {e}，使用默认值")
    else:
        print(f"[Config] 配置文件不存在: {config_file}，使用默认值")
    
    return host, port


async def main():
    """主函数"""
    host, port = load_config()
    
    service = StudentService(server_host=host, server_port=port)
    
    # 持续运行，自动重连
    while True:
        try:
            await service.connect()
        except KeyboardInterrupt:
            print("\n服务停止")
            break
        except Exception as e:
            print(f"服务异常: {e}")
            await asyncio.sleep(5)


if __name__ == "__main__":
    # 打印启动信息
    print("=" * 50)
    print("学生端服务启动")
    print(f"计算机名: {socket.gethostname()}")
    host, port = load_config()
    print(f"服务器: {host}:{port}")
    print("=" * 50)
    
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        print("\n服务已停止")
