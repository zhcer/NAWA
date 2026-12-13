/**
 * @file speech_echo.h
 * @brief 判别识别文本是「自己的回声」还是「用户的插话」
 * @date 2026-12-13
 * @details 无 AEC 时，播报期间麦克风会同时收到扬声器输出与用户说话。
 *          只能靠内容判别：与正在播报的文本高度相似 -> 回声；否则 -> 用户插话。
 */
#pragma once

#include <cstddef>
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

/**
 * @fn novelContentRatio
 * @brief 识别文本中「不属于播报内容」的字符占比（0~1）
 * @param[in] sAsrText 识别文本
 * @param[in] sSpokenText 播报文本
 * @return 新增内容占比
 * @details 半双工下用户插话会与 TTS 输出落在同一个 VAD 段，ASR 把两者拼成一句。
 *          仅看整体相似度会把用户的话一起丢掉，因此需要知道
 *          「有多少内容是我没说过的」。
 */
float novelContentRatio(const std::string& sAsrText, const std::string& sSpokenText);

/**
 * @fn looksLikePureSelfEcho
 * @brief 判断是否为「纯回声」（既相似又没有新增内容）
 * @param[in] sAsrText 识别文本
 * @param[in] sSpokenText 播报文本
 * @param[in] f32EchoThreshold 相似度阈值
 * @param[in] f32NovelThreshold 新增内容占比上限；超过即认为含用户插话
 * @return true 纯回声，可安全丢弃
 * @details 与 looksLikeSelfEcho 的区别：这里要求「相似 且 几乎无新增内容」。
 *          半双工下用户插话会与 TTS 输出混在同一段，只看相似度会误杀。
 */
bool looksLikePureSelfEcho(const std::string& sAsrText, const std::string& sSpokenText,
                           float f32EchoThreshold = 0.55F,
                           float f32NovelThreshold = 0.25F);

/**
 * @fn extractNovelContent
 * @brief 从「回声 + 插话」的混合识别文本中剥离出用户新增的部分
 * @param[in] sAsrText 识别文本
 * @param[in] sSpokenText 播报文本
 * @return 用户新增内容；无法提取时返回原文
 * @details 用码点级最长公共子序列对齐，把与播报内容对齐上的字符丢弃。
 *          若无对齐（或剥完剩不下什么），说明整段都是用户说的话，返回原文。
 */
std::string extractNovelContent(const std::string& sAsrText,
                                const std::string& sSpokenText);

/**
 * @fn countContentCodepoints
 * @brief 统计有实义的码点数（剔除 ASCII 与中文标点、空白）
 * @param[in] sText UTF-8 文本
 * @return 有效码点数
 * @details 用于判断「剥掉回声后还剩多少真正的话」：
 *          ASR 对自己的播放会幻觉出通顺短句，剥离后往往只剩 2~4 个字的碎片，
 *          这类碎片绝不能当成用户输入提交，否则会引发自言自语的正反馈。
 */
size_t countContentCodepoints(const std::string& sText);

/**
 * @fn isBargeCommand
 * @brief 是否命中打断指令白名单（"停"、"别说了" 等）
 * @param[in] sText 识别文本
 * @return true 命中
 * @details 指令通常只有 1~3 个字，必须能在「碎片过滤」里豁免，
 *          否则用户喊"停"也停不下来。
 */
bool isBargeCommand(const std::string& sText);

}  // namespace nawa
// [AI-END]
