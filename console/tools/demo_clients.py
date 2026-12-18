"""模拟学生机客户端（用于联调与界面演示）。

用法:
    python demo_clients.py            # 12 台模拟机器
    python demo_clients.py 30         # 30 台
"""
import asyncio
import json
import random
import socket
import sys

HOST = "127.0.0.1"
PORT = 8888
NAMES = [
    "A-01 高一(1)班", "A-02 高一(1)班", "A-03 高一(1)班", "A-04 高一(1)班",
    "A-05 高一(1)班", "A-06 高一(1)班", "B-01 高一(2)班", "B-02 高一(2)班",
    "B-03 高一(2)班", "B-04 高一(2)班", "C-01 机房三", "C-02 机房三",
    "C-03 机房三", "C-04 机房三", "D-01 机房四", "D-02 机房四",
    "D-03 机房四", "D-04 机房四", "E-01 备考室", "E-02 备考室",
]
SYS = ["Windows 10 10.0.19045", "Windows 11 10.0.22631", "Windows 7 6.1.7601"]


class FakeClient:
    def __init__(self, name, user):
        self.name = name
        self.user = user
        self.volume = round(random.uniform(0.2, 0.85), 2)
        self.muted = False
        self.locked = random.random() < 0.25
        self.device_disabled = False
        self.adjust_blocked = False
        self.writer = None
        # 演示"拦下外部改音量"的计数，让界面上的「干扰 N」有真实数据可看
        self.fights = 0

    async def run(self):
        while True:
            try:
                reader, writer = await asyncio.open_connection(HOST, PORT)
                self.writer = writer
                await self.send("register", {
                    "client_id": self.name,
                    "name": self.name,
                    "os": random.choice(SYS),
                    "user": self.user,
                    "version": "2.0.0",
                    "session": "interactive",
                    "volume": self.volume,
                    "muted": self.muted,
                    "locked": self.locked,
                    "device_disabled": self.device_disabled,
                    "adjust_blocked": self.adjust_blocked,
                    "device_admin": True,
                })
                await asyncio.gather(self.heartbeat(), self.read_loop(reader))
            except Exception:
                await asyncio.sleep(3)

    async def send(self, msg_type, data=None):
        if not self.writer:
            return
        line = json.dumps({"msg_type": msg_type, "data": data or {}}, ensure_ascii=False) + "\n"
        self.writer.write(line.encode("utf-8"))
        await self.writer.drain()

    async def heartbeat(self):
        while True:
            await asyncio.sleep(3)
            await self.send("heartbeat", {
                "volume": self.volume, "muted": self.muted,
                "locked": self.locked, "keys_blocked": self.locked,
                # 模拟客户端不发设备值的话，界面会误报"设备 0%"冲突
                "device_volume": self.volume, "device_muted": self.muted,
                "mute_fallback": False, "fights": self.fights,
                "device_disabled": self.device_disabled,
                "adjust_blocked": self.adjust_blocked,
                "device_admin": True,
                "device_error": "",
            })

    async def read_loop(self, stream):
        while True:
            raw = await stream.readline()
            if not raw:
                return
            msg = json.loads(raw.decode("utf-8"))
            t = msg.get("msg_type")
            data = msg.get("data", {})
            if t == "mute":
                self.muted, self.locked = True, True
            elif t == "unmute":
                self.muted, self.locked = False, True
            elif t == "set_volume":
                self.volume = float(data.get("volume", 0.5))
                self.muted = self.volume <= 0.005
                self.locked = True
            elif t == "sync_settings":
                if data.get("volume") is not None:
                    self.volume = float(data["volume"])
                if data.get("muted") is not None:
                    self.muted = bool(data["muted"])
                if data.get("locked") is not None:
                    self.locked = bool(data["locked"])
            elif t == "lock":
                self.locked = True
            elif t == "unlock":
                if not self.adjust_blocked:
                    self.locked = False
            elif t == "disable_audio":
                self.device_disabled = True
            elif t == "enable_audio":
                self.device_disabled = False
            elif t == "block_adjust":
                self.adjust_blocked = True
                self.locked = True
            elif t == "unblock_adjust":
                self.adjust_blocked = False
            await self.send("volume_status", {
                "volume": self.volume, "muted": self.muted, "locked": self.locked,
                "device_volume": self.volume, "device_muted": self.muted,
                "device_disabled": self.device_disabled,
                "adjust_blocked": self.adjust_blocked,
                "device_admin": True,
                "device_error": "",
            })


async def main(count):
    clients = []
    for i in range(count):
        name = NAMES[i % len(NAMES)]
        if i >= len(NAMES):
            name = f"{name}-{i}"
        c = FakeClient(name, random.choice(["student", "admin", "teacher01"]))
        if i == 0:
            # 第一台固定成"静音 + 锁定 + 被学生改过 2 次"，用来展示干扰计数
            c.muted, c.locked, c.fights, c.volume = True, True, 2, 0.55
        elif i == 1:
            # 第二台：锁定但未静音，也被改过 5 次
            c.locked, c.fights = True, 5
        elif i == 2:
            # 第三台：演示「禁用声卡」
            c.device_disabled, c.locked = True, True
        elif i == 3:
            # 第四台：演示「禁止调节」
            c.adjust_blocked, c.locked = True, True
        clients.append(c)
    await asyncio.gather(*(c.run() for c in clients))


if __name__ == "__main__":
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 12
    if len(sys.argv) > 2:
        PORT = int(sys.argv[2])
    print(f"模拟 {n} 台学生机连接 {HOST}:{PORT}")
    try:
        asyncio.run(main(n))
    except KeyboardInterrupt:
        print("已停止")
