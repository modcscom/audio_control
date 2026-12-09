"""
声卡控制模块 - 使用Windows Core Audio API
"""
import ctypes
from ctypes import cast, POINTER
from comtypes import CLSCTX_ALL, CoInitialize
from pycaw.pycaw import AudioUtilities, IAudioEndpointVolume


class AudioController:
    """声卡控制器"""
    
    def __init__(self):
        self._master_volume = None
        self._initialized = False
        self._init_master_volume()
    
    def _init_master_volume(self):
        """初始化主音量控制"""
        try:
            # 初始化COM组件（每个线程只需要调用一次）
            CoInitialize()
            self._initialized = True
            
            # 使用AudioUtilities获取默认音频设备
            # GetSpeakers() 返回的是 MMDevice 对象，需要通过接口获取音量控制
            device = AudioUtilities.GetSpeakers()
            if device is None:
                print("[Audio] 错误: 无法获取音频设备")
                return
            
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
                print("[Audio] 错误: 无法激活音量控制接口")
                return
                
            self._master_volume = cast(interface, POINTER(IAudioEndpointVolume))
            
            if self._master_volume:
                print("[Audio] 音量控制初始化成功")
                # 测试读取当前音量
                vol = self._master_volume.GetMasterVolumeLevelScalar()
                print(f"[Audio] 当前音量: {int(vol * 100)}%")
            else:
                print("[Audio] 错误: 音量控制对象为空")
                
        except Exception as e:
            print(f"[Audio] 初始化音量控制失败: {e}")
            import traceback
            traceback.print_exc()
    
    def get_master_volume(self) -> float:
        """获取主音量（0.0 - 1.0）"""
        try:
            if self._master_volume:
                vol = self._master_volume.GetMasterVolumeLevelScalar()
                return vol
            else:
                print("[Audio] 错误: 音量控制未初始化")
        except Exception as e:
            print(f"[Audio] 获取音量失败: {e}")
        return 0.0
    
    # 别名方法，供外部调用
    def get_volume(self) -> float:
        """获取音量（0.0 - 1.0）"""
        return self.get_master_volume()
    
    def set_master_volume(self, volume: float):
        """设置主音量（0.0 - 1.0）"""
        try:
            if self._master_volume:
                volume = max(0.0, min(1.0, volume))
                self._master_volume.SetMasterVolumeLevelScalar(volume, None)
                print(f"[Audio] 音量已设置为 {int(volume * 100)}%")
            else:
                print("[Audio] 错误: 音量控制未初始化，无法设置音量")
        except Exception as e:
            print(f"[Audio] 设置音量失败: {e}")
            import traceback
            traceback.print_exc()
    
    # 别名方法，供外部调用
    def set_volume(self, volume: float):
        """设置音量（0.0 - 1.0）"""
        self.set_master_volume(volume)
    
    def mute(self):
        """静音"""
        try:
            if self._master_volume:
                self._master_volume.SetMute(1, None)
                print("[Audio] 已静音")
            else:
                print("[Audio] 错误: 音量控制未初始化，无法静音")
        except Exception as e:
            print(f"[Audio] 静音失败: {e}")
            import traceback
            traceback.print_exc()
    
    def unmute(self):
        """取消静音"""
        try:
            if self._master_volume:
                self._master_volume.SetMute(0, None)
                print("[Audio] 已取消静音")
            else:
                print("[Audio] 错误: 音量控制未初始化，无法取消静音")
        except Exception as e:
            print(f"[Audio] 取消静音失败: {e}")
            import traceback
            traceback.print_exc()
    
    def is_muted(self) -> bool:
        """检查是否静音"""
        try:
            if self._master_volume:
                return self._master_volume.GetMute() == 1
            else:
                print("[Audio] 错误: 音量控制未初始化")
        except Exception as e:
            print(f"[Audio] 检查静音状态失败: {e}")
        return False
    
    def get_status(self) -> dict:
        """获取音频状态"""
        volume = self.get_master_volume()
        muted = self.is_muted()
        return {
            "volume": volume,
            "muted": muted
        }


# 全局控制器实例
_audio_controller = None


def get_audio_controller() -> AudioController:
    """获取全局声卡控制器实例"""
    global _audio_controller
    if _audio_controller is None:
        _audio_controller = AudioController()
    return _audio_controller
