"""
机房音量控制 - 教师端常驻服务

结构：
  * 8888 端口 TCP 服务：与客户端（ac_client.exe / 旧版 Python 客户端）保持长连接
  * 8080 端口 HTTP 服务：提供 Web 管理控制台与 SSE 实时推送

设计要点：
  * Web 只是"遥控器"，真正的常驻逻辑在本进程里。浏览器关掉不影响控制，
    客户端自身也会在本地持续锁定音量，断网后仍然生效。
  * 新客户端上线时自动下发当前策略（音量/静音/锁定），所以重装或重启也不会"漏掉"。
  * 管理控制台必须登录（PBKDF2 密码 + 会话 Cookie），所有 /api 接口都校验会话。
  * 零第三方依赖，直接 python console_server.py 即可运行。

用法：
  python console_server.py [--host 0.0.0.0] [--client-port 8888] [--web-port 8080]
  python console_server.py --set-password 新密码        # 忘记密码时重置
"""
from __future__ import annotations

import argparse
import asyncio
import base64
import hashlib
import hmac
import json
import mimetypes
import os
import secrets
import socket
import sys
import time
from collections import deque
from datetime import datetime
from typing import Any, Dict, List, Optional, Tuple
from urllib.parse import parse_qs, urlparse

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
WEB_DIR = os.path.join(BASE_DIR, "web")
SETTINGS_FILE = os.path.join(BASE_DIR, "settings.json")
LOG_FILE = os.path.join(BASE_DIR, "console.log")
VERSION = "2.5.1"

SESSION_COOKIE = "ac_session"
SESSION_TTL = 12 * 3600          # 12 小时
LOGIN_MAX_FAILS = 8              # 5 分钟内允许的失败次数
LOGIN_WINDOW = 300


def _local_ip() -> str:
    try:
        return socket.gethostbyname(socket.gethostname())
    except OSError:
        return "127.0.0.1"


def emit(line: str) -> None:
    """输出到控制台和日志文件（pythonw / 服务方式下无控制台也不报错）。"""
    if sys.stdout is not None:
        try:
            print(line, flush=True)
        except Exception:
            pass
    try:
        if os.path.exists(LOG_FILE) and os.path.getsize(LOG_FILE) > 2 * 1024 * 1024:
            os.replace(LOG_FILE, LOG_FILE + ".1")
        with open(LOG_FILE, "a", encoding="utf-8") as f:
            f.write(line + "\n")
    except Exception:
        pass


# ---------------------------------------------------------------------------
# 工具
# ---------------------------------------------------------------------------

def now_iso() -> str:
    return datetime.now().strftime("%Y-%m-%d %H:%M:%S")


def log_json(obj: Any) -> bytes:
    return (json.dumps(obj, ensure_ascii=False) + "\n").encode("utf-8")


def clamp01(v: Any) -> float:
    try:
        f = float(v)
    except (TypeError, ValueError):
        return 0.0
    if f != f:          # NaN
        return 0.0
    return max(0.0, min(1.0, f))


# ---------------------------------------------------------------------------
# 鉴权：PBKDF2-HMAC-SHA256 + 内存会话
# ---------------------------------------------------------------------------

class Auth:
    def __init__(self) -> None:
        self.user = "admin"
        self.salt = secrets.token_bytes(16)
        self.pwd_hash = b""
        self.iterations = 120_000
        self.is_default = True
        self.sessions: Dict[str, float] = {}
        self.fails: Dict[str, List[float]] = {}
        self.set_password("admin123", is_default=True)

    # ---- 派生 / 校验 ----
    def _derive(self, pwd: str, salt: Optional[bytes] = None) -> bytes:
        return hashlib.pbkdf2_hmac("sha256", pwd.encode("utf-8"),
                                   salt if salt is not None else self.salt,
                                   self.iterations)

    def set_password(self, pwd: str, user: Optional[str] = None, is_default: bool = False) -> None:
        self.salt = secrets.token_bytes(16)
        self.pwd_hash = self._derive(pwd)
        if user:
            self.user = user
        self.is_default = is_default

    def verify(self, user: str, pwd: str) -> bool:
        if not isinstance(pwd, str) or not pwd:
            return False
        candidate = self._derive(pwd)
        user_ok = hmac.compare_digest((user or "").encode("utf-8"), self.user.encode("utf-8"))
        return hmac.compare_digest(candidate, self.pwd_hash) and user_ok

    # ---- 会话 ----
    def new_session(self) -> str:
        token = secrets.token_urlsafe(32)
        now = time.time()
        # 顺手清理过期会话
        for t in [t for t, exp in self.sessions.items() if exp < now]:
            self.sessions.pop(t, None)
        self.sessions[token] = now + SESSION_TTL
        return token

    def valid(self, token: Optional[str]) -> bool:
        if not token:
            return False
        exp = self.sessions.get(token)
        if not exp:
            return False
        if exp < time.time():
            self.sessions.pop(token, None)
            return False
        return True

    def revoke(self, token: Optional[str]) -> None:
        if token:
            self.sessions.pop(token, None)

    def revoke_all(self) -> None:
        self.sessions.clear()

    # ---- 登录限流 ----
    def rate_limited(self, ip: str) -> bool:
        now = time.time()
        arr = [t for t in self.fails.get(ip, []) if now - t < LOGIN_WINDOW]
        self.fails[ip] = arr
        return len(arr) >= LOGIN_MAX_FAILS

    def note_fail(self, ip: str) -> None:
        self.fails.setdefault(ip, []).append(time.time())

    def reset_fail(self, ip: str) -> None:
        self.fails.pop(ip, None)

    # ---- 持久化 ----
    def to_dict(self) -> Dict[str, Any]:
        return {
            "user": self.user,
            "salt": base64.b64encode(self.salt).decode("ascii"),
            "hash": base64.b64encode(self.pwd_hash).decode("ascii"),
            "iterations": self.iterations,
            "default": self.is_default,
        }

    def load(self, data: Dict[str, Any]) -> None:
        try:
            self.user = str(data.get("user") or "admin")
            self.salt = base64.b64decode(data.get("salt") or "")
            self.pwd_hash = base64.b64decode(data.get("hash") or "")
            self.iterations = int(data.get("iterations") or 120_000)
            self.is_default = bool(data.get("default", False))
            if not self.salt or not self.pwd_hash:
                raise ValueError("empty credentials")
        except Exception:
            self.set_password("admin123")
            self.is_default = True


# ---------------------------------------------------------------------------
# 客户端会话
# ---------------------------------------------------------------------------

class ClientSession:
    def __init__(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter, ip: str):
        self.reader = reader
        self.writer = writer
        self.ip = ip
        peer = writer.get_extra_info("peername")
        self.port = peer[1] if peer else 0
        self.client_id: str = ""
        self.name: str = ""
        self.os: str = ""
        self.user: str = ""
        self.version: str = ""
        self.session: str = ""
        self.win_session: int = -1
        self.volume: float = 0.0
        self.muted: bool = False
        self.locked: bool = False
        self.keys_blocked: bool = False
        self.fights: int = 0
        # 设备真实值：用于诊断"目标 55% 但设备 0%"这类第三方软件抢音量的问题
        self.device_volume: float = 0.0
        self.device_muted: bool = False
        self.mute_fallback: bool = False
        # v2.4：禁用声卡（真正禁用播放设备）/ 禁止调节（强制锁定 + 关面板 + 拦键）
        self.device_disabled: bool = False
        self.adjust_blocked: bool = False
        self.device_admin: bool = True
        self.device_error: str = ""
        self.connected_at: float = time.time()
        self.last_seen: float = time.time()
        self.send_lock = asyncio.Lock()

    def to_dict(self) -> Dict[str, Any]:
        return {
            "id": self.client_id or self.ip,
            "name": self.name or self.ip,
            "ip": self.ip,
            "port": self.port,
            "os": self.os,
            "user": self.user,
            "version": self.version,
            "session": self.session,
            "win_session": self.win_session,
            "volume": round(self.volume, 4),
            "muted": self.muted,
            "locked": self.locked,
            "keys_blocked": self.keys_blocked,
            "fights": self.fights,
            "device_volume": round(self.device_volume, 4),
            "device_muted": self.device_muted,
            "mute_fallback": self.mute_fallback,
            "device_disabled": self.device_disabled,
            "adjust_blocked": self.adjust_blocked,
            "device_admin": self.device_admin,
            "device_error": self.device_error,
            "connected_at": self.connected_at,
            "last_seen": self.last_seen,
            "online_seconds": int(time.time() - self.connected_at),
        }


# ---------------------------------------------------------------------------
# 核心 Hub：客户端 + Web 订阅 + 策略 + 日志
# ---------------------------------------------------------------------------

class Hub:
    def __init__(self) -> None:
        self.clients: Dict[str, ClientSession] = {}
        self.subscribers: List[asyncio.Queue] = []
        self.logs: deque = deque(maxlen=600)
        self.recent: deque = deque(maxlen=40)
        self.policy: Dict[str, Any] = {
            "volume": None, "muted": None, "locked": None,
            "device_disabled": None, "adjust_blocked": None,
        }
        self.options: Dict[str, Any] = {"auto_sync": True, "block_keys": True}
        self.auth = Auth()
        self.started_at = time.time()
        self.client_port = 8888
        self.web_port = 8080
        self.host = "0.0.0.0"
        self.local_ip = "127.0.0.1"
        self._notify_handle: Optional[asyncio.TimerHandle] = None
        self._notify_dirty: bool = False
        self._notify_delay: float = 0.15
        # 同名重复注册告警限流：同一 client_id 每 5 秒最多记一条，避免多实例互顶时刷屏
        self._dup_log_at: Dict[str, float] = {}
        self._load_settings()

    # ---- 设置持久化 ----
    def _load_settings(self) -> None:
        try:
            with open(SETTINGS_FILE, "r", encoding="utf-8") as f:
                data = json.load(f)
            policy = data.get("policy", {})
            for k in ("volume", "muted", "locked", "device_disabled", "adjust_blocked"):
                if k in policy:
                    self.policy[k] = policy[k]
            options = data.get("options", {})
            for k in ("auto_sync", "block_keys"):
                if k in options:
                    self.options[k] = bool(options[k])
            if isinstance(data.get("auth"), dict):
                self.auth.load(data["auth"])
            self.client_port = int(data.get("client_port", self.client_port))
            self.web_port = int(data.get("web_port", self.web_port))

            # 旧版本可能在静音时把音量一并存成了 0，形成"静音 + 0%"的自相矛盾状态。
            # 直接下发会让客户端变成"静音且音量 0"，一取消静音就是无声。
            # 这里把音量清空，让客户端保留它自己的值。
            if self.policy.get("muted") and (self.policy.get("volume") or 0) <= 0.005:
                self.policy["volume"] = None
                self.add_log("warn", "检测到“静音 + 音量 0%”的矛盾策略，已清空音量值（保留客户端原音量）")
        except FileNotFoundError:
            pass
        except Exception as exc:  # 配置损坏时回退默认值
            self.add_log("warn", f"读取 settings.json 失败: {exc}")

    def save_settings(self) -> None:
        data = {
            "policy": self.policy,
            "options": self.options,
            "auth": self.auth.to_dict(),
            "client_port": self.client_port,
            "web_port": self.web_port,
        }
        tmp = SETTINGS_FILE + ".tmp"
        try:
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(data, f, ensure_ascii=False, indent=2)
            os.replace(tmp, SETTINGS_FILE)
        except Exception as exc:
            self.add_log("error", f"保存设置失败: {exc}")

    # ---- 日志 ----
    def add_log(self, level: str, message: str) -> None:
        item = {"time": now_iso(), "level": level, "message": message}
        self.logs.append(item)
        emit(f"[{item['time']}] [{level.upper():5}] {message}")
        self.broadcast({"type": "log", "data": item})

    # ---- SSE ----
    def subscribe(self) -> asyncio.Queue:
        q: asyncio.Queue = asyncio.Queue(maxsize=256)
        self.subscribers.append(q)
        return q

    def unsubscribe(self, q: asyncio.Queue) -> None:
        if q in self.subscribers:
            self.subscribers.remove(q)

    def broadcast(self, payload: Dict[str, Any]) -> None:
        # 浏览器/网络慢导致队列满时，丢最旧的一条再放新消息，而不是把订阅者
        # 悄悄摘掉——旧逻辑摘掉后 SSE 连接还开着但再也不推数据，页面看着像"卡死"。
        for q in list(self.subscribers):
            try:
                q.put_nowait(payload)
            except asyncio.QueueFull:
                try:
                    q.get_nowait()
                    q.put_nowait(payload)
                except Exception:
                    pass

    # ---- 状态快照 ----
    def snapshot(self) -> Dict[str, Any]:
        clients = [c.to_dict() for c in self.clients.values()]
        clients.sort(key=lambda c: (c["name"] or "").lower())
        muted = sum(1 for c in clients if c["muted"])
        locked = sum(1 for c in clients if c["locked"])
        volumes = [c["volume"] for c in clients if not c["muted"]]
        avg = sum(volumes) / len(volumes) if volumes else 0.0
        return {
            "version": VERSION,
            "server": {
                "uptime": int(time.time() - self.started_at),
                "client_port": self.client_port,
                "web_port": self.web_port,
                "host": self.host,
                "address": self.local_ip,
            },
            "stats": {
                "online": len(clients),
                "muted": muted,
                "locked": locked,
                "device_disabled": sum(1 for c in clients if c["device_disabled"]),
                "adjust_blocked": sum(1 for c in clients if c["adjust_blocked"]),
                "normal": len(clients) - muted,
                "avg_volume": round(avg, 4),
            },
            "policy": self.policy,
            "options": self.options,
            "account": {"user": self.auth.user, "default_password": self.auth.is_default},
            "clients": clients,
            "recent": list(self.recent),
        }

    def notify_state(self, delay: float = 0.15) -> None:
        """节流广播状态快照。

        旧实现每次调用都会 cancel 掉上一个定时器再重排；50 台客户端每 3 秒
        心跳一次（平均 60ms 一条），定时器永远等不到 0.3 秒，状态推送被饿死。
        现在已有定时器时只标记 dirty，到点统一发一次；更短的延迟（如指令下发）
        会提前触发，发完后若期间又有变化再补发一次。
        """
        try:
            loop = asyncio.get_running_loop()
        except RuntimeError:
            loop = asyncio.get_event_loop()
        if self._notify_handle is None:
            self._notify_delay = delay
            self._notify_dirty = False
            self._notify_handle = loop.call_later(delay, self._fire_notify)
        else:
            self._notify_dirty = True
            if delay < self._notify_delay:
                self._notify_handle.cancel()
                self._notify_delay = delay
                self._notify_handle = loop.call_later(delay, self._fire_notify)

    def _fire_notify(self) -> None:
        self._notify_handle = None
        self.broadcast({"type": "state", "data": self.snapshot()})
        if self._notify_dirty:
            self._notify_dirty = False
            self._notify_handle = asyncio.get_running_loop().call_later(
                max(self._notify_delay, 0.4), self._fire_notify)

    # ---- 下发指令 ----
    async def send(self, client: ClientSession, msg_type: str, data: Optional[dict] = None) -> bool:
        msg = {"msg_type": msg_type, "data": data or {}, "client_id": client.client_id}
        try:
            async with client.send_lock:
                client.writer.write(log_json(msg))
                await asyncio.wait_for(client.writer.drain(), timeout=5)
            return True
        except Exception as exc:
            self.add_log("warn", f"下发 {msg_type} 到 {client.name or client.ip} 失败: {exc}")
            return False

    def has_defaults(self) -> bool:
        return any(self.policy.get(k) is not None
                   for k in ("volume", "muted", "locked", "device_disabled", "adjust_blocked"))

    async def apply_policy(self, client: ClientSession, force: bool = False) -> bool:
        """把服务器默认策略下发给单个客户端（新机器上线 / 手动"保存并下发"）。

        默认策略包含：音量 / 静音 / 锁定 / 禁用声卡 / 禁止调节。
        """
        if not force and not self.options.get("auto_sync", True):
            return False
        p = self.policy
        ok_all = True
        sent = False

        if any(p.get(k) is not None for k in ("volume", "muted", "locked")):
            data: Dict[str, Any] = {}
            if p.get("volume") is not None:
                data["volume"] = p["volume"]
            if p.get("muted") is not None:
                data["muted"] = p["muted"]
            if p.get("locked") is not None:
                data["locked"] = p["locked"]
            data["block_keys"] = bool(self.options.get("block_keys", True))
            ok = await self.send(client, "sync_settings", data)
            ok_all = ok_all and ok
            sent = True
            if ok:
                if p.get("volume") is not None:
                    client.volume = clamp01(p["volume"])
                if p.get("muted") is not None:
                    client.muted = bool(p["muted"])
                if p.get("locked") is not None:
                    client.locked = bool(p["locked"])

        if p.get("adjust_blocked") is not None:
            sent = True
            if p.get("adjust_blocked") is True:
                if not client.adjust_blocked:
                    ok = await self.send(client, "block_adjust")
                    ok_all = ok_all and ok
                    if ok:
                        client.adjust_blocked = True
                        client.locked = True
            elif client.adjust_blocked:
                ok = await self.send(client, "unblock_adjust")
                ok_all = ok_all and ok
                if ok:
                    client.adjust_blocked = False

        if p.get("device_disabled") is not None:
            sent = True
            if p.get("device_disabled") is True:
                if not client.device_disabled:
                    ok = await self.send(client, "disable_audio")
                    ok_all = ok_all and ok
                    if ok:
                        client.device_disabled = True
                        client.device_error = ""
            elif client.device_disabled:
                ok = await self.send(client, "enable_audio")
                ok_all = ok_all and ok
                if ok:
                    client.device_disabled = False
                    client.device_error = ""

        return sent and ok_all

    async def command(self, action: str, ids: List[str], volume: Optional[float] = None) -> Dict[str, Any]:
        targets = [c for c in self.clients.values() if not ids or c.client_id in ids or c.ip in ids]
        if not targets:
            return {"ok": False, "sent": 0, "failed": 0, "message": "没有匹配的在线机器"}

        v = clamp01(volume if volume is not None else 0.0)

        async def one(c: ClientSession) -> bool:
            if action == "mute":
                ok = await self.send(c, "mute")
                c.muted, c.locked = True, True
            elif action == "unmute":
                ok = await self.send(c, "unmute")
                c.muted, c.locked = False, True
            elif action == "set_volume":
                ok = await self.send(c, "set_volume", {"volume": v})
                c.volume = v
                c.locked = True
                # 音量命令不再隐式清除静音，静音由指令显式控制
            elif action == "lock":
                ok = await self.send(c, "lock")
                c.locked = True
            elif action == "unlock":
                ok = await self.send(c, "unlock")
                c.locked = False
            elif action == "disable_audio":
                ok = await self.send(c, "disable_audio")
                c.device_disabled = True
                c.device_error = ""
            elif action == "enable_audio":
                ok = await self.send(c, "enable_audio")
                c.device_disabled = False
                c.device_error = ""
            elif action == "block_adjust":
                ok = await self.send(c, "block_adjust")
                c.adjust_blocked = True
                c.locked = True
            elif action == "unblock_adjust":
                ok = await self.send(c, "unblock_adjust")
                c.adjust_blocked = False
            elif action == "sync":
                ok = await self.apply_policy(c, force=True)
            else:
                ok = False
            return ok

        results = await asyncio.gather(*(one(c) for c in targets), return_exceptions=True)
        sent = sum(1 for r in results if r is True)

        # 记录策略（新机器上线时套用）
        if action == "mute":
            self.policy["muted"] = True
            self.policy["locked"] = True
        elif action == "unmute":
            self.policy["muted"] = False
            self.policy["locked"] = True
        elif action == "set_volume":
            self.policy["volume"] = v
            self.policy["locked"] = True
        elif action == "lock":
            self.policy["locked"] = True
        elif action == "unlock":
            self.policy["locked"] = False
        elif action == "disable_audio":
            self.policy["device_disabled"] = True
        elif action == "enable_audio":
            self.policy["device_disabled"] = False
        elif action == "block_adjust":
            self.policy["adjust_blocked"] = True
            self.policy["locked"] = True
        elif action == "unblock_adjust":
            self.policy["adjust_blocked"] = False
        self.save_settings()

        label = {
            "mute": "静音", "unmute": "取消静音",
            "set_volume": f"设置音量 {int(v * 100)}%",
            "lock": "锁定音量", "unlock": "解除锁定", "sync": "同步策略",
            "disable_audio": "禁用声卡", "enable_audio": "恢复声卡",
            "block_adjust": "禁止调节音量", "unblock_adjust": "恢复调节音量",
        }.get(action, action)
        self.add_log("info", f"{label} → {sent}/{len(targets)} 台成功")
        self.notify_state(0.02)
        return {"ok": sent > 0, "sent": sent, "failed": len(targets) - sent}

    def remember_disconnect(self, client: ClientSession) -> None:
        self.recent.appendleft({
            "name": client.name or client.ip,
            "ip": client.ip,
            "at": now_iso(),
        })


# ---------------------------------------------------------------------------
# TCP：客户端协议（行分隔 JSON）
# ---------------------------------------------------------------------------

async def handle_client(hub: Hub, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
    peer = writer.get_extra_info("peername") or ("0.0.0.0", 0)
    ip = peer[0]
    session = ClientSession(reader, writer, ip)
    hub.add_log("info", f"新的连接来自 {ip}")
    registered = False

    try:
        while True:
            try:
                raw = await asyncio.wait_for(reader.readline(), timeout=90)
            except asyncio.TimeoutError:
                hub.add_log("warn", f"{session.name or ip} 心跳超时，断开连接")
                break
            if not raw:
                break

            try:
                msg = json.loads(raw.decode("utf-8", "ignore").strip())
            except json.JSONDecodeError:
                hub.add_log("warn", f"收到无法解析的数据（来自 {ip}）")
                continue

            msg_type = msg.get("msg_type", "")
            data = msg.get("data", {}) or {}
            session.last_seen = time.time()

            if msg_type == "register":
                session.client_id = str(data.get("client_id") or ip)
                session.name = str(data.get("name") or session.client_id)
                session.os = str(data.get("os") or "")
                session.user = str(data.get("user") or "")
                session.version = str(data.get("version") or "")
                session.session = str(data.get("session") or "")
                try:
                    session.win_session = int(data.get("win_session", -1))
                except (TypeError, ValueError):
                    session.win_session = -1
                if "volume" in data:
                    session.volume = clamp01(data.get("volume"))
                if "muted" in data:
                    session.muted = bool(data.get("muted"))
                for k in ("device_disabled", "adjust_blocked"):
                    if k in data:
                        setattr(session, k, bool(data.get(k)))
                if "device_admin" in data:
                    session.device_admin = bool(data.get("device_admin"))
                if "device_error" in data:
                    session.device_error = str(data.get("device_error") or "")

                # 同名机器重连：顶掉旧连接
                old = hub.clients.get(session.client_id)
                if old and old is not session:
                    same_ip = (old.ip == ip)
                    now = time.time()
                    if now - hub._dup_log_at.get(session.client_id, 0.0) >= 5.0:
                        hub._dup_log_at[session.client_id] = now

                        def _sess_desc(s: ClientSession) -> str:
                            ss = f"Session {s.win_session}" if s.win_session >= 0 else "Session ?"
                            return f"{ss}，v{s.version or '?'}，{s.user or '?'}"

                        if same_ip:
                            hub.add_log("warn",
                                        f"同一台机器（{ip}）有多个客户端在同时连接：{session.client_id} "
                                        f"新连接（{_sess_desc(session)}）顶掉了旧连接（{_sess_desc(old)}）。"
                                        f"不需要旧版本也会出现：最常见是同一台机器有多个登录会话"
                                        f"（本地控制台 + 远程桌面/切换用户），每个会话各跑一个客户端；"
                                        f"如果两个 Session 号相同，则可能是旧版 Windows 服务"
                                        f"（AudioClientSvc / AudioControlStudent）或手工启动的实例。"
                                        f"在该机以管理员运行 diagnose.bat 可列出所有实例与服务")
                        else:
                            hub.add_log("warn",
                                        f"两台机器使用了相同的计算机名：{session.client_id}（{ip}，{_sess_desc(session)}）"
                                        f"顶掉了 {old.ip}（{_sess_desc(old)}）的连接。请把其中一台改名，"
                                        f"否则教师端会看到音量在两组值之间来回跳")
                    try:
                        old.writer.close()
                    except Exception:
                        pass

                hub.clients[session.client_id] = session
                registered = True
                await hub.send(session, "register_ack", {"status": "ok", "message": "注册成功"})
                hub.add_log("info", f"机器上线: {session.name} ({ip}) {session.os}")

                # 新客户端自动套用当前默认策略（音量/静音/锁定/禁用声卡/禁止调节）
                if hub.has_defaults():
                    await hub.apply_policy(session)
                hub.notify_state(0.05)

            elif msg_type == "heartbeat":
                _apply_reported(hub, session, data)
                await hub.send(session, "heartbeat_ack", {})
                hub.notify_state(0.8)

            elif msg_type == "volume_status":
                _apply_reported(hub, session, data)
                hub.notify_state(0.2)

    except (ConnectionResetError, ConnectionAbortedError, BrokenPipeError):
        pass
    except Exception as exc:
        hub.add_log("error", f"处理 {ip} 连接出错: {exc}")
    finally:
        if registered and hub.clients.get(session.client_id) is session:
            del hub.clients[session.client_id]
            hub.remember_disconnect(session)
            hub.add_log("info", f"机器离线: {session.name} ({ip})")
            hub.notify_state(0.05)
        try:
            writer.close()
            await writer.wait_closed()
        except Exception:
            pass


def _apply_reported(hub: Hub, session: ClientSession, data: Dict[str, Any]) -> None:
    """更新客户端回报的状态。

    兼容旧版客户端：部分声卡在静音时把音量报成 0，会让界面从 55% 跳到 0%。
    这里用服务器策略兜底，保证教师端看到的数值稳定。
    """
    if "volume" in data:
        session.volume = clamp01(data.get("volume"))
    if "muted" in data:
        session.muted = bool(data.get("muted"))
    if "locked" in data:
        session.locked = bool(data.get("locked"))
    if "keys_blocked" in data:
        session.keys_blocked = bool(data.get("keys_blocked"))
    if "fights" in data:
        try:
            new_fights = int(data.get("fights") or 0)
        except (TypeError, ValueError):
            new_fights = 0
        # 客户端每纠正一次外部改动就 +1：这里落进日志，教师能直接看到
        # "DNSB01 的音量被改动了 N 次，已自动拉回"，而不是界面上什么都没发生。
        if new_fights > session.fights:
            now = time.time()
            if now - getattr(session, "_fight_log_at", 0.0) >= 8:
                base = getattr(session, "_fight_logged", session.fights)
                session._fight_log_at = now            # type: ignore[attr-defined]
                session._fight_logged = new_fights     # type: ignore[attr-defined]
                policy_pct = int(round(clamp01(session.volume) * 100))
                hub.add_log(
                    "warn",
                    f"{session.name or session.ip} 音量被外部改动 {new_fights - base} 次，"
                    f"已自动拉回 {policy_pct}%",
                )
        session.fights = new_fights
    if "device_volume" in data:
        session.device_volume = clamp01(data.get("device_volume"))
    if "device_muted" in data:
        session.device_muted = bool(data.get("device_muted"))
    if "mute_fallback" in data:
        session.mute_fallback = bool(data.get("mute_fallback"))
    if "device_disabled" in data:
        session.device_disabled = bool(data.get("device_disabled"))
    if "adjust_blocked" in data:
        session.adjust_blocked = bool(data.get("adjust_blocked"))
    if "device_admin" in data:
        session.device_admin = bool(data.get("device_admin"))
    if "device_error" in data:
        session.device_error = str(data.get("device_error") or "")

    if session.muted and session.volume <= 0.005:
        policy_vol = hub.policy.get("volume")
        if policy_vol:
            session.volume = clamp01(policy_vol)


# ---------------------------------------------------------------------------
# HTTP：管理控制台
# ---------------------------------------------------------------------------

CONTENT_TYPES = {
    ".html": "text/html; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".js": "application/javascript; charset=utf-8",
    ".svg": "image/svg+xml",
    ".png": "image/png",
    ".ico": "image/x-icon",
    ".json": "application/json; charset=utf-8",
    ".woff2": "font/woff2",
}

REASONS = {
    200: "OK", 204: "No Content", 302: "Found", 400: "Bad Request",
    401: "Unauthorized", 403: "Forbidden", 404: "Not Found",
    429: "Too Many Requests", 500: "Internal Server Error",
}


async def send_http(writer: asyncio.StreamWriter, status: int, body: bytes,
                    content_type: str = "application/json; charset=utf-8",
                    extra: Optional[Dict[str, str]] = None) -> None:
    headers = [
        f"HTTP/1.1 {status} {REASONS.get(status, 'OK')}",
        f"Content-Type: {content_type}",
        f"Content-Length: {len(body)}",
        "Connection: close",
        "Cache-Control: no-store",
        "X-Content-Type-Options: nosniff",
    ]
    if extra:
        headers += [f"{k}: {v}" for k, v in extra.items()]
    writer.write(("\r\n".join(headers) + "\r\n\r\n").encode("latin-1") + body)
    await writer.drain()


async def send_json(writer: asyncio.StreamWriter, status: int, obj: Any,
                    extra: Optional[Dict[str, str]] = None) -> None:
    await send_http(writer, status, json.dumps(obj, ensure_ascii=False).encode("utf-8"),
                    "application/json; charset=utf-8", extra)


def session_cookie(token: str, max_age: int = SESSION_TTL) -> Dict[str, str]:
    return {"Set-Cookie": f"{SESSION_COOKIE}={token}; Path=/; Max-Age={max_age}; HttpOnly; SameSite=Lax"}


def clear_cookie() -> Dict[str, str]:
    return {"Set-Cookie": f"{SESSION_COOKIE}=; Path=/; Max-Age=0; HttpOnly; SameSite=Lax"}


def parse_cookies(header: str) -> Dict[str, str]:
    out: Dict[str, str] = {}
    for part in (header or "").split(";"):
        if "=" not in part:
            continue
        k, v = part.split("=", 1)
        out[k.strip()] = v.strip()
    return out


async def serve_static(writer: asyncio.StreamWriter, path: str, default_file: str = "index.html") -> None:
    rel = path.split("?", 1)[0].lstrip("/")
    if rel in ("", "/"):
        rel = default_file
    full = os.path.normpath(os.path.join(WEB_DIR, rel))
    web_root = os.path.normpath(WEB_DIR)
    if not (full == web_root or full.startswith(web_root + os.sep)) or not os.path.isfile(full):
        await send_http(writer, 404, b"Not Found", "text/plain; charset=utf-8")
        return
    ext = os.path.splitext(full)[1].lower()
    ctype = CONTENT_TYPES.get(ext) or mimetypes.guess_type(full)[0] or "application/octet-stream"
    try:
        with open(full, "rb") as f:
            body = f.read()
    except Exception as exc:
        await send_http(writer, 500, str(exc).encode(), "text/plain; charset=utf-8")
        return
    await send_http(writer, 200, body, ctype)


async def stream_events(hub: Hub, writer: asyncio.StreamWriter) -> None:
    q = hub.subscribe()
    try:
        headers = [
            "HTTP/1.1 200 OK",
            "Content-Type: text/event-stream; charset=utf-8",
            "Cache-Control: no-cache",
            "Connection: keep-alive",
            "X-Accel-Buffering: no",
        ]
        writer.write(("\r\n".join(headers) + "\r\n\r\n").encode("latin-1"))
        payload = json.dumps({"type": "state", "data": hub.snapshot()}, ensure_ascii=False)
        writer.write(f"event: message\ndata: {payload}\n\n".encode("utf-8"))
        for item in list(hub.logs)[-80:]:
            writer.write(f"event: message\ndata: {json.dumps({'type': 'log', 'data': item}, ensure_ascii=False)}\n\n".encode("utf-8"))
        await writer.drain()

        while True:
            try:
                item = await asyncio.wait_for(q.get(), timeout=15)
                writer.write(f"event: message\ndata: {json.dumps(item, ensure_ascii=False)}\n\n".encode("utf-8"))
            except asyncio.TimeoutError:
                writer.write(b": ping\n\n")
            await writer.drain()
    except (ConnectionResetError, asyncio.CancelledError):
        pass
    except Exception as exc:
        hub.add_log("warn", f"SSE 推送中断: {exc}")
    finally:
        hub.unsubscribe(q)


PUBLIC_PATHS = ("/api/login", "/api/version")


async def handle_http(hub: Hub, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
    try:
        try:
            head = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), timeout=15)
        except (asyncio.IncompleteReadError, asyncio.LimitOverrunError, asyncio.TimeoutError):
            writer.close()
            return

        lines = head.decode("latin-1").split("\r\n")
        parts = lines[0].split(" ")
        if len(parts) < 2:
            await send_http(writer, 400, b"Bad Request", "text/plain")
            return
        method, raw_path = parts[0], parts[1]

        headers: Dict[str, str] = {}
        for line in lines[1:]:
            if ":" in line:
                k, v = line.split(":", 1)
                headers[k.strip().lower()] = v.strip()

        body = b""
        length = int(headers.get("content-length", "0") or 0)
        if length:
            body = await reader.readexactly(length)

        path = raw_path.split("?", 1)[0]
        cookies = parse_cookies(headers.get("cookie", ""))
        token = cookies.get(SESSION_COOKIE) or headers.get("authorization", "").replace("Bearer ", "")
        authed = hub.auth.valid(token)
        ip = (writer.get_extra_info("peername") or ("", 0))[0]

        # ---------------- 公开接口 ----------------
        if path == "/api/version":
            await send_json(writer, 200, {"version": VERSION})
            return

        if path == "/api/login" and method == "POST":
            if hub.auth.rate_limited(ip):
                await send_json(writer, 429, {"ok": False, "message": "尝试次数过多，请 5 分钟后再试"})
                return
            try:
                req = json.loads(body.decode("utf-8") or "{}")
            except json.JSONDecodeError:
                await send_json(writer, 400, {"ok": False, "message": "请求格式错误"})
                return
            user = str(req.get("user") or "")
            pwd = str(req.get("password") or "")
            if hub.auth.verify(user, pwd):
                hub.auth.reset_fail(ip)
                new_token = hub.auth.new_session()
                hub.add_log("info", f"管理员登录成功（{ip}）")
                await send_json(writer, 200,
                                {"ok": True, "user": hub.auth.user, "default_password": hub.auth.is_default},
                                session_cookie(new_token))
            else:
                hub.auth.note_fail(ip)
                hub.add_log("warn", f"登录失败（{ip}，账号 {user or '-'}）")
                await asyncio.sleep(0.4)
                await send_json(writer, 401, {"ok": False, "message": "账号或密码不正确"})
            return

        if path in ("/login", "/login.html"):
            await serve_static(writer, "/login.html")
            return

        if path.startswith("/assets/") or path == "/favicon.ico":
            await serve_static(writer, path)
            return

        # ---------------- 需要登录 ----------------
        if not authed:
            if path.startswith("/api/"):
                await send_json(writer, 401, {"ok": False, "code": "auth", "message": "请先登录"})
            else:
                nxt = raw_path if raw_path.startswith("/") else "/"
                await send_http(writer, 302, b"",
                                "text/plain; charset=utf-8",
                                {"Location": "/login?next=" + nxt.replace("&", "%26")})
            return

        if path == "/api/me":
            await send_json(writer, 200, {"ok": True, "user": hub.auth.user,
                                          "default_password": hub.auth.is_default})
            return

        if path == "/api/logout" and method == "POST":
            hub.auth.revoke(token)
            hub.add_log("info", f"管理员退出登录（{ip}）")
            await send_json(writer, 200, {"ok": True}, clear_cookie())
            return

        if path == "/api/password" and method == "POST":
            try:
                req = json.loads(body.decode("utf-8") or "{}")
            except json.JSONDecodeError:
                await send_json(writer, 400, {"ok": False, "message": "请求格式错误"})
                return
            old = str(req.get("old") or "")
            new = str(req.get("new") or "")
            if not hub.auth.verify(hub.auth.user, old):
                await send_json(writer, 403, {"ok": False, "message": "原密码不正确"})
                return
            if len(new) < 6:
                await send_json(writer, 400, {"ok": False, "message": "新密码至少 6 位"})
                return
            hub.auth.set_password(new, is_default=False)
            hub.auth.revoke_all()
            hub.save_settings()
            hub.add_log("warn", f"管理员密码已修改（{ip}），所有会话已失效")
            new_token = hub.auth.new_session()
            await send_json(writer, 200, {"ok": True}, session_cookie(new_token))
            return

        if path == "/":
            await serve_static(writer, "/index.html")
            return

        # ---------------- 业务接口 ----------------
        if path.startswith("/api/events"):
            await stream_events(hub, writer)
            return

        if path.startswith("/api/state"):
            await send_json(writer, 200, hub.snapshot())
            return

        if path.startswith("/api/logs"):
            await send_json(writer, 200, list(hub.logs))
            return

        if path.startswith("/api/export.csv"):
            rows = ["名称,IP,操作系统,音量,静音,锁定,声卡,音量调节,连接时间"]
            for c in hub.clients.values():
                rows.append(f'{c.name},{c.ip},{c.os},{int(c.volume * 100)}%,'
                            f'{"是" if c.muted else "否"},{"是" if c.locked else "否"},'
                            f'{"已禁用" if c.device_disabled else "正常"},'
                            f'{"已禁止" if c.adjust_blocked else "可调"},'
                            f'{datetime.fromtimestamp(c.connected_at).strftime("%Y-%m-%d %H:%M:%S")}')
            csv = "\ufeff" + "\n".join(rows)
            await send_http(writer, 200, csv.encode("utf-8"), "text/csv; charset=utf-8",
                            {"Content-Disposition": 'attachment; filename="machines.csv"'})
            return

        if path.startswith("/api/cmd") and method == "POST":
            try:
                req = json.loads(body.decode("utf-8") or "{}")
            except json.JSONDecodeError:
                await send_json(writer, 400, {"ok": False, "message": "bad json"})
                return
            action = str(req.get("action", ""))
            ids = req.get("ids") or []
            volume = req.get("volume")
            result = await hub.command(action, [str(i) for i in ids],
                                       float(volume) if volume is not None else None)
            await send_json(writer, 200, result)
            return

        if path.startswith("/api/settings") and method == "POST":
            try:
                req = json.loads(body.decode("utf-8") or "{}")
            except json.JSONDecodeError:
                await send_json(writer, 400, {"ok": False, "message": "bad json"})
                return
            if "volume" in req and req["volume"] is not None:
                hub.policy["volume"] = clamp01(req["volume"])
            for k in ("muted", "locked", "device_disabled", "adjust_blocked"):
                if k in req and req[k] is not None:
                    hub.policy[k] = bool(req[k])
            for k in ("auto_sync", "block_keys"):
                if k in req:
                    hub.options[k] = bool(req[k])
            hub.save_settings()
            hub.add_log("info", f"策略已更新: {hub.policy}")
            hub.notify_state(0.02)
            await send_json(writer, 200, {"ok": True})
            return

        if path.startswith("/api/apply") and method == "POST":
            result = await hub.command("sync", [])
            await send_json(writer, 200, result)
            return

        await serve_static(writer, path)
    except Exception as exc:
        try:
            await send_http(writer, 500, json.dumps({"error": str(exc)}).encode())
        except Exception:
            pass
    finally:
        try:
            writer.close()
            await writer.wait_closed()
        except Exception:
            pass


# ---------------------------------------------------------------------------
# 启动
# ---------------------------------------------------------------------------

async def amain(host: str, client_port: int, web_port: int) -> None:
    hub = Hub()
    hub.host = host
    if client_port:
        hub.client_port = client_port
    if web_port:
        hub.web_port = web_port

    client_server = await asyncio.start_server(
        lambda r, w: handle_client(hub, r, w), host, hub.client_port, reuse_address=True)
    http_server = await asyncio.start_server(
        lambda r, w: handle_http(hub, r, w), host, hub.web_port, reuse_address=True)

    # 开机自启（SYSTEM）时网络/DNS 可能尚未就绪，取本机 IP 失败不能让服务起不来
    try:
        ip = socket.gethostbyname(socket.gethostname())
    except OSError:
        ip = "127.0.0.1"
    hub.local_ip = ip
    hub.add_log("info", f"客户端服务已启动: {host}:{hub.client_port}")
    hub.add_log("info", f"管理控制台已启动: http://{ip}:{hub.web_port}")

    emit("=" * 62)
    emit(f"  机房音量控制 教师端 v{VERSION}")
    emit(f"  客户端端口 : {hub.client_port}")
    emit(f"  控制台地址 : http://127.0.0.1:{hub.web_port}")
    emit(f"  管理员账号 : {hub.auth.user}")
    if hub.auth.is_default:
        emit("  初始密码   : admin123  ← 请登录后在【系统设置 → 账户安全】中修改")
    emit("=" * 62)

    async with client_server, http_server:
        await asyncio.gather(client_server.serve_forever(), http_server.serve_forever())


def reset_password(new_pwd: str) -> int:
    if len(new_pwd) < 6:
        emit("密码至少 6 位")
        return 1
    hub = Hub()
    hub.auth.set_password(new_pwd, is_default=False)
    hub.save_settings()
    hub.auth.revoke_all()
    emit(f"管理员 {hub.auth.user} 的密码已重置，请用新密码登录控制台。")
    return 0


def main() -> None:
    if sys.stdout is not None:
        try:
            sys.stdout.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass

    parser = argparse.ArgumentParser(description="机房音量控制 - 教师端常驻服务")
    parser.add_argument("--host", default="0.0.0.0")
    parser.add_argument("--client-port", type=int, default=0)
    parser.add_argument("--web-port", type=int, default=0)
    parser.add_argument("--set-password", metavar="PWD", help="重置管理员密码后退出")
    args = parser.parse_args()

    if args.set_password:
        sys.exit(reset_password(args.set_password))

    emit(f"==== 控制台服务启动 {now_iso()} ====")

    try:
        asyncio.run(amain(args.host, args.client_port, args.web_port))
    except KeyboardInterrupt:
        print("\n服务已停止")
    except OSError as exc:
        # pythonw / 计划任务方式运行时 stderr 为空，未捕获异常会静默消失，必须落盘到 console.log
        import traceback
        code = getattr(exc, "winerror", None) or exc.errno
        hint = ""
        if code in (10048, 10013):
            hint = "（端口被占用或无权绑定，可能已有一个控制台实例在运行）"
        emit(f"[FATAL] 服务启动失败{hint}: {traceback.format_exc().strip()}")
        sys.exit(1)
    except Exception:
        import traceback
        emit(f"[FATAL] 服务异常退出: {traceback.format_exc().strip()}")
        sys.exit(1)


if __name__ == "__main__":
    main()
