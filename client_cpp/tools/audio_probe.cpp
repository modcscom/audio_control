// 仅用于本机验证：直接读取默认播放设备的音量与静音标志
#include "../src/audio.h"
#include <cstdio>
#include <windows.h>

int main() {
    ac::AudioController a;
    if (!a.Init()) { std::printf("NO DEVICE\n"); return 1; }
    std::printf("device: %s\n", a.DeviceName().c_str());
    for (int i = 0; i < 12; ++i) {
        float v = -1; bool m = false;
        a.GetVolume(v);
        a.GetMute(m);
        std::printf("%d vol=%.3f mute=%d\n", i, v, m ? 1 : 0);
        std::fflush(stdout);
        ::Sleep(400);
    }
    a.Close();
    return 0;
}
