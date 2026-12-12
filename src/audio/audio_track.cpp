/**
 * @file audio_track.cpp
 * @brief 音频轨实现：把采集器与识别器串起来并上报说话状态
 * @date 2026-12-13
 */
// [AI-BEGIN]
#include "nawa/audio/audio_track.h"

#include <atomic>
#include <utility>

#include "nawa/audio/iaudio_capture.h"
#include "nawa/common/log.h"

namespace nawa {
namespace {

/**
 * @class AudioTrackImpl
 * @brief 音频轨实现
 */
class AudioTrackImpl final : public IAudioTrack {
public:
    /**
     * @fn start
     * @brief 启动采集与识别
     * @param[in] stCfg 交互层配置
     * @param[in] stCb 回调
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool start(const InteractionConfig& stCfg, AudioTrackCallbacks stCb,
               std::string& sErr) override {
        bool bRet = false;

        do {
            if (false == stCfg.m_stAudio.m_bEnabled) {
                sErr = "audio capture disabled by config";
                break;
            }
            m_stCb = std::move(stCb);
            m_upRecognizer = createSpeechRecognizer();
            if (nullptr == m_upRecognizer.get()) {
                sErr = "speech recognizer unavailable";
                break;
            }
            if (false == m_upRecognizer->init(stCfg.m_stVad, stCfg.m_stAsr, sErr)) {
                break;
            }
            m_upRecognizer->setUtteranceHandler([this](const Utterance& stUtt) {
                if (true == static_cast<bool>(m_stCb.m_fnUtterance)) {
                    m_stCb.m_fnUtterance(stUtt);
                }
            });
            m_upCapture = createWasapiCapture();
            if (nullptr == m_upCapture.get()) {
                sErr = "wasapi capture unavailable";
                break;
            }
            if (false == m_upCapture->start(
                             stCfg.m_stAudio,
                             [this](const float* pSamples, int32_t s32Count, int64_t s64TsMs) {
                                 onPcm(pSamples, s32Count, s64TsMs);
                             },
                             sErr)) {
                break;
            }
            bRet = true;
        } while (0);

        if (false == bRet) {
            stop();
        }
        return bRet;
    }

    /**
     * @fn stop
     * @brief 停止采集与识别
     * @return 无
     */
    void stop() override {
        if (nullptr != m_upCapture.get()) {
            m_upCapture->stop();
            m_upCapture.reset();
        }
        m_upRecognizer.reset();
        m_bSpeaking = false;
        return;
    }

    /**
     * @fn running
     * @brief 是否运行中
     * @return true 运行中
     */
    bool running() const override {
        bool bRet = false;

        if (nullptr != m_upCapture.get()) {
            bRet = m_upCapture->running();
        }
        return bRet;
    }

private:
    /**
     * @fn onPcm
     * @brief 采集回调：送识别器并同步说话状态
     * @param[in] pSamples 采样
     * @param[in] s32Count 数量
     * @param[in] s64TsMs 时间戳
     * @return 无
     */
    void onPcm(const float* pSamples, int32_t s32Count, int64_t s64TsMs) {
        bool bSpeaking = false;

        if (nullptr == m_upRecognizer.get()) {
            return;
        }
        m_upRecognizer->acceptPcm(pSamples, s32Count, s64TsMs);
        bSpeaking = m_upRecognizer->isSpeaking();
        if (bSpeaking != m_bSpeaking.load()) {
            m_bSpeaking = bSpeaking;
            if (true == static_cast<bool>(m_stCb.m_fnSpeaking)) {
                m_stCb.m_fnSpeaking(bSpeaking);
            }
        }
        return;
    }

    AudioTrackCallbacks m_stCb;
    std::unique_ptr<ISpeechRecognizer> m_upRecognizer;
    std::unique_ptr<IAudioCapture> m_upCapture;
    std::atomic<bool> m_bSpeaking{false};
};

}  // namespace

/**
 * @fn createAudioTrack
 * @brief 创建音频轨
 * @return 实例
 */
std::unique_ptr<IAudioTrack> createAudioTrack() {
    std::unique_ptr<IAudioTrack> upRet;

    upRet = std::make_unique<AudioTrackImpl>();
    return upRet;
}

}  // namespace nawa
// [AI-END]
