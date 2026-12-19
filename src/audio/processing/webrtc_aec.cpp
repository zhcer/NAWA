/**
 * @file webrtc_aec.cpp
 * @brief WebRTC APM（AEC3）适配：仅当 NAWA_WITH_WEBRTC_APM 且依赖可用时编译接入
 * @date 2026-12-20
 * @details 未链接依赖时明确报告不可用，绝不静默启用旁路冒充 AEC
 */
// [AI-END]
#include "nawa/audio/processing/audio_processing.h"

#include <string>
#include <vector>

#ifdef NAWA_WITH_WEBRTC_APM
#include "modules/audio_processing/include/audio_processing.h"
#endif

namespace nawa {
namespace {

#ifdef NAWA_WITH_WEBRTC_APM
/**
 * @class WebrtcProcessor
 * @brief AEC3 处理器：先喂反向参考，再处理采集帧
 */
class WebrtcProcessor final : public IAudioProcessor {
public:
    /**
     * @fn init
     * @brief 创建 APM 并只启用回声处理（NS/AGC2 按配置）
     * @param[in] stCfg 音频处理配置
     * @param[in] s32SampleRate 采样率（须 16000）
     * @param[in] s32FrameSamples 帧采样数（须 160）
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool init(const AudioProcessingConfig& stCfg, int32_t s32SampleRate, int32_t s32FrameSamples,
              std::string& sErr) override {
        bool bRet = false;

        do {
            if (kAudioProcessRate != s32SampleRate || 160 != s32FrameSamples) {
                sErr = "webrtc APM requires 16000 Hz and 10 ms frames (160 samples)";
                break;
            }
            m_stStream = webrtc::StreamConfig(kAudioProcessRate, 1, false);
            webrtc::AudioProcessingBuilder stBuilder;
            webrtc::AudioProcessing* pRaw = stBuilder.Create();

            if (nullptr == pRaw) {
                sErr = "AudioProcessingBuilder::Create failed";
                break;
            }
            m_spApm = rtc::scoped_refptr<webrtc::AudioProcessing>(pRaw);
            if (webrtc::AudioProcessing::kNoError != m_spApm->Initialize()) {
                sErr = "AudioProcessing::Initialize failed";
                break;
            }
            webrtc::AudioProcessing::Config stApmCfg;

            stApmCfg.echo_canceller.enabled = true;
            stApmCfg.echo_canceller.mobile_mode = false;
            stApmCfg.noise_suppression.enabled = stCfg.m_bNoiseSuppression;
            stApmCfg.gain_controller2.enabled = stCfg.m_bAgc2;
            // AGC2 只开总开关时 adaptive_digital 仍为默认关闭，必须同时打开才会实际调整增益
            stApmCfg.gain_controller2.adaptive_digital.enabled = stCfg.m_bAgc2;
            m_spApm->ApplyConfig(stApmCfg);
            bRet = true;
        } while (0);

        return bRet;
    }

    /**
     * @fn process
     * @brief 先 ProcessReverseStream(参考)，再 ProcessStream(采集)
     * @param[in] pCapture 采集帧
     * @param[in] pReference 参考帧（可为 nullptr，按静音喂）
     * @param[in] s32Frames 帧采样数（须 160）
     * @param[out] pOut 输出帧
     * @return true 成功
     */
    bool process(const float* pCapture, const float* pReference, int32_t s32Frames,
                 float* pOut) override {
        bool bRet = false;
        const float* pRefSrc[1];
        float* pCapDst[1];
        const float* pCapSrc[1];
        float* pRefDst[1];

        do {
            if (nullptr == pCapture || nullptr == pOut || 160 != s32Frames ||
                nullptr == m_spApm.get()) {
                break;
            }
            if (nullptr != pReference) {
                m_vecRef.assign(pReference, pReference + 160);
            } else {
                m_vecRef.assign(160, 0.0F);
            }
            m_vecRefOut.assign(160, 0.0F);
            pRefSrc[0] = m_vecRef.data();
            pRefDst[0] = m_vecRefOut.data();
            if (webrtc::AudioProcessing::kNoError !=
                m_spApm->ProcessReverseStream(pRefSrc, m_stStream, m_stStream, pRefDst)) {
                break;
            }
            pCapSrc[0] = pCapture;
            pCapDst[0] = pOut;
            if (webrtc::AudioProcessing::kNoError !=
                m_spApm->ProcessStream(pCapSrc, m_stStream, m_stStream, pCapDst)) {
                break;
            }
            bRet = true;
        } while (0);

        return bRet;
    }

    void reset() override {
        m_spApm = nullptr;
        return;
    }

    const char* name() const override { return "webrtc"; }

private:
    rtc::scoped_refptr<webrtc::AudioProcessing> m_spApm;
    webrtc::StreamConfig m_stStream{16000, 1, false};
    std::vector<float> m_vecRef;
    std::vector<float> m_vecRefOut;
};
#endif

}  // namespace

/**
 * @fn isWebrtcApmAvailable
 * @brief WebRTC APM 是否已链接
 * @return true 可用
 */
bool isWebrtcApmAvailable() {
#ifdef NAWA_WITH_WEBRTC_APM
    return true;
#else
    return false;
#endif
}

/**
 * @fn createWebrtcProcessor
 * @brief 创建 AEC3 处理器
 * @param[out] sReason 不可用原因
 * @return 处理器实例
 */
std::unique_ptr<IAudioProcessor> createWebrtcProcessor(std::string& sReason) {
    std::unique_ptr<IAudioProcessor> upRet;

#ifdef NAWA_WITH_WEBRTC_APM
    sReason.clear();
    upRet = std::make_unique<WebrtcProcessor>();
#else
    sReason = "AEC3 backend unavailable: NAWA_WITH_WEBRTC_APM is off or WebRTC APM not linked";
#endif
    return upRet;
}

}  // namespace nawa
// [AI-END]
