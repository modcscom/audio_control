"""
教师端服务器 - 服务模式（无GUI，作为Windows服务运行）
"""
import asyncio
import sys
import os
import logging
import time
from datetime import datetime
from typing import Dict

# 添加父目录到路径
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from common.protocol import Message, MessageType, DEFAULT_PORT, HEARTBEAT_INTERVAL, TIMEOUT

# 设置日志
log_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "logs")
os.makedirs(log_dir, exist_ok=True)

logging.basicConfig(
    level=logging.INFO,
    format='%(asctime)s [%(levelname)s] %(message)s',
    handlers=[
        logging.FileHandler(os.path.join(log_dir, "teacher_service.log"), encoding='utf-8'),
        logging.StreamHandler()
    ]
)
logger = logging.getLogger(__name__)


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


class TeacherServerService:
    """教师端服务器 - 服务模式"""
    
    def __init__(self):
        self.clients: Dict[str, ClientInfo] = {}
        self.server = None
        self.running = False
        self.loop = None
        # 保存全局设置状态
        self.global_settings = {
            "volume": None,
            "muted": None
        }
    
    async def start(self, host: str = "0.0.0.0", port: int = DEFAULT_PORT):
        """启动服务器"""
        self.running = True
        self.loop = asyncio.get_running_loop()
        self.server = await asyncio.start_server(
            self._handle_client, host, port
        )
        addr = self.server.sockets[0].getsockname()
        logger.info(f"服务器已启动，监听地址: {addr[0]}:{addr[1]}")
        
        async with self.server:
            await self.server.serve_forever()
    
    async def _handle_client(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter):
        """处理客户端连接"""
        addr = writer.get_extra_info('peername')
        logger.info(f"新的客户端连接: {addr}")
        
        client_info = None
        
        try:
            while self.running:
                try:
                    data = await asyncio.wait_for(
                        reader.readline(),
                        timeout=TIMEOUT
                    )
                    
                    if not data:
                        break
                    
                    message = Message.from_json(data.decode().strip())
                    client_info = await self._process_message(message, writer, addr, client_info)
                    
                    if client_info:
                        client_info.last_heartbeat = datetime.now()
                    
                except asyncio.TimeoutError:
                    if client_info:
                        logger.info(f"客户端 [{client_info.name}] 心跳超时")
                    break
                except Exception as e:
                    logger.error(f"处理消息时出错: {e}")
                    break
        
        except Exception as e:
            logger.error(f"处理客户端连接时出错: {e}")
        
        finally:
            if client_info and client_info.client_id in self.clients:
                del self.clients[client_info.client_id]
                logger.info(f"客户端断开连接: {client_info.name}")
            
            try:
                writer.close()
                await writer.wait_closed()
            except:
                pass
    
    async def _process_message(self, message: Message, writer: asyncio.StreamWriter, 
                               addr: tuple, client_info: ClientInfo) -> ClientInfo:
        """处理消息"""
        if message.msg_type == MessageType.REGISTER.value:
            client_id = message.data.get("client_id", str(addr))
            name = message.data.get("name", f"未知-{addr[0]}")
            
            client_info = ClientInfo(client_id, name, addr)
            client_info.writer = writer
            self.clients[client_id] = client_info
            
            ack = Message(
                msg_type=MessageType.REGISTER_ACK.value,
                data={"status": "ok", "message": "注册成功"}
            )
            await self._send_message(writer, ack)
            await self._sync_settings_to_client(writer)
            
            logger.info(f"客户端注册成功: {name} ({client_id})")
        
        elif message.msg_type == MessageType.HEARTBEAT.value:
            ack = Message(
                msg_type=MessageType.HEARTBEAT_ACK.value,
                data={}
            )
            await self._send_message(writer, ack)
        
        elif message.msg_type == MessageType.VOLUME_STATUS.value:
            if client_info:
                client_info.volume = message.data.get("volume", 0)
                client_info.muted = message.data.get("muted", False)
        
        return client_info
    
    async def _send_message(self, writer: asyncio.StreamWriter, message: Message):
        """发送消息"""
        try:
            data = message.to_json() + "\n"
            writer.write(data.encode())
            await writer.drain()
        except Exception as e:
            logger.error(f"发送消息失败: {e}")
    
    async def send_command(self, client_id: str, msg_type: str, data: dict):
        """发送命令到指定客户端"""
        if client_id not in self.clients:
            return False
        
        client = self.clients[client_id]
        if not client.writer:
            return False
        
        message = Message(
            msg_type=msg_type,
            data=data,
            client_id=client_id
        )
        
        try:
            await self._send_message(client.writer, message)
            return True
        except Exception as e:
            logger.error(f"发送命令失败: {e}")
            return False
    
    async def broadcast_command(self, msg_type: str, data: dict):
        """广播命令到所有客户端"""
        if msg_type == MessageType.MUTE.value:
            self.global_settings["muted"] = True
        elif msg_type == MessageType.UNMUTE.value:
            self.global_settings["muted"] = False
        elif msg_type == MessageType.SET_VOLUME.value:
            self.global_settings["volume"] = data.get("volume")
        
        tasks = []
        for client_id in self.clients:
            tasks.append(self.send_command(client_id, msg_type, data))
        
        if tasks:
            await asyncio.gather(*tasks, return_exceptions=True)
    
    async def _sync_settings_to_client(self, writer: asyncio.StreamWriter):
        """同步全局设置到指定客户端"""
        settings_to_sync = {}
        
        if self.global_settings["volume"] is not None:
            settings_to_sync["volume"] = self.global_settings["volume"]
        
        if self.global_settings["muted"] is not None:
            settings_to_sync["muted"] = self.global_settings["muted"]
        
        if settings_to_sync:
            sync_msg = Message(
                msg_type=MessageType.SYNC_SETTINGS.value,
                data=settings_to_sync
            )
            await self._send_message(writer, sync_msg)
            logger.info(f"已同步设置到客户端: {settings_to_sync}")
    
    def stop(self):
        """停止服务器"""
        self.running = False
        if self.server:
            self.server.close()
        logger.info("服务器已停止")


def main():
    """主函数"""
    logger.info("=" * 50)
    logger.info("声卡远程控制系统 - 教师端服务启动")
    logger.info("=" * 50)
    
    server = TeacherServerService()
    
    try:
        asyncio.run(server.start())
    except KeyboardInterrupt:
        logger.info("收到停止信号")
        server.stop()
    except Exception as e:
        logger.error(f"服务器运行错误: {e}")
        raise


if __name__ == "__main__":
    main()
