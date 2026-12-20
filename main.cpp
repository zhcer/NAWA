/**
 * @file main.cpp
 * @brief nawa 主程序：装配六层组件、主循环、切源命令与退出流程
 * @date 2026-12-06
 * @details 退出顺序有硬约束：先停线程池再关 Media Foundation 源
 */
// [AI-BEGIN]
#include "nawa/audio/wake_runtime.h"
#include <windows.h>

#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "nlohmann/json.hpp"
#include "nawa/audio/audio_track.h"
#include "nawa/audio/ispeech_recognizer.h"
#include "nawa/common/log.h"
#include "nawa/config/config.h"
#include "nawa/control/command_queue.h"
#include "nawa/control/control_api.h"
#include "nawa/control/runtime_stats.h"
#include "nawa/control/runtime_tunables.h"
#include "nawa/dialog/attention_gate.h"
#include "nawa/dialog/dialog_engine.h"
#include "nawa/dialog/intent.h"
#include "nawa/dialog/itts.h"
#include "nawa/dialog/ivoice_clone.h"
#include "nawa/dialog/prompt_builder.h"
#include "nawa/dialog/voice_profile.h"
#include "nawa/dialog/speech_echo.h"
#include "nawa/io/frame_source.h"
#include "nawa/model/infer_backend.h"
#include "nawa/pipeline/orchestrator.h"
#include "nawa/pipeline/runtime.h"
#include "nawa/preview/mjpeg_sink.h"
#include "nawa/preview/preview_hub.h"
#include "nawa/preview/rtp_sink.h"
#include "nawa/report/reporter.h"
#include "nawa/state/iperson_state_store.h"

namespace {

std::atomic<bool> g_bStop{false};


/// 剥掉自己的声音后，至少要有这么多「实义字」才算用户真的在说话。
/// ASR 对扬声器播放会幻觉出通顺短句，剥完常只剩 2~4 个字（"问我"/"懂想"），
/// 这类碎片提交给 LLM 只会得到更短的回复、进而被再次误判，形成自言自语死循环
constexpr size_t kMinBargeChars = 5;
/// 两次打断之间的最小间隔：防连打
constexpr int64_t kBargeCooldownMs = 1500;
/// 同一句话在窗口内重复出现，视为回声残留
constexpr int64_t kBargeDupWindowMs = 5000;
/// 熔断：窗口内打断次数达到该值，判定为误判死循环
constexpr int32_t kBargeBurstLimit = 3;
constexpr int64_t kBargeBurstWindowMs = 10000;
/// 熔断后的静默倾听时长：这段时间内播报中收到的识别一律丢弃
constexpr int64_t kListenOnlyMs = 8000;
/**
 * @fn getExeDirPath
 * @brief 获取可执行文件所在目录
 * @return 目录路径
 */
std::filesystem::path getExeDirPath() {
    wchar_t awchPath[MAX_PATH] = {0};
    std::filesystem::path pathRet;

    ::GetModuleFileNameW(nullptr, awchPath, MAX_PATH);
    pathRet = std::filesystem::path(awchPath).parent_path();
    return pathRet;
}

/**
 * @fn resolveExisting
 * @brief 在候选根目录中解析相对路径（便于从 build\ 或任意目录启动）
 * @param[in] sInput 输入路径（UTF-8；绝对或相对）
 * @param[in] vecRoots 候选根目录，按优先级排列
 * @return 命中的路径（UTF-8）；都不存在时原样返回
 */
std::string resolveExisting(const std::string& sInput, const std::vector<std::filesystem::path>& vecRoots) {
    std::string sRet = sInput;
    std::filesystem::path pathInput;
    std::filesystem::path pathCandidate;

    do {
        if (true == sInput.empty()) {
            break;
        }
        pathInput = std::filesystem::u8path(sInput);
        if (true == std::filesystem::exists(pathInput)) {
            break;
        }
        for (const auto& pathRoot : vecRoots) {
            pathCandidate = pathRoot / pathInput;
            if (true == std::filesystem::exists(pathCandidate)) {
                sRet = pathCandidate.u8string();
                break;
            }
        }
    } while (0);

    return sRet;
}

/**
 * @fn resolveInteractionPaths
 * @brief 把 interaction 段里的相对模型路径解析成可打开的路径
 * @param[inout] stCfg 配置
 * @param[in] vecRoots 候选根目录
 * @return 无法解析的路径数量
 * @details 从 build\ 启动时 CWD 不是仓库根，交互层路径必须自己解析，
 *          否则 VAD/ASR/人脸模型都会以"文件不存在"失败
 */
int32_t resolveInteractionPaths(nawa::AppConfig& stCfg,
                                const std::vector<std::filesystem::path>& vecRoots) {
    int32_t s32Missing = 0;
    nawa::InteractionConfig& stInt = stCfg.m_stInteraction;
    std::vector<std::string*> vecPaths;

    vecPaths.push_back(&stInt.m_stFace.m_sFaceModel);
    vecPaths.push_back(&stInt.m_stFace.m_sEmotionModel);
    vecPaths.push_back(&stInt.m_stVad.m_sModel);
    vecPaths.push_back(&stInt.m_stTts.m_sModelDir);
    vecPaths.push_back(&stInt.m_stTts.m_sModel);
    vecPaths.push_back(&stInt.m_stTts.m_sVoices);
    vecPaths.push_back(&stInt.m_stTts.m_sTokens);
    vecPaths.push_back(&stInt.m_stTts.m_sLexicon);
    vecPaths.push_back(&stInt.m_stTts.m_sVocoder);
    vecPaths.push_back(&stInt.m_stTts.m_sEncoder);
    vecPaths.push_back(&stInt.m_stTts.m_sDecoder);
    vecPaths.push_back(&stInt.m_stTts.m_sReferenceAudio);
    vecPaths.push_back(&stInt.m_stVoiceClone.m_sModelDir);
    vecPaths.push_back(&stInt.m_stAsr.m_sKwsDir);
    vecPaths.push_back(&stInt.m_stAsr.m_sSpeakerModel);
    if (!stInt.m_stAsr.m_sSpeakerReference.empty()) vecPaths.push_back(&stInt.m_stAsr.m_sSpeakerReference);
    vecPaths.push_back(&stInt.m_stAsr.m_sModel);
    vecPaths.push_back(&stInt.m_stAsr.m_sTokens);
    vecPaths.push_back(&stInt.m_stAsr.m_sSecondaryModel);
    vecPaths.push_back(&stInt.m_stAsr.m_sSecondaryTokens);
    for (std::string* pPath : vecPaths) {
        std::string sResolved;

        if (nullptr == pPath || true == pPath->empty()) {
            continue;
        }
        sResolved = resolveExisting(*pPath, vecRoots);
        if (sResolved != *pPath) {
            NAWA_LOGD("interaction path resolved: %s -> %s", pPath->c_str(), sResolved.c_str());
            *pPath = sResolved;
        }
        if (false == std::filesystem::exists(std::filesystem::u8path(*pPath))) {
            ++s32Missing;
        }
    }
    return s32Missing;
}

/**
 * @fn resolveConfigEntry
 * @brief 把入口配置（指针文件）解析成真正的配置文件路径
 * @param[in] sEntry 入口文件路径
 * @param[in] vecRoots 候选根目录
 * @param[out] sWarn 提示信息（回退模板时说明怎么补）
 * @return 配置文件路径；入口不是指针时原样返回
 * @details 入口形如 {"config": "local.json"}：相对路径以入口文件所在目录为基准，
 *          找不到目标就回退到同目录的 template.json，保证「克隆即可跑」
 */
std::string resolveConfigEntry(const std::string& sEntry,
                               const std::vector<std::filesystem::path>& vecRoots,
                               std::string& sWarn) {
    std::string sRet = sEntry;
    std::ifstream ifsFile;
    std::string sText;
    nlohmann::json jDoc;
    std::string sTarget;
    std::filesystem::path pathEntry;
    std::filesystem::path pathTarget;
    std::error_code ecErr;
    bool bFound = false;

    do {
        if (true == sEntry.empty()) {
            break;
        }
        ifsFile.open(std::filesystem::u8path(sEntry), std::ios::binary);
        if (false == ifsFile.is_open()) {
            break;
        }
        sText.assign(std::istreambuf_iterator<char>(ifsFile), std::istreambuf_iterator<char>());
        jDoc = nlohmann::json::parse(sText, nullptr, false);
        if (true == jDoc.is_discarded() || false == jDoc.is_object() ||
            false == jDoc.contains("config") || false == jDoc["config"].is_string()) {
            break;
        }
        sTarget = jDoc["config"].get<std::string>();
        if (true == sTarget.empty()) {
            break;
        }
        pathEntry = std::filesystem::u8path(sEntry);
        pathTarget = pathEntry.parent_path() / std::filesystem::u8path(sTarget);
        if (true == std::filesystem::exists(pathTarget, ecErr)) {
            sRet = pathTarget.u8string();
            bFound = true;
            break;
        }
        for (const auto& pathRoot : vecRoots) {
            pathTarget = pathRoot / std::filesystem::u8path(sTarget);
            if (true == std::filesystem::exists(pathTarget, ecErr)) {
                sRet = pathTarget.u8string();
                bFound = true;
                break;
            }
        }
        if (true == bFound) {
            break;
        }
        // 目标不存在：回退模板，并告诉用户怎么补上自己的 profile
        pathTarget = pathEntry.parent_path() / "template.json";
        sWarn = "config entry '" + sTarget + "' not found; using template.json "
                "(copy configs/template.json to configs/" + sTarget +
                ", fill interaction.llm.api_key, then rerun)";
        if (true == std::filesystem::exists(pathTarget, ecErr)) {
            sRet = pathTarget.u8string();
        }
    } while (0);

    return sRet;
}

/**
 * @fn resolveOutDir
 * @brief 把输出目录的相对路径挂到仓库根（含 configs\ 的那层）
 * @param[in] sInput 目录路径
 * @param[in] vecRoots 候选根目录
 * @return 解析结果
 * @details 录音与档案属于产出物，从 build\ 启动时不应落到 build\out\voice 里
 */
std::string resolveOutDir(const std::string& sInput,
                          const std::vector<std::filesystem::path>& vecRoots) {
    std::string sRet = sInput;
    std::filesystem::path pathIn;
    std::error_code ecErr;

    do {
        if (true == sInput.empty()) {
            break;
        }
        pathIn = std::filesystem::u8path(sInput);
        if (false == pathIn.is_relative()) {
            break;
        }
        sRet = (std::filesystem::current_path() / pathIn).u8string();
        for (const auto& pathRoot : vecRoots) {
            if (true == std::filesystem::exists(pathRoot / "configs", ecErr)) {
                sRet = (pathRoot / pathIn).u8string();
                break;
            }
        }
    } while (0);

    return sRet;
}

struct Args {
    std::string m_sConfig;  // 空 = 自动加载入口 configs/nawa.json
    std::string m_sSource;
    std::string m_sBackend;
    std::string m_sReport;
    bool m_bWorkspaceWorker = false;
    bool m_bWorkspaceOnce = false;
    std::string m_sSay;     // 非空 = 单轮对话模式，不启动采集与推理
    bool m_bTestWake=false;
    std::string m_sAsrWav;  // 非空 = 离线音频诊断模式（wav 文件）
    std::string m_sCloneWav;  // 非空 = 音色克隆诊断模式（拿现成 wav 克隆）
    std::string m_sTtsText;  // 非空 = 离线合成诊断模式
    std::string m_sTtsOut;   // 非空 = 只合成到 wav，不播放
    std::string m_sTtsFamily;    // 覆盖 interaction.tts.family（A/B 用）
    std::string m_sTtsModelDir;  // 覆盖 interaction.tts.model_dir（A/B 用）
    int32_t m_s32TtsSid = -1;    // <0 = 用配置里的说话人编号
    float m_f32TtsSpeed = 0.0F;  // <=0 = 用配置里的语速
    std::string m_sTtsRef;       // 覆盖 interaction.tts.reference_audio（音色克隆）
    std::string m_sTtsRefText;   // 覆盖 interaction.tts.reference_text
    int32_t m_s32Seconds = 0;
    uint64_t m_u64Frames = 0;
};

/**
 * @fn nowMs
 * @brief 单调时钟毫秒
 * @return 毫秒
 */
int64_t nowMs() {
    int64_t s64Ret = 0;

    s64Ret = std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now().time_since_epoch())
                 .count();
    return s64Ret;
}

/**
 * @fn readWavMono16k
 * @brief 读取 16bit PCM 单声道 wav 并转换成 float
 * @param[in] sPath 文件路径
 * @param[out] vecSamples 采样
 * @param[out] s32SampleRate 采样率
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool readWavMono16k(const std::string& sPath, std::vector<float>& vecSamples,
                    int32_t& s32SampleRate, std::string& sErr) {
    bool bRet = false;
    std::ifstream ifsFile(sPath, std::ios::binary);
    std::vector<char> vecBuf;
    size_t szIdx = 12;
    uint32_t u32ChunkSize = 0;
    uint16_t u16Format = 0;
    uint16_t u16Channels = 0;
    uint16_t u16Bits = 0;
    size_t szDataOffset = 0;
    size_t szDataBytes = 0;
    const int16_t* pInt16 = nullptr;
    size_t szCount = 0;

    do {
        if (false == ifsFile.is_open()) {
            sErr = "wav not found: " + sPath;
            break;
        }
        vecBuf.assign(std::istreambuf_iterator<char>(ifsFile), std::istreambuf_iterator<char>());
        if (vecBuf.size() < 44 || 0 != std::memcmp(vecBuf.data(), "RIFF", 4) ||
            0 != std::memcmp(vecBuf.data() + 8, "WAVE", 4)) {
            sErr = "not a RIFF/WAVE file";
            break;
        }
        while (szIdx + 8 <= vecBuf.size()) {
            std::memcpy(&u32ChunkSize, vecBuf.data() + szIdx + 4, 4);
            if (0 == std::memcmp(vecBuf.data() + szIdx, "fmt ", 4)) {
                if (szIdx + 24 > vecBuf.size()) {
                    break;
                }
                std::memcpy(&u16Format, vecBuf.data() + szIdx + 8, 2);
                std::memcpy(&u16Channels, vecBuf.data() + szIdx + 10, 2);
                std::memcpy(&s32SampleRate, vecBuf.data() + szIdx + 12, 4);
                std::memcpy(&u16Bits, vecBuf.data() + szIdx + 22, 2);
            } else if (0 == std::memcmp(vecBuf.data() + szIdx, "data", 4)) {
                szDataOffset = szIdx + 8;
                szDataBytes = u32ChunkSize;
                break;
            }
            szIdx += 8 + u32ChunkSize + (u32ChunkSize & 1u);
        }
        if (0 == szDataOffset || szDataOffset + szDataBytes > vecBuf.size()) {
            sErr = "wav data chunk missing";
            break;
        }
        if (1 != u16Format && 0xFFFE != u16Format) {
            sErr = "wav must be PCM";
            break;
        }
        if (1 != u16Channels || 16 != u16Bits) {
            sErr = "wav must be mono 16bit";
            break;
        }
        pInt16 = reinterpret_cast<const int16_t*>(vecBuf.data() + szDataOffset);
        szCount = szDataBytes / 2;
        vecSamples.resize(szCount);
        for (szIdx = 0; szIdx < szCount; ++szIdx) {
            vecSamples[szIdx] = static_cast<float>(pInt16[szIdx]) / 32768.0F;
        }
        bRet = true;
    } while (0);

    return bRet;
}

nlohmann::json speechEvent(const nawa::Utterance& stUtt) {
    nlohmann::json voice={{"event",stUtt.wakeOnly?"wake_word_detected":"voice_request"},
                          {"keyword",stUtt.keywordLabel},{"lang",stUtt.m_sLang},
                          {"transcript",stUtt.primary}};
    if(stUtt.wakeOnly || stUtt.primary.empty()) voice["transcript"]=nullptr;
    if(!stUtt.alternate.empty()) voice["alternate"]=stUtt.alternate;
    return voice;
}

/**
 * @fn runAsrOnce
 * @brief 离线音频诊断：读一个 wav 走完 VAD 断句 + 识别，打印结果
 * @param[in] stCfg 已加载配置
 * @param[in] sWavPath wav 路径（16kHz 单声道 16bit）
 * @return 0: 成功
 */
int32_t runAsrOnce(const nawa::AppConfig& stCfg, const std::string& sWavPath) {
    int32_t s32Ret = 1;
    std::string sErr;
    std::unique_ptr<nawa::ISpeechRecognizer> upRecognizer = nawa::createSpeechRecognizer();
    std::vector<float> vecSamples;
    std::vector<nawa::Utterance> vecResults;
    nlohmann::json jOut;
    nlohmann::json jItems = nlohmann::json::array();
    int32_t s32SampleRate = 0;
    int32_t s32Offset = 0;
    int32_t s32Chunk = 512;
    size_t szIdx = 0;

    do {
        if (nullptr == upRecognizer.get()) {
            std::fprintf(stderr, "asr: recognizer unavailable (built without NAWA_WITH_AUDIO?)\n");
            break;
        }
        if (false == readWavMono16k(sWavPath, vecSamples, s32SampleRate, sErr)) {
            std::fprintf(stderr, "asr: %s\n", sErr.c_str());
            break;
        }
        if (16000 != s32SampleRate) {
            std::fprintf(stderr, "asr: sample_rate must be 16000, got %d\n", s32SampleRate);
            break;
        }
        upRecognizer->setUtteranceHandler(
            [&vecResults](const nawa::Utterance& stUtt) {
                vecResults.push_back(stUtt);
                if (stUtt.m_bAdmitted) {
                    auto& runtime=nawa::wakeRuntime();
                    runtime.until=stUtt.m_s64TsMs+runtime.window;
                }
            });
        if (false == upRecognizer->init(stCfg.m_stInteraction.m_stVad,
                                       stCfg.m_stInteraction.m_stAsr, sErr)) {
            std::fprintf(stderr, "asr: init failed: %s\n", sErr.c_str());
            break;
        }
        while (s32Offset < static_cast<int32_t>(vecSamples.size())) {
            int32_t s32Count = std::min(s32Chunk, static_cast<int32_t>(vecSamples.size()) - s32Offset);

            const int64_t mediaMs=1000000LL+(s32Offset+s32Count)*1000LL/s32SampleRate;
            upRecognizer->acceptPcm(vecSamples.data() + s32Offset, s32Count, mediaMs);
            s32Offset += s32Count;
        }
        upRecognizer->flush();
        for (szIdx = 0; szIdx < vecResults.size(); ++szIdx) {
            jItems.push_back({{"text", vecResults[szIdx].m_sText},
                              {"keyword",vecResults[szIdx].m_bKeyword},
                              {"wake_only",vecResults[szIdx].wakeOnly},
                              {"voice_event",speechEvent(vecResults[szIdx])},
                              {"backend",vecResults[szIdx].backend},
                              {"last_token_ms",vecResults[szIdx].lastTokenMs},
                              {"alternate",vecResults[szIdx].alternate},
                              {"alternate_ms",vecResults[szIdx].alternateMs},
                              {"lang", vecResults[szIdx].m_sLang},
                              {"emotion", vecResults[szIdx].m_sEmotion},
                              {"event", vecResults[szIdx].m_sEvent},
                              {"samples", vecResults[szIdx].m_s32Samples},
                              {"latency_ms", vecResults[szIdx].m_s32LatencyMs}});
        }
        if(stCfg.m_stInteraction.m_stAsr.m_bCaptureSample) {
            const auto& wav=nawa::wakeRuntime().sampleWav;
            for(const auto& result:nawa::compareSpeechSample(stCfg.m_stInteraction.m_stAsr,wav)) {
                jOut["sample_comparison"].push_back({{"backend",result.backend},{"text",result.m_sText},
                                                      {"ms",result.m_s32LatencyMs}});
            }
        }
        jOut["file"] = sWavPath;
        jOut["utterances"] = jItems;
        jOut["kws"]=nawa::wakeRuntime().kws.load();
        jOut["asr"]=nawa::wakeRuntime().asr.load();
        jOut["speaker_rejected"]=nawa::wakeRuntime().denied.load();
        std::printf("%s\n", jOut.dump(2).c_str());
        std::fflush(stdout);
        s32Ret = (false == vecResults.empty()) ? 0 : 1;
    } while (0);

    return s32Ret;
}

/**
 * @fn runTtsOnce
 * @brief 离线合成诊断：把一段文本合成成 wav 或直接播报
 * @param[in] stTts 语音合成配置（已含命令行覆盖）
 * @param[in] sText 文本
 * @param[in] sWavOut 非空 = 只写 wav 不播放
 * @return 0: 成功
 * @details 听感 A/B 用：同一句话换 tts.family / model_dir 各出一份 wav 对比
 */
int32_t runTtsOnce(const nawa::TtsConfig& stTts, const std::string& sText,
                   const std::string& sWavOut) {
    int32_t s32Ret = 1;
    std::string sErr;
    nlohmann::json jOut;
    int64_t s64BeginMs = 0;
    int64_t s64CostMs = 0;

    do {
        jOut["engine"] = stTts.m_sEngine;
        jOut["family"] = stTts.m_sFamily;
        jOut["text"] = sText;
        s64BeginMs = nowMs();
        if (false == sWavOut.empty()) {
            if (false == nawa::synthesizeToWav(stTts, sText, sWavOut, sErr)) {
                std::fprintf(stderr, "tts: %s\n", sErr.c_str());
                break;
            }
            jOut["wav"] = sWavOut;
        } else {
            std::unique_ptr<nawa::ITts> upTts = nawa::createTts(stTts);

            if (nullptr == upTts.get()) {
                std::fprintf(stderr, "tts: engine unavailable\n");
                break;
            }
            if (false == upTts->init(stTts, sErr)) {
                std::fprintf(stderr, "tts: init failed: %s\n", sErr.c_str());
                break;
            }
            if (false == upTts->speak(sText)) {
                std::fprintf(stderr, "tts: speak failed\n");
                break;
            }
            jOut["played"] = true;
        }
        s64CostMs = nowMs() - s64BeginMs;
        jOut["cost_ms"] = s64CostMs;
        std::printf("%s\n", jOut.dump(2).c_str());
        std::fflush(stdout);
        s32Ret = 0;
    } while (0);

    return s32Ret;
}

/**
 * @fn voiceArgName
 * @brief 从工具参数里取音色名字
 * @param[in] sArgsJson 参数 JSON（{"name":"张三"}，也兼容 {"voice":"张三"}）
 * @return 名字；没给返回空串
 */
std::string voiceArgName(const std::string& sArgsJson) {
    nlohmann::json jArgs = nlohmann::json::parse(sArgsJson, nullptr, false);

    if (true == jArgs.is_discarded() || false == jArgs.is_object()) {
        return std::string();
    }
    if (true == jArgs.contains("name") && true == jArgs["name"].is_string()) {
        return jArgs["name"].get<std::string>();
    }
    if (true == jArgs.contains("voice") && true == jArgs["voice"].is_string()) {
        return jArgs["voice"].get<std::string>();
    }
    return std::string();
}

/**
 * @fn voiceLibraryText
 * @brief 音色库列表的可播报文本
 * @param[in] pClone 克隆服务
 * @return 文本（如「张三（正在用）、XiaoHongBao」）；空表示库里没有
 */
std::string voiceLibraryText(nawa::IVoiceCloneService* pClone) {
    std::string sRet;

    if (nullptr == pClone) {
        return sRet;
    }
    std::vector<nawa::VoiceEntry> vecEntry = pClone->listVoices();
    for (size_t szI = 0; szI < vecEntry.size(); ++szI) {
        if (0 < szI) {
            sRet += "、";
        }
        sRet += vecEntry[szI].m_sName;
        if (true == vecEntry[szI].m_bActive) {
            sRet += "（正在用）";
        }
    }
    return sRet;
}

/**
 * @fn handleVoiceTool
 * @brief 执行音色类工具调用（clone_voice / use_voice / list_voices / reset_voice）
 * @param[in] sName 工具名
 * @param[in] sArgsJson 工具参数 JSON
 * @param[in] pClone 克隆服务（可为空）
 * @param[in] pDialog 对话引擎（热替换 TTS 用）
 * @param[inout] stCfg 全局配置（保持 TTS 段同步，控制面能看到当前配置）
 * @param[in] stTtsBase 克隆前的 TTS 配置（reset_voice 恢复用）
 * @param[inout] bRecording 录制标志（采集侧与门控侧共享）
 * @param[inout] s64RecStartMs 参考句播报起点（ASR 段落落在窗口内的要丢）
 * @param[inout] s64RecEndMs 参考音录制终点
 * @return 要接着播报的话；空表示不说话
 * @details 在对话线程同步执行：录音期间阻塞，期间到达的语音观测会被丢弃
 */
std::string handleVoiceTool(const std::string& sName, const std::string& sArgsJson,
                            nawa::IVoiceCloneService* pClone, nawa::IDialogEngine* pDialog,
                            nawa::AppConfig& stCfg, const nawa::TtsConfig& stTtsBase,
                            std::atomic<bool>& bRecording, std::atomic<int64_t>& s64RecStartMs,
                            std::atomic<int64_t>& s64RecEndMs) {
    std::string sRet;
    nawa::VoiceCloneResult stRes;
    nawa::TtsConfig stTts;
    int32_t s32RecordMs = 0;
    int64_t s64StartMs = 0;
    int64_t s64DeadlineMs = 0;
    std::string sVoiceName;

    do {
        if (nullptr == pClone || nullptr == pDialog) {
            break;
        }
        sVoiceName = nawa::sanitizeVoiceName(voiceArgName(sArgsJson));
        if ("clone_voice" == sName) {
            const std::string& sCfgPrompt = stCfg.m_stInteraction.m_stVoiceClone.m_sPromptText;
            const std::string sPrompt = sCfgPrompt.empty()
                                            ? std::string(nawa::defaultClonePromptText())
                                            : sCfgPrompt;

            if (true == sVoiceName.empty()) {
                // 名字没问到就先不录：音色库里一人一份，靠名字区分
                sRet = "这段声音叫什么名字？您说一个名字，我就用这个名字存下来。";
                break;
            }
            pClone->setRecordName(sVoiceName);
            s32RecordMs = std::max(1, stCfg.m_stInteraction.m_stVoiceClone.m_s32RecordSeconds) * 1000;
            // 念参考句之前就置位：这条 TTS 也可能被上一句的回声误打断
            bRecording = true;
            s64RecStartMs = nowMs();
            // 参考句由这里念：念完立刻开录，用户跟着念就正好落在录音窗口里
            pDialog->announce("请跟着我说：" + sPrompt);
            pClone->beginRecord();
            s64StartMs = nowMs();
            // 多留 10s 余量：等的是「录满」，不是「等够时长」
            s64DeadlineMs = s64StartMs + s32RecordMs + 10000;
            while (false == pClone->recordDone() && false == g_bStop.load() &&
                   nowMs() < s64DeadlineMs) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            bRecording = false;
            s64RecEndMs = nowMs();
            stRes = pClone->finishRecord();
            if (false == stRes.m_bOk) {
                NAWA_LOGW("voice clone failed: %s", stRes.m_sError.c_str());
                sRet = "这次没录成：" + stRes.m_sError + "。要再试一次吗？";
                break;
            }
            stTts = stCfg.m_stInteraction.m_stTts;
            nawa::applyCloneVoiceConfig(stTts, stRes.m_stProfile);
            pDialog->updateTtsConfig(stTts);
            stCfg.m_stInteraction.m_stTts = stTts;
            NAWA_LOGI("voice clone applied: voice=%s text=%s", sVoiceName.c_str(),
                      stRes.m_stProfile.m_sReferenceText.c_str());
            sRet = "好了，我记住「" + sVoiceName + "」的声音了，接下来就用这个音色说话。";
        } else if ("list_voices" == sName) {
            const std::string sList = voiceLibraryText(pClone);

            sRet = sList.empty() ? "音色库里还没有录过的声音。" : ("现在存了这些音色：" + sList + "。");
        } else if ("use_voice" == sName) {
            if (true == sVoiceName.empty()) {
                sRet = "您想用谁的声音？";
                break;
            }
            if (false == pClone->selectVoice(sVoiceName)) {
                const std::string sList = voiceLibraryText(pClone);

                sRet = "没有叫「" + sVoiceName + "」的音色。";
                if (false == sList.empty()) {
                    sRet += "现在有：" + sList + "。";
                }
                break;
            }
            // 从内置基线叠加，避免上一个音色的残留字段
            stTts = stTtsBase;
            nawa::applyCloneVoiceConfig(stTts, pClone->loadSaved());
            pDialog->updateTtsConfig(stTts);
            stCfg.m_stInteraction.m_stTts = stTts;
            NAWA_LOGI("voice switched: %s", sVoiceName.c_str());
            sRet = "好了，我用「" + sVoiceName + "」的声音说话。";
        } else if ("reset_voice" == sName) {
            nawa::VoiceProfile stDefault = pClone->loadDefault();

            pClone->clearProfile();
            // 不用个人音色后回到「默认音色」：有仓库自带的默认参考音就用它，没有才回配置里的内置音色
            stTts = stTtsBase;
            if (true == stDefault.m_bValid) {
                nawa::applyCloneVoiceConfig(stTts, stDefault);
            }
            pDialog->updateTtsConfig(stTts);
            stCfg.m_stInteraction.m_stTts = stTts;
            NAWA_LOGI("voice clone reset: back to default voice (shipped_default=%s)",
                      (true == stDefault.m_bValid) ? "yes" : "no");
            sRet = "好的，我换回原来的声音了，之前存的音色都还在。";
        }
    } while (0);

    return sRet;
}

/**
 * @fn applyVoiceSelection
 * @brief 切换生效音色并热替换 TTS（对话工具与控制面共用）
 * @param[in] sName 音色名（空 = 不用个人音色，回退默认）
 * @param[in] pClone 克隆服务
 * @param[in] pDialog 对话引擎
 * @param[inout] stCfg 全局配置（同步 TTS 段）
 * @param[in] stTtsBase 内置音色基线
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool applyVoiceSelection(const std::string& sName, nawa::IVoiceCloneService* pClone,
                         nawa::IDialogEngine* pDialog, nawa::AppConfig& stCfg,
                         const nawa::TtsConfig& stTtsBase, std::string& sErr) {
    nawa::TtsConfig stTts = stTtsBase;
    nawa::VoiceProfile stProfile;
    bool bRet = false;

    do {
        if (nullptr == pClone || nullptr == pDialog) {
            sErr = "voice clone unavailable";
            break;
        }
        if (true == sName.empty()) {
            pClone->clearProfile();
            stProfile = pClone->loadDefault();
        } else {
            if (false == pClone->selectVoice(sName)) {
                sErr = "no such voice: " + sName;
                break;
            }
            stProfile = pClone->loadSaved();
            if (false == stProfile.m_bValid) {
                sErr = "profile invalid: " + sName;
                break;
            }
        }
        if (true == stProfile.m_bValid) {
            nawa::applyCloneVoiceConfig(stTts, stProfile);
        }
        pDialog->updateTtsConfig(stTts);
        stCfg.m_stInteraction.m_stTts = stTts;
        bRet = true;
    } while (0);

    return bRet;
}

/**
 * @fn runCloneOnce
 * @brief 音色克隆诊断：拿现成 wav 走「识别参考文本 → 存档案」，可选顺带试听
 * @param[in] stCfg 已加载配置
 * @param[in] sWavPath 参考音 wav（16k 单声道 16bit）
 * @param[in] sText 非空则用克隆音色合成这句
 * @param[in] sOutWav 合成输出 wav
 * @return 0: 成功
 * @details 不经过麦克风，用于在没有录音条件的机器上验证克隆链路
 */
int32_t runCloneOnce(const nawa::AppConfig& stCfg, const std::string& sWavPath,
                     const std::string& sText, const std::string& sOutWav) {
    int32_t s32Ret = 1;
    nlohmann::json jOut;
    std::string sErr;
    std::unique_ptr<nawa::IVoiceCloneService> upClone;
    nawa::VoiceCloneResult stRes;
    nawa::TtsConfig stTts;

    do {
        upClone = nawa::createVoiceCloneService(stCfg.m_stInteraction.m_stVoiceClone,
                                                stCfg.m_stInteraction.m_stAudio,
                                                stCfg.m_stInteraction.m_stVad,
                                                stCfg.m_stInteraction.m_stAsr);
        if (nullptr == upClone.get()) {
            std::fprintf(stderr, "clone: service unavailable\n");
            break;
        }
        stRes = upClone->cloneFromWav(sWavPath);
        jOut["ok"] = stRes.m_bOk;
        jOut["wav"] = sWavPath;
        jOut["profile"] = upClone->profilePath();
        jOut["reference_audio"] = upClone->referencePath();
        jOut["reference_text"] = stRes.m_stProfile.m_sReferenceText;
        jOut["samples"] = stRes.m_s32Samples;
        jOut["latency_ms"] = stRes.m_s32LatencyMs;
        if (false == stRes.m_bOk) {
            jOut["error"] = stRes.m_sError;
            std::printf("%s\n", jOut.dump(2).c_str());
            break;
        }
        stTts = stCfg.m_stInteraction.m_stTts;
        nawa::applyCloneVoiceConfig(stTts, stRes.m_stProfile);
        if (false == sText.empty() && false == sOutWav.empty()) {
            if (true == nawa::synthesizeToWav(stTts, sText, sOutWav, sErr)) {
                jOut["synth"] = sOutWav;
            } else {
                jOut["synth_error"] = sErr;
            }
        }
        std::printf("%s\n", jOut.dump(2).c_str());
        std::fflush(stdout);
        s32Ret = 0;
    } while (0);

    return s32Ret;
}

/**
 * @fn runChatOnce
 * @brief 单轮对话模式：状态容器 -> 中枢无关直连对话引擎 -> 打印结果
 * @param[in] stCfg 已加载配置
 * @param[in] sText 用户输入
 * @return 0: 成功
 * @details 用于在没有摄像头/麦克风的机器上验证 LLM 链路与提示词装配
 */
int32_t runChatOnce(const nawa::AppConfig& stCfg, const std::string& sText) {
    int32_t s32Ret = 1;
    std::string sErr;
    std::unique_ptr<nawa::IPersonStateStore> upState = nawa::createPersonStateStore();
    std::unique_ptr<nawa::IDialogEngine> upDialog;
    nawa::PersonSnapshot stSnap;
    nawa::DialogTurnResult stResult;
    nlohmann::json jOut;
    std::mutex muResult;
    std::condition_variable cvResult;
    bool bDone = false;
    int32_t s32Spin = 0;
    int64_t s64Now = nowMs();

    do {
        if (nullptr == upState.get()) {
            std::fprintf(stderr, "chat: create state store failed\n");
            break;
        }
        nawa::registerDefaultStateFields(*upState);
        upDialog = nawa::createDialogEngine(stCfg.m_stInteraction);
        if (nullptr == upDialog.get()) {
            std::fprintf(stderr, "chat: create dialog engine failed\n");
            break;
        }
        upDialog->setTurnHandler([&muResult, &cvResult, &bDone, &stResult](
                                     const nawa::DialogTurnResult& stIn) {
            {
                std::lock_guard<std::mutex> stLock(muResult);
                stResult = stIn;
                bDone = true;
            }
            cvResult.notify_all();
        });
        if (false == upDialog->start(sErr)) {
            std::fprintf(stderr, "chat: dialog start failed: %s\n", sErr.c_str());
            break;
        }
        stSnap = upState->snapshot(s64Now, 0);
        if (false == upDialog->submit(stSnap, s64Now, sText)) {
            std::fprintf(stderr, "chat: submit rejected\n");
            break;
        }
        {
            std::unique_lock<std::mutex> stLock(muResult);
            for (s32Spin = 0; s32Spin < (stCfg.m_stInteraction.m_stWorkspace.m_bEnabled ? 18000 : 900) && false == bDone; ++s32Spin) {
                cvResult.wait_for(stLock, std::chrono::milliseconds(100));
            }
        }
        if (false == bDone) {
            std::fprintf(stderr, "chat: turn timeout\n");
            break;
        }
        jOut["ok"] = stResult.m_bOk;
        jOut["act"] = nawa::intentActName(stResult.m_stIntent.m_enAct);
        jOut["confidence"] = stResult.m_stIntent.m_f32Confidence;
        jOut["reply"] = stResult.m_sReply;
        jOut["error"] = stResult.m_sError;
        jOut["latency_ms"] = stResult.m_s32LatencyMs;
        jOut["plan_steps"] = static_cast<int32_t>(stResult.m_stIntent.m_vecPlan.size());
        jOut["state_block"] = stResult.m_sStateBlock;
        std::printf("%s\n", jOut.dump(2).c_str());
        std::fflush(stdout);
        s32Ret = (true == stResult.m_bOk) ? 0 : 1;
    } while (0);

    if (nullptr != upDialog.get()) {
        upDialog->stop();
    }
    return s32Ret;
}

/**
 * @brief 运行不依赖摄像头或麦克风的计划任务进程。
 */
int32_t runWorkspaceWorker(const nawa::AppConfig& stCfg, bool bOnce) {
    int32_t s32Ret = 1;
    std::string sErr;
    std::atomic<bool> bDone{false};
    auto upDialog = nawa::createDialogEngine(stCfg.m_stInteraction);
    do {
        if (!stCfg.m_stInteraction.m_bEnabled || !stCfg.m_stInteraction.m_stWorkspace.m_bEnabled ||
            !stCfg.m_stInteraction.m_stWorkspace.m_bScheduleEnabled) {
            std::fprintf(stderr,"workspace: enable interaction.workspace and schedule_enabled first\n");
            break;
        }
        upDialog->setTurnHandler([&bDone](const nawa::DialogTurnResult&) { bDone = true; });
        if (!upDialog->start(sErr)) {
            std::fprintf(stderr,"workspace: %s\n",sErr.c_str());
            break;
        }
        const auto tpDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
        while (!g_bStop && (!bOnce || (!bDone && std::chrono::steady_clock::now() < tpDeadline))) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        s32Ret = !bOnce || bDone ? 0 : 1;
    } while (0);
    upDialog->stop();
    return s32Ret;
}

/**
 * @fn ctrlHandler
 * @brief 控制台中断处理：置位停止标志
 * @param[in] u32Type 事件类型
 * @return TRUE 已处理
 */
BOOL WINAPI ctrlHandler(DWORD u32Type) {
    BOOL bRet = FALSE;

    if (CTRL_C_EVENT == u32Type || CTRL_BREAK_EVENT == u32Type || CTRL_CLOSE_EVENT == u32Type) {
        g_bStop.store(true);
        bRet = TRUE;
    }
    return bRet;
}

/**
 * @fn toLogLevel
 * @brief 配置字符串转日志级别
 * @param[in] sLevel 级别字符串
 * @return 日志级别
 */
nawa::LogLevel toLogLevel(const std::string& sLevel) {
    nawa::LogLevel enRet = nawa::LogLevel::NAWA_LOG_LEVEL_INFO;

    if ("debug" == sLevel) {
        enRet = nawa::LogLevel::NAWA_LOG_LEVEL_DEBUG;
    } else if ("warn" == sLevel) {
        enRet = nawa::LogLevel::NAWA_LOG_LEVEL_WARN;
    } else if ("error" == sLevel) {
        enRet = nawa::LogLevel::NAWA_LOG_LEVEL_ERROR;
    } else {
        enRet = nawa::LogLevel::NAWA_LOG_LEVEL_INFO;
    }
    return enRet;
}

/**
 * @fn ansiToUtf8
 * @brief 把 ANSI(当前代码页，如 GBK) 字节串转成 UTF-8
 * @param[in] sText ANSI 字节串
 * @return UTF-8 字节串；转换失败时返回原文
 * @details Windows 的 main(char**) 拿到的是当前 ANSI 代码页的字节（简体中文系统
 *          即 GBK）。直接当 UTF-8 用会让 nlohmann::json::dump() 抛
 *          type_error.316，在对话线程内无人捕获，最终 std::terminate 使进程 abort。
 */
std::string ansiToUtf8(const std::string& sText) {
    std::string sRet = sText;
    std::wstring swWide;
    std::string sUtf8;
    int32_t s32Wide = 0;
    int32_t s32Utf8 = 0;

    do {
        if (true == sText.empty()) {
            break;
        }
        s32Wide = MultiByteToWideChar(CP_ACP, 0, sText.c_str(),
                                      static_cast<int>(sText.size()), nullptr, 0);
        if (0 >= s32Wide) {
            break;
        }
        swWide.resize(static_cast<size_t>(s32Wide));
        if (0 == MultiByteToWideChar(CP_ACP, 0, sText.c_str(),
                                     static_cast<int>(sText.size()), &swWide[0], s32Wide)) {
            break;
        }
        s32Utf8 = WideCharToMultiByte(CP_UTF8, 0, swWide.c_str(), s32Wide, nullptr, 0, nullptr,
                                      nullptr);
        if (0 >= s32Utf8) {
            break;
        }
        sUtf8.resize(static_cast<size_t>(s32Utf8));
        if (0 == WideCharToMultiByte(CP_UTF8, 0, swWide.c_str(), s32Wide, &sUtf8[0], s32Utf8,
                                     nullptr, nullptr)) {
            break;
        }
        sRet = sUtf8;
    } while (0);

    return sRet;
}

/**
 * @fn parseArgs
 * @brief 解析命令行参数
 * @param[in] argc 参数个数
 * @param[in] argv 参数数组
 * @param[out] stArgs 输出参数
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool parseArgs(int argc, char** argv, Args& stArgs, std::string& sErr) {
    bool bRet = false;
    int32_t s32Idx = 0;
    std::string sArg;
    std::string sValue;

    do {
        bRet = true;
        for (s32Idx = 1; s32Idx < argc; ++s32Idx) {
            sArg = argv[s32Idx];
            if ("--workspace-worker" == sArg || "--workspace-worker-once" == sArg) {
                stArgs.m_bWorkspaceWorker = true;
                stArgs.m_bWorkspaceOnce = ("--workspace-worker-once" == sArg);
                continue;
            } else if ("--config" == sArg || "--source" == sArg || "--backend" == sArg ||
                "--report" == sArg || "--seconds" == sArg || "--frames" == sArg ||
                "--say" == sArg || "--wake-test" == sArg || "--asr" == sArg || "--tts" == sArg || "--tts-out" == sArg ||
                "--tts-family" == sArg || "--tts-model-dir" == sArg || "--tts-sid" == sArg ||
                "--tts-speed" == sArg || "--tts-ref" == sArg || "--tts-ref-text" == sArg ||
                "--clone" == sArg) {
                if ((s32Idx + 1) >= argc) {
                    sErr = "missing value for " + sArg;
                    bRet = false;
                    break;
                }
                sValue = argv[++s32Idx];
                if ("--config" == sArg) {
                    stArgs.m_sConfig = sValue;
                } else if ("--source" == sArg) {
                    stArgs.m_sSource = sValue;
                } else if ("--backend" == sArg) {
                    stArgs.m_sBackend = sValue;
                } else if ("--report" == sArg) {
                    stArgs.m_sReport = sValue;
                } else if ("--say" == sArg) {
                    stArgs.m_sSay = sValue;
                } else if ("--asr" == sArg || "--wake-test" == sArg) {
                    stArgs.m_bTestWake = "--wake-test" == sArg;
                    stArgs.m_sAsrWav = sValue;
                } else if ("--tts" == sArg) {
                    stArgs.m_sTtsText = sValue;
                } else if ("--tts-out" == sArg) {
                    stArgs.m_sTtsOut = sValue;
                } else if ("--tts-family" == sArg) {
                    stArgs.m_sTtsFamily = sValue;
                } else if ("--tts-model-dir" == sArg) {
                    stArgs.m_sTtsModelDir = sValue;
                } else if ("--tts-sid" == sArg) {
                    stArgs.m_s32TtsSid = std::stoi(sValue);
                } else if ("--tts-speed" == sArg) {
                    stArgs.m_f32TtsSpeed = std::stof(sValue);
                } else if ("--tts-ref" == sArg) {
                    stArgs.m_sTtsRef = sValue;
                } else if ("--tts-ref-text" == sArg) {
                    stArgs.m_sTtsRefText = sValue;
                } else if ("--clone" == sArg) {
                    stArgs.m_sCloneWav = sValue;
                } else if ("--seconds" == sArg) {
                    stArgs.m_s32Seconds = std::stoi(sValue);
                } else {
                    stArgs.m_u64Frames = std::stoull(sValue);
                }
                continue;
            }
            if ("--help" == sArg || "-h" == sArg) {
                std::printf(
                    "nawa [--config <file>] [--source <uri|index>] [--backend cpu|gpu]\n"
                    "          [--report http|stdout] [--seconds N] [--frames N]\n"
                    "          [--say \"<text>\"]  单轮对话模式，不启动采集\n"
                    "          [--workspace-worker|--workspace-worker-once]  后台计划队列\n"
                    "          [--wake-test <file.wav>] 离线唤醒检测与转写诊断\n"
                    "          [--asr <file.wav>] 离线音频诊断：VAD + 本地 ASR 识别\n"
                    "          [--tts \"<text>\" [--tts-out <file.wav>]] 离线合成诊断：带 --tts-out 只出 wav 不播放\n"
                    "          [--tts-family <vits|kokoro|matcha|zipvoice>] [--tts-model-dir <dir>] 覆盖 tts 模型（听感 A/B）\n"
                    "          [--tts-sid N] [--tts-speed F] [--tts-ref <wav>] [--tts-ref-text <text>]\n"
                    "          [--clone <wav>] 音色克隆诊断：识别参考文本存档案，配 --tts/--tts-out 顺带试听\n"
                    "  no args: auto-load configs/nawa.json -> the profile it names (see configs/nawa.json)\n"
                    "  first  : copy configs/template.json to configs/local.json, fill interaction.llm.api_key\n"
                    "  chat   : nawa --config configs/local.json --say \"你好 娜娃\"\n");
                std::exit(0);
            }
            sErr = "unknown argument: " + sArg;
            bRet = false;
            break;
        }
    } while (0);

    return bRet;
}

}  // namespace

/**
 * @fn main
 * @brief 程序入口：加载配置、构建流水线、采集并上报
 * @param[in] argc 参数个数
 * @param[in] argv 参数数组
 * @return 0: 成功, 其他: 错误码
 */
int main(int argc, char** argv) {
    int32_t s32Ret = 0;
    bool bComInit = false;
    Args stArgs;
    std::string sErr;
    nawa::AppConfig stCfg;
    std::unique_ptr<nawa::IReporter> upReporter;
    std::unordered_map<std::string, std::unique_ptr<nawa::IInferBackend>> mapBackends;
    std::unique_ptr<nawa::ThreadPool> upPool;
    std::unique_ptr<nawa::PipelineRuntime> upRuntime;
    std::unique_ptr<nawa::IFrameSource> upSource;
    std::shared_ptr<nawa::PreviewHub> spHub;
    std::unique_ptr<nawa::MjpegSink> upMjpeg;
    std::unique_ptr<nawa::RtpSink> upRtp;
    nawa::StageServices stServices;
    nawa::RuntimeStats stStats;
    std::unique_ptr<nawa::RuntimeTunables> upTunables;
    nawa::CommandQueue stQueue;
    nawa::ControlContext stCtl;
    nawa::SourceCommand stSourceCmd;
    nawa::SourceConfig stActiveSource;
    nawa::PreviewCounters stPreviewCounters;
    nawa::MjpegStats stMjpegStats;
    std::unique_ptr<nawa::IPersonStateStore> upState;
    std::unique_ptr<nawa::IOrchestrator> upOrch;
    std::unique_ptr<nawa::IDialogEngine> upDialog;
    std::unique_ptr<nawa::IAudioTrack> upAudio;
    std::unique_ptr<nawa::IAttentionGate> upGate;
    std::unique_ptr<nawa::IVoiceCloneService> upVoiceClone;
    nawa::TtsConfig stTtsBase;  // 克隆音色叠加前的 TTS 配置（reset_voice 用）
    std::atomic<bool> bVoiceRecording{false};  // 录制参考音期间抑制对话提交
    std::atomic<int64_t> s64VoiceRecStartMs{0};  // 参考句播报起点：之后开口的语音段属于跟读
    std::atomic<int64_t> s64VoiceRecEndMs{0};    // 参考音录制终点
    nawa::PerceptionCache stPerception;
    nawa::DialogStatus stDialogStatus;
    std::atomic<int64_t> s64LastTurnEndMs{0};
    std::atomic<uint64_t> u64UtteranceSeq{0};
    size_t szLimit = 0;
    nawa::TimePoint tpStart;
    nawa::TimePoint tpLastStat;
    nawa::TimePoint tpLastNoFrameWarn;
    bool bNoFrameWarned = false;
    nawa::FrameHandle spFrame;
    nawa::PipelineContextPtr spCtx;
    nawa::ThreadPoolStats stPoolStats;
    uint64_t u64Captured = 0;
    uint64_t u64Submitted = 0;
    uint64_t u64Dropped = 0;
    uint64_t u64LastSubmitted = 0;
    uint64_t u64LastCaptured = 0;
    int64_t s64ElapsedSec = 0;
    std::vector<std::string> vecUtf8Args;
    std::vector<char*> vecArgv;
    int32_t s32ArgIdx = 0;
    UINT u32OldOutputCp = 0;

    do {
        // 控制台按 UTF-8 输出：源码与日志都是 UTF-8，控制台默认 GBK 会把中文打成乱码。
        // 重定向到文件/管道时字节不变，不受影响；退出前还原，别把用户的窗口改脏
        u32OldOutputCp = GetConsoleOutputCP();
        if (0 < u32OldOutputCp && CP_UTF8 != u32OldOutputCp) {
            SetConsoleOutputCP(CP_UTF8);
        }
        // 命令行先统一成 UTF-8，避免中文参数在 GBK 控制台下把进程 abort
        vecUtf8Args.reserve(static_cast<size_t>(argc));
        for (s32ArgIdx = 0; s32ArgIdx < argc; ++s32ArgIdx) {
            vecUtf8Args.push_back(ansiToUtf8(argv[s32ArgIdx]));
        }
        for (std::string& sItem : vecUtf8Args) {
            vecArgv.push_back(sItem.data());
        }
        if (false == parseArgs(argc, vecArgv.data(), stArgs, sErr)) {
            std::fprintf(stderr, "%s\n", sErr.c_str());
            s32Ret = 2;
            break;
        }

        if (S_OK == CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {
            bComInit = true;
        }
        SetConsoleCtrlHandler(ctrlHandler, TRUE);

        // 允许从 build\ 或任意目录启动：相对路径依次在 当前目录 / exe 目录 /
        // exe 的上一级（仓库根）中查找。
        std::filesystem::path pathExeDir = getExeDirPath();
        std::vector<std::filesystem::path> vecRoots = {std::filesystem::current_path(), pathExeDir,
                                                       pathExeDir.parent_path()};
        std::string sConfigPath;
        std::string sConfigEntry;
        std::vector<std::string> vecCandidates;

        // 不传 --config 时自动加载入口配置：先找 configs/nawa.json，再找 exe 旁的 nawa.json
        if (true == stArgs.m_sConfig.empty()) {
            vecCandidates = {"configs/nawa.json", "nawa.json"};
        } else {
            vecCandidates = {stArgs.m_sConfig};
        }
        for (const auto& sCandidate : vecCandidates) {
            sConfigPath = resolveExisting(sCandidate, vecRoots);
            if (true == std::filesystem::exists(std::filesystem::u8path(sConfigPath))) {
                break;
            }
            sConfigPath.clear();
        }
        if (true == sConfigPath.empty()) {
            sConfigPath = vecCandidates.front();
            std::fprintf(stderr, "config error: no config file found, tried:");
            for (const auto& sCandidate : vecCandidates) {
                std::fprintf(stderr, " %s", sCandidate.c_str());
            }
            std::fprintf(stderr, " (cwd=%s, exe=%s)\n", vecRoots[0].u8string().c_str(),
                         pathExeDir.u8string().c_str());
            s32Ret = 1;
            break;
        }
        // 入口文件只是指针（{"config":"local.json"}），解析出真正的配置文件
        sConfigEntry = sConfigPath;
        sConfigPath = resolveConfigEntry(sConfigEntry, vecRoots, sErr);
        if (false == sErr.empty()) {
            NAWA_LOGW("%s", sErr.c_str());
            sErr.clear();
        }
        if (true == sConfigEntry.empty() || sConfigEntry != sConfigPath) {
            NAWA_LOGI("config: %s (entry %s)", sConfigPath.c_str(), sConfigEntry.c_str());
        } else {
            NAWA_LOGI("config: %s", sConfigPath.c_str());
        }

        if (false == nawa::loadConfig(sConfigPath, stCfg, sErr)) {
            std::fprintf(stderr, "config error: %s\n", sErr.c_str());
            s32Ret = 1;
            break;
        }
        if (false == sErr.empty()) {
            NAWA_LOGW("%s", sErr.c_str());
        }

        // 交互层模型路径与视觉流水线一致地做相对路径解析（从 build\ 启动也能找到 models\）
        if (true == stCfg.m_stInteraction.m_bEnabled) {
            resolveInteractionPaths(stCfg, vecRoots);
            stCfg.m_stInteraction.m_stMemory.m_sPath =
                resolveOutDir(stCfg.m_stInteraction.m_stMemory.m_sPath, vecRoots);
            stCfg.m_stInteraction.m_stWorkspace.m_sDirectory =
                resolveOutDir(stCfg.m_stInteraction.m_stWorkspace.m_sDirectory, vecRoots);
            stCfg.m_stInteraction.m_stWorkspace.m_sProjectDirectory =
                resolveOutDir(stCfg.m_stInteraction.m_stWorkspace.m_sProjectDirectory, vecRoots);
            stCfg.m_stInteraction.m_stWorkspace.m_sAdapterDirectory =
                resolveExisting(stCfg.m_stInteraction.m_stWorkspace.m_sAdapterDirectory, vecRoots);
        }
        // 音色档案目录是产出物：相对路径挂到仓库根，避免从 build\ 启动时写到 build\out 里
        if (true == stCfg.m_stInteraction.m_stVoiceClone.m_bEnabled) {
            stCfg.m_stInteraction.m_stVoiceClone.m_sProfileDir =
                resolveOutDir(stCfg.m_stInteraction.m_stVoiceClone.m_sProfileDir, vecRoots);
        }
        // 日志级别必须在 --say/--asr 这些诊断模式之前生效，否则这些模式永远只有 INFO
        nawa::setLogLevel(toLogLevel(stCfg.m_stLogging.m_sLevel));

        auto& wake = nawa::wakeRuntime();
        const auto& asrCfg=stCfg.m_stInteraction.m_stAsr;
        wake.enabled=stCfg.m_stInteraction.m_bEnabled && asrCfg.m_bWake;
        wake.adaptive=stCfg.m_stInteraction.m_bEnabled && asrCfg.m_bAdaptive;
        wake.echo=asrCfg.m_bEcho;
        wake.gazeWake=asrCfg.m_bGazeWake && !asrCfg.m_sSpeakerReference.empty();
        wake.proactive=asrCfg.m_bProactive;
        wake.window=std::clamp(stCfg.m_stInteraction.m_stAttention.m_s32ConversationWindowMs,0,300000);
        if (stArgs.m_bWorkspaceWorker) {
            s32Ret = runWorkspaceWorker(stCfg, stArgs.m_bWorkspaceOnce);
            break;
        }

        // 单轮对话模式：验证 LLM 链路与提示词装配，不启动采集
        if (false == stArgs.m_sSay.empty()) {
            s32Ret = runChatOnce(stCfg, stArgs.m_sSay);
            break;
        }
        // 离线音频诊断：用 wav 文件验证 VAD + 识别链路
        if (false == stArgs.m_sAsrWav.empty()) {
            stCfg.m_stInteraction.m_stAsr.m_bLiveInput=stArgs.m_bTestWake;
            if(stArgs.m_bTestWake) stCfg.m_stInteraction.m_stAsr.m_bWake=true;
            s32Ret = runAsrOnce(stCfg, resolveExisting(stArgs.m_sAsrWav, vecRoots));
            break;
        }
        // 音色克隆诊断：用现成 wav 走完「参考文本识别 + 档案落盘」，可选顺带试听
        // 必须排在 --tts 之前：两者同时给出时 --tts 只是试听文本
        if (false == stArgs.m_sCloneWav.empty()) {
            s32Ret = runCloneOnce(stCfg, resolveExisting(stArgs.m_sCloneWav, vecRoots),
                                  stArgs.m_sTtsText, stArgs.m_sTtsOut);
            break;
        }
        // 离线合成诊断：听感 A/B，只出 wav 或直接播报
        if (false == stArgs.m_sTtsText.empty()) {
            nawa::TtsConfig stTts = stCfg.m_stInteraction.m_stTts;

            // 没显式指定模型时，若已有克隆档案就沿用（克隆完直接 --tts 试听）
            if (true == stArgs.m_sTtsFamily.empty() && true == stArgs.m_sTtsModelDir.empty() &&
                true == stArgs.m_sTtsRef.empty() &&
                true == stCfg.m_stInteraction.m_stVoiceClone.m_bEnabled) {
                nawa::VoiceProfile stProfile = nawa::loadVoiceProfile(
                    nawa::voiceProfilePath(stCfg.m_stInteraction.m_stVoiceClone.m_sProfileDir));

                if (false == stProfile.m_bValid) {
                    stProfile = nawa::loadVoiceProfile(nawa::voiceProfilePath(
                        stCfg.m_stInteraction.m_stVoiceClone.m_sDefaultProfileDir));
                }
                if (true == stProfile.m_bValid) {
                    nawa::applyCloneVoiceConfig(stTts, stProfile);
                }
            }
            if (false == stArgs.m_sTtsFamily.empty()) {
                stTts.m_sFamily = stArgs.m_sTtsFamily;
            }
            if (false == stArgs.m_sTtsModelDir.empty()) {
                stTts.m_sModelDir = resolveExisting(stArgs.m_sTtsModelDir, vecRoots);
            }
            if (0 <= stArgs.m_s32TtsSid) {
                stTts.m_s32Sid = stArgs.m_s32TtsSid;
            }
            if (0.0F < stArgs.m_f32TtsSpeed) {
                stTts.m_f32Speed = stArgs.m_f32TtsSpeed;
            }
            if (false == stArgs.m_sTtsRef.empty()) {
                stTts.m_sReferenceAudio = resolveExisting(stArgs.m_sTtsRef, vecRoots);
            }
            if (false == stArgs.m_sTtsRefText.empty()) {
                stTts.m_sReferenceText = stArgs.m_sTtsRefText;
            }
            s32Ret = runTtsOnce(stTts, stArgs.m_sTtsText, stArgs.m_sTtsOut);
            break;
        }

        // 相对路径的输出文件（如 RTP 的 SDP）落到配置文件所在目录，便于随仓库就地查看
        if (false == stCfg.m_stPreview.m_sRtpSdpFile.empty() &&
            true == std::filesystem::u8path(stCfg.m_stPreview.m_sRtpSdpFile).is_relative()) {
            stCfg.m_stPreview.m_sRtpSdpFile =
                (std::filesystem::u8path(sConfigPath).parent_path() /
                 std::filesystem::u8path(stCfg.m_stPreview.m_sRtpSdpFile))
                    .u8string();
        }

        if (false == stArgs.m_sSource.empty()) {
            stCfg.m_stSource.m_sUri = stArgs.m_sSource;
        }
        if (false == stArgs.m_sReport.empty()) {
            stCfg.m_stReport.m_sType = stArgs.m_sReport;
        }
        for (auto& stStage : stCfg.m_stPipeline.m_vecStages) {
            if (false == stArgs.m_sBackend.empty() && "yolo_detect" == stStage.m_sType) {
                stStage.m_sDevice = stArgs.m_sBackend;
            }
        }

        // 日志落盘：相对目录按配置文件所在目录展开，便于随仓库查看 logs/
        if (true == stCfg.m_stLogging.m_bFileEnabled) {
            std::string sLogDir = stCfg.m_stLogging.m_sFileDir;
            std::string sLogPath;

            if (false == sLogDir.empty() &&
                true == std::filesystem::u8path(sLogDir).is_relative()) {
                sLogDir = (std::filesystem::u8path(sConfigPath).parent_path() /
                           std::filesystem::u8path(sLogDir))
                              .u8string();
            }
            {
                // 归一化，避免日志里出现 configs\..\logs 这类冗余路径
                std::error_code stEc;

                sLogDir = std::filesystem::weakly_canonical(std::filesystem::u8path(sLogDir), stEc)
                              .u8string();
            }
            if (false == nawa::enableLogFile(sLogDir, "nawa", sLogPath, sErr)) {
                std::fprintf(stderr, "log file disabled: %s\n", sErr.c_str());
            }
        }

        {
            // 摘要进 INFO，完整 JSON 降到 DEBUG：避免日志面板被一大段配置刷掉
            const nawa::StageConfig* pDet = nullptr;

            for (const auto& stStage : stCfg.m_stPipeline.m_vecStages) {
                if ("yolo_detect" == stStage.m_sType) {
                    pDet = &stStage;
                    break;
                }
            }
            NAWA_LOGI("config: src=%s idx=%d %dx%d@%d | det=%s %s conf=%.2f iou=%.2f | report=%s | "
                      "preview=%s %d:%d rtp=%s | log=%s",
                      stCfg.m_stSource.m_sType.c_str(), stCfg.m_stSource.m_s32Index,
                      stCfg.m_stSource.m_s32Width, stCfg.m_stSource.m_s32Height,
                      stCfg.m_stSource.m_s32Fps,
                      (nullptr != pDet) ? pDet->m_sId.c_str() : "-",
                      (nullptr != pDet) ? pDet->m_sDevice.c_str() : "-",
                      (nullptr != pDet) ? pDet->m_f32Conf : 0.f,
                      (nullptr != pDet) ? pDet->m_f32Iou : 0.f, stCfg.m_stReport.m_sType.c_str(),
                      (true == stCfg.m_stPreview.m_bEnabled) ? "on" : "off",
                      stCfg.m_stPreview.m_s32Fps, stCfg.m_stPreview.m_s32HttpPort,
                      (true == stCfg.m_stPreview.m_bRtpEnabled) ? "on" : "off",
                      stCfg.m_stLogging.m_sLevel.c_str());
            NAWA_LOGD("effective config:\n%s", nawa::configToJson(stCfg).c_str());
        }
        if (false == nawa::getLogFilePath().empty()) {
            NAWA_LOGI("log file: %s", nawa::getLogFilePath().c_str());
        }

        // 控制面：热改参数与统计容器（在预览路由注册前就要就绪）
        upTunables = std::make_unique<nawa::RuntimeTunables>(stCfg);
        stServices.m_pStats = &stStats;
        stServices.m_pTunables = upTunables.get();
        stStats.setReport(stCfg.m_stReport.m_sType);

        // 上报层
        if ("stdout" == stCfg.m_stReport.m_sType) {
            upReporter = nawa::createStdoutReporter(stCfg.m_stReport.m_bStdoutVerbose,
                                                   stCfg.m_stReport.m_s32StdoutEveryN);
        } else {
            upReporter = nawa::createHttpReporter(stCfg.m_stReport.m_stHttp);
        }
        if (nullptr == upReporter.get()) {
            std::fprintf(stderr, "failed to create reporter\n");
            s32Ret = 1;
            break;
        }

        // 交互层装配：状态容器 -> 编排中枢（唯一写者） -> 对话执行器 -> 音频轨
        // 全部参数来自配置层 interaction 段，此处不出现任何硬编码模型路径或密钥
        if (true == stCfg.m_stInteraction.m_bEnabled) {
            upState = nawa::createPersonStateStore();
            if (nullptr == upState.get()) {
                NAWA_LOGW("interaction disabled: state store unavailable");
                stCfg.m_stInteraction.m_bEnabled = false;
            } else {
                nawa::registerDefaultStateFields(*upState);
            }
        }
        if (true == stCfg.m_stInteraction.m_bEnabled) {
            nawa::OrchestratorConfig stOrchCfg;

            // 音色克隆：启动时按 voice_clone.startup 决定音色
            //   auto    有档案就用档案，否则用配置里的 builtin 音色（默认）
            //   clone   必须有档案，缺档案时告警并退回 builtin
            //   builtin 永远用配置里的 family/model_dir/sid，忽略档案
            // 服务本身与 enabled 解耦：enabled 只管「要不要把克隆工具交给 LLM」
            stTtsBase = stCfg.m_stInteraction.m_stTts;
            if (false == stCfg.m_stInteraction.m_stVoiceClone.m_sProfileDir.empty()) {
                // 旧版单档案（<库目录>/voice_profile.json）自动迁进音色库，别把已录的音色弄丢
                std::string sMigrated = nawa::migrateLegacyVoiceProfile(
                    stCfg.m_stInteraction.m_stVoiceClone.m_sProfileDir,
                    stCfg.m_stInteraction.m_stVoiceClone.m_sLegacyVoiceName);
                if (false == sMigrated.empty()) {
                    NAWA_LOGI("voice: migrated legacy profile into library as %s",
                              sMigrated.c_str());
                }
                upVoiceClone = nawa::createVoiceCloneService(
                    stCfg.m_stInteraction.m_stVoiceClone, stCfg.m_stInteraction.m_stAudio,
                    stCfg.m_stInteraction.m_stVad, stCfg.m_stInteraction.m_stAsr);
            }
            if (nullptr != upVoiceClone.get() &&
                "builtin" != stCfg.m_stInteraction.m_stVoiceClone.m_sStartupVoice) {
                nawa::VoiceProfile stProfile = upVoiceClone->loadSaved();

                // 个人档案缺失/失效 → 退回仓库自带的默认参考音（configs/voice_default）
                if (false == stProfile.m_bValid) {
                    stProfile = upVoiceClone->loadDefault();
                    if (true == stProfile.m_bValid) {
                        NAWA_LOGI("voice: no personal profile, using shipped default (%s)",
                                  upVoiceClone->defaultProfilePath().c_str());
                    }
                }
                if (true == stProfile.m_bValid) {
                    nawa::applyCloneVoiceConfig(stCfg.m_stInteraction.m_stTts, stProfile);
                    NAWA_LOGI("voice: startup=clone, profile applied (ref=%s, audio=%s)",
                              stProfile.m_sReferenceText.c_str(),
                              stProfile.m_sReferenceAudio.c_str());
                } else if ("clone" == stCfg.m_stInteraction.m_stVoiceClone.m_sStartupVoice) {
                    NAWA_LOGW("voice: startup=clone but no valid profile at %s; using builtin voice",
                              upVoiceClone->profilePath().c_str());
                }
            }
            upOrch = nawa::createOrchestrator(stOrchCfg);
            upDialog = nawa::createDialogEngine(stCfg.m_stInteraction);
            if (nullptr == upDialog.get()) {
                NAWA_LOGW("interaction disabled: dialog engine unavailable");
                upOrch.reset();
                stCfg.m_stInteraction.m_bEnabled = false;
            }
        }
        if (true == stCfg.m_stInteraction.m_bEnabled &&
            true == stCfg.m_stInteraction.m_stAttention.m_bEnabled) {
            upGate = nawa::createAttentionGate(stCfg.m_stInteraction.m_stAttention);
            if (nullptr == upGate.get()) {
                NAWA_LOGW("attention gate unavailable; falling back to always-respond");
            } else {
                NAWA_LOGI("attention gate ready: threshold=%.2f exit=%.2f cooldown=%dms",
                          static_cast<double>(stCfg.m_stInteraction.m_stAttention.m_f32Threshold),
                          static_cast<double>(
                              stCfg.m_stInteraction.m_stAttention.m_f32ExitThreshold),
                          stCfg.m_stInteraction.m_stAttention.m_s32CooldownMs);
            }
        }
        if (true == stCfg.m_stInteraction.m_bEnabled) {
            // 状态写入统一经中枢：音频/对话线程只投递消息，泵线程是唯一写者
            upOrch->setHandler(nawa::EMsgKind::NAWA_MSG_STATE_UPDATE, "",
                               [&upState](const nawa::OrchestratorMessage& stMsg) {
                                   std::string sField = stMsg.m_sTopic;
                                   nlohmann::json jPayload =
                                       nlohmann::json::parse(stMsg.m_sPayload, nullptr, false);
                                   std::string sSrc;

                                   if (nullptr == upState.get() ||
                                       true == jPayload.is_discarded()) {
                                       return;
                                   }
                                   // 来源由生产者声明，缺省 state；否则调试台会把视觉字段误标成音频
                                   sSrc = jPayload.value("source", std::string("state"));
                                   if (true == jPayload.contains("bool") &&
                                       true == jPayload["bool"].is_boolean()) {
                                       upState->publish(
                                           sField,
                                           nawa::makeStateBool(jPayload["bool"].get<bool>(), 0.9F,
                                                               sSrc, stMsg.m_s64TsMs));
                                   } else if (true == jPayload.contains("text") &&
                                              true == jPayload["text"].is_string()) {
                                       upState->publish(sField,
                                                        nawa::makeStateString(
                                                            jPayload["text"].get<std::string>(),
                                                            jPayload.value("conf", 0.9F), sSrc,
                                                            stMsg.m_s64TsMs));
                                   } else if (true == jPayload.contains("number") &&
                                              true == jPayload["number"].is_number()) {
                                       upState->publish(sField,
                                                        nawa::makeStateFloat(
                                                            jPayload["number"].get<double>(),
                                                            jPayload.value("conf", 0.9F), sSrc,
                                                            stMsg.m_s64TsMs));
                                   }
                               });
            upOrch->setHandler(
                nawa::EMsgKind::NAWA_MSG_EVENT, "asr.final",
                [&upState, &upOrch, &u64UtteranceSeq, &stPerception,
                 &stCfg, &upDialog, &bVoiceRecording, &s64VoiceRecStartMs,
                 &s64VoiceRecEndMs](const nawa::OrchestratorMessage& stMsg) {
                    nlohmann::json jPayload =
                        nlohmann::json::parse(stMsg.m_sPayload, nullptr, false);
                    std::string sText;

                    if (true == jPayload.is_discarded() || nullptr == upState.get()) {
                        return;
                    }
                    // 念参考句 + 录参考音这段期间，进来的识别文本要么是自己的回声，
                    // 要么是用户在跟读参考句，都不该触发打断或新回合
                    if (true == bVoiceRecording.load()) {
                        NAWA_LOGI("asr dropped (voice clone in progress): %s",
                                  jPayload.value("text", std::string()).c_str());
                        return;
                    }
                    // 录音结束后 VAD 才收尾的那一段（跟读 + 自己的回声混在一起）同样要丢：
                    // 用段落的时间跨度与录音窗口求交集，而不是只看到达时刻
                    {
                        const int64_t s64RecStart = s64VoiceRecStartMs.load();
                        const int64_t s64RecEnd = s64VoiceRecEndMs.load();

                        if (0 < s64RecStart && 0 < s64RecEnd) {
                            const int32_t s32Rate = (0 < stCfg.m_stInteraction.m_stAudio.m_s32SampleRate)
                                                        ? stCfg.m_stInteraction.m_stAudio.m_s32SampleRate
                                                        : 16000;
                            const int64_t s64Samples = jPayload.value("samples", 0);
                            const int64_t s64End =
                                (0 < stMsg.m_s64TsMs) ? stMsg.m_s64TsMs : nowMs();
                            const int64_t s64Begin = s64End - s64Samples * 1000 / s32Rate;

                            if (s64Begin <= s64RecEnd && s64End >= s64RecStart) {
                                NAWA_LOGI("asr dropped (voice clone window): %s",
                                          jPayload.value("text", std::string()).c_str());
                                return;
                            }
                        }
                    }
                    // 半双工下的自回声 vs 用户插话判别：
                    // 播报中收到的识别文本，与正在播报的内容相似 -> 丢；不相似 -> 用户在打断。
                    {
                        bool bTtsActive = false;
                        int64_t s64TtsEndMs = 0;
                        int64_t s64Now = nowMs();
                        int64_t s64LastBargeMs = 0;
                        int64_t s64ListenOnlyUntil = 0;
                        std::string sSpoken;
                        std::string sLastBargeText;

                        {
                            std::lock_guard<std::mutex> stLock(stPerception.m_mu);

                            bTtsActive = stPerception.m_bTtsActive;
                            s64TtsEndMs = stPerception.m_s64TtsEndMs;
                            s64LastBargeMs = stPerception.m_s64LastBargeInMs;
                            s64ListenOnlyUntil = stPerception.m_s64ListenOnlyUntilMs;
                            sLastBargeText = stPerception.m_sLastBargeText;
                        }
                        const bool overlap = !jPayload.value("explicit",false) && (bTtsActive ||
                            (s64TtsEndMs>0 && jPayload.value("begin_ms",s64Now) <= s64TtsEndMs+350));
                        if (overlap &&
                            nullptr != upDialog.get()) {
                            // 上一句的回声常在下一句已经开播后才回来（reply 播完接着播工具提示），
                            // 只比对「当前这句」会把回声当成用户插话，把那句提示打断
                            const std::string sRec = jPayload.value("text", std::string());
                            std::vector<std::string> vecSpoken =
                                upDialog->recentSpeech(30000);
                            float f32Best = -1.0F;

                            for (const std::string& sItem : vecSpoken) {
                                float f32Sim = nawa::textSimilarity(sRec, sItem);

                                if (f32Sim > f32Best) {
                                    f32Best = f32Sim;
                                    sSpoken = sItem;
                                }
                            }
                            if (true == sSpoken.empty()) {
                                sSpoken = upDialog->currentSpeech();
                            }
                        }
                        // 播报中 / 播报刚结束：都要先证明「这段真的是用户在说话」。
                        // ASR 对自己的播放会幻觉出通顺短句（实测"你想问我什么？"），
                        // 与播报文本相似度不高，所以不能只靠相似度，还要看剥完剩多少实义字。
                        if (overlap) {
                            std::string sRecText = jPayload.value("text", std::string());
                            std::string sNovel;
                            size_t szContent = 0;
                            const bool admitted=jPayload.value("admitted",false);

                            if (true == nawa::looksLikePureSelfEcho(sRecText, sSpoken)) {
                                NAWA_LOGI("asr dropped (pure echo): %s", sRecText.c_str());
                                return;
                            }
                            sNovel = nawa::extractNovelContent(sRecText, sSpoken);
                            if (true == sNovel.empty()) {
                                NAWA_LOGI("asr dropped (echo only after strip)");
                                return;
                            }
                            szContent = nawa::countContentCodepoints(sNovel);

                            // 剥掉自己的声音后只剩 2~4 个字的碎片，多半是幻觉回声，
                            // 提交给 LLM 只会得到更离谱的回复，进而再次被误打断
                            if (!admitted && szContent < kMinBargeChars) {
                                NAWA_LOGI("asr dropped (fragment after strip, %zu chars): %s",
                                          szContent, sNovel.c_str());
                                return;
                            }
                            if (true == bTtsActive && s64Now < s64ListenOnlyUntil) {
                                NAWA_LOGI("asr dropped (listen-only mode, %lld ms left): %s",
                                          static_cast<long long>(s64ListenOnlyUntil - s64Now),
                                          sNovel.c_str());
                                return;
                            }
                            if (0 < s64LastBargeMs && s64Now - s64LastBargeMs < kBargeCooldownMs) {
                                NAWA_LOGI("asr dropped (barge-in cooldown, %lld ms): %s",
                                          static_cast<long long>(s64Now - s64LastBargeMs),
                                          sNovel.c_str());
                                return;
                            }
                            if (sNovel == sLastBargeText &&
                                s64Now - s64LastBargeMs < kBargeDupWindowMs) {
                                NAWA_LOGI("asr dropped (duplicate of last barge-in): %s",
                                          sNovel.c_str());
                                return;
                            }
                            if (true == bTtsActive) {
                                NAWA_LOGI("barge-in: user interrupted while speaking: %s",
                                          sNovel.c_str());
                                if (nullptr != upDialog.get()) {
                                    upDialog->interrupt();
                                }
                                // 立刻清掉 self_tts 否决位：interrupt() 的 stop() 是异步的，
                                // 若等 dialog 线程回调 notifyTtsState(false) 才更新，
                                // 紧接着这条 OBSERVATION 会在门控里被 tts 硬否决，整句被吞
                                {
                                    std::lock_guard<std::mutex> stLock(stPerception.m_mu);

                                    stPerception.m_bTtsActive = false;
                                    // 熔断：窗口内打断次数超限，说明已经进入误判死循环，
                                    // 先静默倾听一段时间，避免越滚越糟
                                    if (0 == stPerception.m_s64BurstWindowStartMs ||
                                        s64Now - stPerception.m_s64BurstWindowStartMs >
                                            kBargeBurstWindowMs) {
                                        stPerception.m_s64BurstWindowStartMs = s64Now;
                                        stPerception.m_s32BargeBurst = 0;
                                    }
                                    stPerception.m_s32BargeBurst += 1;
                                    if (stPerception.m_s32BargeBurst >= kBargeBurstLimit) {
                                        stPerception.m_s64ListenOnlyUntilMs =
                                            s64Now + kListenOnlyMs;
                                        stPerception.m_s32BargeBurst = 0;
                                        stPerception.m_s64BurstWindowStartMs = 0;
                                        NAWA_LOGW(
                                            "barge-in burst detected, listen-only for %lld ms",
                                            static_cast<long long>(kListenOnlyMs));
                                    }
                                    stPerception.m_s64LastBargeInMs = s64Now;
                                    stPerception.m_sLastBargeText = sNovel;
                                }
                            }
                            jPayload["original_text"]=jPayload["text"];
                            jPayload["text"] = sNovel;
                        }
                    }
                    sText = jPayload.value("text", std::string());
                    if (true == sText.empty()) {
                        return;
                    }
                    upState->publish("speech.last_text",
                                     nawa::makeStateString(sText, jPayload.value("conf", 0.9F),
                                                           "asr", stMsg.m_s64TsMs));
                    upState->publish("speech.last_end_ms",
                                     nawa::makeStateInt(stMsg.m_s64TsMs, 1.0F, "asr",
                                                        stMsg.m_s64TsMs));
                    upState->publish("speech.language",
                                     nawa::makeStateString(jPayload.value("lang", std::string()),
                                                           0.9F, "asr", stMsg.m_s64TsMs));
                    if (true == jPayload.contains("emotion") && true == jPayload["emotion"].is_string()) {
                        upState->publish("emotion.label",
                                         nawa::makeStateString(
                                             jPayload["emotion"].get<std::string>(), 0.8F, "audio",
                                             stMsg.m_s64TsMs));
                        upState->publish("emotion.conf",
                                         nawa::makeStateFloat(0.8, 0.8F, "audio", stMsg.m_s64TsMs));
                    }

                    // 带上文本再发一条观测：门控的「唤醒词」信号只在 final 时才有值
                    {
                        nawa::OrchestratorMessage stObsMsg;
                        nlohmann::json jObs;
                        uint64_t u64Seq = u64UtteranceSeq.fetch_add(1) + 1;

                        {
                            std::lock_guard<std::mutex> stLock(stPerception.m_mu);
                            stPerception.m_u64UttSeq = u64Seq;
                            jObs["face"] = stPerception.m_bFaceVisible;
                            jObs["gaze"] = stPerception.m_sGaze;
                            jObs["emotion"] = stPerception.m_sEmotion;
                        }
                        jObs["text"] = sText;
                        jObs["seq"] = u64Seq;
                        jObs["keyword"] = jPayload.value("keyword",false);
                        if(jPayload.contains("voice_event")) {
                            auto voice=jPayload["voice_event"];
                            if(voice["event"]=="voice_request" && jPayload.value("original_text",sText)!=sText) {
                                voice["transcript"]=sText;
                                voice.erase("alternate");
                            }
                            jObs["voice_event"]=voice.dump();
                        }
                        jObs["admitted"] = jPayload.value("admitted",false);
                        jObs["explicit"] = jPayload.value("explicit", false) || jPayload.value("admitted",false);
                        // 关键：vad 用「这句话说了多久」而不是「此刻是否在说」。
                        // ASR final 到达时说话已结束，若用实时 speaking 计时会立刻归零，
                        // 导致「有文本但分数塌掉」永远进不了 RESPOND。
                        {
                            int32_t s32Samples = jPayload.value("samples", 0);
                            int32_t s32Rate =
                                stCfg.m_stInteraction.m_stAudio.m_s32SampleRate;

                            if (0 < s32Samples && 0 < s32Rate) {
                                jObs["vad_ms"] =
                                    static_cast<double>(s32Samples) * 1000.0 /
                                    static_cast<double>(s32Rate);
                            }
                        }
                        stObsMsg.m_enKind = nawa::EMsgKind::NAWA_MSG_OBSERVATION;
                        stObsMsg.m_sTopic = "asr.final";
                        stObsMsg.m_sPayload = jObs.dump();
                        stObsMsg.m_s64TsMs = stMsg.m_s64TsMs;
                        upOrch->post(stObsMsg);
                    }
                });

            // 门控：感知观测 → 打分 → 满足条件才提交 LLM 回合
            upOrch->setHandler(
                nawa::EMsgKind::NAWA_MSG_OBSERVATION, "",
                [&upState, &upDialog, &upOrch, &upGate, &stPerception, &u64UtteranceSeq,
                 &bVoiceRecording](const nawa::OrchestratorMessage& stMsg) {
                    nlohmann::json jObs =
                        nlohmann::json::parse(stMsg.m_sPayload, nullptr, false);
                    nawa::GateObservation stObs;
                    nawa::GateResult stGate;
                    nawa::PersonSnapshot stSnap;
                    bool bFaceVisible = false;
                    std::string sGaze;
                    std::string sEmotion;
                    int64_t s64SpeakingStart = 0;
                    bool bTtsActive = false;

                    if (true == jObs.is_discarded() || nullptr == upState.get()) {
                        return;
                    }
                    // 正在录参考音：用户读的那句话不是新回合，不能提交给对话引擎
                    if (true == bVoiceRecording.load()) {
                        return;
                    }
                    bFaceVisible = jObs.value("face", false);
                    sGaze = jObs.value("gaze", std::string());
                    sEmotion = jObs.value("emotion", std::string());
                    {
                        // 用最近一次视觉观测补齐缺省字段（音频 final 触发的那条没有 face 信息时）
                        std::lock_guard<std::mutex> stLock(stPerception.m_mu);

                        if (false == jObs.contains("face")) {
                            bFaceVisible = stPerception.m_bFaceVisible;
                            sGaze = stPerception.m_sGaze;
                        }
                        if (true == sEmotion.empty()) {
                            sEmotion = stPerception.m_sEmotion;
                        }
                        stPerception.m_bFaceVisible = bFaceVisible;
                        stPerception.m_sGaze = sGaze;
                        stPerception.m_sEmotion = sEmotion;
                        s64SpeakingStart = stPerception.m_s64SpeakingStartMs;
                        bTtsActive = stPerception.m_bTtsActive;
                    }

                    if (stMsg.m_sTopic=="perception") {
                        nawa::wakeRuntime().observePresence(bFaceVisible,sGaze=="camera",nowMs());
                    }
                    stObs.m_s64NowMs = (0 != stMsg.m_s64TsMs) ? stMsg.m_s64TsMs : nowMs();
                    // 带文本的观测（ASR final）用句子实际时长；纯视觉观测才用实时计时
                    if (true == jObs.contains("vad_ms")) {
                        stObs.m_f32VadMs = jObs.value("vad_ms", 0.0F);
                    } else {
                        stObs.m_f32VadMs =
                            (0 != s64SpeakingStart)
                                ? static_cast<float>(stObs.m_s64NowMs - s64SpeakingStart)
                                : 0.0F;
                    }
                    stObs.m_u64UttSeq = jObs.value("seq", static_cast<uint64_t>(0));
                    stObs.m_sUttText = jObs.value("text", std::string());
                    stObs.m_bFaceVisible = bFaceVisible;
                    stObs.m_sGaze = sGaze;
                    stObs.m_sEmotion = sEmotion;
                    stObs.m_bSelfTtsActive = bTtsActive;

                    if (nullptr == upGate.get()) {
                        // 门控未启用时退化为「有文本就响应」
                        stGate.m_enDecision = (false == stObs.m_sUttText.empty())
                                                  ? nawa::EGateDecision::NAWA_GATE_RESPOND
                                                  : nawa::EGateDecision::NAWA_GATE_IGNORE;
                    } else {
                        stGate = upGate->evaluate(stObs);
                    }
                    // 显式输入（打字/调试台）是明确意图，不受门控约束；
                    // 只改决策不改分数，保持分项数据显示真实（便于排查 tts 否决）
                    if (true == jObs.value("explicit", false) && false == stObs.m_sUttText.empty()) {
                        stGate.m_enDecision = nawa::EGateDecision::NAWA_GATE_RESPOND;
                    }
                    {
                        std::lock_guard<std::mutex> stLock(stPerception.m_mu);

                        stPerception.m_f32GateScore = stGate.m_f32Score;
                        stPerception.m_sGateDecision = nawa::gateDecisionName(stGate.m_enDecision);
                        stPerception.m_f32GateVad = stGate.m_f32Vad;
                        stPerception.m_f32GateName = stGate.m_f32Name;
                        stPerception.m_f32GateFace = stGate.m_f32Face;
                        stPerception.m_f32GateEmotionJump = stGate.m_f32EmotionJump;
                        stPerception.m_f32GateConversation = stGate.m_f32Conversation;
                        stPerception.m_f32GateSelfTts = stGate.m_f32SelfTts;
                        // 只在决策切换时打一行，既能排障又不会刷屏
                        if (stPerception.m_sGateDecision != stPerception.m_sLastGateDecision) {
                            NAWA_LOGI(
                                "gate: %s -> %s score=%.2f (vad=%.2f name=%.2f face=%.2f "
                                "emo=%.2f conv=%.2f tts=%.2f) text=%s",
                                stPerception.m_sLastGateDecision.c_str(),
                                stPerception.m_sGateDecision.c_str(),
                                static_cast<double>(stGate.m_f32Score),
                                static_cast<double>(stGate.m_f32Vad),
                                static_cast<double>(stGate.m_f32Name),
                                static_cast<double>(stGate.m_f32Face),
                                static_cast<double>(stGate.m_f32EmotionJump),
                                static_cast<double>(stGate.m_f32Conversation),
                                static_cast<double>(stGate.m_f32SelfTts),
                                stObs.m_sUttText.c_str());
                            stPerception.m_sLastGateDecision = stPerception.m_sGateDecision;
                        }
                    }
                    if (nawa::EGateDecision::NAWA_GATE_RESPOND != stGate.m_enDecision ||
                        nullptr == upDialog.get()) {
                        return;
                    }
                    // 忙碌时由 DialogEngine 排队（用户插话必须被处理，不能丢）
                    stSnap = upState->snapshot(stObs.m_s64NowMs, 0);
                    if (true == upDialog->submit(stSnap, stObs.m_s64NowMs, stObs.m_sUttText, jObs.value("keyword",false),
                                                  jObs.value("voice_event",std::string()))) {
                        if (jObs.value("admitted",false)) nawa::wakeRuntime().renew();
                        upState->publish("interaction.dialog_state",
                                         nawa::makeStateString("THINKING", 1.0F, "dialog",
                                                               stObs.m_s64NowMs));
                        upState->publish(
                            "interaction.attention_score",
                            nawa::makeStateFloat(static_cast<double>(stGate.m_f32Score), 1.0F,
                                                 "gate", stObs.m_s64NowMs));
                        NAWA_LOGI("gate=respond score=%.2f text=%s",
                                  static_cast<double>(stGate.m_f32Score),
                                  stObs.m_sUttText.c_str());
                    }
                });
            upOrch->start();
        }
        if (true == stCfg.m_stInteraction.m_bEnabled && nullptr != upDialog.get()) {
            upDialog->setTurnHandler([&stDialogStatus, &upOrch, &upState, &s64LastTurnEndMs,
                                      &upGate, &stPerception](
                                         const nawa::DialogTurnResult& stRes) {
                {
                    std::lock_guard<std::mutex> stLock(stDialogStatus.m_mu);
                    stDialogStatus.m_bOk = stRes.m_bOk;
                    stDialogStatus.m_sAct = nawa::intentActName(stRes.m_stIntent.m_enAct);
                    stDialogStatus.m_sReply = stRes.m_sReply;
                    stDialogStatus.m_sError = stRes.m_sError;
                    stDialogStatus.m_s32LatencyMs = stRes.m_s32LatencyMs;
                    stDialogStatus.m_s64TsMs = stRes.m_s64TsMs;
                    ++stDialogStatus.m_u64Turns;
                }
                if (nullptr != upOrch.get()) {
                    nawa::OrchestratorMessage stMsg;

                    s64LastTurnEndMs = nowMs();

                    if (nullptr != upGate.get()) {
                        upGate->onTurnFinished(s64LastTurnEndMs.load());
                    }
                    stMsg.m_enKind = nawa::EMsgKind::NAWA_MSG_STATE_UPDATE;
                    stMsg.m_sTopic = "interaction.dialog_state";
                    stMsg.m_sPayload = "{\"text\":\"IDLE\"}";
                    stMsg.m_s64TsMs = stRes.m_s64TsMs;
                    upOrch->post(stMsg);
                }
            });
            // 工具调用：LLM 判定用户要换音色时，这里录参考音并热替换 TTS
            // enabled=false 时不给 LLM 工具，但启动音色仍可来自档案（startup 控制）
            if (nullptr != upVoiceClone.get() &&
                true == stCfg.m_stInteraction.m_stVoiceClone.m_bEnabled) {
                upDialog->setToolHandler(
                    [&upVoiceClone, &upDialog, &stCfg, &stTtsBase, &bVoiceRecording,
                     &s64VoiceRecStartMs, &s64VoiceRecEndMs](
                        const std::string& sName, const std::string& sArgsJson) -> std::string {
                        return handleVoiceTool(sName, sArgsJson, upVoiceClone.get(), upDialog.get(),
                                               stCfg, stTtsBase, bVoiceRecording, s64VoiceRecStartMs,
                                               s64VoiceRecEndMs);
                    });
            }
            // 播报状态 → 门控 self_tts 否决；同时作为 ASR 丢弃窗口的起点
            upDialog->setTtsStateHandler([&stPerception](bool bActive) {
                std::lock_guard<std::mutex> stLock(stPerception.m_mu);

                auto& runtime=nawa::wakeRuntime();
                if (bActive) {
                    ++runtime.tts.count;
                    runtime.tts.active=1;
                    runtime.ttsStart=nowMs();
                    ++runtime.playbackGeneration;
                    runtime.tts.reason="语音播报";
                } else {
                    runtime.playbackEnd=nowMs();
                    runtime.tts.active=0;
                    runtime.tts.micros=(nowMs()-runtime.ttsStart.load())*1000;
                }
                runtime.speaking=bActive;
                stPerception.m_bTtsActive = bActive;
                if (true == bActive) {
                    NAWA_LOGI("tts: speaking started (gate self_tts active)");
                } else {
                    stPerception.m_s64TtsEndMs = nowMs();
                }
            });
            std::string sDialogErr;

            if (false == upDialog->start(sDialogErr)) {
                NAWA_LOGW("dialog disabled: %s", sDialogErr.c_str());
                upDialog.reset();
            } else {
                NAWA_LOGI("dialog ready: llm=%s model=%s",
                          stCfg.m_stInteraction.m_stLlm.m_sBaseUrl.c_str(),
                          stCfg.m_stInteraction.m_stLlm.m_sModel.c_str());
            }
        }
        if (true == stCfg.m_stInteraction.m_bEnabled && nullptr != upOrch.get()) {
            nawa::AudioTrackCallbacks stAudioCb;

            stAudioCb.m_fnSpeaking = [&upOrch, &stPerception](bool bSpeaking) {
                nawa::OrchestratorMessage stMsg;

                {
                    std::lock_guard<std::mutex> stLock(stPerception.m_mu);

                    stPerception.m_s64SpeakingStartMs = bSpeaking ? nowMs() : 0;
                }
                stMsg.m_enKind = nawa::EMsgKind::NAWA_MSG_STATE_UPDATE;
                stMsg.m_sTopic = "speech.speaking";
                stMsg.m_sPayload = bSpeaking ? "{\"bool\":true}" : "{\"bool\":false}";
                stMsg.m_s64TsMs = nowMs();
                upOrch->post(stMsg);
            };
            stAudioCb.m_fnUtterance = [&upOrch](const nawa::Utterance& stUtt) {
                nawa::OrchestratorMessage stMsg;
                nlohmann::json jPayload;

                jPayload["text"] = stUtt.m_sText;
                jPayload["lang"] = stUtt.m_sLang;
                jPayload["emotion"] = stUtt.m_sEmotion;
                jPayload["event"] = stUtt.m_sEvent;
                jPayload["begin_ms"] = stUtt.m_s64TsMs - stUtt.m_s32Samples*1000LL/16000;
                jPayload["keyword"] = stUtt.m_bKeyword;
                jPayload["voice_event"]=speechEvent(stUtt);
                jPayload["last_token_ms"]=stUtt.lastTokenMs;
                jPayload["alternate_ms"]=stUtt.alternateMs;
                jPayload["backend"]=stUtt.backend;
                jPayload["admitted"] = stUtt.m_bAdmitted;
                jPayload["samples"] = stUtt.m_s32Samples;
                jPayload["latency_ms"] = stUtt.m_s32LatencyMs;
                {
                    auto& runtime=nawa::wakeRuntime();
                    std::lock_guard<std::mutex> lock(runtime.sampleMutex);
                    runtime.lastSpeech=jPayload.dump();
                }
                stMsg.m_enKind = nawa::EMsgKind::NAWA_MSG_EVENT;
                stMsg.m_sTopic = "asr.final";
                stMsg.m_sPayload = jPayload.dump();
                stMsg.m_s64TsMs = (0 != stUtt.m_s64TsMs) ? stUtt.m_s64TsMs : nowMs();
                upOrch->post(stMsg);
            };
            stAudioCb.m_fnPcm = [&upVoiceClone](const float* pSamples, int32_t s32Count,
                                                int64_t s64TsMs) {
                (void)s64TsMs;
                if (nullptr != upVoiceClone.get()) {
                    upVoiceClone->acceptPcm(pSamples, s32Count);
                }
            };
            // 净后近端语音确认插话：只停当前播报，不取消任务/工具副作用
            stAudioCb.m_fnBargeInStop = [&upDialog, &stPerception](const std::string& sReason) {
                if (nullptr != upDialog.get()) {
                    upDialog->interrupt();
                }
                {
                    std::lock_guard<std::mutex> stLock(stPerception.m_mu);

                    stPerception.m_bTtsActive = false;
                    stPerception.m_s64TtsEndMs = nowMs();
                }
                nawa::wakeRuntime().speaking = false;
                NAWA_LOGI("barge-in: %s", sReason.c_str());
            };
            upAudio = nawa::createAudioTrack();
            if (nullptr != upAudio.get()) {
                std::string sAudioErr;

                if (false == upAudio->start(stCfg.m_stInteraction, stAudioCb, sAudioErr)) {
                    NAWA_LOGW("audio disabled: %s", sAudioErr.c_str());
                    upAudio.reset();
                } else {
                    NAWA_LOGI("audio ready: %d Hz mono, vad=%s", stCfg.m_stInteraction.m_stAudio.m_s32SampleRate,
                              stCfg.m_stInteraction.m_stVad.m_sModel.c_str());
                }
            }
        }
        // 控制面共享给 /api/dialog/*
        stCtl.m_pOrch = upOrch.get();
        stCtl.m_pState = upState.get();
        stCtl.m_pDialog = upDialog.get();
        stCtl.m_pDialogStatus = &stDialogStatus;
        stCtl.m_pInteractionCfg = &stCfg.m_stInteraction;
        stCtl.m_pPerception = &stPerception;
        // 音色库：调试台 /api/voice/* 与对话工具共用同一套切换逻辑
        stCtl.m_fnVoiceList = [&upVoiceClone]() -> std::string {
            nlohmann::json jOut;

            jOut["ok"] = true;
            jOut["active"] = (nullptr != upVoiceClone.get())
                                 ? upVoiceClone->activeVoice()
                                 : std::string();
            jOut["voices"] = nlohmann::json::array();
            if (nullptr != upVoiceClone.get()) {
                nawa::VoiceProfile stDefault = upVoiceClone->loadDefault();

                jOut["shipped_default"] = stDefault.m_bValid;
                jOut["shipped_default_text"] = stDefault.m_sReferenceText;
                for (const nawa::VoiceEntry& stEntry : upVoiceClone->listVoices()) {
                    jOut["voices"].push_back({{"name", stEntry.m_sName},
                                              {"reference_text", stEntry.m_sReferenceText},
                                              {"created_ms", stEntry.m_s64CreatedMs},
                                              {"active", stEntry.m_bActive}});
                }
            }
            return jOut.dump(2);
        };
        stCtl.m_fnVoiceSelect = [&upVoiceClone, &upDialog, &stCfg, &stTtsBase](
                                    const std::string& sName, std::string& sErr) -> bool {
            return applyVoiceSelection(sName, upVoiceClone.get(), upDialog.get(), stCfg, stTtsBase,
                                       sErr);
        };
        stCtl.m_fnVoiceRemove = [&upVoiceClone](const std::string& sName,
                                                std::string& sErr) -> bool {
            if (nullptr == upVoiceClone.get()) {
                sErr = "voice clone unavailable";
                return false;
            }
            if (false == upVoiceClone->removeVoice(sName)) {
                sErr = "remove failed";
                return false;
            }
            return true;
        };

        // 模型后端：同一模型被多个阶段引用时共享
        for (auto& stModel : stCfg.m_vecModels) {
            bool bUsed = false;
            bool bGpu = false;

            for (const auto& stStage : stCfg.m_stPipeline.m_vecStages) {
                if ("yolo_detect" == stStage.m_sType && stModel.m_sName == stStage.m_sModel) {
                    bUsed = true;
                    bGpu = ("cpu" != stStage.m_sDevice);
                    break;
                }
            }
            if (false == bUsed) {
                continue;
            }

            auto upBackend = nawa::createOnnxRuntimeBackend();
            if (nullptr == upBackend.get()) {
                std::fprintf(stderr, "inference backend unavailable (built without NAWA_WITH_ORT?)\n");
                s32Ret = 1;
                break;
            }
            nawa::BackendOptions stOpt;
            // 模型与标签同样支持相对路径的兜底解析
            stOpt.m_sModelPath = resolveExisting(stModel.m_sPath, vecRoots);
            if (stOpt.m_sModelPath != stModel.m_sPath) {
                NAWA_LOGI("model resolved: %s", stOpt.m_sModelPath.c_str());
            }
            // 标签文件同样要解析：否则从 build\ 启动时按 CWD 找不到，会静默回退到 COCO 类别名
            if (false == stModel.m_sLabelFile.empty()) {
                std::string sLabelPath = resolveExisting(stModel.m_sLabelFile, vecRoots);

                if (sLabelPath != stModel.m_sLabelFile) {
                    NAWA_LOGI("labels resolved: %s", sLabelPath.c_str());
                }
                stModel.m_sLabelFile = sLabelPath;
            }
            stOpt.m_enDevice = bGpu ? nawa::DeviceKind::NAWA_DEVICE_GPU : nawa::DeviceKind::NAWA_DEVICE_CPU;
            stOpt.m_s32GpuId = stCfg.m_stDevice.m_s32GpuId;
            stOpt.m_s32MaxInflight = stCfg.m_stDevice.m_s32MaxInflightPerGpu;
            if (false == upBackend->init(stOpt, sErr)) {
                std::fprintf(stderr, "backend init failed: %s\n", sErr.c_str());
                s32Ret = 1;
                break;
            }
            mapBackends[stModel.m_sName] = std::move(upBackend);
        }
        if (0 != s32Ret) {
            break;
        }

        // 调度层
        upPool = std::make_unique<nawa::ThreadPool>(
            stCfg.m_stScheduler.m_s32CpuThreads, static_cast<size_t>(stCfg.m_stScheduler.m_s32QueueCapacity),
            "drop_oldest" != stCfg.m_stScheduler.m_sDropPolicy);
        stServices.m_pCfg = &stCfg;
        stServices.m_pBackends = &mapBackends;
        stServices.m_pReporter = upReporter.get();
        stServices.m_pOrch = upOrch.get();

        // 预览层（旁路，失败不影响主流水线）
        if (true == stCfg.m_stPreview.m_bEnabled) {
            spHub = std::make_shared<nawa::PreviewHub>(stCfg.m_stPreview);
            upMjpeg = std::make_unique<nawa::MjpegSink>(spHub, stCfg.m_stPreview);

            // 调试台复用预览的 HTTP 端口，故必须先注入路由再启动
            stCtl.m_pStats = &stStats;
            stCtl.m_pTunables = upTunables.get();
            stCtl.m_pQueue = &stQueue;
            stCtl.m_pCfg = &stCfg;
            stCtl.m_pHub = spHub.get();
            stCtl.m_pMjpeg = upMjpeg.get();
            upMjpeg->setRouteRegistrar([&stCtl](httplib::Server& stServer) {
                nawa::registerControlRoutes(stServer, stCtl);
            });

            if (false == upMjpeg->start(sErr)) {
                NAWA_LOGW("preview disabled: %s", sErr.c_str());
                stCtl.m_pMjpeg = nullptr;
                stCtl.m_pHub = nullptr;
                upMjpeg.reset();
                spHub.reset();
            } else {
                stServices.m_spPreviewHub = spHub;
            }
        }
        if (nullptr != spHub.get() && true == stCfg.m_stPreview.m_bRtpEnabled) {
            upRtp = std::make_unique<nawa::RtpSink>(spHub, stCfg.m_stPreview);
            if (false == upRtp->start(sErr)) {
                NAWA_LOGW("rtp disabled: %s", sErr.c_str());
                upRtp.reset();
            }
        }

        // 编排层
        upRuntime = std::make_unique<nawa::PipelineRuntime>(*upPool);
        if (false == upRuntime->build(stCfg.m_stPipeline, stServices, sErr)) {
            std::fprintf(stderr, "pipeline build failed: %s\n", sErr.c_str());
            s32Ret = 1;
            break;
        }
        // 必须等池与帧图真实存在后再交给控制面，否则架构图上的节点指标永远是 0
        stCtl.m_pPool = upPool.get();
        stCtl.m_pRuntime = upRuntime.get();

        // 图像输入层
        upSource = nawa::createMediaFoundationSource();
        if (false == upSource->open(stCfg.m_stSource, sErr)) {
            std::fprintf(stderr, "source open failed: %s\n", sErr.c_str());
            s32Ret = 1;
            break;
        }
        stActiveSource = stCfg.m_stSource;
        stStats.setSource(stActiveSource.m_sType, stActiveSource.m_s32Index,
                          upSource->getStreamId());
        stStats.setSourceModes(upSource->getNativeModes());
        stStats.setSourceState("ok", "");

        szLimit = static_cast<size_t>(std::max(4, stCfg.m_stScheduler.m_s32QueueCapacity));
        tpStart = nawa::now();
        tpLastStat = tpStart;
        NAWA_LOGI("running (Ctrl+C to stop)");

        bool hotkeyDown=false;
        while (false == g_bStop.load()) {
            const bool pressed=(GetAsyncKeyState(VK_CONTROL)&0x8000) && (GetAsyncKeyState(VK_MENU)&0x8000) &&
                (GetAsyncKeyState('N')&0x8000);
            if (wake.enabled && pressed && !hotkeyDown) {
                wake.renew();
                if(upDialog && wake.speaking) upDialog->interrupt();
                NAWA_LOGI("wake: Ctrl+Alt+N");
            }
            hotkeyDown=pressed;
            s64ElapsedSec = std::chrono::duration_cast<std::chrono::seconds>(nawa::now() - tpStart).count();
            if (0 < stArgs.m_s32Seconds && s64ElapsedSec >= stArgs.m_s32Seconds) {
                break;
            }
            if (0 < stArgs.m_u64Frames && u64Submitted >= stArgs.m_u64Frames) {
                break;
            }

            // 控制面的切源命令：只能在主循环线程执行，Media Foundation 资源由此保持单所有者
            if (true == stQueue.takeSource(stSourceCmd)) {
                std::string sRollbackErr;
                bool bSameCfg = (stSourceCmd.m_stCfg.m_sType == stActiveSource.m_sType) &&
                                (stSourceCmd.m_stCfg.m_s32Index == stActiveSource.m_s32Index) &&
                                (stSourceCmd.m_stCfg.m_sUri == stActiveSource.m_sUri) &&
                                (stSourceCmd.m_stCfg.m_s32Width == stActiveSource.m_s32Width) &&
                                (stSourceCmd.m_stCfg.m_s32Height == stActiveSource.m_s32Height) &&
                                (stSourceCmd.m_stCfg.m_s32Fps == stActiveSource.m_s32Fps);

                if (true == bSameCfg) {
                    // 参数未变化时跳过重开：MF 重新激活设备需要数秒，没必要付这个代价
                    stQueue.reportResult(stSourceCmd.m_u64Seq, true, "");
                    stStats.setSourceState("ok", "");
                } else {
                    NAWA_LOGI("source switch: type=%s index=%d %dx%d@%d",
                              stSourceCmd.m_stCfg.m_sType.c_str(), stSourceCmd.m_stCfg.m_s32Index,
                              stSourceCmd.m_stCfg.m_s32Width, stSourceCmd.m_stCfg.m_s32Height,
                              stSourceCmd.m_stCfg.m_s32Fps);
                    stStats.setSourceState("opening", "");
                    upRuntime->waitIdle();
                    upReporter->flush();
                    // 不在这里 close：open() 内部会判断能否原地重配（同设备换分辨率无需释放设备）
                    if (false == upSource->open(stSourceCmd.m_stCfg, sErr)) {
                        NAWA_LOGW("source switch failed: %s; rolling back", sErr.c_str());
                        if (false == upSource->open(stActiveSource, sRollbackErr)) {
                            NAWA_LOGW("source rollback failed: %s", sRollbackErr.c_str());
                            stQueue.reportResult(stSourceCmd.m_u64Seq, false, sErr);
                            stStats.setSourceState("error", sErr + " / rollback: " + sRollbackErr);
                            break;  // 无可用输入源，进入收尾
                        }
                        stQueue.reportResult(stSourceCmd.m_u64Seq, false, sErr);
                        // 回滚成功：旧源仍在正常出流，state 保持 ok，拒绝原因放在 error 字段
                        stStats.setSourceState("ok", sErr);
                    } else {
                        stActiveSource = stSourceCmd.m_stCfg;
                        stQueue.reportResult(stSourceCmd.m_u64Seq, true, "");
                        stStats.setSourceState("ok", "");
                        stStats.setSource(stActiveSource.m_sType, stActiveSource.m_s32Index,
                                          upSource->getStreamId());
                        stStats.setSourceModes(upSource->getNativeModes());
                        NAWA_LOGI("source switched: %s", upSource->getStreamId().c_str());
                    }
                    tpLastStat = nawa::now();
                    u64LastCaptured = u64Captured;
                    u64LastSubmitted = u64Submitted;
                }
            }

            spFrame = upSource->readNext();
            if (nullptr == spFrame.get()) {
                if (true == upSource->isEof()) {
                    break;
                }
                // 拿不到帧（相机被别的程序占用 / 起流失败）时，别让现象只留在日志里：
                // 画面没了会连带「看不见人」「没人脸状态」，隔 5 s 提醒一次
                if (nawa::now() - tpLastNoFrameWarn >= std::chrono::seconds(5)) {
                    tpLastNoFrameWarn = nawa::now();
                    bNoFrameWarned = true;
                    NAWA_LOGW("no frame from source (%s): camera busy or stream failed, "
                              "vision state will be missing",
                              upSource->getStreamId().c_str());
                    stStats.setSourceState("stalled", "no frame from source");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            if (true == bNoFrameWarned) {
                bNoFrameWarned = false;
                stStats.setSourceState("ok", "");
                NAWA_LOGI("frames are back from source (%s)", upSource->getStreamId().c_str());
            }
            ++u64Captured;
            stStats.onFrameCaptured();
            stStats.setFrameSize(spFrame->m_s32Width, spFrame->m_s32Height);

            // 背压：在途帧过多时丢弃最新帧
            if (upRuntime->getInflight() >= szLimit) {
                ++u64Dropped;
                stStats.onFrameDropped();
                continue;
            }

            spCtx = std::make_shared<nawa::PipelineContext>();
            spCtx->m_u64FrameId = spFrame->m_u64Id;
            spCtx->m_sStreamId = spFrame->m_sStreamId;
            spCtx->m_tpCapture = spFrame->m_tpCapture;
            spCtx->m_spImage = spFrame;
            upRuntime->submit(std::move(spCtx));
            ++u64Submitted;
            stStats.onFrameSubmitted();

            if (0 < stCfg.m_stLogging.m_s32StatsIntervalMs &&
                nawa::now() - tpLastStat >=
                    std::chrono::milliseconds(stCfg.m_stLogging.m_s32StatsIntervalMs)) {
                stPoolStats = upPool->getStats();
                NAWA_LOGI("capture=%llu submit=%llu done=%llu inflight=%zu drop=%llu queue=%zu fps=%.1f",
                          static_cast<unsigned long long>(u64Captured),
                          static_cast<unsigned long long>(u64Submitted),
                          static_cast<unsigned long long>(upRuntime->getCompletedFrames()),
                          upRuntime->getInflight(), static_cast<unsigned long long>(u64Dropped),
                          stPoolStats.m_szQueued,
                          static_cast<double>(u64Submitted - u64LastSubmitted) * 1000.0 /
                              static_cast<double>(stCfg.m_stLogging.m_s32StatsIntervalMs));
                stStats.setFps(
                    static_cast<double>(u64Captured - u64LastCaptured) * 1000.0 /
                        static_cast<double>(stCfg.m_stLogging.m_s32StatsIntervalMs),
                    static_cast<double>(u64Submitted - u64LastSubmitted) * 1000.0 /
                        static_cast<double>(stCfg.m_stLogging.m_s32StatsIntervalMs));
                stStats.setBacklog(upRuntime->getInflight(), stPoolStats.m_szQueued,
                                   upSource->getFreeSlots(), upSource->getSlotCount());
                stStats.setCompleted(upRuntime->getCompletedFrames());
                stStats.setUptime(s64ElapsedSec);
                if (nullptr != upMjpeg.get()) {
                    stMjpegStats = upMjpeg->getStats();
                    stPreviewCounters.m_szSubscribers = stMjpegStats.m_szSubscribers;
                    stPreviewCounters.m_u64Encoded = stMjpegStats.m_u64Encoded;
                    stPreviewCounters.m_u64Failures = stMjpegStats.m_u64Failures;
                    stPreviewCounters.m_szLastJpegBytes = stMjpegStats.m_szLastJpegBytes;
                    stStats.setPreview(stPreviewCounters);
                }
                u64LastSubmitted = u64Submitted;
                u64LastCaptured = u64Captured;
                tpLastStat = nawa::now();
            }
        }

        NAWA_LOGI("stopping: waiting for in-flight frames...");
        // 交互层先停：避免退出被 LLM 请求/播报拖住
        if (nullptr != upAudio.get()) {
            upAudio->stop();
            upAudio.reset();
        }
        if (nullptr != upDialog.get()) {
            upDialog->stop();
            upDialog.reset();
        }
        if (nullptr != upOrch.get()) {
            upOrch->stop();
            upOrch.reset();
        }
        upRuntime->waitIdle();
        NAWA_LOGD("teardown: runtime idle");
        upReporter->flush();
        NAWA_LOGD("teardown: reporter flushed");

        // 关闭顺序约束：必须先在 Media Foundation 仍存活时停掉调度线程池。
        // 若先关闭 MF 源再 join 工作线程，线程会卡在退出路径。
        upPool->shutdown();
        NAWA_LOGD("teardown: pool shutdown");
        if (nullptr != upRtp.get()) {
            upRtp->stop();
            NAWA_LOGD("teardown: rtp stopped");
        }
        if (nullptr != upMjpeg.get()) {
            upMjpeg->stop();
            NAWA_LOGD("teardown: mjpeg stopped");
        }
        if (nullptr != spHub.get()) {
            spHub->stop();
            NAWA_LOGD("teardown: hub stopped");
        }
        upSource->close();
        NAWA_LOGD("teardown: source closed");
        NAWA_LOGI("teardown complete");

        NAWA_LOGI("summary: captured=%llu submitted=%llu completed=%llu dropped=%llu",
                  static_cast<unsigned long long>(u64Captured),
                  static_cast<unsigned long long>(u64Submitted),
                  static_cast<unsigned long long>(upRuntime->getCompletedFrames()),
                  static_cast<unsigned long long>(u64Dropped));
    } while (0);

    upRuntime.reset();
    NAWA_LOGD("teardown: runtime released");
    upPool.reset();
    NAWA_LOGD("teardown: pool released");
    upRtp.reset();
    NAWA_LOGD("teardown: rtp released");
    upMjpeg.reset();
    NAWA_LOGD("teardown: mjpeg released");
    spHub.reset();
    NAWA_LOGD("teardown: hub released");
    upReporter.reset();
    NAWA_LOGD("teardown: reporter released");
    upSource.reset();      // 采集源最后释放：此时线程池已停止
    NAWA_LOGD("teardown: source released");
    upTunables.reset();    // 阶段已随 runtime 释放，热改参数可安全回收
    mapBackends.clear();   // 释放 Ort::Env / Session，必须早于 COM 反初始化
    NAWA_LOGD("teardown: backends released");
    nawa::closeLogFile();  // 最后关闭日志文件，保留前面所有收尾日志
    if (true == bComInit) {
        CoUninitialize();
    }
    NAWA_LOGD("teardown: com released");
    if (0 < u32OldOutputCp) {
        SetConsoleOutputCP(u32OldOutputCp);  // 还原控制台代码页
    }

    // 显式清理已经完成，直接结束进程：第三方运行时（Media Foundation /
    // ONNX Runtime）的 CRT 退出处理在部分环境下会死锁，跳过 CRT atexit。
    ::ExitProcess(static_cast<UINT>(s32Ret));
    return s32Ret;
}
// [AI-END]
