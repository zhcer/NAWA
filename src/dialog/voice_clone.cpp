/**
 * @file voice_clone.cpp
 * @brief 音色克隆服务实现：录音缓冲、wav 落盘、参考文本识别与档案生成
 * @date 2026-12-18
 * @details 识别走 SenseVoice（与 ASR 同链路）；没编入 NAWA_WITH_AUDIO 时只剩档案读写
 */
// [AI-BEGIN]
#include "nawa/dialog/ivoice_clone.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

#include "nawa/audio/ispeech_recognizer.h"
#include "nawa/common/log.h"

namespace nawa {
namespace {

/// 静音判定阈值（20 ms 窗 RMS 的基准值）：低于它视为没在说话
constexpr float kSilenceThreshold = 0.008F;
/// 录制期起音判定阈值（20 ms 窗 RMS）：够低才能不漏轻声，够高才能不被底噪触发提前收工
constexpr double kOnsetRms = 0.005;
/// 起音后多录一点余量（毫秒），保证截到 max_reference_seconds 时不缺尾音
constexpr int32_t kOnsetMarginMs = 400;
/// 去静音时保留的余量（毫秒）
constexpr int32_t kTrimMarginMs = 120;
/// 参考音下限：太短克隆出来不像（毫秒）；需 ≤ voice_clone.max_reference_seconds，否则永远判太短
constexpr int32_t kMinReferenceMs = 800;
/// ASR 送样本的分块大小（VAD 对窗口有要求，与 asr 探针一致）
constexpr int32_t kAsrChunk = 512;
/// 「还没找到起音」的位置标记
const size_t kNoPos = static_cast<size_t>(-1);

/**
 * @fn nowMs
 * @brief 单调时钟毫秒
 * @return 毫秒
 */
int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/**
 * @fn writeWavMono16
 * @brief 写 16bit 单声道 wav
 * @param[in] sPath 输出路径
 * @param[in] vecSamples 采样（[-1,1]）
 * @param[in] s32Rate 采样率
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool writeWavMono16(const std::string& sPath, const std::vector<float>& vecSamples,
                    int32_t s32Rate, std::string& sErr) {
    bool bRet = false;
    std::ofstream ofsFile;
    std::vector<int16_t> vecPcm;
    std::error_code ecErr;
    uint32_t u32DataBytes = 0;
    uint32_t u32RiffSize = 0;
    uint32_t u32FmtSize = 16;
    uint16_t u16Format = 1;
    uint16_t u16Channels = 1;
    uint16_t u16Bits = 16;
    uint32_t u32ByteRate = 0;
    uint16_t u16BlockAlign = 2;
    uint32_t u32Rate = static_cast<uint32_t>(s32Rate);

    do {
        if (true == sPath.empty() || vecSamples.empty() || 0 >= s32Rate) {
            sErr = "invalid wav input";
            break;
        }
        std::filesystem::create_directories(std::filesystem::u8path(sPath).parent_path(), ecErr);
        ofsFile.open(std::filesystem::u8path(sPath), std::ios::binary | std::ios::trunc);
        if (false == ofsFile.is_open()) {
            sErr = "create wav failed: " + sPath;
            break;
        }
        vecPcm.resize(vecSamples.size());
        for (size_t szI = 0; szI < vecSamples.size(); ++szI) {
            float f32Clamped = std::max(-1.0F, std::min(1.0F, vecSamples[szI]));

            vecPcm[szI] = static_cast<int16_t>(std::lround(f32Clamped * 32767.0F));
        }
        u32DataBytes = static_cast<uint32_t>(vecPcm.size() * 2);
        u32RiffSize = 36 + u32DataBytes;
        u32ByteRate = u32Rate * u16BlockAlign;
        ofsFile.write("RIFF", 4);
        ofsFile.write(reinterpret_cast<const char*>(&u32RiffSize), 4);
        ofsFile.write("WAVEfmt ", 8);
        ofsFile.write(reinterpret_cast<const char*>(&u32FmtSize), 4);
        ofsFile.write(reinterpret_cast<const char*>(&u16Format), 2);
        ofsFile.write(reinterpret_cast<const char*>(&u16Channels), 2);
        ofsFile.write(reinterpret_cast<const char*>(&u32Rate), 4);
        ofsFile.write(reinterpret_cast<const char*>(&u32ByteRate), 4);
        ofsFile.write(reinterpret_cast<const char*>(&u16BlockAlign), 2);
        ofsFile.write(reinterpret_cast<const char*>(&u16Bits), 2);
        ofsFile.write("data", 4);
        ofsFile.write(reinterpret_cast<const char*>(&u32DataBytes), 4);
        ofsFile.write(reinterpret_cast<const char*>(vecPcm.data()), u32DataBytes);
        bRet = ofsFile.good();
        if (false == bRet) {
            sErr = "write wav failed: " + sPath;
        }
    } while (0);

    return bRet;
}

/**
 * @fn readWavMono16
 * @brief 读 16bit 单声道 wav 成 float 采样
 * @param[in] sPath 文件路径
 * @param[out] vecSamples 采样
 * @param[out] s32Rate 采样率
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool readWavMono16(const std::string& sPath, std::vector<float>& vecSamples, int32_t& s32Rate,
                   std::string& sErr) {
    bool bRet = false;
    std::ifstream ifsFile;
    std::vector<char> vecBuf;
    size_t szIdx = 12;
    uint32_t u32ChunkSize = 0;
    uint16_t u16Format = 0;
    uint16_t u16Channels = 0;
    uint16_t u16Bits = 0;
    size_t szDataOffset = 0;
    size_t szDataBytes = 0;
    const int16_t* pInt16 = nullptr;

    do {
        ifsFile.open(std::filesystem::u8path(sPath), std::ios::binary);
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
                std::memcpy(&s32Rate, vecBuf.data() + szIdx + 12, 4);
                std::memcpy(&u16Bits, vecBuf.data() + szIdx + 22, 2);
            } else if (0 == std::memcmp(vecBuf.data() + szIdx, "data", 4)) {
                szDataOffset = szIdx + 8;
                szDataBytes = std::min<size_t>(u32ChunkSize, vecBuf.size() - szDataOffset);
                break;
            }
            szIdx += 8 + u32ChunkSize + (u32ChunkSize & 1u);
        }
        if (0 == szDataOffset) {
            sErr = "wav data chunk missing";
            break;
        }
        if ((1 != u16Format && 0xFFFE != u16Format) || 1 != u16Channels || 16 != u16Bits) {
            sErr = "wav must be mono 16bit PCM";
            break;
        }
        pInt16 = reinterpret_cast<const int16_t*>(vecBuf.data() + szDataOffset);
        vecSamples.resize(szDataBytes / 2);
        for (size_t szI = 0; szI < vecSamples.size(); ++szI) {
            vecSamples[szI] = static_cast<float>(pInt16[szI]) / 32768.0F;
        }
        bRet = true;
    } while (0);

    return bRet;
}

/**
 * @fn bufferPeak
 * @brief 采样里的峰值幅度
 * @param[in] vecSamples 采样
 * @return 峰值（0..1）
 * @details 录不出声时用它判断是「没收到数据」还是「收到了但太小声」
 */
float bufferPeak(const std::vector<float>& vecSamples) {
    float f32Ret = 0.0F;

    for (float f32Val : vecSamples) {
        f32Ret = std::max(f32Ret, std::fabs(f32Val));
    }
    return f32Ret;
}

/**
 * @fn trimSilence
 * @brief 掐掉首尾静音，保留一点余量
 * @param[in] vecSamples 采样
 * @param[in] s32Rate 采样率
 * @return 结果采样
 * @details 参考文献里带大段静音会拉长 zipvoice 的 prompt 特征，越短越不容易撞长度约束
 */
std::vector<float> trimSilence(const std::vector<float>& vecSamples, int32_t s32Rate) {
    std::vector<float> vecRet;
    std::vector<double> vecRms;
    size_t szWin = 0;
    size_t szBegin = 0;
    size_t szEnd = 0;
    size_t szMargin = 0;
    size_t szOff = 0;
    int32_t s32Run = 0;
    bool bFound = false;
    double f64Sum = 0.0;
    double f64Rms = 0.0;
    double f64MaxRms = 0.0;
    double f64Thresh = 0.0;

    do {
        if (true == vecSamples.empty() || 0 >= s32Rate) {
            break;
        }
        // 用 20 ms 窗的 RMS 判定有声段，并要求连续 3 窗（60 ms）才算起音：
        // 只按单点幅度阈值会被开头的点击/喷麦带偏，导致起点落在静音上
        szWin = std::max<size_t>(1, static_cast<size_t>(s32Rate) * 20 / 1000);
        for (szOff = 0; szOff + szWin <= vecSamples.size(); szOff += szWin) {
            f64Sum = 0.0;
            for (size_t szI = szOff; szI < szOff + szWin; ++szI) {
                f64Sum += static_cast<double>(vecSamples[szI]) * vecSamples[szI];
            }
            f64Rms = std::sqrt(f64Sum / static_cast<double>(szWin));
            vecRms.push_back(f64Rms);
            f64MaxRms = std::max(f64MaxRms, f64Rms);
        }
        // 阈值按整段的响度自适应：麦克风增益低的机器上固定阈值可能一个窗都过不了，
        // 结果把正常朗读判成静音。整段最响处都低于半个阈值才认定没听到人声
        if (f64MaxRms < static_cast<double>(kSilenceThreshold) * 0.5) {
            break;
        }
        f64Thresh = std::max(static_cast<double>(kSilenceThreshold) * 0.25, f64MaxRms * 0.2);
        for (size_t szIdx = 0; szIdx < vecRms.size(); ++szIdx) {
            if (vecRms[szIdx] > f64Thresh) {
                ++s32Run;
                if (false == bFound && s32Run >= 3) {
                    szBegin = (szIdx - 2) * szWin;
                    bFound = true;
                }
                szEnd = (szIdx + 1) * szWin;
            } else {
                s32Run = 0;
            }
        }
        if (false == bFound) {
            break;
        }
        szMargin = static_cast<size_t>(s32Rate) * kTrimMarginMs / 1000;
        szBegin = (szBegin > szMargin) ? (szBegin - szMargin) : 0;
        szEnd = std::min(vecSamples.size(), szEnd + szMargin);
        vecRet.assign(vecSamples.begin() + static_cast<ptrdiff_t>(szBegin),
                      vecSamples.begin() + static_cast<ptrdiff_t>(szEnd));
    } while (0);

    return vecRet;
}

/**
 * @fn capLength
 * @brief 把参考音裁到最长 s32MaxSeconds 秒
 * @param[in] vecSamples 采样
 * @param[in] s32Rate 采样率
 * @param[in] s32MaxSeconds 上限（秒）；<=0 表示不限
 * @return 结果采样
 * @details sherpa 的 zipvoice 每次 generate 都会重采样 + 重算参考音的 mel 特征，
 *          成本随参考音长度增长（3.25 s 参考音 ≈ 每句多 0.4 s），故按配置截断
 */
std::vector<float> capLength(const std::vector<float>& vecSamples, int32_t s32Rate,
                             float f32MaxSeconds) {
    std::vector<float> vecRet;

    do {
        if (true == vecSamples.empty() || 0 >= s32Rate || 0.0F >= f32MaxSeconds) {
            vecRet = vecSamples;
            break;
        }
        const size_t szMax = static_cast<size_t>(static_cast<float>(s32Rate) * f32MaxSeconds);

        if (vecSamples.size() > szMax) {
            vecRet.assign(vecSamples.begin(), vecSamples.begin() + static_cast<ptrdiff_t>(szMax));
        } else {
            vecRet = vecSamples;
        }
    } while (0);

    return vecRet;
}

/**
 * @class VoiceCloneImpl
 * @brief 音色克隆服务实现
 */
class VoiceCloneImpl final : public IVoiceCloneService {
public:
    /**
     * @fn VoiceCloneImpl
     * @brief 构造
     * @param[in] stClone 克隆配置
     * @param[in] stAudio 采集配置
     * @param[in] stVad VAD 配置
     * @param[in] stAsr ASR 配置
     * @return 无
     */
    VoiceCloneImpl(const VoiceCloneConfig& stClone, const AudioCaptureConfig& stAudio,
                   const VadConfig& stVad, const AsrConfig& stAsr)
        : m_stClone(stClone), m_stVad(stVad), m_stAsr(stAsr) {
        size_t szNeed = 0;

        m_s32Rate = (0 < stAudio.m_s32SampleRate) ? stAudio.m_s32SampleRate : 16000;
        m_szTarget = static_cast<size_t>(m_s32Rate) *
                     static_cast<size_t>(std::max(1, stClone.m_s32RecordSeconds));
        // 够一次参考音（含余量）就提前收工，不必等满 record_seconds
        szNeed = static_cast<size_t>(static_cast<float>(m_s32Rate) *
                                     (std::max(0.8F, stClone.m_f32MaxRefSeconds) + kOnsetMarginMs / 1000.0F));
        m_szEnough = std::max(szNeed, static_cast<size_t>(m_s32Rate) * kMinReferenceMs / 1000);
        m_szEnough = std::min(m_szEnough, m_szTarget);
    }

    /**
     * @fn loadSaved
     * @brief 读取当前生效的档案
     * @return 档案
     */
    VoiceProfile loadSaved() const override {
        return loadVoiceProfile(profilePath());
    }

    /**
     * @fn loadDefault
     * @brief 读取仓库自带的默认档案
     * @return 档案
     */
    VoiceProfile loadDefault() const override {
        return loadVoiceProfile(defaultProfilePath());
    }

    /**
     * @fn defaultProfilePath
     * @brief 仓库自带默认档案的路径
     * @return 路径
     */
    std::string defaultProfilePath() const override {
        return voiceProfilePath(m_stClone.m_sDefaultProfileDir);
    }

    /**
     * @fn setRecordName
     * @brief 指定下一次录制的音色名字
     * @param[in] sName 名字
     * @return 无
     */
    void setRecordName(const std::string& sName) override { m_sRecordName = sName; }

    /**
     * @fn listVoices
     * @brief 列出音色库里的全部音色
     * @return 档案列表
     */
    std::vector<VoiceEntry> listVoices() const override {
        return listVoiceLibrary(m_stClone.m_sProfileDir);
    }

    /**
     * @fn selectVoice
     * @brief 切换当前生效的音色
     * @param[in] sName 名字（空 = 回退默认）
     * @return true 成功
     */
    bool selectVoice(const std::string& sName) override {
        bool bRet = false;
        std::string sClean = sanitizeVoiceName(sName);

        do {
            if (true == sName.empty()) {
                bRet = saveActiveVoiceName(m_stClone.m_sProfileDir, std::string());
                break;
            }
            if (true == sClean.empty()) {
                break;
            }
            if (false == loadVoiceProfile(voiceProfilePath(
                             voiceDirOf(m_stClone.m_sProfileDir, sClean)))
                             .m_bValid) {
                break;
            }
            bRet = saveActiveVoiceName(m_stClone.m_sProfileDir, sClean);
        } while (0);

        return bRet;
    }

    /**
     * @fn removeVoice
     * @brief 删除音色库里的某个音色
     * @param[in] sName 名字
     * @return true 成功
     */
    bool removeVoice(const std::string& sName) override {
        return removeVoiceFromLibrary(m_stClone.m_sProfileDir, sName);
    }

    /**
     * @fn activeVoice
     * @brief 当前生效的个人音色名
     * @return 名字
     */
    std::string activeVoice() const override {
        return loadActiveVoiceName(m_stClone.m_sProfileDir);
    }

    /**
     * @fn beginRecord
     * @brief 开始录制
     * @return 无
     */
    void beginRecord() override {
        std::lock_guard<std::mutex> stLock(m_muBuf);

        m_vecBuf.clear();
        m_vecBuf.reserve(m_szTarget);
        m_szScan = 0;
        m_szOnset = kNoPos;
        m_szVoicedEnd = 0;
        m_s32Run = 0;
        m_bDone = false;
        m_bRecording = true;
        logMessage(LogLevel::NAWA_LOG_LEVEL_INFO, "[voice] recording start (target %.1fs)",
                   static_cast<double>(m_szTarget) / static_cast<double>(m_s32Rate));
        return;
    }

    /**
     * @fn acceptPcm
     * @brief 采集线程送样本
     * @param[in] pSamples 采样
     * @param[in] s32Count 数量
     * @return 无
     */
    void acceptPcm(const float* pSamples, int32_t s32Count) override {
        size_t szTake = 0;

        if (nullptr == pSamples || 0 >= s32Count || false == m_bRecording.load()) {
            return;
        }
        std::lock_guard<std::mutex> stLock(m_muBuf);
        if (false == m_bRecording.load()) {
            return;
        }
        szTake = std::min(static_cast<size_t>(s32Count), m_szTarget - m_vecBuf.size());
        m_vecBuf.insert(m_vecBuf.end(), pSamples, pSamples + szTake);
        if (m_vecBuf.size() >= m_szTarget) {
            // 录满就自动停：之后时钟继续走也不会再收，避免参考音越录越长
            m_bRecording = false;
            m_bDone = true;
        } else {
            scanSpeechLocked();
        }
        return;
    }

    /**
     * @fn scanSpeechLocked
     * @brief 边录边找起音，语音够长就提前结束
     * @return 无
     * @details 用户读完参考句就停，不必等满 record_seconds；也只有这里能知道「说话已经结束」，
     *          否则晚开口的人会被窗口截断。调用方需已持有 m_muBuf
     */
    void scanSpeechLocked() {
        const size_t szWin = std::max<size_t>(1, static_cast<size_t>(m_s32Rate) * 20 / 1000);
        double f64Sum = 0.0;

        while (m_szScan + szWin <= m_vecBuf.size() && false == m_bDone.load()) {
            f64Sum = 0.0;
            for (size_t szI = m_szScan; szI < m_szScan + szWin; ++szI) {
                f64Sum += static_cast<double>(m_vecBuf[szI]) * m_vecBuf[szI];
            }
            if (std::sqrt(f64Sum / static_cast<double>(szWin)) > kOnsetRms) {
                ++m_s32Run;
                // 连续 3 窗（60 ms）才算起音，避免环境里的一下响声被当成开口
                if (kNoPos == m_szOnset && m_s32Run >= 3) {
                    m_szOnset = m_szScan - 2 * szWin;
                    logMessage(LogLevel::NAWA_LOG_LEVEL_INFO, "[voice] speech onset at %.2fs",
                               static_cast<double>(m_szOnset) / static_cast<double>(m_s32Rate));
                }
                if (kNoPos != m_szOnset) {
                    m_szVoicedEnd = m_szScan + szWin;
                }
                if (kNoPos != m_szOnset && (m_szVoicedEnd - m_szOnset) >= m_szEnough) {
                    logMessage(LogLevel::NAWA_LOG_LEVEL_INFO, "[voice] speech enough: %.2fs",
                               static_cast<double>(m_szVoicedEnd - m_szOnset) /
                                   static_cast<double>(m_s32Rate));
                    m_bRecording = false;
                    m_bDone = true;
                }
            } else {
                m_s32Run = 0;
            }
            m_szScan += szWin;
        }
        return;
    }

    /**
     * @fn recording
     * @brief 是否正在录制
     * @return true 录制中
     */
    bool recording() const override { return m_bRecording.load(); }

    /**
     * @fn recordDone
     * @brief 是否已录满
     * @return true 录满
     */
    bool recordDone() const override { return m_bDone.load(); }

    /**
     * @fn finishRecord
     * @brief 结束录制并生成档案
     * @return 结果
     */
    VoiceCloneResult finishRecord() override {
        VoiceCloneResult stRet;
        std::vector<float> vecBuf;
        std::vector<float> vecTrimmed;
        std::string sErr;
        std::string sName;
        std::string sWav;
        int64_t s64BeginMs = 0;

        {
            std::lock_guard<std::mutex> stLock(m_muBuf);

            vecBuf = m_vecBuf;
            m_vecBuf.clear();
            m_bRecording = false;
            m_bDone = false;
        }
        s64BeginMs = nowMs();
        vecTrimmed = trimSilence(vecBuf, m_s32Rate);
        logMessage(LogLevel::NAWA_LOG_LEVEL_INFO,
                   "[voice] record %.2fs peak=%.4f -> trimmed %.2fs", 
                   static_cast<double>(vecBuf.size()) / static_cast<double>(m_s32Rate),
                   bufferPeak(vecBuf),
                   static_cast<double>(vecTrimmed.size()) / static_cast<double>(m_s32Rate));
        if (true == vecBuf.empty()) {
            stRet.m_sError = "没收到麦克风数据，检查音频采集是否被占用";
            return stRet;
        }
        if (vecTrimmed.size() < static_cast<size_t>(m_s32Rate) * kMinReferenceMs / 1000) {
            stRet.m_sError = "录音太短或没听到声音";
            return stRet;
        }
        // 只留前 N 秒：sherpa 的 zipvoice 每次 generate 都会重算参考音特征，越长越慢
        vecTrimmed = capLength(vecTrimmed, m_s32Rate, m_stClone.m_f32MaxRefSeconds);
        if (vecTrimmed.size() < static_cast<size_t>(m_s32Rate) * kMinReferenceMs / 1000) {
            stRet.m_sError = "参考音有效部分太短（不足 0.8 秒），请离麦克风近一点再说一遍";
            return stRet;
        }
        sName = takeRecordName();
        sWav = referencePathOf(sName);
        backupReference(sWav);
        if (false == writeWavMono16(sWav, vecTrimmed, m_s32Rate, sErr)) {
            stRet.m_sError = sErr;
            return stRet;
        }
        stRet.m_s32Samples = static_cast<int32_t>(vecTrimmed.size());
        return finishFromSamples(sWav, vecTrimmed, s64BeginMs, sName, stRet);
    }

    /**
     * @fn cloneFromWav
     * @brief 用现成 wav 直接克隆
     * @param[in] sWavPath 16bit 单声道 wav
     * @return 结果
     */
    VoiceCloneResult cloneFromWav(const std::string& sWavPath) override {
        VoiceCloneResult stRet;
        std::vector<float> vecSamples;
        int32_t s32Rate = 0;
        std::string sErr;
        std::string sName;
        std::string sWav;
        int64_t s64BeginMs = nowMs();

        if (false == readWavMono16(sWavPath, vecSamples, s32Rate, sErr)) {
            stRet.m_sError = sErr;
            return stRet;
        }
        if (m_s32Rate != s32Rate) {
            stRet.m_sError = "wav sample rate mismatch (want " + std::to_string(m_s32Rate) +
                             ", got " + std::to_string(s32Rate) + ")";
            return stRet;
        }
        vecSamples = trimSilence(vecSamples, s32Rate);
        if (vecSamples.empty()) {
            stRet.m_sError = "wav 里没有有效语音";
            return stRet;
        }
        vecSamples = capLength(vecSamples, s32Rate, m_stClone.m_f32MaxRefSeconds);
        if (vecSamples.size() < static_cast<size_t>(s32Rate) * kMinReferenceMs / 1000) {
            stRet.m_sError = "参考音有效部分太短（不足 0.8 秒）";
            return stRet;
        }
        // 落盘到档案目录，保证档案里的参考音与 reference_text 是同一段（裁剪后重新识别）
        sName = takeRecordName();
        sWav = referencePathOf(sName);
        backupReference(sWav);
        if (false == writeWavMono16(sWav, vecSamples, s32Rate, sErr)) {
            stRet.m_sError = sErr;
            return stRet;
        }
        stRet.m_s32Samples = static_cast<int32_t>(vecSamples.size());
        return finishFromSamples(sWav, vecSamples, s64BeginMs, sName, stRet);
    }

    /**
     * @fn clearProfile
     * @brief 不用个人音色（清掉生效指针，回退默认音色）
     * @return true 成功
     */
    bool clearProfile() override {
        return saveActiveVoiceName(m_stClone.m_sProfileDir, std::string());
    }

    /**
     * @fn profilePath
     * @brief 当前生效档案的路径
     * @return 路径；没有生效音色时为空串
     */
    std::string profilePath() const override {
        std::string sName = activeVoice();

        if (true == sName.empty()) {
            return std::string();
        }
        return voiceProfilePath(voiceDirOf(m_stClone.m_sProfileDir, sName));
    }

    /**
     * @fn referencePath
     * @brief 参考音 wav 路径
     * @return 路径
     */
    std::string referencePath() const override {
        std::string sName = activeVoice();

        if (true == sName.empty()) {
            sName = sanitizeVoiceName(m_sRecordName);
        }
        if (true == sName.empty()) {
            sName = makeAutoVoiceName();
        }
        return referencePathOf(sName);
    }

private:
    /**
     * @fn takeRecordName
     * @brief 取出本次录制要存成的名字（取完清空，避免下一次误用）
     * @return 名字（没指定就按时间自动命名）
     */
    std::string takeRecordName() {
        std::string sRet = sanitizeVoiceName(m_sRecordName);

        m_sRecordName.clear();
        return (true == sRet.empty()) ? makeAutoVoiceName() : sRet;
    }

    /**
     * @fn referencePathOf
     * @brief 某个音色的参考音路径
     * @param[in] sName 名字
     * @return 路径
     */
    std::string referencePathOf(const std::string& sName) const {
        std::string sDir = voiceDirOf(m_stClone.m_sProfileDir, sName);
        std::string sRet;

        if (false == sDir.empty()) {
            sRet = (std::filesystem::u8path(sDir) / "voice_reference.wav").u8string();
        }
        return sRet;
    }

    /**
     * @fn backupReference
     * @brief 覆盖参考音前先留一份 .bak，录坏了还能捞回上一版
     * @param[in] sPath 参考音路径
     * @return 无
     */
    void backupReference(const std::string& sPath) {
        std::error_code ecErr;

        if (true == sPath.empty()) {
            return;
        }
        if (false == std::filesystem::exists(std::filesystem::u8path(sPath), ecErr)) {
            return;
        }
        std::filesystem::copy_file(std::filesystem::u8path(sPath),
                                   std::filesystem::u8path(sPath + ".bak"),
                                   std::filesystem::copy_options::overwrite_existing, ecErr);
        return;
    }

    /**
     * @fn finishFromSamples
     * @brief 识别参考文本并保存档案
     * @param[in] sWavPath 参考音路径
     * @param[in] vecSamples 参考音采样
     * @param[in] s64BeginMs 起始时刻
     * @param[in] sName 音色名字
     * @param[inout] stRet 结果
     * @return 结果
     * @details 存进音色库的独立子目录并设为当前生效，其它人的音色不受影响
     */
    VoiceCloneResult finishFromSamples(const std::string& sWavPath,
                                       const std::vector<float>& vecSamples, int64_t s64BeginMs,
                                       const std::string& sName, VoiceCloneResult& stRet) {
        std::string sErr;
        std::string sText;
        std::string sSaveErr;

        sText = transcribe(vecSamples, sErr);
        if (false == sErr.empty()) {
            stRet.m_sError = sErr;
            return stRet;
        }
        if (true == sText.empty()) {
            stRet.m_sError = "没听清参考句，再说一次";
            return stRet;
        }
        stRet.m_stProfile.m_sReferenceAudio = sWavPath;
        stRet.m_stProfile.m_sReferenceText = sText;
        stRet.m_stProfile.m_sModelDir = m_stClone.m_sModelDir;
        stRet.m_stProfile.m_s64CreatedMs = nowMs();
        stRet.m_stProfile.m_bValid = true;
        if (false == saveVoiceProfile(voiceProfilePath(voiceDirOf(m_stClone.m_sProfileDir, sName)),
                                      stRet.m_stProfile, sSaveErr)) {
            stRet.m_sError = sSaveErr;
            return stRet;
        }
        saveActiveVoiceName(m_stClone.m_sProfileDir, sName);
        stRet.m_s32LatencyMs = static_cast<int32_t>(nowMs() - s64BeginMs);
        stRet.m_bOk = true;
        logMessage(LogLevel::NAWA_LOG_LEVEL_INFO,
                   "[voice] clone ok: voice=%s samples=%d text=%s cost=%d ms",
                   sName.c_str(), stRet.m_s32Samples, sText.c_str(), stRet.m_s32LatencyMs);
        return stRet;
    }

    /**
     * @fn transcribe
     * @brief 用 SenseVoice 取参考文本
     * @param[in] vecSamples 采样（16k 单声道）
     * @param[out] sErr 错误信息
     * @return 识别文本
     */
    std::string transcribe(const std::vector<float>& vecSamples, std::string& sErr) {
        std::string sRet;

#ifdef NAWA_WITH_AUDIO
        std::unique_ptr<ISpeechRecognizer> upRecognizer = createSpeechRecognizer();
        std::vector<Utterance> vecUtt;
        int32_t s32Offset = 0;

        do {
            if (nullptr == upRecognizer.get()) {
                sErr = "speech recognizer unavailable";
                break;
            }
            upRecognizer->setUtteranceHandler(
                [&vecUtt](const Utterance& stUtt) { vecUtt.push_back(stUtt); });
            if (false == upRecognizer->init(m_stVad, m_stAsr, sErr)) {
                break;
            }
            while (s32Offset < static_cast<int32_t>(vecSamples.size())) {
                int32_t s32Count = std::min(kAsrChunk,
                                            static_cast<int32_t>(vecSamples.size()) - s32Offset);

                upRecognizer->acceptPcm(vecSamples.data() + s32Offset, s32Count, nowMs());
                s32Offset += s32Count;
            }
            upRecognizer->flush();
            for (const Utterance& stUtt : vecUtt) {
                sRet += stUtt.m_sText;
            }
        } while (0);
#else
        (void)vecSamples;
        sErr = "built without NAWA_WITH_AUDIO";
#endif

        return sRet;
    }

    VoiceCloneConfig m_stClone;
    VadConfig m_stVad;
    AsrConfig m_stAsr;
    int32_t m_s32Rate = 16000;
    size_t m_szTarget = 0;
    size_t m_szEnough = 0;
    size_t m_szScan = 0;
    size_t m_szOnset = kNoPos;
    size_t m_szVoicedEnd = 0;
    int32_t m_s32Run = 0;
    mutable std::mutex m_muBuf;
    std::vector<float> m_vecBuf;
    std::string m_sRecordName;  ///< 本次录制要存成的名字（由 setRecordName 指定）
    std::atomic<bool> m_bRecording{false};
    std::atomic<bool> m_bDone{false};
};

}  // namespace

/**
 * @fn createVoiceCloneService
 * @brief 创建音色克隆服务
 * @param[in] stClone 克隆配置
 * @param[in] stAudio 采集配置
 * @param[in] stVad VAD 配置
 * @param[in] stAsr ASR 配置
 * @return 实例
 */
std::unique_ptr<IVoiceCloneService> createVoiceCloneService(const VoiceCloneConfig& stClone,
                                                           const AudioCaptureConfig& stAudio,
                                                           const VadConfig& stVad,
                                                           const AsrConfig& stAsr) {
    std::unique_ptr<IVoiceCloneService> upRet;

    upRet = std::make_unique<VoiceCloneImpl>(stClone, stAudio, stVad, stAsr);
    logMessage(LogLevel::NAWA_LOG_LEVEL_DEBUG,
               "[voice] clone service: record=%ds max_ref=%.2fs profile_dir=%s",
               stClone.m_s32RecordSeconds, static_cast<double>(stClone.m_f32MaxRefSeconds),
               stClone.m_sProfileDir.c_str());
    return upRet;
}

}  // namespace nawa
// [AI-END]
