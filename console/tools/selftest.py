"""控制台自检 + 界面截图（Playwright 驱动本机 Chrome）

用法：
    python tools/selftest.py
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request

from playwright.sync_api import sync_playwright

BASE_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(BASE_DIR)
SHOT_DIR = os.path.join(ROOT, "build", "shots")
CHROME = r"C:\Program Files\Google\Chrome\Application\chrome.exe"

WEB_PORT = 18080
CLIENT_PORT = 18888
BASE = f"http://127.0.0.1:{WEB_PORT}"
PASSWORD = "admin123"

OP = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def api(path, body=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(BASE + path, data=data,
                                 headers={"Content-Type": "application/json"} if data else {})
    return json.loads(OP.open(req, timeout=6).read().decode())


def shot(page, name):
    os.makedirs(SHOT_DIR, exist_ok=True)
    path = os.path.join(SHOT_DIR, name + ".png")
    page.screenshot(path=path)
    print(f"截图 {name}: {os.path.getsize(path) // 1024} KB")
    return path


def main():
    settings = os.path.join(BASE_DIR, "settings.json")
    # 自检要用干净的初始状态（未改密的 admin），但绝不能毁掉线上配置：
    # 先把真实 settings.json 备份到临时目录，结束后原样还原。
    backup = None
    if os.path.exists(settings):
        fd, backup = tempfile.mkstemp(prefix="ac-settings-", suffix=".json")
        os.close(fd)
        shutil.copy2(settings, backup)
        os.remove(settings)

    srv = subprocess.Popen([sys.executable, os.path.join(BASE_DIR, "console_server.py"),
                            "--client-port", str(CLIENT_PORT), "--web-port", str(WEB_PORT)],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.6)
    demo = subprocess.Popen([sys.executable, os.path.join(BASE_DIR, "tools", "demo_clients.py"),
                             "12", str(CLIENT_PORT)],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(2.2)

    ok = True
    try:
        with sync_playwright() as p:
            browser = p.chromium.launch(executable_path=CHROME, args=["--no-proxy-server"])
            ctx = browser.new_context(viewport={"width": 1600, "height": 1000},
                                      device_scale_factor=2, locale="zh-CN")
            page = ctx.new_page()

            # 1) 未登录访问首页 -> 跳转登录页
            page.goto(BASE + "/", wait_until="domcontentloaded")
            page.wait_for_url("**/login**", timeout=8000)
            page.wait_for_timeout(500)
            shot(page, "login")

            # 2) 错误密码
            page.fill("#password", "bad-password")
            page.click("#submit")
            page.wait_for_timeout(900)
            err = page.inner_text("#err-text") if page.is_visible("#err") else ""
            print("错误密码提示:", err)
            ok = ok and bool(err)

            # 3) 正确密码
            page.fill("#password", PASSWORD)
            page.click("#submit")
            page.wait_for_url(BASE + "/", timeout=8000)
            page.wait_for_timeout(2600)
            shot(page, "dashboard")

            # 3.1) 初始密码时顶栏应出现红色「默认密码」徽标
            badge_on = page.is_visible("#pwd-badge")
            print("默认密码徽标(改密前):", "可见" if badge_on else "缺失")
            ok = ok and badge_on

            # 4) 机器列表
            page.click('[data-view="machines"]')
            page.wait_for_timeout(1200)
            shot(page, "machines")

            # 5) 日志
            page.click('[data-view="logs"]')
            page.wait_for_timeout(1200)
            shot(page, "logs")

            # 6) 设置（含账户安全）
            page.click('[data-view="settings"]')
            page.wait_for_timeout(900)
            shot(page, "settings")

            # 6.1) 改密链路：改完徽标应消失，再改回来
            page.fill("#pwd-old", PASSWORD)
            page.fill("#pwd-new", "test123456")
            page.fill("#pwd-confirm", "test123456")
            page.click("#btn-save-password")
            page.wait_for_timeout(1400)
            badge_off = not page.is_visible("#pwd-badge")
            print("改密后徽标:", "已消失" if badge_off else "仍存在(FAIL)")
            ok = ok and badge_off

            # 7) 深色主题
            page.click('[data-view="dashboard"]')
            page.evaluate("""() => {
                localStorage.setItem('ac.theme', 'dark');
                document.documentElement.dataset.theme = 'dark';
            }""")
            page.wait_for_timeout(900)
            shot(page, "dashboard-dark")

            # 8) 退出登录 -> 回到登录页
            page.evaluate("document.querySelector('#btn-logout').click()")
            page.wait_for_url("**/login**", timeout=8000)
            print("退出登录:", "OK" if "/login" in page.url else "FAIL")

            browser.close()
    finally:
        demo.terminate()
        srv.terminate()
        time.sleep(0.5)
        try:
            demo.kill()
            srv.kill()
        except Exception:
            pass
        # 还原线上配置（自检生成的那份要丢掉）
        try:
            if os.path.exists(settings):
                os.remove(settings)
            if backup:
                shutil.copy2(backup, settings)
                os.remove(backup)
                print("已还原原有 settings.json")
        except Exception as exc:
            print("还原 settings.json 失败:", exc)

    print("自检完成:", "PASS" if ok else "FAIL")


if __name__ == "__main__":
    main()
