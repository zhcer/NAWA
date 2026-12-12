/**
 * @file context_builder.cpp
 * @brief 人物状态块的确定性渲染实现
 * @date 2026-12-13
 * @details 严格按设计文档 §10.8.2 的 12 个顶层键顺序输出；未知字段只进 missing
 */
// [AI-BEGIN]
#include "nawa/dialog/context_builder.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace nawa {
namespace {

/// 单 token 折算的字节数
constexpr int32_t kBytesPerToken = 3;

/// 状态块标题
const char* const kBlockTitle = "【人物状态 v1】";

/**
 * @fn jsonEscape
 * @brief 转义 JSON 字符串内容
 * @param[in] sText 原文
 * @return 转义结果
 */
std::string jsonEscape(const std::string& sText) {
    std::string sRet;

    sRet.reserve(sText.size() + 8);
    for (char chCur : sText) {
        if ('"' == chCur) {
            sRet += "\\\"";
        } else if ('\\' == chCur) {
            sRet += "\\\\";
        } else if ('\n' == chCur) {
            sRet += "\\n";
        } else if ('\r' == chCur) {
            sRet += "\\r";
        } else if ('\t' == chCur) {
            sRet += "\\t";
        } else if (static_cast<unsigned char>(chCur) < 0x20) {
            sRet += ' ';
        } else {
            sRet += chCur;
        }
    }
    return sRet;
}

/**
 * @fn fmtDouble
 * @brief 按指定小数位格式化浮点数
 * @param[in] d64Value 值
 * @param[in] s32Decimals 小数位
 * @return 文本
 */
std::string fmtDouble(double d64Value, int32_t s32Decimals) {
    char achBuf[32] = {0};
    std::string sRet;

    if (false == std::isfinite(d64Value)) {
        sRet = "0";
    } else {
        std::snprintf(achBuf, sizeof(achBuf), (1 == s32Decimals) ? "%.1f" : "%.2f", d64Value);
        sRet = achBuf;
    }
    return sRet;
}

/**
 * @fn getValid
 * @brief 取有效字段
 * @param[in] stSnap 快照
 * @param[in] sField 字段名
 * @return 字段指针；无效或不存在返回 nullptr
 */
const StateValue* getValid(const PersonSnapshot& stSnap, const std::string& sField) {
    const StateValue* pRet = findStateValue(stSnap, sField);

    if (nullptr != pRet && false == pRet->m_bValid) {
        pRet = nullptr;
    }
    return pRet;
}

/**
 * @fn appendPart
 * @brief 追加一个键值片段
 * @param[inout] vecParts 片段表
 * @param[in] sKey 键
 * @param[in] sValueJson 已序列化的值
 * @return 无
 */
void appendPart(std::vector<std::pair<std::string, std::string>>& vecParts,
                const std::string& sKey, const std::string& sValueJson) {
    vecParts.push_back(std::make_pair(sKey, sValueJson));
    return;
}

/**
 * @fn renderLastUtt
 * @brief 渲染 last_utt 子对象
 * @param[in] stSnap 快照
 * @param[in] s64NowMs 当前时刻
 * @param[out] sValue 渲染结果
 * @return true 有内容
 */
bool renderLastUtt(const PersonSnapshot& stSnap, int64_t s64NowMs, std::string& sValue) {
    const StateValue* pText = getValid(stSnap, "speech.last_text");
    const StateValue* pEnd = getValid(stSnap, "speech.last_end_ms");
    const StateValue* pConf = getValid(stSnap, "speech.last_conf");
    const StateValue* pLang = getValid(stSnap, "speech.language");
    std::string sBody;

    if (nullptr != pText) {
        sBody += "\"text\":\"" + jsonEscape(pText->m_sText) + "\"";
    }
    if (nullptr != pEnd) {
        if (false == sBody.empty()) {
            sBody += ",";
        }
        sBody += "\"end_s_ago\":" +
                 fmtDouble(static_cast<double>(s64NowMs - pEnd->m_s64Int) / 1000.0, 1);
    }
    if (nullptr != pConf) {
        if (false == sBody.empty()) {
            sBody += ",";
        }
        sBody += "\"conf\":" + fmtDouble(pConf->m_d64Float, 2);
    }
    if (nullptr != pLang && false == pLang->m_sText.empty()) {
        if (false == sBody.empty()) {
            sBody += ",";
        }
        sBody += "\"lang\":\"" + jsonEscape(pLang->m_sText) + "\"";
    }
    sValue = "{" + sBody + "}";
    return (false == sBody.empty());
}

/**
 * @fn renderEmotion
 * @brief 渲染 emotion 子对象（保留分源）
 * @param[in] stSnap 快照
 * @param[out] sValue 渲染结果
 * @return true 有内容
 */
bool renderEmotion(const PersonSnapshot& stSnap, std::string& sValue) {
    const StateValue* pLabel = getValid(stSnap, "emotion.label");
    const StateValue* pConf = getValid(stSnap, "emotion.conf");
    bool bRet = false;
    std::string sSource;
    std::string sConf;

    if (nullptr != pLabel) {
        sSource = pLabel->m_sSource.empty() ? std::string("video") : pLabel->m_sSource;
        sConf = (nullptr != pConf) ? fmtDouble(pConf->m_d64Float, 2)
                                   : fmtDouble(static_cast<double>(pLabel->m_f32Conf), 2);
        sValue = "{\"" + jsonEscape(sSource) + "\":\"" + jsonEscape(pLabel->m_sText) + ":" + sConf +
                 "\"}";
        bRet = true;
    }
    return bRet;
}

/**
 * @fn buildJson
 * @brief 由片段表拼出单行 JSON
 * @param[in] vecParts 片段表
 * @param[in] stSnap 快照（用于 missing）
 * @return JSON 文本
 */
std::string buildJson(const std::vector<std::pair<std::string, std::string>>& vecParts,
                      const PersonSnapshot& stSnap) {
    std::string sRet = "{";
    size_t szIdx = 0;

    for (szIdx = 0; szIdx < vecParts.size(); ++szIdx) {
        if (0 < szIdx) {
            sRet += ",";
        }
        sRet += "\"" + vecParts[szIdx].first + "\":" + vecParts[szIdx].second;
    }
    if (false == stSnap.m_vecMissing.empty()) {
        if (false == vecParts.empty()) {
            sRet += ",";
        }
        sRet += "\"missing\":[";
        for (szIdx = 0; szIdx < stSnap.m_vecMissing.size(); ++szIdx) {
            if (0 < szIdx) {
                sRet += ",";
            }
            sRet += "\"" + jsonEscape(stSnap.m_vecMissing[szIdx]) + "\"";
        }
        sRet += "]";
    }
    sRet += "}";
    return sRet;
}

/**
 * @fn collectParts
 * @brief 按固定顺序收集可渲染片段
 * @param[in] stSnap 快照
 * @param[in] s64NowMs 当前时刻
 * @return 片段表
 */
std::vector<std::pair<std::string, std::string>> collectParts(const PersonSnapshot& stSnap,
                                                              int64_t s64NowMs) {
    std::vector<std::pair<std::string, std::string>> vecRet;
    const StateValue* pValue = nullptr;
    std::string sSub;

    pValue = getValid(stSnap, "person.present");
    if (nullptr != pValue) {
        appendPart(vecRet, "present", pValue->m_bBool ? "true" : "false");
    }
    pValue = getValid(stSnap, "person.face_visible");
    if (nullptr != pValue) {
        appendPart(vecRet, "face", pValue->m_bBool ? "\"visible\"" : "\"none\"");
    }
    pValue = getValid(stSnap, "person.distance_band");
    if (nullptr != pValue && false == pValue->m_sText.empty()) {
        appendPart(vecRet, "distance", "\"" + jsonEscape(pValue->m_sText) + "\"");
    }
    if (true == renderEmotion(stSnap, sSub)) {
        appendPart(vecRet, "emotion", sSub);
    }
    pValue = getValid(stSnap, "emotion.held_ms");
    if (nullptr != pValue) {
        appendPart(vecRet, "emotion_held_s",
                   fmtDouble(static_cast<double>(pValue->m_s64Int) / 1000.0, 1));
    }
    pValue = getValid(stSnap, "face.gaze");
    if (nullptr != pValue && false == pValue->m_sText.empty()) {
        appendPart(vecRet, "gaze", "\"" + jsonEscape(pValue->m_sText) + "\"");
    }
    pValue = getValid(stSnap, "face.head_pose");
    if (nullptr != pValue && false == pValue->m_sText.empty()) {
        appendPart(vecRet, "head", pValue->m_sText);
    }
    pValue = getValid(stSnap, "speech.speaking");
    if (nullptr != pValue) {
        appendPart(vecRet, "speaking", pValue->m_bBool ? "true" : "false");
    }
    if (true == renderLastUtt(stSnap, s64NowMs, sSub)) {
        appendPart(vecRet, "last_utt", sSub);
    }
    pValue = getValid(stSnap, "interaction.attention_score");
    if (nullptr != pValue) {
        appendPart(vecRet, "attention", fmtDouble(pValue->m_d64Float, 2));
    }
    pValue = getValid(stSnap, "interaction.dialog_state");
    if (nullptr != pValue && false == pValue->m_sText.empty()) {
        appendPart(vecRet, "dialog", "\"" + jsonEscape(pValue->m_sText) + "\"");
    }
    return vecRet;
}

/**
 * @fn dropPart
 * @brief 按优先级丢弃一个片段
 * @param[inout] vecParts 片段表
 * @param[in] sKey 待丢弃的键
 * @return true 找到并丢弃
 */
bool dropPart(std::vector<std::pair<std::string, std::string>>& vecParts, const std::string& sKey) {
    bool bRet = false;
    size_t szIdx = 0;

    for (szIdx = 0; szIdx < vecParts.size(); ++szIdx) {
        if (vecParts[szIdx].first == sKey) {
            vecParts.erase(vecParts.begin() + static_cast<long>(szIdx));
            bRet = true;
            break;
        }
    }
    return bRet;
}

}  // namespace

/**
 * @fn renderPersonStateJson
 * @brief 只渲染状态 JSON 行
 * @param[in] stSnap 状态快照
 * @param[in] s64NowMs 当前时刻
 * @param[in] s32BudgetTokens token 预算
 * @return 单行 JSON
 */
std::string renderPersonStateJson(const PersonSnapshot& stSnap, int64_t s64NowMs,
                                  int32_t s32BudgetTokens) {
    std::vector<std::pair<std::string, std::string>> vecParts = collectParts(stSnap, s64NowMs);
    std::string sRet;
    size_t szLimitBytes = 0;
    const char* const arrDropOrder[] = {"head", "emotion_held_s", "distance"};

    szLimitBytes = static_cast<size_t>(std::max(16, s32BudgetTokens) * kBytesPerToken);
    sRet = buildJson(vecParts, stSnap);
    for (const char* pKey : arrDropOrder) {
        if (sRet.size() <= szLimitBytes) {
            break;
        }
        if (true == dropPart(vecParts, std::string(pKey))) {
            sRet = buildJson(vecParts, stSnap);
        }
    }
    return sRet;
}

/**
 * @fn renderPersonStateBlock
 * @brief 渲染【人物状态 vN】状态块
 * @param[in] stSnap 状态快照
 * @param[in] s64NowMs 当前时刻
 * @param[in] stCfg 渲染配置
 * @return 状态块文本
 */
std::string renderPersonStateBlock(const PersonSnapshot& stSnap, int64_t s64NowMs,
                                   const ContextBuildConfig& stCfg) {
    std::string sRet;

    sRet = std::string(kBlockTitle) + "\n" +
           renderPersonStateJson(stSnap, s64NowMs, stCfg.m_s32BudgetTokens);
    return sRet;
}

}  // namespace nawa
// [AI-END]
