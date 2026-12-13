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
#include <cstdint>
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
 * @fn splitCodepoints
 * @brief 按 UTF-8 码点切分字符串
 * @param[in] sText 文本
 * @return 码点序列
 */
std::vector<std::string> splitCodepoints(const std::string& sText) {
    std::vector<std::string> vecRet;
    size_t szIdx = 0;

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
        vecRet.push_back(sText.substr(szIdx, szLen));
        szIdx += szLen;
    }
    return vecRet;
}

/**
 * @fn bigrams
 * @brief 提取字符二元组集合
 * @param[in] sText 已归一化文本
 * @return 二元组集合
 */
std::set<std::string> bigrams(const std::string& sText) {
    std::set<std::string> setRet;
    std::vector<std::string> vecChars = splitCodepoints(sText);
    size_t szIdx = 0;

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

/**
 * @fn decodeCodepoint
 * @brief 把单个 UTF-8 码点解码成 Unicode 码位
 * @param[in] sCp 单个 UTF-8 码点
 * @return 码位
 */
uint32_t decodeCodepoint(const std::string& sCp) {
    uint32_t u32Ret = 0;
    size_t szIdx = 0;

    if (true == sCp.empty()) {
        return 0;
    }
    if (1 == sCp.size()) {
        return static_cast<uint32_t>(static_cast<unsigned char>(sCp[0]));
    }
    u32Ret = static_cast<uint32_t>(static_cast<unsigned char>(sCp[0]) &
                                   (0xFFU >> (sCp.size() + 1)));
    for (szIdx = 1; szIdx < sCp.size(); ++szIdx) {
        u32Ret = (u32Ret << 6) |
                 (static_cast<uint32_t>(static_cast<unsigned char>(sCp[szIdx])) & 0x3FU);
    }
    return u32Ret;
}

/**
 * @fn isPunctuationCodepoint
 * @brief 判断码点是否为标点/空白（含中文全角标点）
 * @param[in] sCp 单个 UTF-8 码点
 * @return true 标点或空白
 */
bool isPunctuationCodepoint(const std::string& sCp) {
    bool bRet = false;
    uint32_t u32Code = decodeCodepoint(sCp);

    if (0x80U > u32Code) {
        bRet = (0 != std::isspace(static_cast<int>(u32Code))) ||
               (0 != std::ispunct(static_cast<int>(u32Code)));
    } else if ((0x2000U <= u32Code && 0x206FU >= u32Code) ||
               (0x3000U <= u32Code && 0x303FU >= u32Code) ||
               (0xFE10U <= u32Code && 0xFE1FU >= u32Code) ||
               (0xFE30U <= u32Code && 0xFE6FU >= u32Code) ||
               (0xFF01U <= u32Code && 0xFF65U >= u32Code) || 0x00B7U == u32Code) {
        bRet = true;
    }
    return bRet;
}

/**
 * @fn normalizeCodepoint
 * @brief 单个码点的归一化形式；标点/空白返回空串
 * @param[in] sCp 单个 UTF-8 码点
 * @return 归一化文本
 */
std::string normalizeCodepoint(const std::string& sCp) {
    std::string sRet;

    if (true == isPunctuationCodepoint(sCp)) {
        return sRet;
    }
    if (1 == sCp.size()) {
        sRet += static_cast<char>(std::tolower(static_cast<unsigned char>(sCp[0])));
    } else {
        sRet = sCp;
    }
    return sRet;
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
 * @fn novelContentRatio
 * @brief 识别文本中「不属于播报内容」的字符占比（0~1）
 * @param[in] sAsrText 识别文本
 * @param[in] sSpokenText 播报文本
 * @return 新增内容占比
 * @details 半双工下用户插话会与 TTS 输出落在同一个 VAD 段，
 *          ASR 把两者拼成一句。仅看整体相似度会把用户的话一起丢掉，
 *          因此需要知道「有多少内容是说我没说过的」。
 */
float novelContentRatio(const std::string& sAsrText, const std::string& sSpokenText) {
    float f32Ret = 0.0F;
    std::vector<std::string> vecAsr =
        splitCodepoints(normalizeForEchoCompare(sAsrText));
    std::vector<std::string> vecSpoken =
        splitCodepoints(normalizeForEchoCompare(sSpokenText));
    std::multiset<std::string> setSpoken(vecSpoken.begin(), vecSpoken.end());
    size_t szNovel = 0;

    do {
        if (true == vecAsr.empty()) {
            break;
        }
        if (true == vecSpoken.empty()) {
            f32Ret = 1.0F;
            break;
        }
        for (const std::string& sChar : vecAsr) {
            std::multiset<std::string>::iterator itFound = setSpoken.find(sChar);

            if (setSpoken.end() != itFound) {
                setSpoken.erase(itFound);  // 消耗式匹配，重复字符也能正确计数
            } else {
                ++szNovel;
            }
        }
        f32Ret = static_cast<float>(szNovel) / static_cast<float>(vecAsr.size());
    } while (0);

    return f32Ret;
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

/**
 * @fn looksLikePureSelfEcho
 * @brief 判断是否为「纯回声」
 * @param[in] sAsrText 识别文本
 * @param[in] sSpokenText 播报文本
 * @param[in] f32EchoThreshold 相似度阈值
 * @param[in] f32NovelThreshold 新增内容占比上限
 * @return true 纯回声
 */
bool looksLikePureSelfEcho(const std::string& sAsrText, const std::string& sSpokenText,
                           float f32EchoThreshold, float f32NovelThreshold) {
    bool bRet = false;

    do {
        if (true == sAsrText.empty() || true == sSpokenText.empty()) {
            break;
        }
        // 相似度不够 -> 不是回声（可能是纯插话）
        if (textSimilarity(sAsrText, sSpokenText) < f32EchoThreshold) {
            break;
        }
        // 相似但含较多新增内容 -> 是"回声 + 用户插话"的混合段，不能丢
        if (novelContentRatio(sAsrText, sSpokenText) > f32NovelThreshold) {
            break;
        }
        bRet = true;
    } while (0);

    return bRet;
}

/**
 * @fn extractNovelContent
 * @brief 从「回声 + 插话」混合段中剥离出用户新增内容
 * @param[in] sAsrText 识别文本
 * @param[in] sSpokenText 播报文本
 * @return 用户新增内容；无法对齐时返回原文
 */
std::string extractNovelContent(const std::string& sAsrText,
                                const std::string& sSpokenText) {
    std::string sRet = sAsrText;
    std::vector<std::string> vecAsr;         // 原文码点
    std::vector<std::string> vecAsrNorm;     // 各码点归一化；空串表示标点/空白
    std::vector<std::string> vecSpokenNorm;  // 播报文本的有效码点
    std::vector<std::string> vecAsrChar;     // 有效码点的归一化字符
    std::vector<std::vector<uint16_t> > vecDp;
    std::vector<unsigned char> vecMatched;
    std::string sBuilt;
    size_t szA = 0;
    size_t szB = 0;
    size_t szIdxA = 0;
    size_t szIdxB = 0;
    size_t szValid = 0;
    size_t szKept = 0;
    size_t szDropped = 0;
    size_t szI = 0;

    do {
        if (true == sAsrText.empty() || true == sSpokenText.empty()) {
            break;
        }
        vecAsr = splitCodepoints(sAsrText);
        for (const std::string& sCp : vecAsr) {
            std::string sNorm = normalizeCodepoint(sCp);

            vecAsrNorm.push_back(sNorm);
            if (false == sNorm.empty()) {
                vecAsrChar.push_back(sNorm);
            }
        }
        for (const std::string& sCp : splitCodepoints(sSpokenText)) {
            std::string sNorm = normalizeCodepoint(sCp);

            if (false == sNorm.empty()) {
                vecSpokenNorm.push_back(sNorm);
            }
        }
        szA = vecAsrChar.size();
        szB = vecSpokenNorm.size();
        if (0 == szA || 0 == szB) {
            break;
        }
        // 码点级最长公共子序列：对齐上的部分视为回声
        vecDp.assign(szA + 1, std::vector<uint16_t>(szB + 1, 0));
        for (szIdxA = 1; szIdxA <= szA; ++szIdxA) {
            for (szIdxB = 1; szIdxB <= szB; ++szIdxB) {
                if (vecAsrChar[szIdxA - 1] == vecSpokenNorm[szIdxB - 1]) {
                    vecDp[szIdxA][szIdxB] = static_cast<uint16_t>(vecDp[szIdxA - 1][szIdxB - 1] + 1);
                } else {
                    vecDp[szIdxA][szIdxB] =
                        std::max(vecDp[szIdxA - 1][szIdxB], vecDp[szIdxA][szIdxB - 1]);
                }
            }
        }
        vecMatched.assign(szA, 0);
        szIdxA = szA;
        szIdxB = szB;
        while (0 < szIdxA && 0 < szIdxB) {
            if (vecAsrChar[szIdxA - 1] == vecSpokenNorm[szIdxB - 1]) {
                vecMatched[szIdxA - 1] = 1;
                --szIdxA;
                --szIdxB;
            } else if (vecDp[szIdxA - 1][szIdxB] >= vecDp[szIdxA][szIdxB - 1]) {
                --szIdxA;
            } else {
                --szIdxB;
            }
        }
        for (szI = 0; szI < vecAsr.size(); ++szI) {
            if (true == vecAsrNorm[szI].empty()) {
                continue;  // 标点与空白一并丢弃，重建后语句仍可读
            }
            if (0 == vecMatched[szValid]) {
                sBuilt += vecAsr[szI];
                ++szKept;
            } else {
                ++szDropped;
            }
            ++szValid;
        }
        // 一个字都没对上：整段都是用户说的话，原样返回
        if (0 == szDropped) {
            break;
        }
        // 全被剥掉时 sBuilt 为空，调用方按纯回声处理
        sRet = sBuilt;
    } while (0);

    return sRet;
}

/**
 * @fn countContentCodepoints
 * @brief 统计有实义的码点数
 * @param[in] sText UTF-8 文本
 * @return 有效码点数
 */
size_t countContentCodepoints(const std::string& sText) {
    size_t szRet = 0;

    for (const std::string& sCp : splitCodepoints(sText)) {
        if (false == normalizeCodepoint(sCp).empty()) {
            ++szRet;
        }
    }
    return szRet;
}

/**
 * @fn isBargeCommand
 * @brief 是否命中打断指令白名单
 * @param[in] sText 识别文本
 * @return true 命中
 * @details 只做「归一化后以关键词开头/结尾」的宽松匹配，
 *          避免 ASR 把"停止"识别成"停止先别说话"时失效。
 */
bool isBargeCommand(const std::string& sText) {
    bool bRet = false;
    static const char* const kCommands[] = {"停止", "停下", "停下", "停", "闭嘴",
                                            "别说了", "别说", "安静", "打住", "别出声",
                                            "等一下", "等等", "先别说"};
    std::string sNorm = normalizeForEchoCompare(sText);
    size_t szIdx = 0;

    do {
        if (true == sNorm.empty()) {
            break;
        }
        for (szIdx = 0; szIdx < sizeof(kCommands) / sizeof(kCommands[0]); ++szIdx) {
            std::string sCmd = normalizeForEchoCompare(kCommands[szIdx]);

            if (true == sCmd.empty()) {
                continue;
            }
            if (0 == sNorm.find(sCmd) || std::string::npos != sNorm.find(sCmd)) {
                bRet = true;
                break;
            }
        }
    } while (0);

    return bRet;
}

}  // namespace nawa
// [AI-END]