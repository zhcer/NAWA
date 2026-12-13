/**
 * @file attention_gate.h
 * @brief 注意力门控：用加权打分决定「要不要响应这个用户」
 * @date 2026-12-13
 * @details score = Σ(wᵢ·sᵢ)；三态输出（忽略 / 关注 / 响应），带滞回与冷却。
 *          纯计算，无线程、无 IO，可在编排层泵线程直接调用。
 */
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "nawa/config/config.h"

namespace nawa {

/**
 * @enum EGateDecision
 * @brief 门控三态决策
 */
enum class EGateDecision : uint8_t {
    NAWA_GATE_IGNORE = 0,  ///< 与我无关，不理会
    NAWA_GATE_ATTEND,      ///< 值得关注，但还没有可提交的内容
    NAWA_GATE_RESPOND      ///< 分值够高且有新内容，可以提交回合
};

/**
 * @struct GateObservation
 * @brief 一次观测的原始信号（由感知层提供，不含任何状态表）
 */
struct GateObservation {
    int64_t m_s64NowMs = 0;
    float m_f32VadMs = 0.0F;      ///< 当前语音段已持续毫秒
    uint64_t m_u64UttSeq = 0;     ///< 新语音的单调序号；0 表示本帧无新语音
    std::string m_sUttText;       ///< 新语音文本（m_u64UttSeq != 0 时有效）
    bool m_bFaceVisible = false;
    std::string m_sGaze;          ///< camera / screen / away
    std::string m_sEmotion;       ///< 情绪标签
    bool m_bSelfTtsActive = false;
};

/**
 * @struct GateResult
 * @brief 门控输出（含分项，便于在调试台上解释「为什么不理你」）
 */
struct GateResult {
    EGateDecision m_enDecision = EGateDecision::NAWA_GATE_IGNORE;
    float m_f32Score = 0.0F;
    float m_f32Vad = 0.0F;
    float m_f32Name = 0.0F;
    float m_f32Face = 0.0F;
    float m_f32EmotionJump = 0.0F;
    float m_f32Conversation = 0.0F;
    float m_f32SelfTts = 0.0F;
};

/**
 * @class IAttentionGate
 * @brief 注意力门控
 */
class IAttentionGate {
public:
    /**
     * @fn ~IAttentionGate
     * @brief 析构函数
     * @return 无
     */
    virtual ~IAttentionGate() = default;

    /**
     * @fn configure
     * @brief 应用配置（可在运行期重新调用）
     * @param[in] stCfg 门控配置
     * @return 无
     */
    virtual void configure(const AttentionConfig& stCfg) = 0;

    /**
     * @fn evaluate
     * @brief 评估一次观测
     * @param[in] stObs 观测
     * @return 门控结果（含分项）
     * @details 只有返回 RESPOND 时才算消费掉 m_u64UttSeq，同一句不会重复触发
     */
    virtual GateResult evaluate(const GateObservation& stObs) = 0;

    /**
     * @fn onTurnFinished
     * @brief 通知一个回合已完成（启动冷却与会话延续计时）
     * @param[in] s64NowMs 完成时刻
     * @return 无
     */
    virtual void onTurnFinished(int64_t s64NowMs) = 0;

    /**
     * @fn last
     * @brief 取最近一次评估结果
     * @return 最近结果
     */
    virtual GateResult last() const = 0;

    /**
     * @fn reset
     * @brief 清空全部内部状态
     * @return 无
     */
    virtual void reset() = 0;
};

/**
 * @fn createAttentionGate
 * @brief 创建门控实例
 * @param[in] stCfg 门控配置
 * @return 实例
 */
std::unique_ptr<IAttentionGate> createAttentionGate(const AttentionConfig& stCfg);

/**
 * @fn gateDecisionName
 * @brief 决策转文本名
 * @param[in] enDecision 决策
 * @return 文本名
 */
const char* gateDecisionName(EGateDecision enDecision);

}  // namespace nawa
// [AI-END]
