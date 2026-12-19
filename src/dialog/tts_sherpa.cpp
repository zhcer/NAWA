/**
 * @file tts_sherpa.cpp
 * @brief sherpa-onnx 离线语音合成实现（vits / kokoro / matcha / zipvoice）
 * @date 2026-12-18
 * @details 分句合成 + WASAPI 共享模式播放；生成与播放两个阶段都可被 stop() 打断。
 *          sherpa 只负责出波形，播放器是本文件内的 WasapiRender
 */
// [AI-BEGIN]
#include "nawa/audio/wake_runtime.h"
#include "nawa/audio/processing/audio_processing.h"
#include "nawa/dialog/itts.h"

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <exception>

#include "nawa/common/log.h"
#include "nawa/dialog/sentence_split.h"

#ifdef NAWA_WITH_AUDIO
#include "sherpa-onnx/c-api/c-api.h"
#endif

#ifdef _DEBUG
#include <crtdbg.h>
#endif

namespace nawa {
namespace {

/// 播放轮询间隔
constexpr int32_t kPollIntervalMs = 5;
/// 缓冲排空后额外等待时长：设备侧还有一拍数据在途
constexpr int32_t kDrainGraceMs = 50;
/// 播放前给首尾做的淡入淡出时长（毫秒）
constexpr int32_t kFadeMs = 10;
/// 句间静音时长（毫秒）：多句共用一条播放流，中间靠这段静音分开
constexpr int32_t kSentenceGapMs = 60;
/// zipvoice 内部切块阈值：设得远大于一句字数，避免它按标点切 chunk 后无过渡地拼接
constexpr const char* kZipvoiceNoSplitExtra =
    "{\"min_words_in_sentence\":1000,\"max_words_in_sentence\":1000}";
/// 句尾噪声判定：窗口 RMS 低于「整句最大窗口 RMS × 该比例」就算噪声尾
constexpr double kTailNoiseRatio = 0.08;
/// 句尾噪声判定的绝对下限（窗口 RMS），低于它一定是底噪
constexpr double kTailNoiseFloor = 0.004;
/// 裁掉噪声尾后至少保留的时长（毫秒），避免把话本身裁没了
constexpr int32_t kTailMinKeepMs = 150;
/// 语音终点之后再留的余量（毫秒）：让裁切点落在自然衰减里，而不是切在音节上
constexpr int32_t kTailMarginMs = 30;
/// 句首噪声块后面「够安静」的判定（相对整句最大窗 RMS）
constexpr double kHeadQuietRatio = 0.02;
/// 句首噪声块最长多少毫秒（再长就当成语音本身，不裁）
constexpr int32_t kHeadNoiseMaxMs = 200;
/// 句首语音起点：RMS 达到最大窗 RMS 的这个比例才算开口
constexpr double kHeadVoiceRatio = 0.10;
/// 句首最多裁掉多少毫秒（防止把整句判没了）
constexpr int32_t kHeadMaxTrimMs = 500;
/// 语音起点之前保留的余量（毫秒）
constexpr int32_t kHeadMarginMs = 20;

/**
 * @fn trimNoiseEnds
 * @brief 掐掉句首/句尾的低电平噪声
 * @param[inout] vecSamples 采样（原地裁短）
 * @param[in] s32Rate 采样率
 * @return 无
 * @details zipvoice 生成的句子两端会带几十到几百毫秒的低声噪声（RMS 0.005~0.03），
 *          按 20 ms 窗 RMS 裁掉：
 *          句尾：留到最后一个达标窗，再补 30 ms 余量；
 *          句首：开头若有「有声块 + 一段深度安静（< 2% 峰值）」的结构，就裁到安静之后的
 *          第一次抬头（= 真正开口）；没有这种结构（开头就是语音）则不动
 */
void trimNoiseEnds(std::vector<float>& vecSamples, int32_t s32Rate) {
    std::vector<double> vecRms;
    size_t szWin = 0;
    size_t szEnd = 0;
    size_t szBegin = 0;
    size_t szCount = 0;
    double f64MaxRms = 0.0;
    double f64Sum = 0.0;
    bool bHeadFound = false;

    do {
        if (0 >= s32Rate || vecSamples.size() < 4) {
            break;
        }
        szWin = std::max<size_t>(1, static_cast<size_t>(s32Rate) * 20 / 1000);
        if (vecSamples.size() < szWin * 2) {
            break;
        }
        for (size_t szOff = 0; szOff + szWin <= vecSamples.size(); szOff += szWin) {
            f64Sum = 0.0;
            for (size_t szI = szOff; szI < szOff + szWin; ++szI) {
                f64Sum += static_cast<double>(vecSamples[szI]) * vecSamples[szI];
            }
            vecRms.push_back(std::sqrt(f64Sum / static_cast<double>(szWin)));
            f64MaxRms = std::max(f64MaxRms, vecRms.back());
        }
        // 句尾：最后一个达标的窗
        for (size_t szIdx = 0; szIdx < vecRms.size(); ++szIdx) {
            if (vecRms[szIdx] >= std::max(kTailNoiseFloor, f64MaxRms * kTailNoiseRatio)) {
                szEnd = (szIdx + 1) * szWin;
            }
        }
        // 句首：嘶声块的结构是「开头一小段有声 + 紧接着一段深度安静」，安静之后的第一次抬头才是真开口。
        // 开头那段有声可能和语音一样响（实测 0.05 vs 峰值 0.13），所以不能只按响度判，
        // 必须靠后面的安静段把它和语音区分开；开头那段太长（>200 ms）就当它是语音本身，不裁
        {
            const double f64Quiet = f64MaxRms * kHeadQuietRatio;
            size_t szQuiet = vecRms.size();

            for (size_t szIdx = 0; szIdx < vecRms.size(); ++szIdx) {
                if (vecRms[szIdx] < f64Quiet) {
                    szQuiet = szIdx;
                    break;
                }
            }
            if (0 < szQuiet && szQuiet < vecRms.size() &&
                static_cast<int32_t>(szQuiet) * 20 <= kHeadNoiseMaxMs) {
                for (size_t szIdx = szQuiet; szIdx < vecRms.size(); ++szIdx) {
                    if (vecRms[szIdx] >= f64MaxRms * kHeadVoiceRatio) {
                        szBegin = szIdx * szWin;
                        bHeadFound = true;
                        break;
                    }
                }
            }
        }
        if (true == bHeadFound &&
            szBegin <= static_cast<size_t>(s32Rate) * kHeadMaxTrimMs / 1000) {
            const size_t szMargin = static_cast<size_t>(s32Rate) * kHeadMarginMs / 1000;

            szBegin = (szBegin > szMargin) ? (szBegin - szMargin) : 0;
        } else {
            szBegin = 0;
        }
        szEnd = std::max(szEnd, static_cast<size_t>(s32Rate) * kTailMinKeepMs / 1000);
        szEnd = std::min(szEnd + static_cast<size_t>(s32Rate) * kTailMarginMs / 1000,
                         vecSamples.size());
        // 别把整句裁没了
        if (szEnd <= szBegin + szWin) {
            break;
        }
        if (0 < szBegin || szEnd < vecSamples.size()) {
            szCount = szEnd - szBegin;
            std::memmove(vecSamples.data(), vecSamples.data() + szBegin, szCount * sizeof(float));
            vecSamples.resize(szCount);
        }
    } while (0);

    return;
}

#ifdef _DEBUG

/**
 * @fn isCtypeAssertHook
 * @brief 吞掉 sherpa 内部 isspace(负值 char) 触发的 debug CRT 断言
 * @param[in] s32ReportType 报告类型
 * @param[in] pMessage 报告文本
 * @param[in] pReturnValue 返回值输出
 * @return TRUE 已处理（不再弹窗/中止）；FALSE 走默认流程
 * @details sherpa-onnx 2.0.4 的 phrase-matcher 把 UTF-8 字节当 char 传给 isspace，
 *          负值在 debug CRT 下触发 isctype.cpp 断言。Release CRT 不会报错，
 *          这里只过滤 isctype 断言，其它断言照旧
 */
int __cdecl isCtypeAssertHook(int s32ReportType, char* pMessage, int* pReturnValue) {
    int s32Ret = FALSE;

    (void)s32ReportType;
    (void)pReturnValue;
    if (nullptr != pMessage && nullptr != std::strstr(pMessage, "isctype.cpp")) {
        s32Ret = TRUE;
    }
    return s32Ret;
}

/**
 * @fn installCtypeAssertFilter
 * @brief 进程内只装一次断言过滤器
 * @return 无
 */
void installCtypeAssertFilter() {
    static bool s_bInstalled = false;

    if (false == s_bInstalled) {
        _CrtSetReportHook2(_CRT_RPTHOOK_INSTALL, &isCtypeAssertHook);
        s_bInstalled = true;
    }
    return;
}

#endif  // _DEBUG

#ifdef NAWA_WITH_AUDIO

/**
 * @fn fileExists
 * @brief 文件是否存在
 * @param[in] sPath 路径
 * @return true 存在
 */
bool fileExists(const std::string& sPath) {
    std::error_code ecErr;

    return (false == sPath.empty()) &&
           (true == std::filesystem::exists(std::filesystem::u8path(sPath), ecErr));
}

/**
 * @fn childPath
 * @brief 拼接目录与文件名
 * @param[in] sDir 目录
 * @param[in] sName 文件名
 * @return 拼接结果
 */
std::string childPath(const std::string& sDir, const std::string& sName) {
    return (std::filesystem::u8path(sDir) / std::filesystem::u8path(sName)).u8string();
}

/**
 * @fn pickBySuffix
 * @brief 在模型目录里挑一个后缀匹配且名字不含排除词的文件
 * @param[in] sDir 目录
 * @param[in] sSuffix 后缀（含点）
 * @param[in] vecExclude 名字里出现即排除的关键词
 * @return 命中路径；未命中返回空串
 * @details 同一个目录里常有 vocoder/encoder/decoder 等多个 onnx，靠排除词挑主模型
 */
std::string pickBySuffix(const std::string& sDir, const std::string& sSuffix,
                         const std::vector<std::string>& vecExclude) {
    std::string sRet;
    std::error_code ecErr;
    std::filesystem::path pathDir = std::filesystem::u8path(sDir);
    std::vector<std::string> vecNames;
    bool bExcluded = false;

    if (false == std::filesystem::is_directory(pathDir, ecErr)) {
        return sRet;
    }
    for (const std::filesystem::directory_entry& stEntry :
         std::filesystem::directory_iterator(pathDir, ecErr)) {
        if (false == stEntry.is_regular_file()) {
            continue;
        }
        vecNames.push_back(stEntry.path().filename().u8string());
    }
    std::sort(vecNames.begin(), vecNames.end());
    for (const std::string& sName : vecNames) {
        if (sName.size() < sSuffix.size() ||
            0 != sName.compare(sName.size() - sSuffix.size(), sSuffix.size(), sSuffix)) {
            continue;
        }
        bExcluded = false;
        for (const std::string& sWord : vecExclude) {
            // 空串会被 find 命中，等于把所有文件都排除掉
            if (false == sWord.empty() && std::string::npos != sName.find(sWord)) {
                bExcluded = true;
                break;
            }
        }
        if (true == bExcluded) {
            continue;
        }
        sRet = childPath(sDir, sName);
        break;
    }
    return sRet;
}

/**
 * @fn joinAllBySuffix
 * @brief 把目录下所有指定后缀的文件按文件名排序拼成逗号分隔串
 * @param[in] sDir 目录
 * @param[in] sSuffix 后缀（含点）
 * @return 拼接结果；无命中返回空串
 * @details 文本正则化 FST（date/number/phone）随模型包一起给，不需要逐个配置
 */
std::string joinAllBySuffix(const std::string& sDir, const std::string& sSuffix) {
    std::string sRet;
    std::error_code ecErr;
    std::filesystem::path pathDir = std::filesystem::u8path(sDir);
    std::vector<std::string> vecNames;

    if (false == std::filesystem::is_directory(pathDir, ecErr)) {
        return sRet;
    }
    for (const std::filesystem::directory_entry& stEntry :
         std::filesystem::directory_iterator(pathDir, ecErr)) {
        if (false == stEntry.is_regular_file()) {
            continue;
        }
        vecNames.push_back(stEntry.path().filename().u8string());
    }
    std::sort(vecNames.begin(), vecNames.end());
    for (const std::string& sName : vecNames) {
        if (sName.size() < sSuffix.size() ||
            0 != sName.compare(sName.size() - sSuffix.size(), sSuffix.size(), sSuffix)) {
            continue;
        }
        if (false == sRet.empty()) {
            sRet += ",";
        }
        sRet += childPath(sDir, sName);
    }
    return sRet;
}

/**
 * @fn autoFillPaths
 * @brief 把 model_dir 下能自动识别的文件补进配置
 * @param[inout] stCfg 配置副本
 * @return 无
 * @details 只补空字段，配置里显式写的路径优先
 */
void autoFillPaths(TtsConfig& stCfg) {
    if (true == stCfg.m_sModelDir.empty()) {
        return;
    }
    if (true == stCfg.m_sModel.empty()) {
        stCfg.m_sModel = pickBySuffix(stCfg.m_sModelDir, ".onnx",
                                      {"vocoder", "encoder", "decoder", "lm_"});
    }
    if (true == stCfg.m_sTokens.empty()) {
        stCfg.m_sTokens = childPath(stCfg.m_sModelDir, "tokens.txt");
    }
    if (true == stCfg.m_sVoices.empty()) {
        stCfg.m_sVoices = childPath(stCfg.m_sModelDir, "voices.bin");
    }
    if (true == stCfg.m_sLexicon.empty()) {
        // kokoro 多语种把语言拆成多个 lexicon，本仓以中文为主，优先中文词典
        stCfg.m_sLexicon = childPath(stCfg.m_sModelDir, "lexicon.txt");
        if (false == fileExists(stCfg.m_sLexicon)) {
            stCfg.m_sLexicon = childPath(stCfg.m_sModelDir, "lexicon-zh.txt");
        }
        if (false == fileExists(stCfg.m_sLexicon)) {
            stCfg.m_sLexicon =
                pickBySuffix(stCfg.m_sModelDir, ".txt", {"tokens", "phone", "date", "number"});
        }
    }
    if (true == stCfg.m_sVocoder.empty()) {
        stCfg.m_sVocoder = pickBySuffix(stCfg.m_sModelDir, ".onnx", {"encoder", "decoder", "lm_",
                                                                   stCfg.m_sModel});
    }
    if (true == stCfg.m_sEncoder.empty()) {
        stCfg.m_sEncoder = pickBySuffix(stCfg.m_sModelDir, ".onnx", {"decoder", "vocoder", "lm_"});
    }
    if (true == stCfg.m_sDecoder.empty()) {
        stCfg.m_sDecoder = pickBySuffix(stCfg.m_sModelDir, ".onnx", {"encoder", "vocoder", "lm_"});
    }
    if (true == stCfg.m_sRuleFsts.empty()) {
        stCfg.m_sRuleFsts = joinAllBySuffix(stCfg.m_sModelDir, ".fst");
    }
    return;
}

/**
 * @fn loadWavFloat
 * @brief 读 16bit PCM 单声道 wav 成 float 采样（音色克隆参考音用）
 * @param[in] sPath 文件路径
 * @param[out] vecSamples 采样（[-1,1]）
 * @param[out] s32SampleRate 采样率
 * @return true 成功
 */
bool loadWavFloat(const std::string& sPath, std::vector<float>& vecSamples,
                  int32_t& s32SampleRate) {
    bool bRet = false;
    std::ifstream ifsFile(std::filesystem::u8path(sPath), std::ios::binary);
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
            break;
        }
        vecBuf.assign(std::istreambuf_iterator<char>(ifsFile), std::istreambuf_iterator<char>());
        if (vecBuf.size() < 44 || 0 != std::memcmp(vecBuf.data(), "RIFF", 4) ||
            0 != std::memcmp(vecBuf.data() + 8, "WAVE", 4)) {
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
                szDataBytes = std::min<size_t>(u32ChunkSize, vecBuf.size() - szDataOffset);
                break;
            }
            szIdx += 8 + u32ChunkSize + (u32ChunkSize & 1u);
        }
        if (0 == szDataOffset) {
            break;
        }
        if (1 != u16Format && 0xFFFE != u16Format) {
            break;
        }
        if (1 != u16Channels || 16 != u16Bits || 0 >= s32SampleRate) {
            break;
        }
        pInt16 = reinterpret_cast<const int16_t*>(vecBuf.data() + szDataOffset);
        szCount = szDataBytes / 2;
        vecSamples.resize(szCount);
        for (size_t szI = 0; szI < szCount; ++szI) {
            vecSamples[szI] = static_cast<float>(pInt16[szI]) / 32768.0F;
        }
        bRet = true;
    } while (0);

    return bRet;
}

/**
 * @class WasapiRender
 * @brief WASAPI 共享模式播放器（16bit 单声道，系统负责重采样）
 */
int64_t steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

class WasapiRender {
public:
    /**
     * @fn ~WasapiRender
     * @brief 释放设备
     * @return 无
     */
    ~WasapiRender() { close(); }

    /**
     * @fn open
     * @brief 打开默认播放设备并按指定采样率初始化
     * @param[in] s32SampleRate 采样率
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool open(int32_t s32SampleRate, std::string& sErr) {
        bool bRet = false;
        HRESULT hRes = E_FAIL;
        IMMDeviceEnumerator* pEnum = nullptr;
        IMMDevice* pDevice = nullptr;
        WAVEFORMATEX stFmt;

        do {
            hRes = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (SUCCEEDED(hRes)) {
                m_bComReady = true;
            } else if (RPC_E_CHANGED_MODE != hRes) {
                sErr = "CoInitializeEx failed";
                break;
            }
            hRes = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    __uuidof(IMMDeviceEnumerator),
                                    reinterpret_cast<void**>(&pEnum));
            if (FAILED(hRes) || nullptr == pEnum) {
                sErr = "create device enumerator failed";
                break;
            }
            hRes = pEnum->GetDefaultAudioEndpoint(eRender, eConsole, &pDevice);
            if (FAILED(hRes) || nullptr == pDevice) {
                sErr = "no default render device";
                break;
            }
            hRes = pDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                     reinterpret_cast<void**>(&m_pClient));
            if (FAILED(hRes) || nullptr == m_pClient) {
                sErr = "activate IAudioClient failed";
                break;
            }
            std::memset(&stFmt, 0, sizeof(stFmt));
            stFmt.wFormatTag = WAVE_FORMAT_PCM;
            stFmt.nChannels = 1;
            stFmt.nSamplesPerSec = static_cast<DWORD>(s32SampleRate);
            stFmt.wBitsPerSample = 16;
            stFmt.nBlockAlign = static_cast<WORD>(stFmt.nChannels * stFmt.wBitsPerSample / 8);
            stFmt.nAvgBytesPerSec = stFmt.nSamplesPerSec * stFmt.nBlockAlign;
            hRes = m_pClient->Initialize(
                AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                10000000LL, 0, &stFmt, nullptr);
            if (FAILED(hRes)) {
                sErr = "IAudioClient::Initialize failed: " +
                       std::to_string(static_cast<long>(hRes));
                break;
            }
            hRes = m_pClient->GetService(__uuidof(IAudioRenderClient),
                                         reinterpret_cast<void**>(&m_pRender));
            if (FAILED(hRes) || nullptr == m_pRender) {
                sErr = "GetService(IAudioRenderClient) failed";
                break;
            }
            // 打断 duck/restore：按会话主音量作用到已缓冲音频，避免只在下次写入生效
            if (SUCCEEDED(m_pClient->GetService(__uuidof(ISimpleAudioVolume),
                                                reinterpret_cast<void**>(&m_pVolume)))) {
                m_stVolume.bind(
                    [this]() {
                        std::lock_guard<std::mutex> stLock(m_muVolume);
                        float f32Current = 1.0F;

                        if (nullptr != m_pVolume) {
                            m_pVolume->GetMasterVolume(&f32Current);
                        }
                        return f32Current;
                    },
                    [this](float f32Gain) {
                        std::lock_guard<std::mutex> stLock(m_muVolume);

                        if (nullptr != m_pVolume) {
                            m_pVolume->SetMasterVolume(f32Gain, nullptr);
                        }
                    });
                setPlaybackGainHook(
                    [this](float f32Relative) { m_stVolume.setRelativeGain(f32Relative); });
            }
            hRes = m_pClient->GetBufferSize(&m_u32BufferFrames);
            if (FAILED(hRes) || 0 == m_u32BufferFrames) {
                sErr = "IAudioClient::GetBufferSize failed";
                break;
            }
            {
                REFERENCE_TIME llLatency100ns = 0;

                if (SUCCEEDED(m_pClient->GetStreamLatency(&llLatency100ns))) {
                    m_s64StreamLatencyMs = static_cast<int64_t>(llLatency100ns / 10000);
                }
            }
            m_s32SampleRate = s32SampleRate;
            bRet = true;
        } while (0);

        if (nullptr != pDevice) {
            pDevice->Release();
        }
        if (nullptr != pEnum) {
            pEnum->Release();
        }
        if (false == bRet) {
            close();
        }
        return bRet;
    }

    /**
     * @fn close
     * @brief 停止并释放 COM 对象
     * @return 无
     */
    void close() {
        setPlaybackGainHook(nullptr);
        m_stVolume.unbind();
        {
            std::lock_guard<std::mutex> stLock(m_muVolume);

            if (nullptr != m_pVolume) {
                m_pVolume->Release();
                m_pVolume = nullptr;
            }
        }
        if (nullptr != m_pClient) {
            m_pClient->Stop();
        }
        if (nullptr != m_pRender) {
            m_pRender->Release();
            m_pRender = nullptr;
        }
        if (nullptr != m_pClient) {
            m_pClient->Release();
            m_pClient = nullptr;
        }
        if (true == m_bComReady) {
            CoUninitialize();
            m_bComReady = false;
        }
        m_u32BufferFrames = 0;
        m_s64StreamLatencyMs = 0;
        m_bStreamStarted = false;
        return;
    }

    /**
     * @fn applyFade
     * @brief 给整段采样加淡入淡出
     * @param[inout] vecPcm 采样
     * @param[in] s32Frames 淡入/淡出各占多少采样
     * @return 无
     */
    static void applyFade(std::vector<int16_t>& vecPcm, int32_t s32Frames) {
        const int32_t s32Total = static_cast<int32_t>(vecPcm.size());

        if (0 >= s32Frames || s32Total <= 2 * s32Frames) {
            return;
        }
        for (int32_t s32I = 0; s32I < s32Frames; ++s32I) {
            const double d64In = static_cast<double>(s32I) / static_cast<double>(s32Frames);
            const double d64Out = static_cast<double>(s32Frames - 1 - s32I) /
                                  static_cast<double>(s32Frames);

            vecPcm[static_cast<size_t>(s32I)] = static_cast<int16_t>(
                static_cast<double>(vecPcm[static_cast<size_t>(s32I)]) * d64In);
            vecPcm[static_cast<size_t>(s32Total - s32Frames + s32I)] = static_cast<int16_t>(
                static_cast<double>(vecPcm[static_cast<size_t>(s32Total - s32Frames + s32I)]) * d64Out);
        }
        return;
    }

    /**
     * @fn write
     * @brief 写入一段采样（首次写入时自动起流），阻塞到写完
     * @param[in] pSamples 采样（mono，[-1,1]）
     * @param[in] s32Count 采样数
     * @param[in] bStop 打断位
     * @param[in] s32Volume 音量 0..100
     * @return true 写完；false 被打断或失败
     * @details 句间不复位流：多句共用同一条流，只在句间插短静音。
     *          每句都 Stop/Start 会让端点反复重启，交界处出「咔」的杂音
     */
    bool write(const float* pSamples, int32_t s32Count, const std::atomic<bool>& bStop,
               int32_t s32Volume) {
        bool bRet = false;
        std::vector<int16_t> vecPcm;
        UINT32 u32Pad = 0;
        UINT32 u32Avail = 0;
        UINT32 u32Write = 0;
        int32_t s32Written = 0;
        BYTE* pData = nullptr;
        float f32Gain = 0.0F;
        bool bFailed = false;
        UINT32 u32Ahead = 0;
        int64_t s64PlayAtMs = 0;

        do {
            if (nullptr == m_pRender || nullptr == pSamples || s32Count <= 0) {
                break;
            }
            f32Gain = static_cast<float>(std::max(0, std::min(100, s32Volume))) / 100.0F;
            vecPcm.resize(static_cast<size_t>(s32Count));
            for (size_t szI = 0; szI < vecPcm.size(); ++szI) {
                vecPcm[szI] = static_cast<int16_t>(
                    std::lround(std::max(-1.0F, std::min(1.0F, pSamples[szI] * f32Gain)) * 32767.0F));
            }
            // 首尾各拉一个很短的淡入淡出：TTS 波形偶尔收在还有幅度的位置（或被硬切），
            // 直接从非零幅度跳到 0 会听成「啪」的一下破音
            applyFade(vecPcm, static_cast<int32_t>(m_s32SampleRate * kFadeMs / 1000));
            if (FAILED(m_pClient->GetCurrentPadding(&u32Pad))) {
                break;
            }
            // 首次写入：先把音频预填进缓冲再 Start（不要整块灌静音，那会白等一个缓冲长度）
            if (false == m_bStreamStarted) {
                u32Avail = m_u32BufferFrames - u32Pad;
                u32Ahead = u32Pad;
                while (0 < u32Avail && s32Written < s32Count) {
                    u32Write = std::min<UINT32>(u32Avail,
                                                static_cast<UINT32>(s32Count - s32Written));
                    s64PlayAtMs =
                        steadyNowMs() + m_s64StreamLatencyMs +
                        static_cast<int64_t>(u32Ahead) * 1000 / m_s32SampleRate;
                    if (FAILED(m_pRender->GetBuffer(u32Write, &pData)) || nullptr == pData) {
                        bFailed = true;
                        break;
                    }
                    std::memcpy(pData, vecPcm.data() + s32Written,
                                static_cast<size_t>(u32Write) * 2);
                    wakeRuntime().render(vecPcm.data()+s32Written,u32Write,m_s32SampleRate);
                    if (FAILED(m_pRender->ReleaseBuffer(u32Write, 0))) {
                        bFailed = true;
                        break;
                    }
                    // 仅当 ReleaseBuffer 成功后才把已提交的 PCM 计入参考
                    publishPlaybackTap(vecPcm.data() + s32Written, static_cast<int32_t>(u32Write),
                                       m_s32SampleRate, s64PlayAtMs);
                    s32Written += static_cast<int32_t>(u32Write);
                    u32Avail -= u32Write;
                    u32Ahead += u32Write;
                }
                if (true == bFailed) {
                    break;
                }
                if (FAILED(m_pClient->Start())) {
                    break;
                }
                m_bStreamStarted = true;
            }
            while (s32Written < s32Count) {
                if (true == bStop.load()) {
                    bFailed = true;
                    break;
                }
                if (FAILED(m_pClient->GetCurrentPadding(&u32Pad))) {
                    bFailed = true;
                    break;
                }
                u32Avail = m_u32BufferFrames - u32Pad;
                if (0 == u32Avail) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(kPollIntervalMs));
                    continue;
                }
                u32Write = std::min<UINT32>(u32Avail, static_cast<UINT32>(s32Count - s32Written));
                s64PlayAtMs =
                    steadyNowMs() + m_s64StreamLatencyMs +
                    static_cast<int64_t>(u32Pad) * 1000 / m_s32SampleRate;
                if (FAILED(m_pRender->GetBuffer(u32Write, &pData)) || nullptr == pData) {
                    bFailed = true;
                    break;
                }
                std::memcpy(pData, vecPcm.data() + s32Written, static_cast<size_t>(u32Write) * 2);
                wakeRuntime().render(vecPcm.data()+s32Written,u32Write,m_s32SampleRate);
                if (FAILED(m_pRender->ReleaseBuffer(u32Write, 0))) {
                    bFailed = true;
                    break;
                }
                publishPlaybackTap(vecPcm.data() + s32Written, static_cast<int32_t>(u32Write),
                                   m_s32SampleRate, s64PlayAtMs);
                s32Written += static_cast<int32_t>(u32Write);
            }
            bRet = false == bFailed;
        } while (0);

        return bRet;
    }

    /**
     * @fn writeSilence
     * @brief 往流里补一段静音（句间停顿）
     * @param[in] s32Frames 采样数
     * @param[in] bStop 打断位
     * @return true 写完
     */
    bool writeSilence(int32_t s32Frames, const std::atomic<bool>& bStop) {
        bool bRet = false;
        std::vector<float> vecZero;

        if (0 >= s32Frames) {
            return true;
        }
        vecZero.assign(static_cast<size_t>(s32Frames), 0.0F);
        bRet = write(vecZero.data(), static_cast<int32_t>(vecZero.size()), bStop, 100);
        return bRet;
    }

    /**
     * @fn drain
     * @brief 等缓冲里的音频播完
     * @param[in] bStop 打断位
     * @return true 播完；false 被打断或失败
     */
    bool drain(const std::atomic<bool>& bStop) {
        UINT32 u32Pad = 0;
        bool bRet = false;

        do {
            if (nullptr == m_pClient) {
                break;
            }
            while (true) {
                if (true == bStop.load()) {
                    break;
                }
                if (FAILED(m_pClient->GetCurrentPadding(&u32Pad))) {
                    break;
                }
                if (0 == u32Pad) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(kDrainGraceMs));
                    bRet = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(kPollIntervalMs));
            }
        } while (0);

        return bRet;
    }

    /**
     * @fn stopStream
     * @brief 停流并清空缓冲（一次播报结束时调用）
     * @return 无
     */
    void stopStream() {
        if (false == m_bStreamStarted || nullptr == m_pClient) {
            return;
        }
        m_pClient->Stop();
        m_pClient->Reset();
        m_bStreamStarted = false;
        return;
    }

private:
    IAudioClient* m_pClient = nullptr;
    IAudioRenderClient* m_pRender = nullptr;
    ISimpleAudioVolume* m_pVolume = nullptr;
    std::mutex m_muVolume;
    PlaybackVolume m_stVolume;
    int64_t m_s64StreamLatencyMs = 0;
    UINT32 m_u32BufferFrames = 0;
    int32_t m_s32SampleRate = 24000;
    bool m_bComReady = false;
    bool m_bStreamStarted = false;
};

/**
 * @class SherpaTts
 * @brief sherpa-onnx 离线合成 + WASAPI 播放
 */
class SherpaTts final : public ITts {
public:
    /**
     * @fn ~SherpaTts
     * @brief 释放模型与播放设备
     * @return 无
     */
    ~SherpaTts() override {
        m_stRender.close();
        if (nullptr != m_pTts) {
            SherpaOnnxDestroyOfflineTts(m_pTts);
            m_pTts = nullptr;
        }
    }

    /**
     * @fn init
     * @brief 按配置创建离线合成器
     * @param[in] stCfg 配置
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool init(const TtsConfig& stCfg, std::string& sErr) override {
        bool bRet = false;
        SherpaOnnxOfflineTtsConfig stTtsCfg;
        TtsConfig stResolved = stCfg;

        do {
            if ("sherpa" != stCfg.m_sEngine) {
                sErr = "tts.engine is not sherpa";
                break;
            }
#ifdef _DEBUG
            installCtypeAssertFilter();
#endif
            autoFillPaths(stResolved);
            // zipvoice 没有单一主模型，按 encoder/decoder 判存在性
            if ("zipvoice" == stResolved.m_sFamily) {
                if (false == fileExists(stResolved.m_sEncoder) ||
                    false == fileExists(stResolved.m_sDecoder)) {
                    sErr = "zipvoice encoder/decoder not found under " + stResolved.m_sModelDir;
                    break;
                }
            } else if (false == fileExists(stResolved.m_sModel)) {
                sErr = "tts model not found: " + stResolved.m_sModel;
                break;
            }
            std::memset(&stTtsCfg, 0, sizeof(stTtsCfg));
            stTtsCfg.model.num_threads = std::max(1, stResolved.m_s32NumThreads);
            stTtsCfg.model.provider = stResolved.m_sProvider.c_str();
            stTtsCfg.model.debug = 0;
            stTtsCfg.max_num_sentences = 1;  // 分句由上层控制，避免一次合成整段无法打断
            stTtsCfg.silence_scale = stResolved.m_f32SilenceScale;
            stTtsCfg.rule_fsts =
                (true == stResolved.m_sRuleFsts.empty()) ? nullptr : stResolved.m_sRuleFsts.c_str();
            if (false == fillModelConfig(stResolved, stTtsCfg, sErr)) {
                break;
            }
            m_pTts = SherpaOnnxCreateOfflineTts(&stTtsCfg);
            if (nullptr == m_pTts) {
                sErr = "SherpaOnnxCreateOfflineTts failed (family=" + stResolved.m_sFamily +
                       ", model=" + stResolved.m_sModel + ")";
                break;
            }
            m_stCfg = stResolved;
            m_s32SampleRate = SherpaOnnxOfflineTtsSampleRate(m_pTts);
            m_s32NumSpeakers = SherpaOnnxOfflineTtsNumSpeakers(m_pTts);
            if (0 >= m_s32NumSpeakers) {
                m_s32NumSpeakers = 1;
            }
            if (0 >= m_s32SampleRate) {
                m_s32SampleRate = 22050;
            }
            if (stResolved.m_s32Sid >= m_s32NumSpeakers) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,
                           "[tts] sid %d out of range (%d speakers), clamped to 0",
                           stResolved.m_s32Sid, m_s32NumSpeakers);
                m_stCfg.m_s32Sid = 0;
            }
            if (false == loadReference(sErr)) {
                break;
            }
            logMessage(LogLevel::NAWA_LOG_LEVEL_INFO,
                       "[tts] sherpa ready: family=%s rate=%d speakers=%d speed=%.2f sid=%d",
                       m_stCfg.m_sFamily.c_str(), m_s32SampleRate, m_s32NumSpeakers,
                       m_stCfg.m_f32Speed, m_stCfg.m_s32Sid);
            bRet = true;
        } while (0);

        return bRet;
    }

    /**
     * @fn speak
     * @brief 分句合成并播放，句间与句内都可被 stop 打断
     * @param[in] sText UTF-8 文本
     * @return true 正常播完；false 失败或被打断
     */
    bool speak(const std::string& sText) override {
        bool bRet = false;
        std::vector<std::string> vecSentences;
        bool bAborted = false;
        bool bFirstAudio = false;
        bool bProducerDone = false;
        int64_t s64FirstMs = 0;
        std::chrono::steady_clock::time_point tpBegin = std::chrono::steady_clock::now();
        std::mutex muQueue;
        std::condition_variable cvQueue;
        std::deque<std::vector<float>> deqAudio;
        std::thread thProducer;

        do {
            if (nullptr == m_pTts || true == sText.empty()) {
                break;
            }
            vecSentences = splitSpeechSentences(sText);
            if (true == vecSentences.empty()) {
                break;
            }
            m_bStopRequested = false;
            m_bSpeaking = true;
            if (false == m_bRenderReady) {
                std::string sErr;

                if (false == m_stRender.open(m_s32SampleRate, sErr)) {
                    logMessage(LogLevel::NAWA_LOG_LEVEL_WARN, "[tts] render open failed: %s",
                               sErr.c_str());
                    break;
                }
                m_bRenderReady = true;
            }
            logMessage(LogLevel::NAWA_LOG_LEVEL_DEBUG, "[tts] sherpa speaking %zu sentence(s)",
                       vecSentences.size());
            // 边合成边播：生产者逐句合成，本线程逐句播放。
            // zipvoice 的 RTF ≈ 0.85（生成几乎不比播放快），串行会让总时长翻倍
            thProducer = std::thread([this, &vecSentences, &muQueue, &cvQueue, &deqAudio,
                                      &bProducerDone]() {
                std::vector<float> vecOut;
                int32_t s32Rate = 0;

                for (const std::string& sSentence : vecSentences) {
                    if (true == m_bStopRequested.load()) {
                        break;
                    }
                    vecOut.clear();
                    s32Rate = 0;
                    if (false == generate(sSentence, vecOut, s32Rate)) {
                        if (true == m_bStopRequested.load()) {
                            break;
                        }
                        continue;
                    }
                    if (true == vecOut.empty()) {
                        continue;
                    }
                    {
                        std::lock_guard<std::mutex> stLock(muQueue);

                        deqAudio.push_back(std::move(vecOut));
                    }
                    cvQueue.notify_one();
                }
                {
                    std::lock_guard<std::mutex> stLock(muQueue);

                    bProducerDone = true;
                }
                cvQueue.notify_all();
                return;
            });
            while (true) {
                std::vector<float> vecNext;
                bool bHave = false;
                bool bDone = false;
                {
                    std::unique_lock<std::mutex> stLock(muQueue);

                    cvQueue.wait(stLock, [this, &deqAudio, &bProducerDone]() {
                        return (false == deqAudio.empty()) || (true == bProducerDone) ||
                               (true == m_bStopRequested.load());
                    });
                    if (false == deqAudio.empty()) {
                        vecNext = std::move(deqAudio.front());
                        deqAudio.pop_front();
                        bHave = true;
                    }
                    bDone = bProducerDone;
                }
                if (true == bHave) {
                    if (false == bFirstAudio) {
                        // 首句合成完就是「第一个音出来」的时刻：用户体感延迟的关键项
                        s64FirstMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - tpBegin)
                                         .count();
                        bFirstAudio = true;
                        logMessage(LogLevel::NAWA_LOG_LEVEL_INFO,
                                   "[tts] first audio in %lldms (sentence=%s)",
                                   static_cast<long long>(s64FirstMs), vecSentences[0].c_str());
                    }
                    if (false == m_stRender.write(vecNext.data(),
                                                  static_cast<int32_t>(vecNext.size()),
                                                  m_bStopRequested, m_stCfg.m_s32Volume)) {
                        bAborted = true;
                        break;
                    }
                    // 句间补一点静音：流不停，只是空一小段，听感上像自然停顿，
                    // 也避免两句波形直接首尾相接
                    if (false == m_stRender.writeSilence(
                                     static_cast<int32_t>(m_s32SampleRate * kSentenceGapMs / 1000),
                                     m_bStopRequested)) {
                        bAborted = true;
                        break;
                    }
                    continue;
                }
                if (true == m_bStopRequested.load()) {
                    bAborted = true;
                    break;
                }
                if (true == bDone) {
                    break;
                }
            }
            if (true == thProducer.joinable()) {
                thProducer.join();
            }
            // 全部句子写完后再等缓冲播空、停流；中途被打断也要收尾
            if (false == bAborted) {
                bAborted = false == m_stRender.drain(m_bStopRequested);
            }
            m_stRender.stopStream();
            thProducer = std::thread();
            bRet = false == bAborted;
            if (true == bAborted) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_INFO, "[tts] interrupted by user");
            } else {
                logMessage(LogLevel::NAWA_LOG_LEVEL_DEBUG, "[tts] speak done in %lldms",
                           static_cast<long long>(
                               std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - tpBegin)
                                   .count()));
            }
        } while (0);

        if (true == thProducer.joinable()) {
            // 提前 break 的路径（render 打不开等）也要收线程
            m_bStopRequested = true;
            thProducer.join();
        }
        m_bSpeaking = false;
        return bRet;
    }

    /**
     * @fn stop
     * @brief 中断合成与播放（可从任意线程调用）
     * @return 无
     */
    void stop() override {
        m_bStopRequested = true;
        return;
    }

    /**
     * @fn warmup
     * @brief 预热：合成一个极短文本但不播放
     * @return 无
     * @details 首次 generate 会带 ORT 的 kernel/内存池初始化开销，放在启动阶段付掉
     */
    void warmup() override {
        std::vector<float> vecSamples;
        int32_t s32Rate = 0;

        if (nullptr == m_pTts) {
            return;
        }
        m_bStopRequested = false;
        generate("嗯", vecSamples, s32Rate);
        return;
    }

    /**
     * @fn isSpeaking
     * @brief 是否正在播报
     * @return true 播报中
     */
    bool isSpeaking() const override { return m_bSpeaking.load(); }

    /**
     * @fn generate
     * @brief 把一段文本合成为 float 采样
     * @param[in] sText 文本
     * @param[out] vecSamples 采样（mono，[-1,1]）
     * @param[out] s32Rate 采样率
     * @return true 成功（被打断时返回 false）
     */
    bool generate(const std::string& sText, std::vector<float>& vecSamples, int32_t& s32Rate) {
        bool bRet = false;
        SherpaOnnxGenerationConfig stGen;
        const SherpaOnnxGeneratedAudio* pAudio = nullptr;
        int64_t s64BeginMs = 0;
        int64_t s64CostMs = 0;

        do {
            if (nullptr == m_pTts || true == sText.empty()) {
                break;
            }
            std::memset(&stGen, 0, sizeof(stGen));
            stGen.speed = m_stCfg.m_f32Speed;
            stGen.silence_scale = m_stCfg.m_f32SilenceScale;
            stGen.sid = m_stCfg.m_s32Sid;
            if ("zipvoice" == m_stCfg.m_sFamily) {
                // zipvoice 会按标点在内部把一句话切成多个 chunk 分别合成，
                // 再直接首尾拼接（不淡入淡出、不留间隔）→ 每个拼接点一声「啪/哒」。
                // 阈值给到远超一句的字数，强制整段一次合成；切句由 speak() 按
                // splitSpeechSentences 负责（每句之间有淡入淡出和静音）
                stGen.extra = kZipvoiceNoSplitExtra;
            }
            if (false == m_vecRefSamples.empty()) {
                stGen.reference_audio = m_vecRefSamples.data();
                stGen.reference_audio_len = static_cast<int32_t>(m_vecRefSamples.size());
                stGen.reference_sample_rate = m_s32RefRate;
                stGen.reference_text =
                    (true == m_stCfg.m_sReferenceText.empty()) ? nullptr
                                                               : m_stCfg.m_sReferenceText.c_str();
            }
            s64BeginMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now().time_since_epoch())
                             .count();
            logMessage(LogLevel::NAWA_LOG_LEVEL_DEBUG, "[tts] generate begin: %s", sText.c_str());
            try {
                pAudio = SherpaOnnxOfflineTtsGenerateWithConfig(m_pTts, sText.c_str(), &stGen,
                                                               &SherpaTts::onProgress, this);
            } catch (const std::exception& eEx) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_WARN, "[tts] generate threw: %s", eEx.what());
                break;
            } catch (...) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_WARN, "[tts] generate threw unknown exception");
                break;
            }
            s64CostMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count() -
                        s64BeginMs;
            if (nullptr == pAudio) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_WARN, "[tts] generate returned null (%lld ms)",
                           static_cast<long long>(s64CostMs));
                break;
            }
            if (true == m_bStopRequested.load()) {
                SherpaOnnxDestroyOfflineTtsGeneratedAudio(pAudio);
                break;
            }
            s32Rate = pAudio->sample_rate;
            if (0 < pAudio->n && nullptr != pAudio->samples) {
                vecSamples.assign(pAudio->samples, pAudio->samples + pAudio->n);
                // 句首/句尾的宽带嘶声在这就裁掉：靠播放端淡出只能盖住「咔」一下，盖不住这一整段噪声
                trimNoiseEnds(vecSamples, s32Rate);
            }
            SherpaOnnxDestroyOfflineTtsGeneratedAudio(pAudio);
            logMessage(LogLevel::NAWA_LOG_LEVEL_DEBUG,
                       "[tts] generated %d samples @%d (%lld ms, %zu chars)",
                       static_cast<int32_t>(vecSamples.size()), s32Rate,
                       static_cast<long long>(s64CostMs), sText.size());
            bRet = true;
        } while (0);

        return bRet;
    }

private:
    /**
     * @fn onProgress
     * @brief 合成进度回调：返回 0 让 sherpa 提前中止
     * @param[in] pSamples 本次新增采样
     * @param[in] s32N 采样数
     * @param[in] f32Progress 进度 0..1
     * @param[in] pArg SherpaTts 实例
     * @return 1 继续；0 中止
     */
    static int32_t onProgress(const float* pSamples, int32_t s32N, float f32Progress, void* pArg) {
        int32_t s32Ret = 1;
        SherpaTts* pSelf = static_cast<SherpaTts*>(pArg);

        if (nullptr != pSelf && true == pSelf->m_bStopRequested.load()) {
            s32Ret = 0;
        }
        return s32Ret;
    }

    /**
     * @fn fillModelConfig
     * @brief 按 family 填充 sherpa 模型配置
     * @param[in] stCfg 已解析路径的配置
     * @param[inout] stTtsCfg sherpa 配置
     * @param[out] sErr 错误信息
     * @return true 识别到已知 family
     */
    bool fillModelConfig(const TtsConfig& stCfg, SherpaOnnxOfflineTtsConfig& stTtsCfg,
                         std::string& sErr) {
        bool bRet = true;
        std::string sFamily = stCfg.m_sFamily;

        if (true == sFamily.empty()) {
            sFamily = "kokoro";
        }
        if ("vits" == sFamily) {
            stTtsCfg.model.vits.model = stCfg.m_sModel.c_str();
            stTtsCfg.model.vits.lexicon = stCfg.m_sLexicon.c_str();
            stTtsCfg.model.vits.tokens = stCfg.m_sTokens.c_str();
            stTtsCfg.model.vits.length_scale = 1.0F;
        } else if ("kokoro" == sFamily) {
            stTtsCfg.model.kokoro.model = stCfg.m_sModel.c_str();
            stTtsCfg.model.kokoro.voices = stCfg.m_sVoices.c_str();
            stTtsCfg.model.kokoro.tokens = stCfg.m_sTokens.c_str();
            stTtsCfg.model.kokoro.lexicon = stCfg.m_sLexicon.c_str();
            stTtsCfg.model.kokoro.length_scale = 1.0F;
        } else if ("matcha" == sFamily) {
            stTtsCfg.model.matcha.acoustic_model = stCfg.m_sModel.c_str();
            stTtsCfg.model.matcha.vocoder = stCfg.m_sVocoder.c_str();
            stTtsCfg.model.matcha.tokens = stCfg.m_sTokens.c_str();
            stTtsCfg.model.matcha.lexicon = stCfg.m_sLexicon.c_str();
            stTtsCfg.model.matcha.length_scale = 1.0F;
        } else if ("zipvoice" == sFamily) {
            stTtsCfg.model.zipvoice.tokens = stCfg.m_sTokens.c_str();
            stTtsCfg.model.zipvoice.encoder = stCfg.m_sEncoder.c_str();
            stTtsCfg.model.zipvoice.decoder = stCfg.m_sDecoder.c_str();
            stTtsCfg.model.zipvoice.vocoder = stCfg.m_sVocoder.c_str();
            stTtsCfg.model.zipvoice.lexicon = stCfg.m_sLexicon.c_str();
            stTtsCfg.model.zipvoice.feat_scale = 0.1F;
            stTtsCfg.model.zipvoice.t_shift = 0.5F;
            stTtsCfg.model.zipvoice.target_rms = 0.1F;
            stTtsCfg.model.zipvoice.guidance_scale = 1.0F;
        } else {
            sErr = "unknown tts.family: " + sFamily;
            bRet = false;
        }
        return bRet;
    }

    /**
     * @fn loadReference
     * @brief 载入音色克隆参考音（zipvoice）
     * @param[out] sErr 错误信息
     * @return true 无需参考音或载入成功
     */
    bool loadReference(std::string& sErr) {
        bool bRet = true;
        int32_t s32Rate = 0;

        if (true == m_stCfg.m_sReferenceAudio.empty()) {
            if ("zipvoice" == m_stCfg.m_sFamily) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,
                           "[tts] zipvoice needs tts.reference_audio, voice cloning disabled");
            }
        } else if (false == loadWavFloat(m_stCfg.m_sReferenceAudio, m_vecRefSamples, s32Rate)) {
            sErr = "reference audio must be mono 16bit wav: " + m_stCfg.m_sReferenceAudio;
            bRet = false;
        } else {
            m_s32RefRate = s32Rate;
            logMessage(LogLevel::NAWA_LOG_LEVEL_INFO, "[tts] reference audio: %zu samples @%d",
                       m_vecRefSamples.size(), m_s32RefRate);
        }
        return bRet;
    }

    TtsConfig m_stCfg;
    const SherpaOnnxOfflineTts* m_pTts = nullptr;
    WasapiRender m_stRender;
    bool m_bRenderReady = false;
    int32_t m_s32SampleRate = 22050;
    int32_t m_s32NumSpeakers = 1;
    std::vector<float> m_vecRefSamples;
    int32_t m_s32RefRate = 0;
    std::atomic<bool> m_bStopRequested{false};
    std::atomic<bool> m_bSpeaking{false};
};

#endif  // NAWA_WITH_AUDIO

}  // namespace

/**
 * @fn createSherpaTts
 * @brief 创建 sherpa-onnx 语音合成器
 * @return 实例；未编入 sherpa-onnx 时返回空
 */
std::unique_ptr<ITts> createSherpaTts() {
    std::unique_ptr<ITts> upRet;

#ifdef NAWA_WITH_AUDIO
    upRet = std::make_unique<SherpaTts>();
#endif
    return upRet;
}

/**
 * @fn createTts
 * @brief 按配置里的 engine 字段创建语音合成器
 * @param[in] stCfg 语音合成配置
 * @return 实例；engine=none 时返回空
 */
std::unique_ptr<ITts> createTts(const TtsConfig& stCfg) {
    std::unique_ptr<ITts> upRet;

    do {
        if ("none" == stCfg.m_sEngine) {
            break;
        }
        if ("sherpa" == stCfg.m_sEngine) {
            upRet = createSherpaTts();
            if (nullptr == upRet.get()) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,
                           "[tts] sherpa unavailable in this build, falling back to sapi");
            }
        }
        if (nullptr == upRet.get()) {
            upRet = createSapiTts();
        }
    } while (0);

    return upRet;
}

/**
 * @fn synthesizeToWav
 * @brief 只合成不播报，把结果写成 wav 文件
 * @param[in] stCfg 语音合成配置
 * @param[in] sText 文本（UTF-8）
 * @param[in] sWavPath 输出 wav 路径
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool synthesizeToWav(const TtsConfig& stCfg, const std::string& sText,
                     const std::string& sWavPath, std::string& sErr) {
    bool bRet = false;

#ifdef NAWA_WITH_AUDIO
    SherpaTts stTts;
    std::vector<float> vecSamples;
    int32_t s32Rate = 0;
    std::error_code ecErr;

    do {
        if (false == stTts.init(stCfg, sErr)) {
            break;
        }
        if (false == stTts.generate(sText, vecSamples, s32Rate)) {
            sErr = "generate failed";
            break;
        }
        // sherpa 的写 wav 不会建目录，out\ 这种刚克隆出来不存在的目录要先建好
        std::filesystem::create_directories(
            std::filesystem::u8path(sWavPath).parent_path(), ecErr);
        if (0 == SherpaOnnxWriteWave(vecSamples.data(), static_cast<int32_t>(vecSamples.size()),
                                     s32Rate, sWavPath.c_str())) {
            sErr = "write wav failed: " + sWavPath;
            break;
        }
        bRet = true;
    } while (0);
#else
    (void)stCfg;
    (void)sText;
    (void)sWavPath;
    sErr = "built without NAWA_WITH_AUDIO";
#endif

    return bRet;
}

}  // namespace nawa
// [AI-END]
