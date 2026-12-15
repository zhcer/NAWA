/**
 * @file sentence_split.h
 * @brief 播报分句：把回复文本切成适合逐句合成的片段
 * @date 2026-12-18
 * @details 逐句合成/播报是打断粒度与首包延迟的共同基础，故抽成公共工具
 */
#pragma once

#include <string>
#include <vector>

namespace nawa {

/**
 * @fn splitSpeechSentences
 * @brief 按标点把文本切成适合逐句播报的片段
 * @param[in] sText UTF-8 文本
 * @return 分句结果（保持原顺序，不丢字符）
 * @details 句末标点必断；句中停顿标点在片段够长后断；无标点超长句强制断
 */
std::vector<std::string> splitSpeechSentences(const std::string& sText);

/**
 * @fn countCodepoints
 * @brief 统计 UTF-8 文本的码点数
 * @param[in] sText UTF-8 文本
 * @return 码点数
 */
size_t countCodepoints(const std::string& sText);

}  // namespace nawa
// [AI-END]
