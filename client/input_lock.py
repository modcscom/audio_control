"""
输入锁定模块 - 禁用音量调整控件
"""
import ctypes
from ctypes import wintypes
import threading
import time


class InputLock:
    """输入锁定器 - 禁用键盘音量键和系统托盘音量控件"""
    
    _instance = None
    _lock = threading.Lock()
    
    def __new__(cls):
        if cls._instance is None:
            with cls._lock:
                if cls._instance is None:
                    cls._instance = super().__new__(cls)
                    cls._instance._initialized = False
        return cls._instance
    
    def __init__(self):
        if self._initialized:
            return
        
        self._initialized = True
        self._keyboard_hook = None
        self._locked = False
        self._stop_event = threading.Event()
        self._hook_thread = None
        
        # 音量键的虚拟键码
        self._volume_keys = {
            0xAE,  # VK_VOLUME_MUTE
            0xAF,  # VK_VOLUME_UP
            0xB0,  # VK_VOLUME_DOWN
        }
    
    def lock(self):
        """锁定音量键"""
        if self._locked:
            return
        
        self._locked = True
        self._stop_event.clear()
        
        # 启动键盘钩子线程
        self._hook_thread = threading.Thread(target=self._hook_loop, daemon=True)
        self._hook_thread.start()
        
        print("[InputLock] 音量键已禁用")
    
    def unlock(self):
        """解锁音量键"""
        if not self._locked:
            return
        
        self._locked = False
        self._stop_event.set()
        
        # 卸载键盘钩子
        if self._keyboard_hook:
            try:
                ctypes.windll.user32.UnhookWindowsHookEx(self._keyboard_hook)
                self._keyboard_hook = None
            except:
                pass
        
        print("[InputLock] 音量键已启用")
    
    def _hook_loop(self):
        """键盘钩子循环"""
        try:
            # 定义钩子回调函数
            def hook_callback(nCode, wParam, lParam):
                if nCode >= 0 and self._locked:
                    # 获取按键信息
                    vk_code = ctypes.cast(lParam, ctypes.POINTER(ctypes.c_long)).contents.value
                    
                    # 如果是音量键，拦截它
                    if vk_code in self._volume_keys:
                        print(f"[InputLock] 拦截音量键: {vk_code}")
                        return 1  # 拦截按键
                
                # 调用下一个钩子
                return ctypes.windll.user32.CallNextHookEx(None, nCode, wParam, lParam)
            
            # 创建钩子过程
            HOOKPROC = ctypes.WINFUNCTYPE(ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_void_p))
            self._hook_proc = HOOKPROC(hook_callback)
            
            # 安装全局键盘钩子
            self._keyboard_hook = ctypes.windll.user32.SetWindowsHookExW(
                13,  # WH_KEYBOARD_LL
                self._hook_proc,
                ctypes.windll.kernel32.GetModuleHandleW(None),
                0
            )
            
            if self._keyboard_hook:
                print("[InputLock] 键盘钩子已安装")
                
                # 消息循环
                msg = ctypes.wintypes.MSG()
                while not self._stop_event.is_set():
                    if ctypes.windll.user32.PeekMessageW(ctypes.byref(msg), None, 0, 0, 1):
                        ctypes.windll.user32.TranslateMessage(ctypes.byref(msg))
                        ctypes.windll.user32.DispatchMessageW(ctypes.byref(msg))
                    else:
                        time.sleep(0.01)
            else:
                print("[InputLock] 安装键盘钩子失败")
                
        except Exception as e:
            print(f"[InputLock] 键盘钩子出错: {e}")
        finally:
            if self._keyboard_hook:
                try:
                    ctypes.windll.user32.UnhookWindowsHookEx(self._keyboard_hook)
                    self._keyboard_hook = None
                except:
                    pass
    
    def is_locked(self) -> bool:
        """检查是否处于锁定状态"""
        return self._locked


# 全局实例
_input_lock = InputLock()


def get_input_lock() -> InputLock:
    """获取输入锁定器实例"""
    return _input_lock
