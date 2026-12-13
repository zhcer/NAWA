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

}  // namespace nawa
// [AI-END]
