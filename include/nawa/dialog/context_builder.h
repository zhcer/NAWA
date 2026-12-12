/**
 * @file context_builder.h
 * @brief 把人物状态快照渲染为固定模板的状态块（供 LLM 的 system 消息使用）
 * @date 2026-12-13
 * @details 输出必须逐字节稳定：固定字段顺序、相对时间、未知字段集中到 missing
 */
#pragma once

#include <cstdint>
#include <string>

#include "nawa/state/person_snapshot.h"

namespace nawa {

/**
 * @struct ContextBuildConfig
 * @brief 渲染配置
 */
struct ContextBuildConfig {
    int32_t m_s32BudgetTokens = 250;   ///< 预算，按 1 token ≈ 3 字节折算
    int64_t m_s64SnapshotMaxAgeMs = 2000;
};

/**
 * @fn renderPersonStateBlock
 * @brief 渲染【人物状态 vN】状态块
 * @param[in] stSnap 状态快照
 * @param[in] s64NowMs 当前时刻（用于计算相对时间）
 * @param[in] stCfg 渲染配置
 * @return 状态块文本（多行：首行标题 + 一行 JSON）
 */
std::string renderPersonStateBlock(const PersonSnapshot& stSnap, int64_t s64NowMs,
                                   const ContextBuildConfig& stCfg);

/**
 * @fn renderPersonStateJson
 * @brief 只渲染状态 JSON 行（不含标题）
 * @param[in] stSnap 状态快照
 * @param[in] s64NowMs 当前时刻
 * @param[in] s32BudgetTokens token 预算
 * @return 单行 JSON
 */
std::string renderPersonStateJson(const PersonSnapshot& stSnap, int64_t s64NowMs,
                                  int32_t s32BudgetTokens);

}  // namespace nawa
// [AI-END]
