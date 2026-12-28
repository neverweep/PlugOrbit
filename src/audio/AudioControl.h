#pragma once
// 音频控制（第 4 轮续，审计 1.3）：系统音量/静音 + 默认播放/录音设备切换。
//
// 设计：
//  - 音量/静音：Core Audio IAudioEndpointVolume（endpointvolume.h，公开 API）；
//  - 默认设备：IPolicyConfig（Windows 未公开接口，手工声明 COM 接口，与主流工具/
//    资料一致的做法；失败回退到诊断信息，不崩溃）。IPolicyConfig 是未公开 API，
//    随 Windows 版本可能变化——调用方需容忍失败（返回 false + 错误文本）。
//  - 端点寻址统一用 MMDevice 的端点 id（与 AudioMonitor 的 AUDIO\<id> 对应）。
#include <string>

namespace hl {

class AudioControl {
public:
    // ---- 音量 / 静音（渲染端点，玩家音量；静音可同时用于录音端点）----
    // 读取指定端点的音量标量 0.0~1.0；失败返回 false（out 不变）。
    static bool getVolume(const std::wstring& endpointId, float& outScalar);
    static bool setVolume(const std::wstring& endpointId, float scalar);
    static bool getMute(const std::wstring& endpointId, bool& outMuted);
    static bool setMute(const std::wstring& endpointId, bool muted);

    // ---- 默认设备切换 ----
    // 读取当前默认播放（render=true）/录音（render=false）端点 id（MMDevice id，不含 AUDIO\ 前缀）。
    static std::wstring defaultEndpointId(bool render);
    // 设置默认：render=true 播放 / false 录音。
    // 成功返回 true 并写 err 为空；失败写 err 说明原因（如 IPolicyConfig 不可用）。
    static bool setDefaultEndpoint(const std::wstring& endpointId, bool render, std::wstring& err);
};

} // namespace hl
