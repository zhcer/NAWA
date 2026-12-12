/**
 * @file intent_validator.cpp
 * @brief LLM 结构化输出的解析与 7 步降级校验
 * @date 2026-12-13
 * @details 第 6 步（工具参数 schema 校验）依赖工具注册表，M0 阶段先留空并在 warnings 中标注
 */
// [AI-BEGIN]
#include "nawa/dialog/intent_validator.h"

#include <algorithm>

#include "nlohmann/json.hpp"

namespace nawa {
namespace {

/**
 * @fn takeString
 * @brief 取对象内的字符串字段
 * @param[in] jObj 对象
 * @param[in] sKey 键
 * @return 字段值；缺失或类型不符返回空串
 */
std::string takeString(const nlohmann::json& jObj, const char* sKey) {
    std::string sRet;

    if (true == jObj.contains(sKey) && true == jObj[sKey].is_string()) {
        sRet = jObj[sKey].get<std::string>();
    }
    return sRet;
}

/**
 * @fn isToolAllowed
 * @brief 判断工具是否在白名单内
 * @param[in] stCfg 配置
 * @param[in] sName 工具名
 * @return true 允许
 */
bool isToolAllowed(const IntentValidatorConfig& stCfg, const std::string& sName) {
    bool bRet = false;

    // 白名单为空表示尚未装配工具注册表，不做限制
    bRet = (true == stCfg.m_vecAllowedTools.empty()) ||
           (stCfg.m_vecAllowedTools.end() !=
            std::find(stCfg.m_vecAllowedTools.begin(), stCfg.m_vecAllowedTools.end(), sName));
    return bRet;
}

/**
 * @fn parsePlan
 * @brief 第 4/5/7 步：逐项校验 plan 并截断
 * @param[in] jRoot 根对象
 * @param[in] stCfg 配置
 * @param[inout] stRet 校验结果
 * @return 无
 */
void parsePlan(const nlohmann::json& jRoot, const IntentValidatorConfig& stCfg,
               IntentResult& stRet) {
    nlohmann::json::const_iterator itStep;
    std::string sOp;
    PlanStep stStep;

    if (false == jRoot.contains("plan") || false == jRoot["plan"].is_array()) {
        return;
    }
    for (itStep = jRoot["plan"].begin(); itStep != jRoot["plan"].end(); ++itStep) {
        if (false == itStep->is_object()) {
            stRet.m_vecWarnings.push_back("step_dropped:not_object");
            continue;
        }
        sOp = takeString(*itStep, "op");
        stStep = PlanStep();
        if ("speak" == sOp) {
            stStep.m_enOp = EPlanOp::NAWA_OP_SPEAK;
            stStep.m_sText = takeString(*itStep, "text");
            stRet.m_stIntent.m_vecPlan.push_back(stStep);
        } else if ("tool" == sOp) {
            stStep.m_enOp = EPlanOp::NAWA_OP_TOOL;
            stStep.m_sName = takeString(*itStep, "name");
            if (false == isToolAllowed(stCfg, stStep.m_sName)) {
                stRet.m_vecWarnings.push_back("step_dropped:tool_not_allowed:" + stStep.m_sName);
                stRet.m_stIntent.m_sReply += "（该操作未授权）";
                continue;
            }
            if (true == itStep->contains("args") && true == (*itStep)["args"].is_object()) {
                stStep.m_sArgsJson = (*itStep)["args"].dump();
            } else {
                stStep.m_sArgsJson = "{}";
            }
            stRet.m_vecWarnings.push_back("tool_schema_unchecked:" + stStep.m_sName);
            stRet.m_stIntent.m_vecPlan.push_back(stStep);
        } else {
            stRet.m_vecWarnings.push_back("step_dropped:bad_op:" + sOp);
        }
    }
    if (static_cast<int32_t>(stRet.m_stIntent.m_vecPlan.size()) > stCfg.m_s32MaxPlanSteps) {
        stRet.m_stIntent.m_vecPlan.resize(static_cast<size_t>(stCfg.m_s32MaxPlanSteps));
        stRet.m_vecWarnings.push_back("plan_truncated");
    }
    return;
}

/**
 * @fn parseClarify
 * @brief 解析 clarify 子对象
 * @param[in] jRoot 根对象
 * @param[inout] stRet 校验结果
 * @return 无
 */
void parseClarify(const nlohmann::json& jRoot, IntentResult& stRet) {
    nlohmann::json::const_iterator itMissing;

    if (false == jRoot.contains("clarify") || false == jRoot["clarify"].is_object()) {
        return;
    }
    stRet.m_stIntent.m_bHasClarify = true;
    stRet.m_stIntent.m_stClarify.m_sQuestion = takeString(jRoot["clarify"], "question");
    if (true == jRoot["clarify"].contains("missing") &&
        true == jRoot["clarify"]["missing"].is_array()) {
        for (itMissing = jRoot["clarify"]["missing"].begin();
             itMissing != jRoot["clarify"]["missing"].end(); ++itMissing) {
            if (true == itMissing->is_string()) {
                stRet.m_stIntent.m_stClarify.m_vecMissing.push_back(itMissing->get<std::string>());
            }
        }
    }
    return;
}

/**
 * @fn forceClarifyForMissingAction
 * @brief §10.13.8：动作类意图缺 action 槽位或置信度不足时强制澄清
 * @param[in] stCfg 配置
 * @param[inout] stRet 校验结果
 * @return 无
 */
void forceClarifyForMissingAction(const IntentValidatorConfig& stCfg, IntentResult& stRet) {
    nlohmann::json jSlots;
    bool bNeedClarify = false;
    std::string sAction;

    if (EIntentAct::NAWA_ACT_REQUEST_ACTION != stRet.m_stIntent.m_enAct) {
        return;
    }
    jSlots = nlohmann::json::parse(stRet.m_stIntent.m_sSlotsJson, nullptr, false);
    if (false == jSlots.is_discarded() && true == jSlots.is_object()) {
        sAction = takeString(jSlots, "action");
    }
    bNeedClarify = (true == sAction.empty()) ||
                   (stRet.m_stIntent.m_f32Confidence < stCfg.m_f32MinConfidence);
    if (true == bNeedClarify) {
        stRet.m_stIntent.m_enAct = EIntentAct::NAWA_ACT_CLARIFY;
        stRet.m_stIntent.m_vecPlan.clear();
        stRet.m_stIntent.m_bHasClarify = true;
        if (true == stRet.m_stIntent.m_stClarify.m_sQuestion.empty()) {
            stRet.m_stIntent.m_stClarify.m_sQuestion =
                (true == stRet.m_stIntent.m_sReply.empty()) ? std::string("能再说清楚一点吗？")
                                                           : stRet.m_stIntent.m_sReply;
        }
        stRet.m_stIntent.m_stClarify.m_vecMissing.insert(
            stRet.m_stIntent.m_stClarify.m_vecMissing.begin(), std::string("action"));
        stRet.m_vecWarnings.push_back("forced_clarify");
    }
    return;
}

}  // namespace

/**
 * @fn stripJsonFence
 * @brief 剥离 Markdown 代码围栏，取出最外层 JSON 对象
 * @param[in] sRaw 原文
 * @return 纯 JSON 文本；找不到返回空串
 */
std::string stripJsonFence(const std::string& sRaw) {
    std::string sRet;
    size_t szBegin = std::string::npos;
    size_t szEnd = std::string::npos;

    szBegin = sRaw.find('{');
    if (std::string::npos != szBegin) {
        szEnd = sRaw.rfind('}');
        if (std::string::npos != szEnd && szEnd > szBegin) {
            sRet = sRaw.substr(szBegin, szEnd - szBegin + 1);
        }
    }
    return sRet;
}

/**
 * @fn validateIntent
 * @brief 解析并校验 LLM 输出，逐级降级
 * @param[in] sRaw LLM 原始输出
 * @param[in] stCfg 校验配置
 * @return 校验结果
 */
IntentResult validateIntent(const std::string& sRaw, const IntentValidatorConfig& stCfg) {
    IntentResult stRet;
    std::string sJson;
    nlohmann::json jRoot;
    std::string sAct;
    size_t szIdx = 0;

    sJson = stripJsonFence(sRaw);
    jRoot = nlohmann::json::parse(sJson, nullptr, false);
    do {
        if (true == jRoot.is_discarded() || false == jRoot.is_object()) {
            // 第 1 步失败：交给上层按 answer 兜底
            stRet.m_vecWarnings.push_back("parse_failed");
            stRet.m_stIntent.m_enAct = EIntentAct::NAWA_ACT_ANSWER;
            stRet.m_stIntent.m_f32Confidence = 0.0F;
            stRet.m_stIntent.m_sReply = sRaw.substr(0, stCfg.m_szReplyMaxChars);
            break;
        }

        // 第 2 步：act 合法
        sAct = takeString(jRoot, "act");
        if (false == intentActFromName(sAct, stRet.m_stIntent.m_enAct)) {
            stRet.m_vecWarnings.push_back("act_invalid:" + sAct);
            stRet.m_stIntent.m_enAct = EIntentAct::NAWA_ACT_ANSWER;
        }

        stRet.m_stIntent.m_f32Confidence = 0.0F;
        if (true == jRoot.contains("confidence") && true == jRoot["confidence"].is_number()) {
            stRet.m_stIntent.m_f32Confidence =
                std::min(1.0F, std::max(0.0F, jRoot["confidence"].get<float>()));
        }
        stRet.m_stIntent.m_sReply = takeString(jRoot, "reply");
        if (true == jRoot.contains("slots") && true == jRoot["slots"].is_object()) {
            stRet.m_stIntent.m_sSlotsJson = jRoot["slots"].dump();
        } else if (true == jRoot.contains("slots")) {
            stRet.m_vecWarnings.push_back("slots_not_object");
        }

        // 第 4/5/7 步：plan 校验与截断
        parsePlan(jRoot, stCfg, stRet);
        parseClarify(jRoot, stRet);

        // 第 3 步：reply 非空（否则退回 plan 内的 speak 文本，再否则 noop）
        if (EIntentAct::NAWA_ACT_NOOP != stRet.m_stIntent.m_enAct &&
            true == stRet.m_stIntent.m_sReply.empty()) {
            for (szIdx = 0; szIdx < stRet.m_stIntent.m_vecPlan.size(); ++szIdx) {
                if (EPlanOp::NAWA_OP_SPEAK == stRet.m_stIntent.m_vecPlan[szIdx].m_enOp &&
                    false == stRet.m_stIntent.m_vecPlan[szIdx].m_sText.empty()) {
                    stRet.m_stIntent.m_sReply = stRet.m_stIntent.m_vecPlan[szIdx].m_sText;
                    break;
                }
            }
            if (true == stRet.m_stIntent.m_sReply.empty()) {
                stRet.m_vecWarnings.push_back("reply_empty_forced_noop");
                stRet.m_stIntent.m_enAct = EIntentAct::NAWA_ACT_NOOP;
                stRet.m_stIntent.m_vecPlan.clear();
            }
        }
        if (EIntentAct::NAWA_ACT_CLARIFY == stRet.m_stIntent.m_enAct &&
            true == stRet.m_stIntent.m_stClarify.m_sQuestion.empty()) {
            stRet.m_stIntent.m_stClarify.m_sQuestion = stRet.m_stIntent.m_sReply;
            stRet.m_stIntent.m_bHasClarify = true;
        }

        // 第 6 步：工具参数 schema 校验依赖工具注册表（M0 未装配，见 parsePlan）
        forceClarifyForMissingAction(stCfg, stRet);
        stRet.m_bOk = true;
    } while (0);

    return stRet;
}

}  // namespace nawa
// [AI-END]
