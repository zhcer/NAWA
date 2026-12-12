/**
 * @file intent_validator.h
 * @brief LLM 结构化输出的解析与降级校验
 * @date 2026-12-13
 * @details 按设计文档 §10.13.7 的 7 步校验执行；任一步降级都会记录在 warnings 中
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "nawa/dialog/intent.h"

namespace nawa {

/**
 * @struct IntentValidatorConfig
 * @brief 校验配置
 */
struct IntentValidatorConfig {
    std::vector<std::string> m_vecAllowedTools;  ///< tools.allow 白名单
    int32_t m_s32MaxPlanSteps = 4;               ///< plan 步数上限
    float m_f32MinConfidence = 0.55F;            ///< 低于该值强制澄清
    size_t m_szReplyMaxChars = 200;              ///< 兜底 reply 截断长度
};

/**
 * @struct IntentResult
 * @brief 校验结果
 */
struct IntentResult {
    bool m_bOk = false;                 ///< 是否得到可用意图
    Intent m_stIntent;                  ///< 意图
    std::vector<std::string> m_vecWarnings;  ///< 降级与丢弃记录
};

/**
 * @fn validateIntent
 * @brief 解析并校验 LLM 输出
 * @param[in] sRaw LLM 原始输出（可含 ``` 围栏）
 * @param[in] stCfg 校验配置
 * @return 校验结果；解析彻底失败时 m_bOk=false
 */
IntentResult validateIntent(const std::string& sRaw, const IntentValidatorConfig& stCfg);

/**
 * @fn stripJsonFence
 * @brief 剥离 Markdown 代码围栏，取出最外层 JSON 对象
 * @param[in] sRaw 原文
 * @return 纯 JSON 文本；找不到返回空串
 */
std::string stripJsonFence(const std::string& sRaw);

}  // namespace nawa
// [AI-END]
