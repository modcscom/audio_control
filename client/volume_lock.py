"""
音量锁定模块 - 防止学生修改音量
"""
import threading
import time
from comtypes import CoInitialize, CoUninitialize


class VolumeLock:
    """音量锁定器 - 后台线程持续监控并强制恢复音量"""
    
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
        self._lock = threading.Lock()
        self._target_volume = None
        self._target_mute = None
        self._strict_mode = False
        self._locked = False
        self._stop_event = threading.Event()
        self._lock_thread = None
        self._thread_started = threading.Event()
        self._master_volume = None
    
    def _get_volume_interface(self):
        """获取音量控制接口"""
        try:
            from pycaw.pycaw import AudioUtilities, IAudioEndpointVolume
            from comtypes import CLSCTX_ALL
            
            device = AudioUtilities.GetSpeakers()
            if device is None:
                print("[VolumeLock] 错误: 无法获取音频设备")
                return None
            
            # 获取设备的Activate方法 - 需要通过接口获取
            # 使用 device._dev 获取底层 COM 对象
            if hasattr(device, '_dev'):
                interface = device._dev.Activate(
                    IAudioEndpointVolume._iid_, 
                    CLSCTX_ALL, 
                    None
                )
            else:
                # 尝试直接使用 device.Activate
                interface = device.Activate(
                    IAudioEndpointVolume._iid_, 
                    CLSCTX_ALL, 
                    None
                )
            
            if interface is None:
                print("[VolumeLock] 错误: 无法激活音量控制接口")
                return None
                
            from ctypes import cast, POINTER
            return cast(interface, POINTER(IAudioEndpointVolume))
        except Exception as e:
            print(f"[VolumeLock] 获取音量接口失败: {e}")
            import traceback
            traceback.print_exc()
            return None
    
    def lock(self, volume: float = None, mute: bool = None):
        """
        锁定音量
        """
        with self._lock:
            self._target_volume = volume
            self._target_mute = mute
            
            # 判断是否启用严格模式（静音或音量为0时）
            self._strict_mode = False
            if mute is True:
                self._strict_mode = True
            if volume is not None and volume <= 0.01:
                self._strict_mode = True
            
            mode_str = "(严格模式)" if self._strict_mode else ""
            print(f"[VolumeLock] 锁定设置{mode_str}: 音量={volume}, 静音={mute}")
        
        # 启动后台线程（在锁外执行）
        self._stop_event.clear()
        self._thread_started.clear()
        
        if self._lock_thread is None or not self._lock_thread.is_alive():
            print("[VolumeLock] 启动监控线程...")
            self._lock_thread = threading.Thread(target=self._lock_loop, daemon=True)
            self._lock_thread.start()
            # 等待线程启动（最多3秒）
            if self._thread_started.wait(timeout=3.0):
                print("[VolumeLock] 监控线程启动成功")
            else:
                print("[VolumeLock] 警告: 监控线程启动超时")
        else:
            print("[VolumeLock] 监控线程已在运行，新设置已生效")
    
    def unlock(self):
        """解锁音量"""
        with self._lock:
            self._target_volume = None
            self._target_mute = None
            self._strict_mode = False
        
        self._stop_event.set()
        print("[VolumeLock] 音量已解锁")
    
    def _apply_lock_immediate(self):
        """立即应用锁定设置"""
        try:
            if self._master_volume is None:
                self._master_volume = self._get_volume_interface()
                if self._master_volume is None:
                    return
            
            with self._lock:
                target_volume = self._target_volume
                target_mute = self._target_mute
                strict_mode = self._strict_mode
            
            if strict_mode:
                # 严格模式：强制静音和音量为0
                self._master_volume.SetMute(1, None)
                self._master_volume.SetMasterVolumeLevelScalar(0.0, None)
            else:
                # 普通模式：应用目标值
                if target_mute is not None:
                    self._master_volume.SetMute(1 if target_mute else 0, None)
                if target_volume is not None:
                    self._master_volume.SetMasterVolumeLevelScalar(target_volume, None)
                    
        except Exception as e:
            print(f"[VolumeLock] 立即应用锁定时出错: {e}")
            self._master_volume = None
    
    def _lock_loop(self):
        """锁定监控循环"""
        print("[VolumeLock] 监控线程开始")
        
        try:
            CoInitialize()
            print("[VolumeLock] COM初始化成功")
            
            self._master_volume = self._get_volume_interface()
            if self._master_volume is None:
                print("[VolumeLock] 错误: 无法获取音量接口")
                self._thread_started.set()
                CoUninitialize()
                return
            
            self._thread_started.set()
            print("[VolumeLock] 进入监控循环")
            
            loop_count = 0
            while not self._stop_event.is_set():
                with self._lock:
                    target_volume = self._target_volume
                    target_mute = self._target_mute
                    strict_mode = self._strict_mode
                
                # 只有在有锁定目标时才检查
                if target_volume is not None or target_mute is not None:
                    try:
                        current_vol = self._master_volume.GetMasterVolumeLevelScalar()
                        current_mute = self._master_volume.GetMute() == 1
                        
                        need_fix = False
                        
                        if strict_mode:
                            # 严格模式：强制静音和音量为0
                            if not current_mute or current_vol > 0.01:
                                need_fix = True
                        else:
                            # 普通模式：检查目标值
                            if target_mute is not None and current_mute != target_mute:
                                need_fix = True
                            if target_volume is not None and abs(current_vol - target_volume) > 0.01:
                                need_fix = True
                        
                        if need_fix:
                            if strict_mode:
                                self._master_volume.SetMute(1, None)
                                self._master_volume.SetMasterVolumeLevelScalar(0.0, None)
                            else:
                                if target_mute is not None:
                                    self._master_volume.SetMute(1 if target_mute else 0, None)
                                if target_volume is not None:
                                    self._master_volume.SetMasterVolumeLevelScalar(target_volume, None)
                            
                            loop_count += 1
                            if loop_count % 10 == 0:
                                print(f"[VolumeLock] 已应用锁定 #{loop_count}")
                            
                    except Exception as e:
                        print(f"[VolumeLock] 监控循环出错: {e}")
                        self._master_volume = self._get_volume_interface()
                
                # 根据模式调整检查间隔
                if strict_mode:
                    time.sleep(0.05)  # 严格模式50ms
                else:
                    time.sleep(0.2)   # 普通模式200ms
                    
        except Exception as e:
            print(f"[VolumeLock] 监控线程异常: {e}")
        finally:
            try:
                CoUninitialize()
            except:
                pass
            print("[VolumeLock] 监控线程退出")
    
    def is_locked(self) -> bool:
        """检查是否处于锁定状态"""
        with self._lock:
            return self._target_volume is not None or self._target_mute is not None


# 全局实例
_volume_lock = VolumeLock()


def get_volume_lock() -> VolumeLock:
    """获取音量锁定器实例"""
    return _volume_lock
