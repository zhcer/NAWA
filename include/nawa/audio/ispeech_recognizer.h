/**
 * @file ispeech_recognizer.h
 * @brief VAD 断句 + 离线语音识别（sherpa-onnx，支持 Paraformer 与 SenseVoice）
 * @date 2026-12-13
 * @details 输入 16kHz 单声道 float PCM，输出一句完整话语的识别结果
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "nawa/config/config.h"

namespace nawa {

/**
 * @struct Utterance
 * @brief 一句已断开的语音的识别结果
 */
struct Utterance {
    std::string m_sText;     ///< 识别文本
    std::string m_sLang;     ///< 语言标签（可能为空）
    std::string m_sEmotion;  ///< 情绪标签（SenseVoice 自带，可能为空）
    std::string m_sEvent;    ///< 音频事件标签（可能为空）
    int32_t m_s32Samples = 0;
    int64_t m_s64TsMs = 0;
    bool m_bAdmitted = false;
    bool m_bKeyword = false;
    bool wakeOnly=false;
    int lastTokenMs=-1;
    std::string alternate, keywordLabel, primary, backend;
    int alternateMs=-1;
    int32_t m_s32LatencyMs = 0;
};

std::vector<Utterance> compareSpeechSample(const AsrConfig& cfg,const std::string& wav);

/// 一句话识别完成回调（在送音频的线程上触发）
using UtteranceHandler = std::function<void(const Utterance&)>;
/// KWS 与可选声纹核验通过回调（在送音频的线程上触发，早于 ASR 识别）
using KeywordConfirmedHandler = std::function<void()>;

/**
 * @class ISpeechRecognizer
 * @brief 语音识别器：送 PCM 进去，断句后回调
 */
class ISpeechRecognizer {
public:
    /**
     * @fn ~ISpeechRecognizer
     * @brief 析构函数
     * @return 无
     */
    virtual ~ISpeechRecognizer() = default;

    /**
     * @fn init
     * @brief 加载 VAD 与 ASR 模型
     * @param[in] stVad VAD 配置
     * @param[in] stAsr ASR 配置
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    virtual bool init(const VadConfig& stVad, const AsrConfig& stAsr, std::string& sErr) = 0;

    /**
     * @fn acceptPcm
     * @brief 送入一段单声道 float PCM（采样率见配置，通常 16000）
     * @param[in] pSamples 采样
     * @param[in] s32Count 采样数
     * @param[in] s64TsMs 起始时间戳
     * @return 本次触发的语句数量
     */
    virtual int32_t acceptPcm(const float* pSamples, int32_t s32Count, int64_t s64TsMs) = 0;

    /**
     * @fn setUtteranceHandler
     * @brief 注册语句完成回调
     * @param[in] fnHandler 回调
     * @return 无
     */
    virtual void setUtteranceHandler(UtteranceHandler fnHandler) = 0;

    /**
     * @fn setKeywordConfirmedHandler
     * @brief 注册 KWS/声纹核验通过回调
     * @param[in] fnHandler 回调
     * @return 无
     */
    virtual void setKeywordConfirmedHandler(KeywordConfirmedHandler fnHandler) = 0;

    /**
     * @fn isSpeaking
     * @brief 当前是否检测到说话
     * @return true 说话中
     */
    virtual bool isSpeaking() const = 0;

    /**
     * @fn flush
     * @brief 冲刷尾部静音，使最后一句立即产出
     * @return 触发数量
     */
    virtual int32_t flush() = 0;

    /**
     * @fn reset
     * @brief 清空断句状态（输入不连续/识别队列溢出后调用）
     * @return 无
     */
    virtual void reset() = 0;
};

/**
 * @fn createSpeechRecognizer
 * @brief 创建 sherpa-onnx 语音识别器
 * @return 实例；未启用 NAWA_WITH_AUDIO 时返回 nullptr
 */
std::unique_ptr<ISpeechRecognizer> createSpeechRecognizer();

}  // namespace nawa
// [AI-END]
