/**
 * @file asr_sherpa.cpp
 * @brief sherpa-onnx 离线识别实现：Silero VAD、声学唤醒及 Paraformer / SenseVoice 离线识别
 * @date 2026-12-13
 * @details VAD 与识别器均用 sherpa 的 C API；SenseVoice 自带 lang/emotion/event 标签
 */
// [AI-BEGIN]
#include "nawa/audio/wake_runtime.h"
#include <fstream>
#include "nawa/audio/ispeech_recognizer.h"

#include <chrono>
#include <filesystem>
#include <numeric>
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

const SherpaOnnxOfflineRecognizer* createModel(const AsrConfig& cfg,const std::string& backend,
                                                const std::string& model,const std::string& tokens) {
    if(!std::ifstream(model) || !std::ifstream(tokens)) return nullptr;
    SherpaOnnxOfflineRecognizerConfig c{};
    c.feat_config.sample_rate=16000;
    c.feat_config.feature_dim=80;
    if(backend=="paraformer") c.model_config.paraformer.model=model.c_str();
    else {
        c.model_config.sense_voice.model=model.c_str();
        c.model_config.sense_voice.language=cfg.m_sLanguage.c_str();
        c.model_config.sense_voice.use_itn=cfg.m_bUseItn;
    }
    c.model_config.tokens=tokens.c_str();
    c.model_config.num_threads=cfg.m_s32Threads>0?cfg.m_s32Threads:2;
    c.model_config.provider="cpu";
    c.decoding_method="greedy_search";
    c.max_active_paths=4;
    return SherpaOnnxCreateOfflineRecognizer(&c);
}

void decode(const SherpaOnnxOfflineRecognizer* model,const float* samples,int count,Utterance& u) {
    const auto start=std::chrono::steady_clock::now();
    if(auto stream=SherpaOnnxCreateOfflineStream(model)) {
        SherpaOnnxAcceptWaveformOffline(stream,16000,samples,count);
        SherpaOnnxDecodeOfflineStream(model,stream);
        if(auto result=SherpaOnnxGetOfflineStreamResult(stream)) {
            u.m_sText=safeText(result->text);
            u.m_sLang=normalizeTag(safeText(result->lang));
            u.m_sEmotion=normalizeTag(safeText(result->emotion));
            u.m_sEvent=normalizeTag(safeText(result->event));
            SherpaOnnxDestroyOfflineRecognizerResult(result);
        }
        SherpaOnnxDestroyOfflineStream(stream);
    }
    u.m_s32LatencyMs=int(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now()-start).count());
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
        if (secondary) SherpaOnnxDestroyOfflineRecognizer(secondary);
        if (m_kws) SherpaOnnxDestroyKeywordSpotter(m_kws);
        if (m_voice) SherpaOnnxDestroySpeakerEmbeddingExtractor(m_voice);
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
     * @brief 加载 VAD、配置的识别模型及可选唤醒和复核模型
     * @param[in] stVad VAD 配置
     * @param[in] stAsr ASR 配置
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool init(const VadConfig& stVad, const AsrConfig& stAsr, std::string& sErr) override {
        bool bRet = false;
        SherpaOnnxVadModelConfig stVadCfg;


        do {
            if (stAsr.m_bLiveInput && stAsr.m_bWake && !initWake(stAsr)) {
                sErr="wake or speaker model unavailable; check asr paths and 16k reference";
                break;
            }
            m_sVadModel = stVad.m_sModel;
            m_sModelPath = stAsr.m_sModel;
            m_s32SampleRate = 16000;

            std::memset(&stVadCfg, 0, sizeof(stVadCfg));
            stVadCfg.silero_vad.model = m_sVadModel.c_str();
            stVadCfg.silero_vad.threshold = stVad.m_f32Threshold;
            stVadCfg.silero_vad.min_silence_duration =
                static_cast<float>(stVad.m_s32MinSilenceMs) / 1000.0F;
            stVadCfg.silero_vad.min_speech_duration =
                static_cast<float>(stVad.m_s32MinSpeechMs) / 1000.0F;
            // 仅唤醒识别器使用短语音参数，保留普通转写和克隆录音原有配置。
            if (m_kws && stAsr.m_f32WakeVadThreshold>0 && stAsr.m_f32WakeVadThreshold<1) {
                stVadCfg.silero_vad.threshold=stAsr.m_f32WakeVadThreshold;
            }
            if (m_kws && stAsr.m_s32WakeMinSpeechMs>0 && stAsr.m_s32WakeMinSpeechMs<stVad.m_s32MaxSegmentMs) {
                stVadCfg.silero_vad.min_speech_duration=stAsr.m_s32WakeMinSpeechMs/1000.f;
            }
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

            cfg=stAsr;
            if(cfg.m_sBackend!="sensevoice" && cfg.m_sBackend!="paraformer") {
                sErr="Unsupported ASR backend";
                break;
            }
            m_pAsr=createModel(cfg,cfg.m_sBackend,cfg.m_sModel,cfg.m_sTokens);
            if(!cfg.m_sSecondaryModel.empty()) {
                const std::string other=cfg.m_sBackend=="sensevoice"?"paraformer":"sensevoice";
                secondary=createModel(cfg,other,cfg.m_sSecondaryModel,cfg.m_sSecondaryTokens);
                if(!secondary) logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,"[asr] secondary unavailable");
                if(!m_pAsr && secondary) {
                    std::swap(m_pAsr,secondary);
                    cfg.m_sBackend=other;
                    logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,"[asr] fallback to %s",other.c_str());
                }
            }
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
        m_total+=s32Count;
        m_s64TsMs = s64TsMs;
        {
            ModelCall vad(wakeRuntime().vad,"音频分帧");
            SherpaOnnxVoiceActivityDetectorAcceptWaveform(m_pVad, pSamples, s32Count);
        }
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
     * @fn setKeywordConfirmedHandler
     * @brief 注册 KWS/声纹核验通过回调
     * @param[in] fnHandler 回调
     * @return 无
     */
    void setKeywordConfirmedHandler(KeywordConfirmedHandler fnHandler) override {
        m_fnKeywordConfirmed = std::move(fnHandler);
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

    /**
     * @fn reset
     * @brief 清空 VAD 断句状态与采样累计，避免拼接不连续语句
     * @return 无
     */
    void reset() override {
        if (nullptr != m_pVad) {
            SherpaOnnxVoiceActivityDetectorReset(m_pVad);
        }
        m_total = 0;
        m_s64TsMs = 0;
        return;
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
        Utterance stUtt;
        UtteranceHandler fnHandler;

        while (0 == SherpaOnnxVoiceActivityDetectorEmpty(m_pVad)) {
            pSeg = SherpaOnnxVoiceActivityDetectorFront(m_pVad);
            if (nullptr == pSeg) {
                break;
            }
            stUtt=Utterance();
            const int64_t end=m_s64TsMs-std::max<int64_t>(0,m_total-pSeg->start-pSeg->n)*1000/16000;
            stUtt.m_bAdmitted=m_kws!=nullptr;
            if (m_kws && !admit(pSeg->samples,pSeg->n,end,stUtt.m_bKeyword)) {
                SherpaOnnxDestroySpeechSegment(pSeg);
                SherpaOnnxVoiceActivityDetectorPop(m_pVad);
                continue;
            }
            if (true == stUtt.m_bKeyword &&
                true == static_cast<bool>(m_fnKeywordConfirmed)) {
                m_fnKeywordConfirmed();
            }
            stUtt.m_s32Samples=pSeg->n;
            stUtt.m_s64TsMs=end;
            if(stUtt.m_bKeyword) {
                stUtt.keywordLabel=m_keyword;
                stUtt.lastTokenMs=lastMs;
                const int duration=pSeg->n/16;
                stUtt.wakeOnly=firstMs>=0 && firstMs<=240 && lastMs>=firstMs &&
                    duration<=950 && duration>=lastMs && duration-lastMs<=std::clamp(cfg.m_s32WakeTailMs,0,500);
            }
            stUtt.backend=cfg.m_sBackend;
            if(!stUtt.wakeOnly) {
                {
                    ModelCall call(wakeRuntime().asr,stUtt.m_bKeyword?"唤醒命中":"常规转写");
                    decode(m_pAsr,pSeg->samples,pSeg->n,stUtt);
                    stUtt.primary=stUtt.m_sText;
                }
                if(secondary && (pSeg->n<=16000 || stUtt.primary.empty() ||
                    (cfg.m_sBackend=="sensevoice" && stUtt.m_sLang!="zh"))) {
                    ModelCall call(wakeRuntime().asr,"第二模型复核");
                    Utterance result;
                    decode(secondary,pSeg->samples,pSeg->n,result);
                    stUtt.alternate=result.m_sText;
                    stUtt.alternateMs=result.m_s32LatencyMs;
                    if(stUtt.primary.empty()) stUtt.m_sText=stUtt.alternate;
                }
            }
            if(cfg.m_bCaptureSample && (stUtt.m_bKeyword || !stUtt.m_sText.empty())) {
                const int size=std::min(pSeg->n,160000)*2;
                std::string wav("RIFF....WAVEfmt \x10\0\0\0\1\0\1\0\x80\x3e\0\0\0\x7d\0\0\2\0\x10\0" "data....",44);
                const int total=size+36;
                std::memcpy(wav.data()+4,&total,4);
                std::memcpy(wav.data()+40,&size,4);
                for(int i=0;i<size/2;++i) {
                    const auto v=int16_t(std::clamp(pSeg->samples[i],-1.f,1.f)*32767);
                    wav.append(reinterpret_cast<const char*>(&v),2);
                }
                auto& rt=wakeRuntime();
                std::lock_guard<std::mutex> lock(rt.sampleMutex);
                rt.sampleWav=std::move(wav);
            }
            SherpaOnnxDestroySpeechSegment(pSeg);
            pSeg = nullptr;
            SherpaOnnxVoiceActivityDetectorPop(m_pVad);
            ++s32Ret;
            if (stUtt.m_bKeyword && stUtt.m_sText.empty()) stUtt.m_sText=m_keyword;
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
    KeywordConfirmedHandler m_fnKeywordConfirmed;
    std::string m_sVadModel;
    std::string m_sModelPath;
    AsrConfig cfg;
    const SherpaOnnxOfflineRecognizer* secondary=nullptr;
    int firstMs=-1,lastMs=-1;
    std::string m_keyword;
    int64_t m_total=0;
    const SherpaOnnxKeywordSpotter* m_kws=nullptr;
    const SherpaOnnxSpeakerEmbeddingExtractor* m_voice=nullptr;
    std::vector<float> m_reference;
    float m_threshold=0.55f;
    float m_retrySpeed=1.f;

    std::vector<float> embedding(const float* samples,int count) {
        std::vector<float> out;
        const auto* stream=SherpaOnnxSpeakerEmbeddingExtractorCreateStream(m_voice);
        if(!stream) return out;
        SherpaOnnxOnlineStreamAcceptWaveform(stream,16000,samples,count);
        SherpaOnnxOnlineStreamInputFinished(stream);
        if(SherpaOnnxSpeakerEmbeddingExtractorIsReady(m_voice,stream)) {
            auto data=SherpaOnnxSpeakerEmbeddingExtractorComputeEmbedding(m_voice,stream);
            if(data) {
                out.assign(data,data+SherpaOnnxSpeakerEmbeddingExtractorDim(m_voice));
                SherpaOnnxSpeakerEmbeddingExtractorDestroyEmbedding(data);
                const float norm=std::sqrt(std::inner_product(out.begin(),out.end(),out.begin(),0.f));
                if(norm>0) {for(auto& v:out) v/=norm;} else out.clear();
            }
        }
        SherpaOnnxDestroyOnlineStream(stream);
        return out;
    }

    bool initWake(const AsrConfig& cfg) {
        const auto dir=cfg.m_sKwsDir+"/";
        const auto enc=dir+"encoder-epoch-12-avg-2-chunk-16-left-64.int8.onnx";
        const auto dec=dir+"decoder-epoch-12-avg-2-chunk-16-left-64.onnx";
        const auto join=dir+"joiner-epoch-12-avg-2-chunk-16-left-64.int8.onnx";
        const auto tokens=dir+"tokens.txt";
        for(const auto& file:{enc,dec,join,tokens}) {
            if(!std::filesystem::is_regular_file(std::filesystem::u8path(file))) return false;
        }
        if(cfg.m_sKeywords.empty() || cfg.m_f32SpeakerThreshold<0.f || cfg.m_f32SpeakerThreshold>1.f) return false;
        SherpaOnnxKeywordSpotterConfig k{};
        k.feat_config.sample_rate=16000;
        k.feat_config.feature_dim=80;
        k.model_config.transducer.encoder=enc.c_str();
        k.model_config.transducer.decoder=dec.c_str();
        k.model_config.transducer.joiner=join.c_str();
        k.model_config.tokens=tokens.c_str();
        k.model_config.provider="cpu";
        k.model_config.num_threads=1;
        k.max_active_paths=4;
        k.keywords_score=3;
        k.keywords_threshold=std::clamp(cfg.m_f32KwsThreshold,0.05f,1.f);
        m_retrySpeed=std::clamp(cfg.m_f32KwsRetrySpeed,0.70f,1.f);
        k.num_trailing_blanks=1;
        k.keywords_buf=cfg.m_sKeywords.c_str();
        k.keywords_buf_size=static_cast<int>(cfg.m_sKeywords.size());
        m_kws=SherpaOnnxCreateKeywordSpotter(&k);
        if(!m_kws) return false;
        if(!cfg.m_sSpeakerReference.empty()) {
            if(!std::filesystem::is_regular_file(std::filesystem::u8path(cfg.m_sSpeakerModel))) return false;
            SherpaOnnxSpeakerEmbeddingExtractorConfig model{};
            model.model=cfg.m_sSpeakerModel.c_str();
            model.num_threads=1;
            model.provider="cpu";
            m_voice=SherpaOnnxCreateSpeakerEmbeddingExtractor(&model);
            if(!m_voice) return false;
            const auto* wave=SherpaOnnxReadWave(cfg.m_sSpeakerReference.c_str());
            if(!wave) return false;
            if(wave->sample_rate==16000) m_reference=embedding(wave->samples,wave->num_samples);
            SherpaOnnxFreeWave(wave);
            if(m_reference.empty()) return false;
            m_threshold=cfg.m_f32SpeakerThreshold;
        }
        wakeRuntime().ready=true;
        return true;
    }

    bool detectKeyword(const float* samples,int n) {
        auto* stream=SherpaOnnxCreateKeywordStream(m_kws);
        if(!stream) return false;
        SherpaOnnxOnlineStreamAcceptWaveform(stream,16000,samples,n);
        static const float tail[9600]={};
        SherpaOnnxOnlineStreamAcceptWaveform(stream,16000,tail,9600);
        bool hit=false;
        while(!hit && SherpaOnnxIsKeywordStreamReady(m_kws,stream)) {
            SherpaOnnxDecodeKeywordStream(m_kws,stream);
            auto* result=SherpaOnnxGetKeywordResult(m_kws,stream);
            hit=result && result->keyword && result->keyword[0];
            if(hit) {
                m_keyword=result->keyword;
                firstMs=lastMs=-1;
                if(result->count>0 && result->timestamps) {
                    firstMs=int(1000*(result->start_time+result->timestamps[0]));
                    lastMs=int(1000*(result->start_time+result->timestamps[result->count-1]));
                }
            }
            if(result) SherpaOnnxDestroyKeywordResult(result);
        }
        SherpaOnnxDestroyOnlineStream(stream);
        return hit;
    }

    bool admit(const float* samples,int n,int64_t end,bool& keyword) {
        auto& state=wakeRuntime();
        const int64_t begin=end-n*1000LL/16000;
        const bool gaze=m_voice && state.gazeWake && state.gazeUntil>=end;
        const auto expires=state.until.load();
        const bool required=state.overlap(begin) || (!gaze && (expires<=begin || expires==0));
        if(required || n<=16000) {
            ModelCall kws(state.kws,state.overlap(begin)?"播报期间检测打断":required?"待机语音":"会话短句");
            bool hit=detectKeyword(samples,n);
            // 非播报期间未命中时复查句首。声纹和 ASR 始终使用原始语速。
            if(!hit && m_retrySpeed<1.f && !state.overlap(begin) && n>1) {
                const int limit=std::min(n,24000);
                std::vector<float> slower;
                slower.reserve(static_cast<size_t>(limit/m_retrySpeed)+1);
                for(int i=0;i*m_retrySpeed<limit-1;++i) {
                    const float pos=i*m_retrySpeed;
                    const auto j=static_cast<int>(pos);
                    slower.push_back(samples[j]+(pos-j)*(samples[j+1]-samples[j]));
                }
                hit=detectKeyword(slower.data(),static_cast<int>(slower.size()));
                if(hit && firstMs>=0) { firstMs=int(firstMs*m_retrySpeed); lastMs=int(lastMs*m_retrySpeed); }
            }
            if(!hit && required) return false;
            keyword=hit;
            if(hit) ++state.hits;
        }
        if(m_voice) {
            ModelCall speaker(state.speaker,"注册声纹核验");
            const auto v=embedding(samples,n);
            if(v.size()!=m_reference.size() ||
               std::inner_product(v.begin(),v.end(),m_reference.begin(),0.f)<m_threshold) {
                ++state.denied;
                return false;
            }
        }
        return true;
    }

    int32_t m_s32SampleRate = 16000;
    int64_t m_s64TsMs = 0;
};

#endif  // NAWA_WITH_AUDIO

}  // namespace

std::vector<Utterance> compareSpeechSample(const AsrConfig& cfg,const std::string& wav) {
    std::vector<Utterance> out;
#ifdef NAWA_WITH_AUDIO
    if(wav.size()<=44) return out;
    std::vector<float> samples((wav.size()-44)/2);
    for(size_t i=0;i<samples.size();++i) {
        int16_t value;
        std::memcpy(&value,wav.data()+44+2*i,2);
        samples[i]=value/32768.f;
    }
    for(bool other:{false,true}) {
        const std::string backend=other?(cfg.m_sBackend=="sensevoice"?"paraformer":"sensevoice"):cfg.m_sBackend;
        auto model=createModel(cfg,backend,other?cfg.m_sSecondaryModel:cfg.m_sModel,
                               other?cfg.m_sSecondaryTokens:cfg.m_sTokens);
        if(!model) continue;
        Utterance u;
        decode(model,samples.data(),int(samples.size()),u);
        SherpaOnnxDestroyOfflineRecognizer(model);
        u.backend=backend;
        out.push_back(std::move(u));
    }
#endif
    return out;
}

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
