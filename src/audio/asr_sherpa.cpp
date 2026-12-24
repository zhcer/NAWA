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

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <numeric>
#include <cstring>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <vector>

#include "nawa/common/log.h"
#include "nawa/identity.h"
#include "nawa/learning.h"

#ifdef NAWA_WITH_AUDIO
#include "sherpa-onnx/c-api/c-api.h"
#include "nawa/audio/wakenet.h"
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

/// 与 AsrConfig 内置默认值保持一致；未显式配置时不得把它当作静态唤醒词加载。
constexpr const char* kBuiltinDefaultKeywords =
    "n à w á @nawa\nn ā w ā @nawa\nn à w ā @nawa";

bool safeScopeComponent(const std::string& scope) {
    if (scope.empty() || scope == "." || scope == ".." || scope.size() > 128) {
        return false;
    }
    for (const unsigned char ch : scope) {
        if (ch == '/' || ch == '\\' || ch == ':' || ch < 0x20U || ch == 0x7FU) {
            return false;
        }
    }
    return true;
}

std::string trimKeywordLine(const std::string& line) {
    const auto begin = line.find_first_not_of(" \t");
    if (begin == std::string::npos) {
        return std::string();
    }
    const auto end = line.find_last_not_of(" \t");
    return line.substr(begin, end - begin + 1);
}

template <typename T>
std::string normalizeKeywords(const T& value) {
    std::vector<std::string> lines;
    auto appendText = [&](const std::string& text) {
        std::size_t pos = 0;
        while (pos <= text.size()) {
            const auto end = text.find_first_of("\r\n", pos);
            const std::string line = trimKeywordLine(
                text.substr(pos, end == std::string::npos ? std::string::npos : end - pos));
            if (!line.empty()) {
                lines.push_back(line);
            }
            if (end == std::string::npos) {
                break;
            }
            pos = end + 1;
        }
    };

    using Value = std::decay_t<T>;
    if constexpr (std::is_convertible_v<const Value&, std::string_view>) {
        appendText(std::string(static_cast<std::string_view>(value)));
    } else {
        for (const auto& item : value) {
            using Item = std::decay_t<decltype(item)>;
            if constexpr (std::is_convertible_v<const Item&, std::string_view>) {
                appendText(std::string(static_cast<std::string_view>(item)));
            }
        }
    }

    std::unordered_set<std::string> seen;
    std::string out;
    for (const auto& line : lines) {
        if (!seen.insert(line).second) {
            continue;
        }
        if (!out.empty()) {
            out.push_back('\n');
        }
        out += line;
    }
    return out;
}

bool hasExplicitKeywords(const AsrConfig& cfg) {
    if (cfg.m_sKeywords.empty()) {
        return false;
    }
    const std::string configured = normalizeKeywords(cfg.m_sKeywords);
    const std::string defaults = normalizeKeywords(std::string(kBuiltinDefaultKeywords));
    return !configured.empty() && configured != defaults;
}

std::string joinPath(const std::string& base, const std::string& child) {
    if (base.empty()) {
        return child;
    }
    if (base.back() == '/' || base.back() == '\\') {
        return base + child;
    }
    return base + "/" + child;
}

std::string withTrailingSlash(std::string path) {
    if (!path.empty() && path.back() != '/' && path.back() != '\\') {
        path.push_back('/');
    }
    return path;
}

/// 动态 KWS/WakeNet 模型唯一允许的目录：<kws_dir>/wakenet/<scope>。
std::string identityWakeDir(const std::string& kwsDir, const std::string& scope) {
    return joinPath(joinPath(kwsDir, "wakenet"), scope);
}

bool regularFile(const std::string& path) {
    try {
        std::error_code ec;
        const bool ok = std::filesystem::is_regular_file(std::filesystem::u8path(path), ec);
        return ok && !ec;
    } catch (...) {
        return false;
    }
}

bool existingDirectory(const std::string& path) {
    try {
        std::error_code ec;
        const bool ok = std::filesystem::is_directory(std::filesystem::u8path(path), ec);
        return ok && !ec;
    } catch (...) {
        return false;
    }
}

std::string currentIdentityScope() {
    try {
        if (!identity::active()) {
            return std::string();
        }
        const std::string scope(identity::scope());
        return safeScopeComponent(scope) ? scope : std::string();
    } catch (...) {
        return std::string();
    }
}

using IdentityRevision = std::decay_t<decltype(identity::revision())>;

IdentityRevision currentIdentityRevision() {
    try {
        return identity::revision();
    } catch (...) {
        return IdentityRevision{};
    }
}

std::string currentIdentityKeywords() {
    try {
        auto words = identity::keywords();
        return normalizeKeywords(words);
    } catch (...) {
        return std::string();
    }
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
        if (m_kwsStream) {
            SherpaOnnxDestroyOnlineStream(m_kwsStream);
            m_kwsStream = nullptr;
        }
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
            cfg = stAsr;
            if (stAsr.m_bLiveInput && stAsr.m_bWake && !initWake(stAsr)) {
                // 唤醒模型缺失或尚未命名时只降级唤醒能力，不能阻断 VAD/ASR 启动。
                logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,
                           "[asr] wake unavailable, continue with vad/asr only");
            }
            m_sVadModel = stVad.m_sModel;
            m_sModelPath = stAsr.m_sModel;
            m_s32SampleRate = 16000;
            m_s32MaxSegmentMs = stVad.m_s32MaxSegmentMs > 0 ? stVad.m_s32MaxSegmentMs : 8000;
            m_s32MinSilenceMs = stVad.m_s32MinSilenceMs > 0 ? stVad.m_s32MinSilenceMs : 500;

            std::memset(&stVadCfg, 0, sizeof(stVadCfg));
            stVadCfg.silero_vad.model = m_sVadModel.c_str();
            stVadCfg.silero_vad.threshold = stVad.m_f32Threshold;
            stVadCfg.silero_vad.min_silence_duration =
                static_cast<float>(stVad.m_s32MinSilenceMs) / 1000.0F;
            stVadCfg.silero_vad.min_speech_duration =
                static_cast<float>(stVad.m_s32MinSpeechMs) / 1000.0F;
            // 仅唤醒识别器使用短语音参数，保留普通转写和克隆录音原有配置。
            if (wakeActive() && stAsr.m_f32WakeVadThreshold>0 && stAsr.m_f32WakeVadThreshold<1) {
                stVadCfg.silero_vad.threshold=stAsr.m_f32WakeVadThreshold;
            }
            if (wakeActive() && stAsr.m_s32WakeMinSpeechMs>0 && stAsr.m_s32WakeMinSpeechMs<stVad.m_s32MaxSegmentMs) {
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
        refreshIdentityWake();
        m_total+=s32Count;
        m_s64TsMs = s64TsMs;
        if (m_wakeNetOpen) {
            m_wakeNet.accept(pSamples, s32Count);
        }
        {
            ModelCall vad(wakeRuntime().vad,"音频分帧");
            SherpaOnnxVoiceActivityDetectorAcceptWaveform(m_pVad, pSamples, s32Count);
        }
        processStreamKws(pSamples, s32Count);
        expireStreamHits();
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

        refreshIdentityWake();
        if (nullptr != m_pVad) {
            SherpaOnnxVoiceActivityDetectorFlush(m_pVad);
            s32Ret = drainSegments();
        }
        clearStreamHits();
        recreateKwsStream(m_total);
        if (m_wakeNetOpen) {
            m_wakeNet.reset();
            m_wakeNetBaseSample = m_total;
        }
        return s32Ret;
    }

    /**
     * @fn reset
     * @brief 清空 VAD 断句状态与采样累计，避免拼接不连续语句
     * @return 无
     */
    void reset() override {
        refreshIdentityWake();
        if (nullptr != m_pVad) {
            SherpaOnnxVoiceActivityDetectorReset(m_pVad);
        }
        m_total = 0;
        m_s64TsMs = 0;
        m_keyword.clear();
        firstMs = lastMs = -1;
        clearStreamHits();
        recreateKwsStream(0);
        if (m_wakeNetOpen) {
            m_wakeNet.reset();
            m_wakeNetBaseSample = 0;
        }
        learning::clear();
        return;
    }

private:
    struct StreamHit {
        int64_t beginSample=0;
        int64_t endSample=0;
        int64_t detectedSample=0;
        std::string keyword;
        bool matched=false;
        bool confirmed=false;
    };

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
            const int64_t segBeginSample = pSeg->start;
            const int64_t segEndSample = pSeg->start + pSeg->n;
            StreamHit stStreamHit;
            const bool hasStreamHit = takeStreamHit(segBeginSample, segEndSample, stStreamHit);
            const bool earlyConfirmed = hasStreamHit && stStreamHit.confirmed;
            const bool wakeRequired = wakeActive();
            stUtt.m_bAdmitted=wakeRequired;
            bool overlapEcho = false;
            bool speakerRejected = false;
            if (wakeRequired && !admit(pSeg->samples,pSeg->n,end,segBeginSample,segEndSample,
                                hasStreamHit ? &stStreamHit : nullptr, stUtt.m_bKeyword,
                                overlapEcho, speakerRejected)) {
                // 仅保存未通过 KWS 的短语候选，排除声纹拒绝与重叠回声，避免收集长对话。
                if (!speakerRejected && !overlapEcho &&
                    pSeg->n > 0 && pSeg->n <= 32000) {
                    learning::observe(pSeg->samples, pSeg->n, false);
                }
                SherpaOnnxDestroySpeechSegment(pSeg);
                SherpaOnnxVoiceActivityDetectorPop(m_pVad);
                continue;
            }
            if (hasStreamHit) {
                const int64_t leadSamples=std::max<int64_t>(0,m_total-stStreamHit.detectedSample);
                wakeRuntime().streamLeadMs.store(static_cast<int>(leadSamples/16));
            }
            if (true == stUtt.m_bKeyword && !earlyConfirmed &&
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
                if(stUtt.wakeOnly && !overlapEcho) {
                    learning::observe(pSeg->samples, pSeg->n, true);
                }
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
    const SherpaOnnxOnlineStream* m_kwsStream=nullptr;
    int64_t m_kwsBaseSample=0;
    std::vector<StreamHit> m_streamHits;
    std::string m_lastStreamKeyword;
    int64_t m_lastStreamBegin=-1,m_lastStreamEnd=-1;
    WakeNet m_wakeNet;
    bool m_wakeNetOpen=false;
    int64_t m_wakeNetBaseSample=0;
    int32_t m_s32MaxSegmentMs=8000,m_s32MinSilenceMs=500;
    const SherpaOnnxSpeakerEmbeddingExtractor* m_voice=nullptr;
    std::vector<float> m_reference;
    float m_threshold=0.55f;
    float m_retrySpeed=1.f;
    bool m_kwsLegacy=false;
    bool m_identityMode=false;
    std::string m_identityScope;
    IdentityRevision m_identityRevision{};
    std::string m_activeKeywords;

    bool wakeActive() const {
        return m_kws != nullptr || m_wakeNetOpen;
    }

    void clearStreamHits() {
        m_streamHits.clear();
        m_lastStreamKeyword.clear();
        m_lastStreamBegin=m_lastStreamEnd=-1;
    }

    void recreateKwsStream(int64_t baseSample) {
        if(m_kwsStream) {
            SherpaOnnxDestroyOnlineStream(m_kwsStream);
            m_kwsStream=nullptr;
        }
        if(m_kws) {
            m_kwsStream=SherpaOnnxCreateKeywordStream(m_kws);
        }
        m_kwsBaseSample=baseSample;
    }

    void expireStreamHits() {
        const int64_t keep=int64_t(std::max(0,m_s32MaxSegmentMs)+
            std::max(0,m_s32MinSilenceMs)+1000)*16;
        m_streamHits.erase(std::remove_if(m_streamHits.begin(),m_streamHits.end(),
            [&](const StreamHit& hit){return hit.endSample+keep<m_total;}),
            m_streamHits.end());
    }

    static int64_t sampleDistance(int64_t a,int64_t b) {
        return a>=b ? a-b : b-a;
    }

    bool duplicateStreamHit(const StreamHit& hit) const {
        const int64_t tolerance=320;
        if(!m_lastStreamKeyword.empty() && hit.keyword==m_lastStreamKeyword &&
           sampleDistance(hit.beginSample,m_lastStreamBegin)<=tolerance &&
           sampleDistance(hit.endSample,m_lastStreamEnd)<=tolerance) {
            return true;
        }
        for(const auto& pending:m_streamHits) {
            if(pending.keyword==hit.keyword &&
               sampleDistance(hit.beginSample,pending.beginSample)<=tolerance &&
               sampleDistance(hit.endSample,pending.endSample)<=tolerance) {
                return true;
            }
        }
        return false;
    }

    void processStreamKws(const float* pSamples,int32_t s32Count) {
        if(!m_kws || !m_kwsStream) return;
        std::vector<StreamHit> candidates;
        candidates.reserve(2);
        {
            ModelCall call(wakeRuntime().kws,"流式唤醒检测");
            SherpaOnnxOnlineStreamAcceptWaveform(m_kwsStream,16000,pSamples,s32Count);
            bool anyHit=false;
            while(SherpaOnnxIsKeywordStreamReady(m_kws,m_kwsStream)) {
                SherpaOnnxDecodeKeywordStream(m_kws,m_kwsStream);
                auto* result=SherpaOnnxGetKeywordResult(m_kws,m_kwsStream);
                if(result) {
                    if(result->keyword && result->keyword[0]) {
                        anyHit=true;
                        double firstSec=result->start_time;
                        double lastSec=result->start_time;
                        if(result->count>0 && result->timestamps) {
                            firstSec+=result->timestamps[0];
                            lastSec+=result->timestamps[result->count-1];
                        }
                        const int64_t maxSample=std::max<int64_t>(0,m_total);
                        int64_t beginSample=m_kwsBaseSample+
                            static_cast<int64_t>(firstSec*16000.0+(firstSec>=0.0?0.5:-0.5));
                        int64_t endSample=m_kwsBaseSample+
                            static_cast<int64_t>(lastSec*16000.0+(lastSec>=0.0?0.5:-0.5));
                        beginSample=std::clamp<int64_t>(beginSample,0,maxSample);
                        endSample=std::clamp<int64_t>(endSample,0,maxSample);
                        if(endSample<beginSample) endSample=beginSample;
                        StreamHit hit;
                        hit.beginSample=beginSample;
                        hit.endSample=endSample;
                        hit.detectedSample=m_total;
                        hit.keyword=safeText(result->keyword);
                        hit.matched=true;
                        candidates.push_back(std::move(hit));
                    }
                    SherpaOnnxDestroyKeywordResult(result);
                }
            }
            if(anyHit) {
                // 重建流以重置内部时间基线；新流从当前采样位置开始计时。
                recreateKwsStream(m_total);
            }
        }
        auto& state=wakeRuntime();
        bool fire=false;
        for(auto& candidate:candidates) {
            if(duplicateStreamHit(candidate)) continue;
            m_lastStreamKeyword=candidate.keyword;
            m_lastStreamBegin=candidate.beginSample;
            m_lastStreamEnd=candidate.endSample;
            m_streamHits.push_back(candidate);
            ++state.streamHits;
            StreamHit& hit=m_streamHits.back();
            if(!m_voice) {
                const int64_t hitMs=m_s64TsMs-
                    std::max<int64_t>(0,m_total-hit.endSample)*1000LL/16000;
                if(!state.overlap(hitMs)) {
                    bool anyConfirmed=false;
                    for(const auto& pending:m_streamHits) {
                        if(pending.confirmed) {
                            anyConfirmed=true;
                            break;
                        }
                    }
                    if(!anyConfirmed && static_cast<bool>(m_fnKeywordConfirmed)) {
                        hit.confirmed=true;
                        fire=true;
                    }
                }
            }
        }
        if(fire && static_cast<bool>(m_fnKeywordConfirmed)) {
            m_fnKeywordConfirmed();
        }
    }

    bool takeStreamHit(int64_t segBeginSample,int64_t segEndSample,StreamHit& out) {
        bool found=false;
        bool confirmed=false;
        StreamHit chosen;
        std::vector<StreamHit> remaining;
        remaining.reserve(m_streamHits.size());
        for(const auto& hit:m_streamHits) {
            const bool overlap=hit.beginSample<segEndSample && hit.endSample>=segBeginSample;
            if(!overlap) {
                remaining.push_back(hit);
                continue;
            }
            if(!found || hit.beginSample<chosen.beginSample) {
                chosen=hit;
            }
            found=true;
            if(hit.confirmed) confirmed=true;
        }
        m_streamHits.swap(remaining);
        if(found) {
            out=std::move(chosen);
            out.matched=true;
            out.confirmed=confirmed;
        }
        return found;
    }

    std::string fallbackKeyword() const {
        std::string line=m_activeKeywords;
        const auto nl=line.find_first_of("\r\n");
        if(nl!=std::string::npos) line.resize(nl);
        const auto at=line.find('@');
        if(at!=std::string::npos) line=line.substr(at+1);
        while(!line.empty() && (line.back()==' ' || line.back()=='\t')) line.pop_back();
        while(!line.empty() && (line.front()==' ' || line.front()=='\t')) line.erase(line.begin());
        if(line.empty() && m_kwsLegacy) line="wake";
        return line;
    }

    std::vector<float> embedding(const SherpaOnnxSpeakerEmbeddingExtractor* extractor,
                                 const float* samples,int count) {
        std::vector<float> out;
        if(!extractor) return out;
        const auto* stream=SherpaOnnxSpeakerEmbeddingExtractorCreateStream(extractor);
        if(!stream) return out;
        SherpaOnnxOnlineStreamAcceptWaveform(stream,16000,samples,count);
        SherpaOnnxOnlineStreamInputFinished(stream);
        if(SherpaOnnxSpeakerEmbeddingExtractorIsReady(extractor,stream)) {
            auto data=SherpaOnnxSpeakerEmbeddingExtractorComputeEmbedding(extractor,stream);
            if(data) {
                out.assign(data,data+SherpaOnnxSpeakerEmbeddingExtractorDim(extractor));
                SherpaOnnxSpeakerEmbeddingExtractorDestroyEmbedding(data);
                const float norm=std::sqrt(std::inner_product(out.begin(),out.end(),out.begin(),0.f));
                if(norm>0) {for(auto& v:out) v/=norm;} else out.clear();
            }
        }
        SherpaOnnxDestroyOnlineStream(stream);
        return out;
    }

    void teardownWake() {
        clearStreamHits();
        if(m_kwsStream) {
            SherpaOnnxDestroyOnlineStream(m_kwsStream);
            m_kwsStream=nullptr;
        }
        if(m_kws) {
            SherpaOnnxDestroyKeywordSpotter(m_kws);
            m_kws=nullptr;
        }
        if(m_voice) {
            SherpaOnnxDestroySpeakerEmbeddingExtractor(m_voice);
            m_voice=nullptr;
        }
        m_reference.clear();
        m_kwsBaseSample=m_total;
        m_wakeNetBaseSample=m_total;
        m_wakeNet=WakeNet();
        m_wakeNetOpen=false;
        m_retrySpeed=1.f;
        m_activeKeywords.clear();
        wakeRuntime().ready=false;
        wakeRuntime().streamLeadMs.store(-1);
    }

    bool buildWake(const AsrConfig& inCfg,const std::string& modelDir,
                   const std::string& wakeNetDir,const std::string& keywords) {
        if(keywords.empty()) {
            return false;
        }
        m_activeKeywords=keywords;
        const auto dir=withTrailingSlash(modelDir);
        const auto enc=dir+"encoder-epoch-12-avg-2-chunk-16-left-64.int8.onnx";
        const auto dec=dir+"decoder-epoch-12-avg-2-chunk-16-left-64.onnx";
        const auto join=dir+"joiner-epoch-12-avg-2-chunk-16-left-64.int8.onnx";
        const auto tokens=dir+"tokens.txt";
        bool modelsReady=true;
        for(const auto& file:{enc,dec,join,tokens}) {
            if(!regularFile(file)) {
                modelsReady=false;
                break;
            }
        }
        m_retrySpeed=std::clamp(inCfg.m_f32KwsRetrySpeed,0.70f,1.f);
        if(modelsReady) {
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
            k.keywords_threshold=std::clamp(inCfg.m_f32KwsThreshold,0.05f,1.f);
            k.num_trailing_blanks=1;
            k.keywords_buf=m_activeKeywords.c_str();
            k.keywords_buf_size=static_cast<int>(m_activeKeywords.size());
            m_kws=SherpaOnnxCreateKeywordSpotter(&k);
            if(!m_kws) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,"[asr] create kws failed: %s",modelDir.c_str());
            }
        } else {
            logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,"[asr] kws model unavailable: %s",modelDir.c_str());
        }

        if(!inCfg.m_sSpeakerReference.empty()) {
            if(inCfg.m_f32SpeakerThreshold<0.f || inCfg.m_f32SpeakerThreshold>1.f) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,"[asr] invalid speaker threshold, skip speaker check");
            } else if(!regularFile(inCfg.m_sSpeakerModel)) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,"[asr] speaker model unavailable: %s",
                           inCfg.m_sSpeakerModel.c_str());
            } else {
                SherpaOnnxSpeakerEmbeddingExtractorConfig model{};
                model.model=inCfg.m_sSpeakerModel.c_str();
                model.num_threads=1;
                model.provider="cpu";
                auto* extractor=SherpaOnnxCreateSpeakerEmbeddingExtractor(&model);
                if(!extractor) {
                    logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,"[asr] create speaker extractor failed");
                } else {
                    const auto* wave=SherpaOnnxReadWave(inCfg.m_sSpeakerReference.c_str());
                    if(wave) {
                        if(wave->sample_rate==16000) {
                            m_reference=embedding(extractor,wave->samples,wave->num_samples);
                        }
                        SherpaOnnxFreeWave(wave);
                    }
                    if(m_reference.empty()) {
                        SherpaOnnxDestroySpeakerEmbeddingExtractor(extractor);
                        logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,
                                   "[asr] speaker reference unavailable, skip speaker check");
                    } else {
                        m_voice=extractor;
                        m_threshold=inCfg.m_f32SpeakerThreshold;
                    }
                }
            }
        }

        if(m_kws) {
            recreateKwsStream(m_total);
            if(!m_kwsStream) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,"[asr] streaming kws unavailable, use segment fallback");
            }
        }
        if(existingDirectory(wakeNetDir)) {
            m_wakeNet.open(wakeNetDir);
            m_wakeNetOpen=true;
            m_wakeNet.reset();
            m_wakeNetBaseSample=m_total;
        } else if(!m_kws) {
            logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,"[asr] wakenet unavailable: %s",wakeNetDir.c_str());
        }
        if(!wakeActive()) {
            if(m_voice) {
                SherpaOnnxDestroySpeakerEmbeddingExtractor(m_voice);
                m_voice=nullptr;
            }
            m_reference.clear();
        }
        wakeRuntime().ready=wakeActive();
        return wakeActive();
    }

    bool initWake(const AsrConfig& inCfg) {
        teardownWake();
        m_kwsLegacy=false;
        m_identityMode=false;
        m_identityScope.clear();
        m_identityRevision=IdentityRevision{};
        m_activeKeywords.clear();

        if(hasExplicitKeywords(inCfg)) {
            // 显式配置 keywords 时沿用旧静态 KWS/唤醒模型目录。
            m_kwsLegacy=true;
            const auto wakeDir=joinPath(inCfg.m_sKwsDir,"wakenet");
            if(!buildWake(inCfg,inCfg.m_sKwsDir,wakeDir,inCfg.m_sKeywords)) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,
                           "[asr] legacy kws unavailable, continue without wake");
                return false;
            }
            return true;
        }

        // 未显式配置：未命名不加载任何静态唤醒词/默认 wakenet。
        m_identityMode=true;
        m_identityScope=currentIdentityScope();
        m_identityRevision=currentIdentityRevision();
        if(m_identityScope.empty()) {
            logMessage(LogLevel::NAWA_LOG_LEVEL_INFO,
                       "[asr] identity not named, dynamic kws disabled");
            return false;
        }
        const auto keywords=currentIdentityKeywords();
        if(keywords.empty()) {
            logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,
                       "[asr] identity %s has no kws keywords",m_identityScope.c_str());
            return false;
        }
        const auto scopedDir=identityWakeDir(inCfg.m_sKwsDir,m_identityScope);
        if(!buildWake(inCfg,scopedDir,scopedDir,keywords)) {
            logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,
                       "[asr] dynamic kws unavailable for scope %s",m_identityScope.c_str());
            return false;
        }
        return true;
    }

    void refreshIdentityWake() {
        if(!m_identityMode) {
            return;
        }
        const auto scope=currentIdentityScope();
        const auto revision=currentIdentityRevision();
        if(scope==m_identityScope && revision==m_identityRevision) {
            return;
        }
        // identity 作用域或版本变化：先清理旧流命中、唤醒时间与学习候选，再重建 KWS。
        clearStreamHits();
        m_keyword.clear();
        firstMs=lastMs=-1;
        learning::clear();
        teardownWake();
        m_identityMode=true;
        m_identityScope=scope;
        m_identityRevision=revision;
        if(scope.empty()) {
            logMessage(LogLevel::NAWA_LOG_LEVEL_INFO,
                       "[asr] identity cleared, dynamic kws unloaded");
            return;
        }
        const auto keywords=currentIdentityKeywords();
        if(keywords.empty()) {
            logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,
                       "[asr] identity %s has no kws keywords",scope.c_str());
            return;
        }
        const auto scopedDir=identityWakeDir(cfg.m_sKwsDir,scope);
        if(!buildWake(cfg,scopedDir,scopedDir,keywords)) {
            logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,
                       "[asr] dynamic kws unavailable for scope %s",scope.c_str());
        }
    }

    bool detectKeyword(const float* samples,int n) {
        if(!m_kws) return false;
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

    bool admit(const float* samples,int n,int64_t end,int64_t segBeginSample,int64_t segEndSample,
               const StreamHit* preHit,bool& keyword,bool& overlapEcho,bool& speakerRejected) {
        auto& state=wakeRuntime();
        const int64_t begin=end-n*1000LL/16000;
        const bool gaze=m_voice && state.gazeWake && state.gazeUntil>=end;
        const auto expires=state.until.load();
        const bool overlap=state.overlap(begin);
        overlapEcho=overlap;
        speakerRejected=false;
        const bool required=overlap || (!gaze && (expires<=begin || expires==0));
        if(preHit && preHit->matched) {
            keyword=true;
            const std::string streamKeyword=preHit->keyword;
            const int streamFirst=static_cast<int>((preHit->beginSample-segBeginSample)*1000LL/16000);
            const int streamLast=static_cast<int>((preHit->endSample-segBeginSample)*1000LL/16000);
            m_keyword=streamKeyword;
            firstMs=streamFirst;
            lastMs=streamLast;
            if(n/16<=950) {
                bool precise=false;
                {
                    ModelCall kws(state.kws,"唤醒短语时间核验");
                    precise=detectKeyword(samples,n);
                }
                if(!precise) {
                    m_keyword=streamKeyword;
                    firstMs=streamFirst;
                    lastMs=streamLast;
                }
            }
            if(firstMs<0 && lastMs>=0) firstMs=0;
            ++state.hits;
        } else if(required || n<=16000) {
            bool hit=false;
            if(m_kws) {
                ModelCall kws(state.kws,state.overlap(begin)?"播报期间检测打断":required?"待机语音":"会话短句");
                hit=detectKeyword(samples,n);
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
            }
            if(!hit && m_wakeNetOpen && !state.overlap(begin) &&
               m_wakeNet.hit(segBeginSample-m_wakeNetBaseSample,segEndSample-m_wakeNetBaseSample)) {
                hit=true;
                m_keyword=fallbackKeyword();
                firstMs=lastMs=-1;
            }
            if(!hit && required) return false;
            keyword=hit;
            if(hit) ++state.hits;
        } else {
            keyword=false;
        }
        if(m_voice) {
            ModelCall speaker(state.speaker,"注册声纹核验");
            const auto v=embedding(m_voice,samples,n);
            if(v.size()!=m_reference.size() ||
               std::inner_product(v.begin(),v.end(),m_reference.begin(),0.f)<m_threshold) {
                ++state.denied;
                speakerRejected=true;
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
