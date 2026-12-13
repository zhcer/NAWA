/**
 * @file asr_sherpa.cpp
 * @brief sherpa-onnx 离线识别实现：Silero VAD 断句 + SenseVoice 转写
 * @date 2026-12-13
 * @details VAD 与识别器均用 sherpa 的 C API；SenseVoice 自带 lang/emotion/event 标签
 */
// [AI-BEGIN]
#include "nawa/audio/ispeech_recognizer.h"

#include <chrono>
#include <cstring>
#include <string>

#include "nawa/common/log.h"

#ifdef NAWA_WITH_AUDIO
#include "sherpa-onnx/c-api/c-api.h"
#endif

namespace nawa {
namespace {

/// VAD 输入窗口（Silero 要求 512 采样 @16k）
constexpr int32_t kSileroWindow = 512;

/// VAD 内部环形缓冲秒数
constexpr float kVadBufferSeconds = 30.0F;

#ifdef NAWA_WITH_AUDIO

/**
 * @fn toFloatSamples
 * @brief 取出新分配的 float 采样（sherpa 返回的 samples 生命周期独立）
 * @param[in] pSamples 采样指针
 * @param[in] s32Count 数量
 * @return 采样拷贝
 */
std::string safeText(const char* pText) { return (nullptr == pText) ? std::string() : pText; }

/**
 * @fn normalizeTag
 * @brief 把 SenseVoice 的 <|zh|> 标签规整成 zh
 * @param[in] sTag 原始标签
 * @return 规整结果
 */
std::string normalizeTag(const std::string& sTag) {
    std::string sRet = sTag;

    if (sRet.size() > 4 && 0 == sRet.compare(0, 2, "<|") &&
        0 == sRet.compare(sRet.size() - 2, 2, "|>")) {
        sRet = sRet.substr(2, sRet.size() - 4);
    }
    for (char& chCur : sRet) {
        if (chCur >= 'A' && chCur <= 'Z') {
            chCur = static_cast<char>(chCur - 'A' + 'a');
        }
    }
    return sRet;
}

/**
 * @class SherpaRecognizer
 * @brief sherpa-onnx VAD + 离线识别
 */
class SherpaRecognizer final : public ISpeechRecognizer {
public:
    /**
     * @fn ~SherpaRecognizer
     * @brief 释放 sherpa 资源
     * @return 无
     */
    ~SherpaRecognizer() override {
        if (nullptr != m_pAsr) {
            SherpaOnnxDestroyOfflineRecognizer(m_pAsr);
            m_pAsr = nullptr;
        }
        if (nullptr != m_pVad) {
            SherpaOnnxDestroyVoiceActivityDetector(m_pVad);
            m_pVad = nullptr;
        }
    }

    /**
     * @fn init
     * @brief 加载 VAD 与 SenseVoice 模型
     * @param[in] stVad VAD 配置
     * @param[in] stAsr ASR 配置
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool init(const VadConfig& stVad, const AsrConfig& stAsr, std::string& sErr) override {
        bool bRet = false;
        SherpaOnnxVadModelConfig stVadCfg;
        SherpaOnnxOfflineRecognizerConfig stAsrCfg;

        do {
            m_sVadModel = stVad.m_sModel;
            m_sModelPath = stAsr.m_sModel;
            m_sTokensPath = stAsr.m_sTokens;
            m_sLang = stAsr.m_sLanguage;
            m_s32SampleRate = 16000;

            std::memset(&stVadCfg, 0, sizeof(stVadCfg));
            stVadCfg.silero_vad.model = m_sVadModel.c_str();
            stVadCfg.silero_vad.threshold = stVad.m_f32Threshold;
            stVadCfg.silero_vad.min_silence_duration =
                static_cast<float>(stVad.m_s32MinSilenceMs) / 1000.0F;
            stVadCfg.silero_vad.min_speech_duration =
                static_cast<float>(stVad.m_s32MinSpeechMs) / 1000.0F;
            stVadCfg.silero_vad.max_speech_duration =
                static_cast<float>(stVad.m_s32MaxSegmentMs) / 1000.0F;
            stVadCfg.silero_vad.window_size = kSileroWindow;
            stVadCfg.sample_rate = m_s32SampleRate;
            stVadCfg.num_threads = 1;
            stVadCfg.provider = "cpu";
            stVadCfg.debug = 0;
            m_pVad = SherpaOnnxCreateVoiceActivityDetector(&stVadCfg, kVadBufferSeconds);
            if (nullptr == m_pVad) {
                sErr = "create vad failed: " + m_sVadModel;
                break;
            }

            std::memset(&stAsrCfg, 0, sizeof(stAsrCfg));
            stAsrCfg.feat_config.sample_rate = m_s32SampleRate;
            stAsrCfg.feat_config.feature_dim = 80;
            stAsrCfg.model_config.sense_voice.model = m_sModelPath.c_str();
            stAsrCfg.model_config.sense_voice.language = m_sLang.c_str();
            stAsrCfg.model_config.sense_voice.use_itn = (true == stAsr.m_bUseItn) ? 1 : 0;
            stAsrCfg.model_config.tokens = m_sTokensPath.c_str();
            stAsrCfg.model_config.num_threads = (0 < stAsr.m_s32Threads) ? stAsr.m_s32Threads : 2;
            stAsrCfg.model_config.provider = "cpu";
            stAsrCfg.model_config.debug = 0;
            stAsrCfg.decoding_method = "greedy_search";
            stAsrCfg.max_active_paths = 4;
            m_pAsr = SherpaOnnxCreateOfflineRecognizer(&stAsrCfg);
            if (nullptr == m_pAsr) {
                sErr = "create recognizer failed: " + m_sModelPath;
                break;
            }
            bRet = true;
        } while (0);

        return bRet;
    }

    /**
     * @fn acceptPcm
     * @brief 送入 PCM 并处理已闭合的语音段
     * @param[in] pSamples 采样
     * @param[in] s32Count 数量
     * @param[in] s64TsMs 时间戳
     * @return 触发的语句数
     */
    int32_t acceptPcm(const float* pSamples, int32_t s32Count, int64_t s64TsMs) override {
        int32_t s32Ret = 0;

        if (nullptr == m_pVad || nullptr == m_pAsr || nullptr == pSamples || 0 >= s32Count) {
            return s32Ret;
        }
        m_s64TsMs = s64TsMs;
        SherpaOnnxVoiceActivityDetectorAcceptWaveform(m_pVad, pSamples, s32Count);
        s32Ret = drainSegments();
        return s32Ret;
    }

    /**
     * @fn setUtteranceHandler
     * @brief 注册回调
     * @param[in] fnHandler 回调
     * @return 无
     */
    void setUtteranceHandler(UtteranceHandler fnHandler) override {
        m_fnHandler = std::move(fnHandler);
        return;
    }

    /**
     * @fn isSpeaking
     * @brief 是否正在说话
     * @return true 说话中
     */
    bool isSpeaking() const override {
        bool bRet = false;

        if (nullptr != m_pVad) {
            bRet = (0 != SherpaOnnxVoiceActivityDetectorDetected(m_pVad));
        }
        return bRet;
    }

    /**
     * @fn flush
     * @brief 冲刷尾部静音
     * @return 触发的语句数
     */
    int32_t flush() override {
        int32_t s32Ret = 0;

        if (nullptr != m_pVad) {
            SherpaOnnxVoiceActivityDetectorFlush(m_pVad);
            s32Ret = drainSegments();
        }
        return s32Ret;
    }

private:
    /**
     * @fn drainSegments
     * @brief 取出并识别所有已闭合语音段
     * @return 识别出的语句数
     */
    int32_t drainSegments() {
        int32_t s32Ret = 0;
        const SherpaOnnxSpeechSegment* pSeg = nullptr;
        const SherpaOnnxOfflineStream* pStream = nullptr;
        const SherpaOnnxOfflineRecognizerResult* pResult = nullptr;
        Utterance stUtt;
        UtteranceHandler fnHandler;

        while (0 == SherpaOnnxVoiceActivityDetectorEmpty(m_pVad)) {
            pSeg = SherpaOnnxVoiceActivityDetectorFront(m_pVad);
            if (nullptr == pSeg) {
                break;
            }
            pStream = SherpaOnnxCreateOfflineStream(m_pAsr);
            if (nullptr == pStream) {
                SherpaOnnxDestroySpeechSegment(pSeg);
                SherpaOnnxVoiceActivityDetectorPop(m_pVad);
                continue;
            }
            {
                std::chrono::steady_clock::time_point tpBegin = std::chrono::steady_clock::now();

                SherpaOnnxAcceptWaveformOffline(pStream, m_s32SampleRate, pSeg->samples, pSeg->n);
                SherpaOnnxDecodeOfflineStream(m_pAsr, pStream);
                pResult = SherpaOnnxGetOfflineStreamResult(pStream);
                stUtt.m_s32Samples = pSeg->n;
                stUtt.m_s64TsMs = m_s64TsMs;
                stUtt.m_s32LatencyMs = static_cast<int32_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - tpBegin)
                        .count());
                if (nullptr != pResult) {
                    stUtt.m_sText = safeText(pResult->text);
                    stUtt.m_sLang = normalizeTag(safeText(pResult->lang));
                    stUtt.m_sEmotion = normalizeTag(safeText(pResult->emotion));
                    stUtt.m_sEvent = normalizeTag(safeText(pResult->event));
                    SherpaOnnxDestroyOfflineRecognizerResult(pResult);
                    pResult = nullptr;
                }
            }
            SherpaOnnxDestroyOfflineStream(pStream);
            pStream = nullptr;
            SherpaOnnxDestroySpeechSegment(pSeg);
            pSeg = nullptr;
            SherpaOnnxVoiceActivityDetectorPop(m_pVad);
            ++s32Ret;
            if (false == stUtt.m_sText.empty()) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_INFO, "[asr] \"%s\" (%d samples, %d ms)",
                           stUtt.m_sText.c_str(), stUtt.m_s32Samples, stUtt.m_s32LatencyMs);
                if (true == static_cast<bool>(m_fnHandler)) {
                    fnHandler = m_fnHandler;
                    fnHandler(stUtt);
                }
            } else {
                logMessage(LogLevel::NAWA_LOG_LEVEL_DEBUG, "[asr] empty text for %d samples",
                           stUtt.m_s32Samples);
            }
        }
        return s32Ret;
    }

    const SherpaOnnxVoiceActivityDetector* m_pVad = nullptr;
    const SherpaOnnxOfflineRecognizer* m_pAsr = nullptr;
    UtteranceHandler m_fnHandler;
    std::string m_sVadModel;
    std::string m_sModelPath;
    std::string m_sTokensPath;
    std::string m_sLang;
    int32_t m_s32SampleRate = 16000;
    int64_t m_s64TsMs = 0;
};

#endif  // NAWA_WITH_AUDIO

}  // namespace

/**
 * @fn createSpeechRecognizer
 * @brief 创建 sherpa-onnx 语音识别器
 * @return 实例
 */
std::unique_ptr<ISpeechRecognizer> createSpeechRecognizer() {
    std::unique_ptr<ISpeechRecognizer> upRet;

#ifdef NAWA_WITH_AUDIO
    upRet = std::make_unique<SherpaRecognizer>();
#else
    logMessage(LogLevel::NAWA_LOG_LEVEL_WARN, "[asr] not built with NAWA_WITH_AUDIO");
#endif
    return upRet;
}

}  // namespace nawa
// [AI-END]
