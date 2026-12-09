# -*- coding: utf-8 -*-
"""
验证：静音 + 锁定后，外部把设备音量拖到任意值，客户端必须拉回目标值，
并且服务器侧仍然稳定显示目标值（不抖），同时能暴露设备真实值。
"""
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
TMP = os.path.join(BASE, "tmp_mute")
PY = sys.executable
PY38 = r"C:\Users\Administrator\AppData\Local\Programs\Python\Python38\python.exe"

CPORT, WPORT = 18888, 18080
POLICY_VOL = 0.55
TAMPER_VOL = 0.93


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
    "print(v.GetMasterVolumeLevelScalar(),v.GetMute())"
)


WATCH = (
    "import comtypes,time;comtypes.CoInitialize()\n"
    "from pycaw.pycaw import AudioUtilities\n"
    "v=AudioUtilities.GetSpeakers().EndpointVolume\n"
    "v.SetMasterVolumeLevelScalar({V},None)\n"
    "t0=time.time(); seq=[]\n"
    "while time.time()-t0 < 1.2:\n"
    "    seq.append((round((time.time()-t0)*1000), round(v.GetMasterVolumeLevelScalar(),3), int(v.GetMute())))\n"
    "    time.sleep(0.01)\n"
    "print(repr(seq))"
)

STUBBORN = (
    "import comtypes,time;comtypes.CoInitialize()\n"
    "from pycaw.pycaw import AudioUtilities\n"
    "v=AudioUtilities.GetSpeakers().EndpointVolume\n"
    "for i in range(4):\n"
    "    v.SetMasterVolumeLevelScalar(0.93,None)\n"
    "    time.sleep(0.35)\n"
    "time.sleep(1.6)\n"
    "print(round(v.GetMasterVolumeLevelScalar(),3), int(v.GetMute()))"
)

def read_dev():
    out, err = py38(READ_DEV)
    if not out:
        raise RuntimeError("读设备失败: " + err)
    a, b = out.split()
    return float(a), b == "1"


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

    def call(self, path, payload=None, method=None):
        url = f"http://127.0.0.1:{WPORT}{path}"
        data = None
        headers = {}
        if payload is not None:
            data = json.dumps(payload).encode()
            headers["Content-Type"] = "application/json"
        if self.cookie:
            headers["Cookie"] = self.cookie
        req = urllib.request.Request(url, data=data, headers=headers,
                                     method=method or ("POST" if data else "GET"))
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
            body = e.read().decode("utf-8", "replace")
            try:
                return e.code, json.loads(body)
            except json.JSONDecodeError:
                return e.code, body


def main():
    ok = True
    orig_vol, orig_mute = read_dev()
    print(f"本机原始: vol={orig_vol:.2f} mute={orig_mute}")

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

        shutil.copy2(os.path.join(DIST, "AudioEndpointHost.exe"), os.path.join(TMP, "AudioEndpointHost.exe"))
        with open(os.path.join(TMP, "AudioEndpointHost.ini"), "w", encoding="ascii", newline="\r\n") as f:
            f.write("[server]\nhost=127.0.0.1\nport=%d\nheartbeat=2\n\n[client]\n"
                    "name=TESTPC\nblock_keys=0\nguard=0\npersist_policy=0\nlog_level=2\n" % CPORT)
        cli = subprocess.Popen([os.path.join(TMP, "AudioEndpointHost.exe"), "--console"],
                               cwd=TMP, stdin=subprocess.PIPE,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        assert wait_port(CPORT), "客户端没连上"

        api = Api()
        st, r = api.call("/api/login", {"user": "admin", "password": "admin123"})
        assert st == 200, f"登录失败 {st} {r}"

        # 找到客户端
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

        # 下发 55% + 静音 + 锁定
        api.call("/api/settings", {"volume": POLICY_VOL, "muted": True, "locked": True})
        st, r = api.call("/api/apply", {})
        print("下发策略:", r)
        time.sleep(2.5)

        dv, dm = read_dev()
        print(f"[应用后] 设备 vol={dv:.2f} mute={dm}")
        if abs(dv - POLICY_VOL) > 0.03 or not dm:
            print("!! 策略没生效")
            ok = False

        # === 核心：外部反复把音量拖走（含同一个值重复拖），每次都要被打回 ===
        for attempt, v in enumerate([0.93, 0.75, 0.93], 1):
            out, err = py38(WATCH.replace("{V}", repr(v)))
            seq = eval(out) if out.startswith("[") else []
            back = next((ms for ms, val, m in seq if abs(val - POLICY_VOL) <= 0.03 and m), None)
            peak_v = max((x[1] for x in seq), default=-1)
            print(f"  第{attempt}次拖到 {v:.0%}: 峰值 {peak_v:.2f}，"
                  + (f"{back}ms 打回" if back is not None else "未打回 !!"))
            if back is None:
                ok = False
            time.sleep(0.4)

        # 详细序列留证（最后一次）
        out, err = py38(WATCH.replace("{V}", repr(TAMPER_VOL)))
        seq = eval(out) if out.startswith("[") else []
        if not seq:
            print("!! 采样失败:", err[:200])
            ok = False
            seq = []
        peak = max(v for _, v, _ in seq) if seq else 0
        back_at = next((ms for ms, v, m in seq
                        if abs(v - POLICY_VOL) <= 0.03 and m), None)
        print(f"篡改瞬间峰值 vol={peak:.2f}；序列(前 12): {seq[:12]}")
        if back_at is None:
            print("!! 音量没有被拉回目标值")
            ok = False
        else:
            print(f"[OK] {back_at}ms 内拉回 {POLICY_VOL:.0%}，且保持静音")

        # 服务器侧看：volume 必须稳定在目标值，device_volume 反映真实
        vals = []
        for _ in range(10):
            st, state = api.call("/api/state")
            c = (state.get("clients") or [{}])[0]
            vals.append((round(c.get("volume", -1), 3), c.get("muted"),
                         round(c.get("device_volume", -1), 3)))
            time.sleep(0.3)
        nums = {v[0] for v in vals}
        print("服务器采样(volume, muted, device_volume):", vals[:4], "...")
        if len(nums) != 1:
            print(f"!! 服务器侧 volume 抖动: {nums}")
            ok = False
        else:
            print(f"[OK] 服务器侧 {len(vals)} 次采样稳定在 {nums.pop()}")

        # 解除静音：应恢复 55%
        api.call("/api/cmd", {"action": "unmute", "ids": [cid]})
        time.sleep(1.5)
        dv2, dm2 = read_dev()
        print(f"[解除静音] 设备 vol={dv2:.2f} mute={dm2}")
        if abs(dv2 - POLICY_VOL) > 0.05 or dm2:
            print("!! 解除静音后音量不对")
            ok = False

        # === 模拟"音量弹窗松手后再提交一次"的顽固写入者 ===
        # v2.3.0 的"同一个值只纠正一次"在这种情况下会直接放弃，设备停在 93%。
        out2, err2 = py38(STUBBORN)
        parts = (out2 or "").split()
        final_v = float(parts[0]) if parts else -1.0
        print(f"[顽固写入者] 停止写入 1.6s 后设备 vol={final_v:.2f}")
        if abs(final_v - POLICY_VOL) > 0.03:
            print("!! 被外部写入者盖掉后没能夺回控制权")
            ok = False
        else:
            print("[OK] 外部连续写 4 次后，最终仍被拉回目标值")

        # 服务器日志应当记录"音量被外部改动 N 次"
        st, logs = api.call("/api/logs")
        hit_srv = any("音量被外部改动" in (l.get("message") or "") for l in logs)
        print("[服务器日志] 是否记录了外部改动:", "是" if hit_srv else "否")
        if not hit_srv:
            ok = False

        # 日志检查
        log = os.path.join(TMP, "logs", "AudioEndpointHost.log")
        if os.path.exists(log):
            text = open(log, encoding="utf-8", errors="replace").read()
            hit = "静音锁定期间音量被改到" in text
            print("[日志] 是否记录了音量被篡改:", "是" if hit else "否")
            if not hit:
                ok = False
    finally:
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
        py38(SET_DEV.replace("{V}", repr(orig_vol)) + "\nv.SetMute(1 if %s else 0,None)" % orig_mute)
        if os.path.exists(backup):
            shutil.move(backup, settings)
        elif os.path.exists(settings):
            os.remove(settings)

    print("结果:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
