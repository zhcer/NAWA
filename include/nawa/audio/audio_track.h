/**
 * @file audio_track.h
 * @brief 音频轨：麦克风采集 -> VAD 断句 -> 识别 -> 回调
 * @date 2026-12-13
 * @details 采集线程内完成识别，回调不可做长耗时操作
 */
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "nawa/audio/ispeech_recognizer.h"
#include "nawa/config/config.h"

namespace nawa {

/**
 * @struct AudioTrackCallbacks
 * @brief 音频轨事件回调
 */
struct AudioTrackCallbacks {
    std::function<void(bool bSpeaking)> m_fnSpeaking;  ///< 说话状态变化
    std::function<void(const Utterance&)> m_fnUtterance;  ///< 一句话识别完成
    /// 原始 PCM 旁路（采集线程回调，采样率同配置）；音色克隆录参考音用，可为空
    std::function<void(const float* pSamples, int32_t s32Count, int64_t s64TsMs)> m_fnPcm;
    /// 语音打断：停止当前播报（LLM/任务不受影响）；可为空
    std::function<void(const std::string& sReason)> m_fnBargeInStop;
};

/**
 * @class IAudioTrack
 * @brief 音频轨
 */
class IAudioTrack {
public:
    /**
     * @fn ~IAudioTrack
     * @brief 析构函数
     * @return 无
     */
    virtual ~IAudioTrack() = default;

    /**
     * @fn start
     * @brief 启动采集与识别
     * @param[in] stCfg 交互层配置
     * @param[in] stCb 回调
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    virtual bool start(const InteractionConfig& stCfg, AudioTrackCallbacks stCb,
                       std::string& sErr) = 0;

    /**
     * @fn stop
     * @brief 停止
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
 * @fn createAudioTrack
 * @brief 创建音频轨
 * @return 实例；未启用音频时返回 nullptr
 */
std::unique_ptr<IAudioTrack> createAudioTrack();

}  // namespace nawa
// [AI-END]
