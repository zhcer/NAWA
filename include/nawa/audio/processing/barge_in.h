/**
 * @file barge_in.h
 * @brief 双讲打断状态机（纯逻辑，时钟注入，动作按播放代次失效）
 * @date 2026-12-20
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "nawa/config/config.h"

namespace nawa {

/// 打断状态
enum class EBargeState { IDLE, LISTENING, CANDIDATE, DUCKED };
/// 打断动作
enum class EBargeActionKind { NONE, DUCK, RESTORE, STOP };
/// 一次判定的输入
struct BargeInInput {
    int64_t m_s64NowMs = 0;
    uint64_t m_u64Generation = 0;
    bool m_bPlaybackActive = false;
    bool m_bNearEndEvidence = false;  ///< 净后近端证据（参考无法解释）
    bool m_bKeywordHit = false;       ///< 严格模式 KWS/声纹已通过
};
/// 动作（同一 tick 可先 duck 再 stop）
struct BargeInAction {
    EBargeActionKind m_enKind = EBargeActionKind::NONE;
    float m_f32GainDb = 0.0F;
    int32_t m_s32RampMs = 0;
    std::string m_sReason;
};

/**
 * @fn hasNearEndEvidence
 * @brief 近端证据判定：绝对电平 + 相对参考的比例，避免残余回声/噪声触发停播
 * @param[in] d64OutRms 处理后近端 RMS
 * @param[in] d64RefRms 当前参考 RMS
 * @param[in] bPlaybackActive 当前是否在播报
 * @param[in] bRefValid 当前参考是否有效
 * @return true 达到近端证据门槛
 */
bool hasNearEndEvidence(double d64OutRms, double d64RefRms, bool bPlaybackActive, bool bRefValid);

/**
 * @class BargeInController
 * @brief 播报中 → 候选 → duck → 确认停止/超时或误触发恢复；旧代次事件丢弃
 */
class BargeInController {
public:
    /**
     * @fn configure
     * @brief 配置并复位
     * @param[in] stCfg 打断参数
     * @param[in] bRequireKeyword 严格模式需关键词（及声纹）确认
     * @return 无
     */
    void configure(const AudioBargeInConfig& stCfg, bool bRequireKeyword);
    /// 复位
    void reset();
    /**
     * @fn update
     * @brief 推进一拍并产出动作
     * @param[in] stIn 输入
     * @param[out] vecOut 追加动作
     * @return 无
     */
    void update(const BargeInInput& stIn, std::vector<BargeInAction>& vecOut);
    /// 当前状态
    EBargeState state() const { return m_enState; }
    /// 状态名（用于快照）
    const char* stateName() const;
    /// 当前 duck 增益（dB）
    float gainDb() const { return m_f32GainDb; }
    /// 当前播放代次
    uint64_t generation() const { return m_u64Generation; }
    /// 是否启用
    bool enabled() const { return m_stCfg.m_bEnabled; }

private:
    AudioBargeInConfig m_stCfg;
    bool m_bRequireKeyword = true;
    EBargeState m_enState = EBargeState::IDLE;
    uint64_t m_u64Generation = 0;
    int64_t m_s64CandidateStartMs = 0;
    int64_t m_s64DuckStartMs = 0;
    float m_f32GainDb = 0.0F;
    bool m_bStopSent = false;
};

}  // namespace nawa
