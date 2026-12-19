/**
 * @file barge_in.cpp
 * @brief 双讲打断状态机实现
 * @date 2026-12-20
 */
// [AI-BEGIN]
#include "nawa/audio/processing/barge_in.h"

#include <algorithm>

namespace nawa {
namespace {

BargeInAction makeAction(EBargeActionKind enKind, float f32GainDb, int32_t s32RampMs,
                         const char* pReason) {
    BargeInAction stAct;

    stAct.m_enKind = enKind;
    stAct.m_f32GainDb = f32GainDb;
    stAct.m_s32RampMs = s32RampMs;
    stAct.m_sReason = pReason;
    return stAct;
}

}  // namespace

bool hasNearEndEvidence(double d64OutRms, double d64RefRms, bool bPlaybackActive, bool bRefValid) {
    bool bRet = false;

    if (true == bPlaybackActive && true == bRefValid && 0.02 <= d64OutRms) {
        if (0.001 >= d64RefRms) {
            bRet = true;
        } else if (d64OutRms >= 0.15 * d64RefRms) {
            bRet = true;
        }
    }
    return bRet;
}

void BargeInController::configure(const AudioBargeInConfig& stCfg, bool bRequireKeyword) {
    m_stCfg = stCfg;
    m_bRequireKeyword = bRequireKeyword;
    reset();
    return;
}

void BargeInController::reset() {
    m_enState = EBargeState::IDLE;
    m_u64Generation = 0;
    m_s64CandidateStartMs = 0;
    m_s64DuckStartMs = 0;
    m_f32GainDb = 0.0F;
    m_bStopSent = false;
    return;
}

const char* BargeInController::stateName() const {
    const char* pRet = "idle";

    if (EBargeState::LISTENING == m_enState) {
        pRet = "listening";
    } else if (EBargeState::CANDIDATE == m_enState) {
        pRet = "candidate";
    } else if (EBargeState::DUCKED == m_enState) {
        pRet = "ducked";
    }
    return pRet;
}

void BargeInController::update(const BargeInInput& stIn, std::vector<BargeInAction>& vecOut) {
    if (false == m_stCfg.m_bEnabled) {
        m_enState = EBargeState::IDLE;
        return;
    }
    // 代次切换：上一句的 duck 需要恢复，旧控制事件不作用到下一句
    if (stIn.m_u64Generation != m_u64Generation) {
        if (EBargeState::DUCKED == m_enState) {
            vecOut.push_back(makeAction(EBargeActionKind::RESTORE, 0.0F, m_stCfg.m_s32RestoreMs,
                                        "generation changed"));
        }
        m_u64Generation = stIn.m_u64Generation;
        m_enState = EBargeState::IDLE;
        m_s64CandidateStartMs = 0;
        m_s64DuckStartMs = 0;
        m_f32GainDb = 0.0F;
        m_bStopSent = false;
    }
    if (false == stIn.m_bPlaybackActive) {
        if (EBargeState::DUCKED == m_enState) {
            vecOut.push_back(makeAction(EBargeActionKind::RESTORE, 0.0F, m_stCfg.m_s32RestoreMs,
                                        "playback ended"));
        }
        m_enState = EBargeState::IDLE;
        m_s64CandidateStartMs = 0;
        m_s64DuckStartMs = 0;
        m_f32GainDb = 0.0F;
        m_bStopSent = false;
        return;
    }
    if (EBargeState::IDLE == m_enState) {
        m_enState = EBargeState::LISTENING;
    }
    switch (m_enState) {
        case EBargeState::LISTENING: {
            if (true == m_bRequireKeyword && true == stIn.m_bKeywordHit) {
                m_f32GainDb = static_cast<float>(m_stCfg.m_s32DuckDb);
                vecOut.push_back(makeAction(EBargeActionKind::DUCK, m_f32GainDb,
                                            std::min(120, m_stCfg.m_s32CandidateMs),
                                            "keyword detected"));
                vecOut.push_back(makeAction(EBargeActionKind::STOP, m_f32GainDb, 0, "keyword confirmed"));
                m_bStopSent = true;
                m_enState = EBargeState::DUCKED;
                m_s64DuckStartMs = stIn.m_s64NowMs;
            } else if (true == stIn.m_bNearEndEvidence) {
                m_enState = EBargeState::CANDIDATE;
                m_s64CandidateStartMs = stIn.m_s64NowMs;
            }
            break;
        }
        case EBargeState::CANDIDATE: {
            if (true == m_bRequireKeyword && true == stIn.m_bKeywordHit) {
                m_f32GainDb = static_cast<float>(m_stCfg.m_s32DuckDb);
                vecOut.push_back(makeAction(EBargeActionKind::DUCK, m_f32GainDb,
                                            std::min(120, m_stCfg.m_s32CandidateMs),
                                            "keyword detected"));
                vecOut.push_back(makeAction(EBargeActionKind::STOP, m_f32GainDb, 0, "keyword confirmed"));
                m_bStopSent = true;
                m_enState = EBargeState::DUCKED;
                m_s64DuckStartMs = stIn.m_s64NowMs;
            } else if (false == stIn.m_bNearEndEvidence) {
                m_enState = EBargeState::LISTENING;
            } else if (stIn.m_s64NowMs - m_s64CandidateStartMs >= m_stCfg.m_s32CandidateMs) {
                m_f32GainDb = static_cast<float>(m_stCfg.m_s32DuckDb);
                vecOut.push_back(makeAction(EBargeActionKind::DUCK, m_f32GainDb,
                                            std::min(120, m_stCfg.m_s32CandidateMs),
                                            "near-end sustained"));
                m_enState = EBargeState::DUCKED;
                m_s64DuckStartMs = stIn.m_s64NowMs;
                if (false == m_bRequireKeyword) {
                    vecOut.push_back(makeAction(EBargeActionKind::STOP, m_f32GainDb, 0,
                                                "near-end sustained (natural mode)"));
                    m_bStopSent = true;
                }
            }
            break;
        }
        case EBargeState::DUCKED: {
            if (true == m_bRequireKeyword && true == stIn.m_bKeywordHit) {
                if (false == m_bStopSent) {
                    vecOut.push_back(makeAction(EBargeActionKind::STOP, m_f32GainDb, 0,
                                                "keyword confirmed"));
                    m_bStopSent = true;
                }
            } else if (false == stIn.m_bNearEndEvidence) {
                vecOut.push_back(makeAction(EBargeActionKind::RESTORE, 0.0F, m_stCfg.m_s32RestoreMs,
                                            "evidence gone"));
                m_f32GainDb = 0.0F;
                m_bStopSent = false;
                m_enState = EBargeState::LISTENING;
            } else if (true == m_bRequireKeyword &&
                       stIn.m_s64NowMs - m_s64DuckStartMs >= m_stCfg.m_s32ConfirmTimeoutMs) {
                vecOut.push_back(makeAction(EBargeActionKind::RESTORE, 0.0F, m_stCfg.m_s32RestoreMs,
                                            "confirm timeout"));
                m_f32GainDb = 0.0F;
                m_bStopSent = false;
                m_enState = EBargeState::LISTENING;
            }
            break;
        }
        default:
            break;
    }
    return;
}

}  // namespace nawa
// [AI-END]
