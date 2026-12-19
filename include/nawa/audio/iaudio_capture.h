/**
 * @file iaudio_capture.h
 * @brief 麦克风采集抽象（WASAPI 共享模式，自动重采样到配置格式）
 * @date 2026-12-13
 * @details 采集线程内部完成 int16 -> float 转换，回调在采集线程触发
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "nawa/config/config.h"
#include "nawa/audio/processing/audio_timebase.h"

namespace nawa {

/// PCM 回调：单声道 float 采样 + 设备位置/时间戳/标志/代次
using PcmHandler = std::function<void(const AudioCaptureChunk&)>;

/**
 * @class IAudioCapture
 * @brief 音频采集器
 */
class IAudioCapture {
public:
    /**
     * @fn ~IAudioCapture
     * @brief 析构函数
     * @return 无
     */
    virtual ~IAudioCapture() = default;

    /**
     * @fn start
     * @brief 打开设备并启动采集线程
     * @param[in] stCfg 采集配置
     * @param[in] fnHandler PCM 回调
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    virtual bool start(const AudioCaptureConfig& stCfg, PcmHandler fnHandler,
                       std::string& sErr) = 0;

    /**
     * @fn stop
     * @brief 停止采集并释放设备
     * @return 无
     */
    virtual void stop() = 0;

    /**
     * @fn running
     * @brief 是否运行中
     * @return true 运行中
     */
    virtual bool running() const = 0;
};

/**
 * @fn createWasapiCapture
 * @brief 创建 WASAPI 采集器
 * @return 实例
 */
std::unique_ptr<IAudioCapture> createWasapiCapture();

}  // namespace nawa
// [AI-END]
