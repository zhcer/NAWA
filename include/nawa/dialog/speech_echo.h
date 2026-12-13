/**
 * @file speech_echo.h
 * @brief 判别识别文本是「自己的回声」还是「用户的插话」
 * @date 2026-12-13
 * @details 无 AEC 时，播报期间麦克风会同时收到扬声器输出与用户说话。
 *          只能靠内容判别：与正在播报的文本高度相似 -> 回声；否则 -> 用户插话。
 */
#pragma once

#include <string>

namespace nawa {

/**
 * @fn normalizeForEchoCompare
 * @brief 归一化：去掉标点/空白并转小写，便于相似度比较
 * @param[in] sText 原文
 * @return 归一化文本
 */
std::string normalizeForEchoCompare(const std::string& sText);

/**
 * @fn textSimilarity
 * @brief 两段文本的相似度（0~1）
 * @param[in] sA 文本 A（通常是识别结果）
 * @param[in] sB 文本 B（通常是播报文本）
 * @return 相似度
 * @details 取字符二元组集合的 Jaccard 与长度比中的较大者：
 *          前者容忍同音误识（"那瓦" vs "nawa" 仍共享部分字），
 *          后者覆盖识别结果只是播报文本一小段的情况。
 */
float textSimilarity(const std::string& sA, const std::string& sB);

/**
 * @fn looksLikeSelfEcho
 * @brief 判断识别文本是否更像自己的回声
 * @param[in] sAsrText 识别文本
 * @param[in] sSpokenText 正在/刚播报的文本
 * @param[in] f32Threshold 判定为回声的相似度阈值
 * @return true 判定为回声
 */
bool looksLikeSelfEcho(const std::string& sAsrText, const std::string& sSpokenText,
                       float f32Threshold = 0.55F);

}  // namespace nawa
// [AI-END]
