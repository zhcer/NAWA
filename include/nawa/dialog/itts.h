/**
 * @file itts.h
 * @brief 语音合成抽象
 * @date 2026-12-13
 * @details 同步接口，调用方负责放到对话线程执行；speak 可被 stop 从其它线程打断
 */
#pragma once

#include <memory>
#include <string>

#include "nawa/config/config.h"

namespace nawa {

/**
 * @class ITts
 * @brief 语音合成器
 */
class ITts {
public:
    /**
     * @fn ~ITts
     * @brief 析构函数
     * @return 无
     */
    virtual ~ITts() = default;

    /**
     * @fn init
     * @brief 初始化（必须在将要调用 speak 的线程上执行）
     * @param[in] stCfg 配置
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    virtual bool init(const TtsConfig& stCfg, std::string& sErr) = 0;

    /**
     * @fn speak
     * @brief 朗读一段文本，阻塞到播报结束或被 stop 打断
     * @param[in] sText 文本（UTF-8）
     * @return true 正常播完；false 失败或被打断
     * @details 必须可从其它线程用 stop() 中断，供「用户插话」使用
     */
    virtual bool speak(const std::string& sText) = 0;

    /**
     * @fn stop
     * @brief 中断正在进行的播报（可从任意线程调用）
     * @return 无
     */
    virtual void stop() = 0;

    /**
     * @fn warmup
     * @brief 预热：合成一小段但不播放，让首次播报不必付推理初始化代价
     * @return 无
     * @details 默认空实现；由 init 之后、拿业务文本之前调用（同线程）
     */
    virtual void warmup() {}

    /**
     * @fn isSpeaking
     * @brief 当前是否正在播报
     * @return true 播报中
     */
    virtual bool isSpeaking() const = 0;
};

/**
 * @fn createSapiTts
 * @brief 创建 Windows SAPI 语音合成器
 * @return 实例；初始化失败时 init 返回 false
 */
std::unique_ptr<ITts> createSapiTts();

/**
 * @fn createSherpaTts
 * @brief 创建 sherpa-onnx 离线语音合成器（vits/kokoro/matcha/zipvoice）
 * @return 实例；初始化失败时 init 返回 false
 * @details 未编入 sherpa-onnx 时返回空指针
 */
std::unique_ptr<ITts> createSherpaTts();

/**
 * @fn createTts
 * @brief 按配置里的 engine 字段创建语音合成器
 * @param[in] stCfg 语音合成配置（读取 m_sEngine）
 * @return 实例；engine=none 或引擎不可用时返回空指针
 */
std::unique_ptr<ITts> createTts(const TtsConfig& stCfg);

/**
 * @fn synthesizeToWav
 * @brief 只合成不播报，把结果写成 wav 文件（听感 A/B 诊断用）
 * @param[in] stCfg 语音合成配置
 * @param[in] sText 文本（UTF-8）
 * @param[in] sWavPath 输出 wav 路径
 * @param[out] sErr 错误信息
 * @return true 成功
 * @details 目前只有 sherpa 引擎支持；返回的 wav 为单声道 16bit
 */
bool synthesizeToWav(const TtsConfig& stCfg, const std::string& sText,
                     const std::string& sWavPath, std::string& sErr);

}  // namespace nawa
// [AI-END]
