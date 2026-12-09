"""
通信协议定义
"""
import json
from enum import Enum, auto
from dataclasses import dataclass, asdict
from typing import Optional


class MessageType(Enum):
    # 连接相关
    REGISTER = "register"           # 学生端注册
    REGISTER_ACK = "register_ack"   # 注册确认
    SYNC_SETTINGS = "sync_settings" # 同步设置
    HEARTBEAT = "heartbeat"         # 心跳
    HEARTBEAT_ACK = "heartbeat_ack" # 心跳确认
    
    # 控制命令
    MUTE = "mute"                   # 静音
    UNMUTE = "unmute"               # 取消静音
    SET_VOLUME = "set_volume"       # 设置音量
    GET_VOLUME = "get_volume"       # 获取音量
    VOLUME_STATUS = "volume_status" # 音量状态
    
    # 状态通知
    CLIENT_LIST = "client_list"     # 客户端列表
    DISCONNECT = "disconnect"       # 断开连接


@dataclass
class Message:
    msg_type: str
    data: dict
    client_id: Optional[str] = None
    
    def to_json(self) -> str:
        return json.dumps({
            "msg_type": self.msg_type,
            "data": self.data,
            "client_id": self.client_id
        }, ensure_ascii=False)
    
    @staticmethod
    def from_json(json_str: str) -> "Message":
        obj = json.loads(json_str)
        return Message(
            msg_type=obj["msg_type"],
            data=obj.get("data", {}),
            client_id=obj.get("client_id")
        )


# 默认端口
DEFAULT_PORT = 8888

# 心跳间隔（秒）
HEARTBEAT_INTERVAL = 3

# 超时时间（秒）- 增加超时时间以适应网络环境
TIMEOUT = 60
