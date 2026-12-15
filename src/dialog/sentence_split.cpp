/**
 * @file sentence_split.cpp
 * @brief 播报分句实现
 * @date 2026-12-18
 * @details 句末标点必断 / 逗号类在够长后断 / 无标点超长强制断
 */
// [AI-BEGIN]
#include "nawa/dialog/sentence_split.h"

#include <cstddef>

namespace nawa {
namespace {

/// 单句码点数达到该值后遇到逗号即断句（约 2~3 秒播报量）
constexpr size_t kChunkSoftChars = 16;
/// 没有任何标点时强制断句的码点数上限（约 5 秒播报量）
constexpr size_t kChunkHardChars = 32;

/**
 * @fn isHardBreak
 * @brief 是否为句末标点
 * @param[in] sCp 单个 UTF-8 码点
 * @return true 句末标点
 */
bool isHardBreak(const std::string& sCp) {
    bool bRet = false;

    if ("。" == sCp || "！" == sCp || "？" == sCp || "!" == sCp || "?" == sCp ||
        "；" == sCp || ";" == sCp || "\n" == sCp) {
        bRet = true;
    }
    return bRet;
}

/**
 * @fn isSoftBreak
 * @brief 是否为句中停顿标点
 * @param[in] sCp 单个 UTF-8 码点
 * @return true 句中停顿标点
 */
bool isSoftBreak(const std::string& sCp) {
    bool bRet = false;

    if ("，" == sCp || "," == sCp || "、" == sCp || "：" == sCp || ":" == sCp) {
        bRet = true;
    }
    return bRet;
}

/**
 * @fn cpLength
 * @brief 由首字节推断 UTF-8 码点字节数
 * @param[in] u8Byte 首字节
 * @return 字节数（1~4）
 */
size_t cpLength(unsigned char u8Byte) {
    size_t szRet = 1;

    if (0xF0 == (u8Byte & 0xF8)) {
        szRet = 4;
    } else if (0xE0 == (u8Byte & 0xF0)) {
        szRet = 3;
    } else if (0xC0 == (u8Byte & 0xE0)) {
        szRet = 2;
    }
    return szRet;
}

}  // namespace

/**
 * @fn splitSpeechSentences
 * @brief 按标点把文本切成适合逐句播报的片段
 * @param[in] sText UTF-8 文本
 * @return 分句结果（保持原顺序，不丢字符）
 */
std::vector<std::string> splitSpeechSentences(const std::string& sText) {
    std::vector<std::string> vecRet;
    std::string sCur;
    std::string sCp;
    size_t szIdx = 0;
    size_t szLen = 1;
    size_t szCurChars = 0;

    while (szIdx < sText.size()) {
        szLen = cpLength(static_cast<unsigned char>(sText[szIdx]));
        if (szIdx + szLen > sText.size()) {
            break;
        }
        sCp = sText.substr(szIdx, szLen);
        szIdx += szLen;
        sCur += sCp;
        ++szCurChars;
        if (true == isHardBreak(sCp)) {
            vecRet.push_back(sCur);
            sCur.clear();
            szCurChars = 0;
        } else if ((true == isSoftBreak(sCp) && kChunkSoftChars <= szCurChars) ||
                   kChunkHardChars <= szCurChars) {
            vecRet.push_back(sCur);
            sCur.clear();
            szCurChars = 0;
        }
    }
    if (false == sCur.empty()) {
        vecRet.push_back(sCur);
    }
    return vecRet;
}

/**
 * @fn countCodepoints
 * @brief 统计 UTF-8 文本的码点数
 * @param[in] sText UTF-8 文本
 * @return 码点数
 */
size_t countCodepoints(const std::string& sText) {
    size_t szRet = 0;
    size_t szIdx = 0;
    size_t szLen = 0;

    while (szIdx < sText.size()) {
        szLen = cpLength(static_cast<unsigned char>(sText[szIdx]));
        if (szIdx + szLen > sText.size()) {
            break;
        }
        szIdx += szLen;
        ++szRet;
    }
    return szRet;
}

}  // namespace nawa
// [AI-END]
