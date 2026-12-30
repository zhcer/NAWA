/**
 * @file audio_track.cpp
 * @brief 音频轨实现：把采集器与识别器串起来并上报说话状态
 * @date 2026-12-13
 */
// [AI-BEGIN]
#include "nawa/audio/wake_runtime.h"
#include "nawa/audio/audio_track.h"
#include "nawa/audio/processing/audio_processing.h"

#include <algorithm>
#include <atomic>
#include <cmath>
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
            if (!stCfg.m_stAsr.m_bEnabled || stCfg.m_stAudio.m_s32SampleRate!=16000) {
                sErr="ASR disabled or sample rate is not 16000 Hz";
                break;
            }
            m_stCb = std::move(stCb);
            m_s32SampleRate = stCfg.m_stAudio.m_s32SampleRate;
            m_upRecognizer = createSpeechRecognizer();
            if (nullptr == m_upRecognizer.get()) {
                sErr = "speech recognizer unavailable";
                break;
            }
            auto live=stCfg.m_stAsr;
            live.m_bLiveInput=true;
            if (false == m_upRecognizer->init(stCfg.m_stVad, live, sErr)) {
                break;
            }
            m_upRecognizer->setUtteranceHandler([this](const Utterance& stUtt) {
                {
                    std::lock_guard<std::mutex> lock(wakeRuntime().addressingMutex);
                    wakeRuntime().addressingState.semantic.transcript = stUtt.m_sText;
                    wakeRuntime().addressingState.semantic.confidence = 0.0F;
                    wakeRuntime().addressingCandidate = neural::fuseAddressing(
                        wakeRuntime().addressingState, true);
                }
                if (true == static_cast<bool>(m_stCb.m_fnUtterance)) {
                    m_stCb.m_fnUtterance(stUtt);
                }
            });
            m_upRecognizer->setKeywordConfirmedHandler([this]() {
                if (true == m_bSessionActive.load() && nullptr != m_upSession.get()) {
                    m_upSession->notifyBargeInConfirmed(
                        wakeRuntime().playbackGeneration.load());
                }
            });
            // 解析回声处理后端：audio_processing 未配置或解析为 legacy 时保持旧路径
            {
                std::string sReason;

                m_enBackend = resolveAudioBackend(stCfg.m_stAudioProcessing, stCfg.m_stAsr.m_bEcho,
                                                 sReason);
                if (false == sReason.empty()) {
                    logMessage(LogLevel::NAWA_LOG_LEVEL_INFO, "[audio] processing: %s",
                               sReason.c_str());
                }
                if (EAudioBackend::LEGACY != m_enBackend) {
                    AudioProcessingCallbacks stCb;
                    std::string sProcErr;

                    stCb.m_fnProcessed = [this](const float* pPcm, int32_t s32Frames,
                                                 int64_t s64TsMs) {
                        onProcessed(pPcm, s32Frames, s64TsMs);
                    };
                    stCb.m_fnNotice = [](const std::string& sNotice) {
                        logMessage(LogLevel::NAWA_LOG_LEVEL_WARN, "[audio] %s", sNotice.c_str());
                    };
                    stCb.m_fnBargeInStop = [this](const std::string& sReason) {
                        if (true == static_cast<bool>(m_stCb.m_fnBargeInStop)) {
                            m_stCb.m_fnBargeInStop(sReason);
                        }
                    };
                    stCb.m_fnDiscontinuity = [this](const std::string& sReason) {
                        if (nullptr != m_upRecognizer.get()) {
                            m_upRecognizer->reset();
                        }
                        logMessage(LogLevel::NAWA_LOG_LEVEL_INFO,
                                   "[audio] recognizer reset: %s", sReason.c_str());
                    };
                    m_upSession = std::make_unique<AudioProcessingSession>();
                    if (false == m_upSession->start(m_enBackend, stCfg.m_stAudioProcessing,
                                                    m_s32SampleRate, stCb, sProcErr,
                                                    stCfg.m_stAsr.m_bWake)) {
                        logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,
                                   "[audio] processing start failed (%s); fallback to legacy",
                                   sProcErr.c_str());
                        m_upSession.reset();
                        m_enBackend = EAudioBackend::LEGACY;
                    } else {
                        m_bSessionActive = true;
                    }
                }
            }
            m_upCapture = createWasapiCapture();
            if (nullptr == m_upCapture.get()) {
                sErr = "wasapi capture unavailable";
                break;
            }
            if (false == m_upCapture->start(
                             stCfg.m_stAudio,
                             [this](const AudioCaptureChunk& stChunk) {
                                 onPcm(stChunk);
                             },
                             sErr)) {
                break;
            }
            wakeRuntime().audioReady=true;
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
        if (nullptr != m_upSession.get()) {
            m_upSession->stop();
            m_upSession.reset();
        }
        m_bSessionActive = false;
        m_upRecognizer.reset();
        wakeRuntime().audioReady=false;
        wakeRuntime().ready=false;
        wakeRuntime().listening=false;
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
     * @param[in] stChunk 采集块（设备位置/时间/标志/代次）
     * @return 无
     */
    void onPcm(const AudioCaptureChunk& stChunk) {
        const float* pSamples = stChunk.m_pSamples;
        const int32_t s32Count = stChunk.m_s32Count;
        const int64_t s64TsMs = stChunk.m_s64SteadyMs;

        if (nullptr == m_upRecognizer.get()) {
            return;
        }
        // 首帧上线时打一次，用于确认麦克风真的在送数据（否则后续日志全是黑的）
        if (false == m_bFirstPcm.exchange(true)) {
            logMessage(LogLevel::NAWA_LOG_LEVEL_INFO,
                       "[audio] first pcm received: %d samples @%d Hz", s32Count,
                       m_s32SampleRate);
        }
        // 旁路先送：录制参考音不依赖识别结果
        if (true == static_cast<bool>(m_stCb.m_fnPcm)) {
            m_stCb.m_fnPcm(pSamples, s32Count, s64TsMs);
        }
        if (true == m_bSessionActive.load() && nullptr != m_upSession.get()) {
            AudioPacket stPkt;

            stPkt.m_u32Generation = stChunk.m_u32Generation;
            stPkt.m_s32SampleRate = m_s32SampleRate;
            stPkt.m_s32Channels = 1;
            stPkt.m_s32Frames = s32Count;
            stPkt.m_s64SteadyMs = s64TsMs;
            stPkt.m_s64StartFrame = stChunk.m_s64StartFrame;
            stPkt.m_u32Flags = stChunk.m_u32Flags;
            stPkt.m_vecPcm.assign(pSamples, pSamples + s32Count);
            m_upSession->pushCapture(std::move(stPkt));
            return;
        }
        feedRecognizer(pSamples, s32Count, s64TsMs);
        return;
    }

    /**
     * @fn onProcessed
     * @brief DSP 线程回调：处理后的近端 PCM 进入识别器
     * @param[in] pSamples 采样
     * @param[in] s32Count 数量
     * @param[in] s64TsMs 时间戳
     * @return 无
     */
    void onProcessed(const float* pSamples, int32_t s32Count, int64_t s64TsMs) {
        if (false == m_bSessionActive.load() || nullptr == m_upRecognizer.get()) {
            return;
        }
        acceptAndReport(pSamples, s32Count, s64TsMs);
        return;
    }

    /**
     * @fn acceptAndReport
     * @brief 送识别器并按需上报说话状态
     * @param[in] pSamples 采样
     * @param[in] s32Count 数量
     * @param[in] s64TsMs 时间戳
     * @return 无
     */
    void acceptAndReport(const float* pSamples, int32_t s32Count, int64_t s64TsMs) {
        bool bSpeaking = false;

        float energy = 0.0F;
        for (int32_t i = 0; i < s32Count; ++i) energy += pSamples[i] * pSamples[i];
        const float rms = s32Count > 0 ? std::sqrt(energy / static_cast<float>(s32Count)) : 0.0F;
        auto& runtime = wakeRuntime();
        {
            std::lock_guard<std::mutex> lock(runtime.addressingMutex);
            runtime.addressingState.audio.speech_activity = std::clamp(rms * 12.0F, 0.0F, 1.0F);
            runtime.addressingState.audio.timestamp_ms = s64TsMs;
            runtime.addressingCandidate = neural::fuseAddressing(runtime.addressingState, true);
        }
        m_upRecognizer->acceptPcm(pSamples, s32Count, s64TsMs);
        bSpeaking = m_upRecognizer->isSpeaking();
        wakeRuntime().listening = bSpeaking;
        if (bSpeaking != m_bSpeaking.load()) {
            m_bSpeaking = bSpeaking;
            logMessage(LogLevel::NAWA_LOG_LEVEL_DEBUG, "[audio] speaking=%d",
                       static_cast<int32_t>(bSpeaking));
            if (true == static_cast<bool>(m_stCb.m_fnSpeaking)) {
                m_stCb.m_fnSpeaking(bSpeaking);
            }
        }
        return;
    }

    /**
     * @fn feedRecognizer
     * @brief 把一段近端 PCM 送入识别器并同步 speaking 状态（旧路径）
     * @param[in] pSamples 采样
     * @param[in] s32Count 数量
     * @param[in] s64TsMs 时间戳
     * @return 无
     */
    void feedRecognizer(const float* pSamples, int32_t s32Count, int64_t s64TsMs) {
        auto& wake = wakeRuntime();
        std::vector<float> filtered;

        if (nullptr == m_upRecognizer.get()) {
            return;
        }
        if (wake.echo && wake.overlap(s64TsMs)) {
            filtered.assign(pSamples, pSamples + s32Count);
            wake.cancel(filtered.data(), s32Count);
            pSamples = filtered.data();
        }
        acceptAndReport(pSamples, s32Count, s64TsMs);
        return;
    }

    AudioTrackCallbacks m_stCb;
    std::unique_ptr<ISpeechRecognizer> m_upRecognizer;
    std::unique_ptr<IAudioCapture> m_upCapture;
    std::atomic<bool> m_bSpeaking{false};
    std::atomic<bool> m_bFirstPcm{false};
    std::atomic<bool> m_bSessionActive{false};
    EAudioBackend m_enBackend = EAudioBackend::LEGACY;
    std::unique_ptr<AudioProcessingSession> m_upSession;
    int32_t m_s32SampleRate = 16000;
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
