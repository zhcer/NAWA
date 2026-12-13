/**
 * @file attention_gate.cpp
 * @brief 注意力门控实现：五路正信号 + 播报负信号，滞回与冷却
 * @date 2026-12-13
 * @details 情绪跳变暂用标签变化近似（ferplus 不产出连续 valence），接入 valence 后可直接替换
 */
// [AI-BEGIN]
#include "nawa/dialog/attention_gate.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <vector>

namespace nawa {
namespace {

/// 唤醒词默认值：小写匹配；含 ASR 对 "nawa" 的常见同音误识
const char* const kWakeNames[] = {"nawa", "nava", "娜瓦", "纳瓦", "那瓦",
                                  "那娃", "娜娃", "哪瓦", "呐瓦"};

/// 情绪跳变视为显著变化的标签集合
const char* const kArousalLabels[] = {"surprise", "anger", "fear", "sadness", "happiness"};

/**
 * @fn toLower
 * @brief 转小写（仅 ASCII，中文不受影响）
 * @param[in] sText 原文
 * @return 小写文本
 */
std::string toLower(const std::string& sText) {
    std::string sRet = sText;

    for (char& chCur : sRet) {
        chCur = static_cast<char>(std::tolower(static_cast<unsigned char>(chCur)));
    }
    return sRet;
}

/**
 * @fn hitWakeName
 * @brief 文本是否命中唤醒词
 * @param[in] sText 文本
 * @param[in] vecNames 唤醒词表
 * @return true 命中
 */
bool hitWakeName(const std::string& sText, const std::vector<std::string>& vecNames) {
    bool bRet = false;
    std::string sLower = toLower(sText);

    for (const std::string& sName : vecNames) {
        if (false == sName.empty() &&
            std::string::npos != sLower.find(toLower(sName))) {
            bRet = true;
            break;
        }
    }
    return bRet;
}

/**
 * @fn isArousalLabel
 * @brief 标签是否属于高唤醒情绪
 * @param[in] sLabel 标签
 * @return true 属于
 */
bool isArousalLabel(const std::string& sLabel) {
    bool bRet = false;

    for (const char* pName : kArousalLabels) {
        if (sLabel == pName) {
            bRet = true;
            break;
        }
    }
    return bRet;
}

/**
 * @class AttentionGateImpl
 * @brief 门控实现
 */
class AttentionGateImpl final : public IAttentionGate {
public:
    /**
     * @fn AttentionGateImpl
     * @brief 构造并应用配置
     * @param[in] stCfg 门控配置
     * @return 无
     */
    explicit AttentionGateImpl(const AttentionConfig& stCfg) { configure(stCfg); }

    /**
     * @fn configure
     * @brief 应用配置
     * @param[in] stCfg 门控配置
     * @return 无
     */
    void configure(const AttentionConfig& stCfg) override {
        m_stCfg = stCfg;
        if (true == m_stCfg.m_vecWakeNames.empty()) {
            for (const char* pName : kWakeNames) {
                m_stCfg.m_vecWakeNames.push_back(pName);
            }
        }
        return;
    }

    /**
     * @fn evaluate
     * @brief 评估一次观测
     * @param[in] stObs 观测
     * @return 门控结果
     */
    GateResult evaluate(const GateObservation& stObs) override {
        GateResult stRet;
        int64_t s64SinceTurnEnd = 0;
        bool bHasNewUtt = (stObs.m_u64UttSeq > m_u64ConsumedSeq);
        bool bInCooldown = false;

        // 分项打分
        stRet.m_f32Vad = scoreVad(stObs.m_f32VadMs);
        stRet.m_f32Name = (true == bHasNewUtt) ? scoreName(stObs.m_sUttText) : 0.0F;
        stRet.m_f32Face = scoreFace(stObs.m_bFaceVisible, stObs.m_sGaze);
        stRet.m_f32EmotionJump = scoreEmotionJump(stObs.m_sEmotion);
        s64SinceTurnEnd = (m_s64LastTurnEndMs > 0) ? (stObs.m_s64NowMs - m_s64LastTurnEndMs) : -1;
        stRet.m_f32Conversation = scoreConversation(s64SinceTurnEnd);
        stRet.m_f32SelfTts = (true == stObs.m_bSelfTtsActive) ? 1.0F : 0.0F;

        stRet.m_f32Score = stRet.m_f32Vad * m_stCfg.m_f32VadWeight +
                           stRet.m_f32Name * m_stCfg.m_f32NameWeight +
                           stRet.m_f32Face * m_stCfg.m_f32FaceWeight +
                           stRet.m_f32EmotionJump * m_stCfg.m_f32EmotionJumpWeight +
                           stRet.m_f32Conversation * m_stCfg.m_f32ConversationWeight +
                           stRet.m_f32SelfTts * m_stCfg.m_f32SelfTtsWeight;

        // 自播报期间强制否决：即便权重被调小，也不允许自己的声音触发回合
        if (true == stObs.m_bSelfTtsActive) {
            stRet.m_f32Score = std::min(stRet.m_f32Score, -1.0F);
        }

        // 冷却期内默认不主动发起，但要区分两种情况：
        //  - 没有新语音：只是感知持续刷新，保持/降到关注态即可
        //  - 有新的整句语音且分数达标：这是用户的新意图，必须立即响应，
        //    否则「它答完我马上接话」会被冷却吃掉（实测 6s 播报 + 5s 冷却 = 11s 无响应）
        bInCooldown = (s64SinceTurnEnd >= 0) &&
                      (s64SinceTurnEnd < static_cast<int64_t>(m_stCfg.m_s32CooldownMs));
        if (true == bInCooldown) {
            if (true == bHasNewUtt && stRet.m_f32Score >= m_stCfg.m_f32Threshold) {
                stRet.m_enDecision = EGateDecision::NAWA_GATE_RESPOND;
                m_u64ConsumedSeq = stObs.m_u64UttSeq;
                m_bAttending = true;
            } else {
                stRet.m_enDecision = (stRet.m_f32Score >= m_stCfg.m_f32Threshold)
                                         ? EGateDecision::NAWA_GATE_ATTEND
                                         : EGateDecision::NAWA_GATE_IGNORE;
                m_bAttending = (EGateDecision::NAWA_GATE_ATTEND == stRet.m_enDecision);
            }
            m_stLast = stRet;
            rememberLabel(stObs.m_sEmotion);
            return stRet;
        }

        stRet.m_enDecision = decide(stRet.m_f32Score, bHasNewUtt);
        if (EGateDecision::NAWA_GATE_RESPOND == stRet.m_enDecision) {
            // 只有真正响应才消费这句话，避免一帧一句重复触发
            m_u64ConsumedSeq = stObs.m_u64UttSeq;
        }
        m_bAttending = (EGateDecision::NAWA_GATE_IGNORE != stRet.m_enDecision);
        m_stLast = stRet;
        rememberLabel(stObs.m_sEmotion);
        return stRet;
    }

    /**
     * @fn onTurnFinished
     * @brief 记录回合完成时刻
     * @param[in] s64NowMs 完成时刻
     * @return 无
     */
    void onTurnFinished(int64_t s64NowMs) override {
        m_s64LastTurnEndMs = s64NowMs;
        return;
    }

    /**
     * @fn last
     * @brief 取最近一次结果
     * @return 结果
     */
    GateResult last() const override { return m_stLast; }

    /**
     * @fn reset
     * @brief 清空状态
     * @return 无
     */
    void reset() override {
        m_bAttending = false;
        m_u64ConsumedSeq = 0;
        m_s64LastTurnEndMs = 0;
        m_sLastEmotion.clear();
        m_stLast = GateResult();
        return;
    }

private:
    /**
     * @fn decide
     * @brief 三态判定（含滞回）
     * @param[in] f32Score 总分
     * @param[in] bHasNewUtt 是否有未消费的新语音
     * @return 决策
     * @details 进入用 threshold，退出用更低的 exit_threshold，避免边界抖动
     */
    EGateDecision decide(float f32Score, bool bHasNewUtt) const {
        EGateDecision enRet = EGateDecision::NAWA_GATE_IGNORE;
        float f32Exit = m_stCfg.m_f32ExitThreshold;
        bool bAbove = false;

        do {
            f32Exit = std::min(f32Exit, m_stCfg.m_f32Threshold);
            // 已在关注态时用更低阈值维持，否则用主阈值进入
            bAbove = (true == m_bAttending) ? (f32Score >= f32Exit)
                                            : (f32Score >= m_stCfg.m_f32Threshold);
            if (false == bAbove) {
                break;
            }
            // 有可提交内容才升级为 RESPOND
            enRet = (true == bHasNewUtt) ? EGateDecision::NAWA_GATE_RESPOND
                                         : EGateDecision::NAWA_GATE_ATTEND;
        } while (0);

        return enRet;
    }

    /**
     * @fn scoreVad
     * @brief 语音持续时长分量
     * @param[in] f32VadMs 持续毫秒
     * @return 0~1
     */
    float scoreVad(float f32VadMs) const {
        float f32Ret = 0.0F;
        float f32Full = (m_stCfg.m_f32VadMsFull > 1.0F) ? m_stCfg.m_f32VadMsFull : 800.0F;

        f32Ret = std::min(1.0F, std::max(0.0F, f32VadMs) / f32Full);
        return f32Ret;
    }

    /**
     * @fn scoreName
     * @brief 唤醒词分量
     * @param[in] sText 文本
     * @return 0 或 1
     */
    float scoreName(const std::string& sText) const {
        float f32Ret = 0.0F;

        f32Ret = (true == hitWakeName(sText, m_stCfg.m_vecWakeNames)) ? 1.0F : 0.0F;
        return f32Ret;
    }

    /**
     * @fn scoreFace
     * @brief 人脸与视线分量
     * @param[in] bVisible 是否可见人脸
     * @param[in] sGaze 视线方向
     * @return 0~1
     */
    float scoreFace(bool bVisible, const std::string& sGaze) const {
        float f32Ret = 0.0F;

        if (false == bVisible) {
            return f32Ret;
        }
        if ("camera" == sGaze) {
            f32Ret = 1.0F;
        } else if ("screen" == sGaze) {
            f32Ret = 0.6F;
        } else if ("away" == sGaze) {
            f32Ret = 0.2F;
        } else {
            f32Ret = 0.3F;  // unknown
        }
        return f32Ret;
    }

    /**
     * @fn scoreEmotionJump
     * @brief 情绪跳变分量（用标签变化近似）
     * @param[in] sLabel 当前标签
     * @return 0~1
     */
    float scoreEmotionJump(const std::string& sLabel) const {
        float f32Ret = 0.0F;

        do {
            if (true == sLabel.empty() || true == m_sLastEmotion.empty()) {
                break;
            }
            if (sLabel == m_sLastEmotion) {
                break;
            }
            // 从平静跳到高唤醒 → 满分；其余变化按半程处理
            if ("neutral" == m_sLastEmotion && true == isArousalLabel(sLabel)) {
                f32Ret = 1.0F;
            } else {
                f32Ret = 0.5F;
            }
        } while (0);

        return f32Ret;
    }

    /**
     * @fn scoreConversation
     * @brief 会话延续分量（线性衰减）
     * @param[in] s64SinceTurnEndMs 距上次回合结束毫秒；负值表示还没打过回合
     * @return 0~1
     */
    float scoreConversation(int64_t s64SinceTurnEndMs) const {
        float f32Ret = 0.0F;
        int64_t s64Window = static_cast<int64_t>(std::max(1, m_stCfg.m_s32ConversationWindowMs));

        do {
            if (0 > s64SinceTurnEndMs || s64SinceTurnEndMs >= s64Window) {
                break;
            }
            f32Ret = 1.0F - static_cast<float>(s64SinceTurnEndMs) / static_cast<float>(s64Window);
        } while (0);

        return f32Ret;
    }

    /**
     * @fn rememberLabel
     * @brief 记住本次情绪标签
     * @param[in] sLabel 标签
     * @return 无
     */
    void rememberLabel(const std::string& sLabel) {
        if (false == sLabel.empty()) {
            m_sLastEmotion = sLabel;
        }
        return;
    }

    AttentionConfig m_stCfg;
    GateResult m_stLast;
    std::string m_sLastEmotion;
    uint64_t m_u64ConsumedSeq = 0;
    int64_t m_s64LastTurnEndMs = 0;
    bool m_bAttending = false;
};

}  // namespace

/**
 * @fn createAttentionGate
 * @brief 创建门控实例
 * @param[in] stCfg 门控配置
 * @return 实例
 */
std::unique_ptr<IAttentionGate> createAttentionGate(const AttentionConfig& stCfg) {
    std::unique_ptr<IAttentionGate> upRet;

    upRet = std::make_unique<AttentionGateImpl>(stCfg);
    return upRet;
}

/**
 * @fn gateDecisionName
 * @brief 决策转文本名
 * @param[in] enDecision 决策
 * @return 文本名
 */
const char* gateDecisionName(EGateDecision enDecision) {
    const char* pRet = "ignore";

    if (EGateDecision::NAWA_GATE_ATTEND == enDecision) {
        pRet = "attend";
    } else if (EGateDecision::NAWA_GATE_RESPOND == enDecision) {
        pRet = "respond";
    }
    return pRet;
}

}  // namespace nawa
// [AI-END]
