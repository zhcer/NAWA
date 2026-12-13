/**
 * @file speech_echo.cpp
 * @brief 回声 / 插话判别实现：字符二元组 Jaccard + 长度比
 * @date 2026-12-13
 * @details 中英文混排都按 UTF-8 字节切分，对中文（3 字节）与英文（1 字节）
 *          的二元组统计同样有效，且不依赖分词。
 */
// [AI-BEGIN]
#include "nawa/dialog/speech_echo.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <string>
#include <vector>

namespace nawa {
namespace {

/// 判定为标点/空白而剔除的 ASCII 字符
bool isPunctuation(unsigned char u8Char) {
    bool bRet = false;

    if (std::isspace(u8Char)) {
        bRet = true;
    } else if (0x80 > u8Char) {
        // ASCII 标点：!"#$%&'()*+,-./:;<=>?@[\]^_`{|}~
        if (0 != std::ispunct(u8Char)) {
            bRet = true;
        }
    } else {
        // UTF-8 中文标点：。，！？；：、“”‘’（）《》…
        // 按字节识别不现实，交给二元组统计自然稀释
    }
    return bRet;
}

/**
 * @fn bigrams
 * @brief 提取字符二元组集合（按 UTF-8 码点切分）
 * @param[in] sText 已归一化文本
 * @return 二元组集合
 */
std::set<std::string> bigrams(const std::string& sText) {
    std::set<std::string> setRet;
    std::vector<std::string> vecChars;
    size_t szIdx = 0;

    // 先按 UTF-8 首字节切出码点字符串
    while (szIdx < sText.size()) {
        unsigned char u8Byte = static_cast<unsigned char>(sText[szIdx]);
        size_t szLen = 1;

        if (0xF0 == (u8Byte & 0xF8)) {
            szLen = 4;
        } else if (0xE0 == (u8Byte & 0xF0)) {
            szLen = 3;
        } else if (0xC0 == (u8Byte & 0xE0)) {
            szLen = 2;
        }
        if (szIdx + szLen > sText.size()) {
            break;
        }
        vecChars.push_back(sText.substr(szIdx, szLen));
        szIdx += szLen;
    }
    for (szIdx = 0; szIdx + 1 < vecChars.size(); ++szIdx) {
        setRet.insert(vecChars[szIdx] + vecChars[szIdx + 1]);
    }
    // 单字文本退化为字符集合，避免空集
    if (true == setRet.empty()) {
        for (const std::string& sChar : vecChars) {
            setRet.insert(sChar);
        }
    }
    return setRet;
}

}  // namespace

/**
 * @fn normalizeForEchoCompare
 * @brief 归一化：去掉 ASCII 标点/空白并转小写
 * @param[in] sText 原文
 * @return 归一化文本
 */
std::string normalizeForEchoCompare(const std::string& sText) {
    std::string sRet;

    sRet.reserve(sText.size());
    for (char chCur : sText) {
        unsigned char u8Byte = static_cast<unsigned char>(chCur);

        if (true == isPunctuation(u8Byte)) {
            continue;
        }
        sRet += static_cast<char>(std::tolower(u8Byte));
    }
    return sRet;
}

/**
 * @fn textSimilarity
 * @brief 两段文本的相似度（0~1）
 * @param[in] sA 文本 A
 * @param[in] sB 文本 B
 * @return 相似度
 * @details 用「较短文本在较长文本中的覆盖率」而非 Jaccard：
 *          辨识结果常常只是播报文本的一小段，Jaccard 会被长文本稀释。
 *          同时要求较短文本至少有 2 个二元组，避免「嗯」这类单字噪声误判。
 */
float textSimilarity(const std::string& sA, const std::string& sB) {
    float f32Ret = 0.0F;
    std::string sNormA = normalizeForEchoCompare(sA);
    std::string sNormB = normalizeForEchoCompare(sB);
    std::set<std::string> setA;
    std::set<std::string> setB;
    const std::set<std::string>* pSmall = nullptr;
    const std::set<std::string>* pLarge = nullptr;
    size_t szInter = 0;
    size_t szUnion = 0;
    float f32Cover = 0.0F;
    float f32Jaccard = 0.0F;

    do {
        if (true == sNormA.empty() || true == sNormB.empty()) {
            break;
        }
        if (sNormA == sNormB) {
            f32Ret = 1.0F;
            break;
        }
        setA = bigrams(sNormA);
        setB = bigrams(sNormB);
        if (true == setA.empty() || true == setB.empty()) {
            break;
        }
        pSmall = (setA.size() <= setB.size()) ? &setA : &setB;
        pLarge = (setA.size() <= setB.size()) ? &setB : &setA;
        // 太短的文本（< 2 个二元组，约 3 个字以内）不足以判定，交给门控决定
        if (2 > pSmall->size()) {
            break;
        }
        for (const std::string& sItem : *pSmall) {
            if (pLarge->end() != pLarge->find(sItem)) {
                ++szInter;
            }
        }
        if (0 == szInter) {
            // 完全无重叠：内容无关，不是回声
            break;
        }
        f32Cover = static_cast<float>(szInter) / static_cast<float>(pSmall->size());
        szUnion = setA.size() + setB.size() - szInter;
        if (0 < szUnion) {
            f32Jaccard = static_cast<float>(szInter) / static_cast<float>(szUnion);
        }
        f32Ret = std::max(f32Cover, f32Jaccard);
    } while (0);

    return std::min(1.0F, std::max(0.0F, f32Ret));
}

/**
 * @fn looksLikeSelfEcho
 * @brief 判断识别文本是否更像自己的回声
 * @param[in] sAsrText 识别文本
 * @param[in] sSpokenText 正在/刚播报的文本
 * @param[in] f32Threshold 阈值
 * @return true 判定为回声
 */
bool looksLikeSelfEcho(const std::string& sAsrText, const std::string& sSpokenText,
                       float f32Threshold) {
    bool bRet = false;

    do {
        if (true == sAsrText.empty() || true == sSpokenText.empty()) {
            break;
        }
        bRet = (textSimilarity(sAsrText, sSpokenText) >= f32Threshold);
    } while (0);

    return bRet;
}

}  // namespace nawa
// [AI-END]
