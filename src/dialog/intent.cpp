/**
 * @file intent.cpp
 * @brief act 枚举与文本名的互转
 * @date 2026-12-13
 */
// [AI-BEGIN]
#include "nawa/dialog/intent.h"

namespace nawa {
namespace {

/// act 名称表，下标与 EIntentAct 一一对应
const char* const kActNames[] = {"greet", "answer", "request_action", "clarify", "confirm",
                                 "noop"};

/// act 数量
constexpr size_t kActCount = sizeof(kActNames) / sizeof(kActNames[0]);

}  // namespace

/**
 * @fn intentActName
 * @brief act 转文本名
 * @param[in] enAct 枚举
 * @return 文本名
 */
const char* intentActName(EIntentAct enAct) {
    const char* pRet = kActNames[kActCount - 1];
    size_t szIdx = static_cast<size_t>(enAct);

    if (szIdx < kActCount) {
        pRet = kActNames[szIdx];
    }
    return pRet;
}

/**
 * @fn intentActFromName
 * @brief 文本名转 act
 * @param[in] sName 文本名
 * @param[out] enAct 枚举
 * @return true 识别成功
 */
bool intentActFromName(const std::string& sName, EIntentAct& enAct) {
    bool bRet = false;
    size_t szIdx = 0;

    for (szIdx = 0; szIdx < kActCount; ++szIdx) {
        if (sName == kActNames[szIdx]) {
            enAct = static_cast<EIntentAct>(szIdx);
            bRet = true;
            break;
        }
    }
    return bRet;
}

}  // namespace nawa
// [AI-END]
