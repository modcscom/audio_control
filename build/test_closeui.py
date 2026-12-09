# -*- coding: utf-8 -*-
"""
验证 close_volume_ui：锁定期间系统音量面板会被自动关掉，未锁定时不打扰。

真机结论（Win10 22H2 实测）：
    点任务栏扬声器图标 → 拉起 SndVol.exe，面板是一个 #32770 对话框
    （84x343，WS_EX_TOPMOST，Z 序第 0 个，无标题）。直接运行 SndVol.exe
    打开的是"音量合成器"（489x350，有标题）。两者都由
    "进程 = SndVol.exe"这一条规则覆盖，与类名无关。

注意：面板被关得足够快时（<100ms），轮询可能一次都没看见它 ——
      这属于最理想的情况，测试按"没出现过"判 PASS。
"""
import ctypes
import ctypes.wintypes as wt
import json
import os
import shutil
import socket
import subprocess
import sys
import time
import urllib.request

BASE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(BASE)
CONSOLE = os.path.join(ROOT, "console")
DIST = os.path.join(ROOT, "client_cpp", "dist")
TMP = os.path.join(BASE, "tmp_closeui")
PY = sys.executable
PY38 = r"C:\Users\Administrator\AppData\Local\Programs\Python\Python38\python.exe"
SNDVOL = r"C:\Windows\System32\SndVol.exe"

CPORT, WPORT = 18889, 18081
POLICY_VOL = 0.55

user32 = ctypes.WinDLL("user32", use_last_error=True)
WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
user32.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
user32.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
user32.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]


# ---------------------------------------------------------------- 音量设备
def py38(code):
    r = subprocess.run([PY38, "-c", code], capture_output=True, text=True, timeout=30)
    return (r.stdout or "").strip(), (r.stderr or "").strip()


READ_DEV = (
    "import comtypes;comtypes.CoInitialize()\n"
    "from pycaw.pycaw import AudioUtilities\n"
    "v=AudioUtilities.GetSpeakers().EndpointVolume\n"
    "print('%.4f %d'%(v.GetMasterVolumeLevelScalar(),v.GetMute()))"
)
SET_DEV = (
    "import comtypes;comtypes.CoInitialize()\n"
    "from pycaw.pycaw import AudioUtilities\n"
    "v=AudioUtilities.GetSpeakers().EndpointVolume\n"
    "v.SetMasterVolumeLevelScalar({V},None)\n"
    "v.SetMute({M},None)\n"
    "print('%.4f %d'%(v.GetMasterVolumeLevelScalar(),v.GetMute()))"
)


def read_dev():
    out, err = py38(READ_DEV)
    if not out:
        raise RuntimeError("读设备失败: " + err)
    a, b = out.split()
    return float(a), b == "1"


# ---------------------------------------------------------------- 窗口探测
def sndvol_pids():
    out = subprocess.run(["tasklist", "/FO", "CSV", "/NH", "/FI", "IMAGENAME eq SndVol.exe"],
                         capture_output=True, text=True, errors="replace").stdout
    pids = set()
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[0].lower() == "sndvol.exe":
            try:
                pids.add(int(parts[1]))
            except ValueError:
                pass
    return pids


def sndvol_visible_windows():
    """返回 SndVol.exe 当前可见的顶层窗口 [(类名, (w,h), 标题, hwnd)]"""
    pids = sndvol_pids()
    if not pids:
        return []
    rows = []

    def cb(hwnd, _lp):
        pid = wt.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value not in pids or not user32.IsWindowVisible(hwnd):
            return True
        cls = ctypes.create_unicode_buffer(256)
        user32.GetClassNameW(hwnd, cls, 256)
        title = ctypes.create_unicode_buffer(512)
        user32.GetWindowTextW(hwnd, title, 512)
        r = wt.RECT()
        user32.GetWindowRect(hwnd, ctypes.byref(r))
        rows.append((cls.value, (r.right - r.left, r.bottom - r.top), title.value, int(hwnd)))
        return True

    user32.EnumWindows(WNDENUMPROC(cb), 0)
    return rows


def kill_sndvol():
    subprocess.run(["taskkill", "/IM", "SndVol.exe", "/F"],
                   capture_output=True, text=True, errors="replace")


def click(x, y):
    user32.SetCursorPos(int(x), int(y))
    time.sleep(0.08)
    user32.mouse_event(0x0002, 0, 0, 0, 0)
    time.sleep(0.04)
    user32.mouse_event(0x0004, 0, 0, 0, 0)


class Observation:
    def __init__(self):
        self.sigs = []          # 见过的窗口特征
        self.first_ms = None    # 首次看见面板的时刻
        self.last_ms = None     # 最后一次看见面板的时刻
        self.proc_started = False

    @property
    def visible_ms(self):
        if self.first_ms is None:
            return 0
        return self.last_ms - self.first_ms

    def __str__(self):
        if not self.sigs:
            return "面板一次都没出现"
        sig = self.sigs[0]
        return f"面板 {sig[0]} {sig[1][0]}x{sig[1][1]} 出现过，停留 {self.visible_ms}ms"


def watch(total=2.0, trigger="launch"):
    """观察窗口：按 trigger 触发一次，然后在 total 秒内高频采样。"""
    obs = Observation()
    kill_sndvol()
    time.sleep(0.25)
    if trigger == "launch":
        subprocess.Popen([SNDVOL])
    else:
        click(int(os.environ.get("TRAY_X", "1715")), int(os.environ.get("TRAY_Y", "1050")))

    t0 = time.time()
    while (time.time() - t0) < total:
        ms = int((time.time() - t0) * 1000)
        if sndvol_pids():
            obs.proc_started = True
        rows = sndvol_visible_windows()
        if rows:
            if obs.first_ms is None:
                obs.first_ms = ms
            obs.last_ms = ms
            sig = (rows[0][0], rows[0][1])
            if sig not in obs.sigs:
                obs.sigs.append(sig)
        time.sleep(0.01)
    return obs


# ---------------------------------------------------------------- 控制台 API
def wait_port(port, timeout=12):
    end = time.time() + timeout
    while time.time() < end:
        try:
            with socket.create_connection(("127.0.0.1", port), 0.4):
                return True
        except OSError:
            time.sleep(0.2)
    return False


class Api:
    def __init__(self):
        self.cookie = None

    def call(self, path, payload=None):
        url = f"http://127.0.0.1:{WPORT}{path}"
        data = None
        headers = {}
        if payload is not None:
            data = json.dumps(payload).encode()
            headers["Content-Type"] = "application/json"
        if self.cookie:
            headers["Cookie"] = self.cookie
        req = urllib.request.Request(url, data=data, headers=headers,
                                     method="POST" if data else "GET")
        try:
            with urllib.request.urlopen(req, timeout=10) as r:
                for k, v in r.headers.items():
                    if k.lower() == "set-cookie":
                        self.cookie = v.split(";")[0]
                body = r.read().decode("utf-8", "replace")
                try:
                    return r.status, json.loads(body)
                except json.JSONDecodeError:
                    return r.status, body
        except urllib.error.HTTPError as e:
            return e.code, e.read().decode("utf-8", "replace")


def main():
    ok = True
    orig_vol, orig_mute = read_dev()
    print(f"本机原始: vol={orig_vol:.2f} mute={orig_mute}")
    kill_sndvol()

    settings = os.path.join(CONSOLE, "settings.json")
    backup = settings + ".testbak"
    if os.path.exists(settings):
        shutil.copy2(settings, backup)
        os.remove(settings)
    if os.path.isdir(TMP):
        shutil.rmtree(TMP)
    os.makedirs(TMP)

    srv = cli = None
    try:
        srv = subprocess.Popen([PY, os.path.join(CONSOLE, "console_server.py"),
                                "--client-port", str(CPORT), "--web-port", str(WPORT)],
                               cwd=CONSOLE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        assert wait_port(WPORT), "控制台没起来"

        shutil.copy2(os.path.join(DIST, "AudioEndpointHost.exe"),
                     os.path.join(TMP, "AudioEndpointHost.exe"))
        with open(os.path.join(TMP, "AudioEndpointHost.ini"), "w",
                  encoding="ascii", newline="\r\n") as f:
            f.write("[server]\nhost=127.0.0.1\nport=%d\nheartbeat=2\n\n[client]\n"
                    "name=TESTPC\nblock_keys=0\nguard=0\npersist_policy=0\n"
                    "close_volume_ui=1\nlog_level=1\n" % CPORT)
        cli = subprocess.Popen([os.path.join(TMP, "AudioEndpointHost.exe"), "--console"],
                               cwd=TMP, stdin=subprocess.PIPE,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        assert wait_port(CPORT), "客户端没连上"

        api = Api()
        st, r = api.call("/api/login", {"user": "admin", "password": "admin123"})
        assert st == 200, f"登录失败 {st} {r}"

        cid = None
        for _ in range(40):
            st, state = api.call("/api/state")
            cs = state.get("clients") or []
            if cs:
                cid = cs[0]["id"]
                break
            time.sleep(0.25)
        assert cid, "控制台没看到客户端"
        print(f"客户端已上线: {cid}")

        # ---------- 阶段 A：未锁定，面板必须正常存在（不能误杀） ----------
        obs = watch(2.0, "launch")
        print(f"[未锁定] {obs}")
        if obs.first_ms is None:
            print("!! 未锁定时面板就没能打开，后续测试无意义")
            return 2
        if obs.visible_ms >= 1000:
            print("[OK] 未锁定时不干扰，面板一直在")
        else:
            print("!! 未锁定就把面板关掉了（误伤）")
            ok = False
        kill_sndvol()

        # ---------- 阶段 B：锁定后，新打开的面板必须被关掉 ----------
        api.call("/api/settings", {"volume": POLICY_VOL, "muted": True, "locked": True})
        api.call("/api/apply", {})
        time.sleep(2.0)
        dv, dm = read_dev()
        print(f"[已锁定] 设备 vol={dv:.2f} mute={dm}")
        if abs(dv - POLICY_VOL) > 0.03 or not dm:
            print("!! 锁定策略没生效")
            ok = False

        obs = watch(2.0, "launch")
        print(f"[已锁定] {obs}")
        if obs.first_ms is None:
            print("[OK] 锁定期间面板根本没能显示出来")
        elif obs.visible_ms <= 600:
            print(f"[OK] 面板 {obs.visible_ms}ms 内被自动关闭")
        else:
            print(f"!! 面板停留了 {obs.visible_ms}ms，没被及时关掉")
            ok = False

        # ---------- 阶段 C：连续重开两次，仍然要被关 ----------
        for i in (1, 2):
            obs = watch(2.0, "launch")
            good = obs.first_ms is None or obs.visible_ms <= 600
            print(f"[第{i}次重开] {obs} -> {'OK' if good else '失败'}")
            if not good:
                ok = False

        # ---------- 关面板不能把音量/静音搞乱 ----------
        time.sleep(0.8)
        dv2, dm2 = read_dev()
        print(f"[收尾] 设备 vol={dv2:.2f} mute={dm2}")
        if abs(dv2 - POLICY_VOL) > 0.05 or not dm2:
            print("!! 关闭面板后音量/静音被改动了")
            ok = False

        # ---------- 阶段 D：真实路径——点任务栏扬声器图标 ----------
        # 用户的实际操作就是点右下角扬声器，这条路径拉起的是 84x343 的竖条面板，
        # 跟直接运行 SndVol.exe 的"音量合成器"不是同一个窗口，单独验一遍。
        if os.environ.get("SKIP_TRAY") != "1":
            obs = watch(2.5, "click")
            print(f"[点扬声器] {obs}")
            if obs.first_ms is None:
                print("[OK] 锁定期间点扬声器，音量面板始终没露出来")
            elif obs.visible_ms <= 600:
                print(f"[OK] 面板露出 {obs.visible_ms}ms 后被关掉（首次出现于 {obs.first_ms}ms）")
            else:
                print(f"!! 面板停留了 {obs.visible_ms}ms，没被及时关掉")
                ok = False
            kill_sndvol()

        # ---------- 解锁后不再拦截 ----------
        api.call("/api/cmd", {"action": "unlock", "ids": [cid]})
        time.sleep(1.2)
        obs = watch(2.0, "launch")
        print(f"[已解锁] {obs}")
        if obs.visible_ms >= 1000:
            print("[OK] 解锁后不再关闭音量面板")
        else:
            print("!! 解锁后仍然把面板关掉了")
            ok = False
        kill_sndvol()

        # ---------- 日志 ----------
        log = os.path.join(TMP, "logs", "AudioEndpointHost.log")
        text = open(log, encoding="utf-8", errors="replace").read() if os.path.exists(log) else ""
        hit = "已关闭系统音量弹窗" in text
        print("[日志] 是否记录了关闭音量弹窗:", "是" if hit else "否")
        if not hit:
            ok = False
        hit2 = "已解除锁定：不再关闭系统音量弹窗" in text
        print("[日志] 是否记录了解锁收尾:", "是" if hit2 else "否")
        if not hit2:
            ok = False
        for line in text.splitlines():
            if "音量弹窗" in line or "close_volume_ui" in line:
                print("   " + line)
    finally:
        kill_sndvol()
        for p in (cli, srv):
            if p:
                try:
                    p.terminate()
                    p.wait(timeout=5)
                except Exception:
                    try:
                        p.kill()
                    except Exception:
                        pass
        py38(SET_DEV.replace("{V}", repr(orig_vol)).replace("{M}", "1" if orig_mute else "0"))
        if os.path.exists(backup):
            shutil.move(backup, settings)
        elif os.path.exists(settings):
            os.remove(settings)

    print("结果:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
