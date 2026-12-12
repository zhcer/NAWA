/**
 * @file intent.h
 * @brief 意图与计划的纯数据定义（不含校验逻辑）
 * @date 2026-12-13
 * @details 与设计文档 §10.13.3 的 act 枚举、§10.13.5 的输出契约一一对应
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nawa {

/**
 * @enum EIntentAct
 * @brief 意图动作枚举
 */
enum class EIntentAct : uint8_t {
    NAWA_ACT_GREET = 0,        ///< 打招呼 / 唤醒应答
    NAWA_ACT_ANSWER,           ///< 回答问题 / 闲聊
    NAWA_ACT_REQUEST_ACTION,   ///< 请求执行设备动作
    NAWA_ACT_CLARIFY,          ///< 信息不足，需要反问
    NAWA_ACT_CONFIRM,          ///< 确认上一步危险操作
    NAWA_ACT_NOOP              ///< 无需响应
};

/**
 * @enum EPlanOp
 * @brief 计划步骤类型
 */
enum class EPlanOp : uint8_t {
    NAWA_OP_SPEAK = 0,  ///< 发声道歉 / 回复
    NAWA_OP_TOOL        ///< 调用工具
};

/**
 * @struct PlanStep
 * @brief 单步计划
 */
struct PlanStep {
    EPlanOp m_enOp = EPlanOp::NAWA_OP_SPEAK;
    std::string m_sText;      ///< op=speak 时的文本
    std::string m_sName;      ///< op=tool 时的工具名
    std::string m_sArgsJson;  ///< op=tool 时的参数对象（JSON 原文）
};

/**
 * @struct ClarifyHint
 * @brief 澄清提示
 */
struct ClarifyHint {
    std::string m_sQuestion;              ///< 反问文本
    std::vector<std::string> m_vecMissing;  ///< 缺失的槽位名
};

/**
 * @struct Intent
 * @brief 一次意图判定的完整结果
 */
struct Intent {
    EIntentAct m_enAct = EIntentAct::NAWA_ACT_ANSWER;
    float m_f32Confidence = 0.0F;
    std::string m_sReply;
    std::string m_sSlotsJson = "{}";
    std::vector<PlanStep> m_vecPlan;
    bool m_bHasClarify = false;
    ClarifyHint m_stClarify;
};

/**
 * @fn intentActName
 * @brief act 转文本名
 * @param[in] enAct 枚举
 * @return 文本名
 */
const char* intentActName(EIntentAct enAct);

/**
 * @fn intentActFromName
 * @brief 文本名转 act
 * @param[in] sName 文本名
 * @param[out] enAct 枚举
 * @return true 识别成功
 */
bool intentActFromName(const std::string& sName, EIntentAct& enAct);

}  // namespace nawa
// [AI-END]
