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

    bRet = false == sName.empty() &&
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
            stRet.m_stIntent.m_vecPlan.push_back(stStep);
        } else {
            stRet.m_vecWarnings.push_back("step_dropped:bad_op:" + sOp);
        }
    }
    if (static_cast<int32_t>(stRet.m_stIntent.m_vecPlan.size()) > std::max(0, stCfg.m_s32MaxPlanSteps)) {
        stRet.m_stIntent.m_vecPlan.resize(static_cast<size_t>(std::max(0, stCfg.m_s32MaxPlanSteps)));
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
 * @brief 将动作收敛到一个已校验的工具步骤，禁止从被剔除的步骤回退执行。
 * @param[in] jRoot 原始意图
 * @param[in] stCfg 校验规则
 * @param[in,out] stRet 规范化结果
 * @return 无
 */
void normalizeAction(const nlohmann::json& jRoot, const IntentValidatorConfig& stCfg,
                     IntentResult& stRet) {
    Intent& stIntent = stRet.m_stIntent;
    auto& vecPlan = stIntent.m_vecPlan;
    nlohmann::json jSlots = nlohmann::json::parse(stIntent.m_sSlotsJson);
    nlohmann::json jArgs = jSlots;
    std::string sAction = takeString(jSlots, "action");
    std::string sReason;
    std::string sQuestion = "你想让我具体做什么？";
    PlanStep stCall;
    size_t szTools = 0;
    size_t szRaw = 0;
    bool bNamed = "clone_voice" == sAction || "use_voice" == sAction;

    do {
        if (EIntentAct::NAWA_ACT_REQUEST_ACTION != stIntent.m_enAct) {
            if (0 != jSlots.erase("action")) {
                stRet.m_vecWarnings.push_back("ignored_action");
            }
            stIntent.m_sSlotsJson = jSlots.dump();
            for (auto it = vecPlan.begin(); it != vecPlan.end();) {
                if (EPlanOp::NAWA_OP_TOOL == it->m_enOp) {
                    it = vecPlan.erase(it);
                    stRet.m_vecWarnings.push_back("ignored_tool");
                } else {
                    ++it;
                }
            }
            if (EIntentAct::NAWA_ACT_NOOP == stIntent.m_enAct) {
                vecPlan.clear();
                stIntent.m_sReply.clear();
            }
            break;
        }
        if (true == jRoot.contains("plan") && true == jRoot["plan"].is_array()) {
            for (const auto& jStep : jRoot["plan"]) {
                if ("tool" == takeString(jStep, "op")) {
                    ++szRaw;
                }
            }
        }
        for (const auto& stStep : vecPlan) {
            if (EPlanOp::NAWA_OP_TOOL == stStep.m_enOp) {
                ++szTools;
                stCall = stStep;
                jArgs = nlohmann::json::parse(stStep.m_sArgsJson);
            }
        }
        if (true == sAction.empty() || stIntent.m_f32Confidence < stCfg.m_f32MinConfidence) {
            sReason = "forced_clarify";
        } else if (false == isToolAllowed(stCfg, sAction)) {
            sReason = "unauthorized_action";
            sQuestion = "这个操作未授权，我现在没法执行。";
        } else if (szRaw != szTools || 1 < szTools ||
                   (1 == szTools && sAction != stCall.m_sName) ||
                   (0 == szTools && (false == vecPlan.empty() || 0 >= stCfg.m_s32MaxPlanSteps ||
                    (true == jRoot.contains("plan") && false == jRoot["plan"].empty())))) {
            sReason = "conflicting_plan";
        } else if (true == bNamed && std::string::npos ==
                   takeString(jArgs, "name").find_first_not_of(" \t\r\n")) {
            sReason = "missing_name";
            sQuestion = "clone_voice" == sAction ? "这个音色叫什么名字？" : "你想用哪个音色？";
        } else if (0 == szTools) {
            stCall.m_enOp = EPlanOp::NAWA_OP_TOOL;
            stCall.m_sName = sAction;
            stCall.m_sArgsJson = jArgs.dump();
            vecPlan.push_back(stCall);
        }
        if (false == sReason.empty()) {
            stRet.m_vecWarnings.push_back(sReason);
            stIntent = Intent();
            stIntent.m_sReply = sQuestion;
            stIntent.m_enAct = EIntentAct::NAWA_ACT_ANSWER;
            if ("unauthorized_action" != sReason) {
                stIntent.m_enAct = EIntentAct::NAWA_ACT_CLARIFY;
                stIntent.m_bHasClarify = true;
                stIntent.m_stClarify.m_sQuestion = sQuestion;
                stIntent.m_stClarify.m_vecMissing.push_back("missing_name" == sReason ? "name" : "action");
                if ("missing_name" == sReason) {
                    stIntent.m_sSlotsJson = nlohmann::json{{"pending_action", sAction}}.dump();
                }
            }
        }
    } while (0);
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
            szIdx = std::min(sRaw.size(), stCfg.m_szReplyMaxChars);
            while (0 < szIdx && szIdx < sRaw.size() && 0x80 == (sRaw[szIdx] & 0xc0)) {
                --szIdx;
            }
            stRet.m_stIntent.m_sReply = sRaw.substr(0, szIdx);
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

        normalizeAction(jRoot, stCfg, stRet);
        stRet.m_bOk = true;
    } while (0);

    return stRet;
}

}  // namespace nawa
// [AI-END]
