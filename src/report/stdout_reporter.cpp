/**
 * @file stdout_reporter.cpp
 * @brief 调试上报器：默认输出一行摘要，verbose 时输出完整 JSONL
 * @date 2026-12-06
 * @details 默认每 N 帧才输出一次，避免控制台被每帧报文刷屏
 */
// [AI-BEGIN]
#include <cstdio>
#include <map>
#include <memory>
#include <string>

#include "nawa/report/reporter.h"

namespace nawa {
namespace {

/// 摘要里最多列出的类别名数量
constexpr size_t kMaxLabelsInSummary = 4;

/**
 * @class StdoutReporter
 * @brief 标准输出上报器
 */
class StdoutReporter : public IReporter {
public:
    /**
     * @fn StdoutReporter
     * @brief 构造
     * @param[in] bVerbose true = 完整 JSONL
     * @param[in] s32EveryN 每 N 帧输出一次；<=1 表示每帧
     * @return 无
     */
    StdoutReporter(bool bVerbose, int32_t s32EveryN)
        : m_bVerbose(bVerbose), m_s32EveryN((1 > s32EveryN) ? 1 : s32EveryN) {}

    /**
     * @fn report
     * @brief 输出一条结果（按节流与详细度裁剪）
     * @param[in] stEnv 结果报文
     * @return 无
     */
    void report(const ResultEnvelope& stEnv) override {
        std::string sOut;

        do {
            ++m_u64Seen;
            // 节流：只输出每 N 帧
            if (1 < m_s32EveryN && 0 != (m_u64Seen % static_cast<uint64_t>(m_s32EveryN))) {
                break;
            }
            sOut = (true == m_bVerbose) ? envelopeToJson(stEnv) : buildSummary(stEnv);
            std::fwrite(sOut.data(), 1, sOut.size(), stdout);
            std::fputc('\n', stdout);
            std::fflush(stdout);
        } while (0);
        return;
    }

    /**
     * @fn getName
     * @brief 获取上报器名称
     * @return 名称
     */
    std::string getName() const override { return "stdout"; }

private:
    /**
     * @fn buildSummary
     * @brief 构造一行摘要
     * @param[in] stEnv 结果报文
     * @return 摘要文本
     */
    std::string buildSummary(const ResultEnvelope& stEnv) const {
        char achBuf[256] = {0};
        std::string sLabels;
        std::string sRet;
        double d64TotalMs = 0.0;
        std::map<std::string, double>::const_iterator itTotal;
        size_t szIdx = 0;

        itTotal = stEnv.m_mapLatencyMs.find("total");
        if (stEnv.m_mapLatencyMs.end() != itTotal) {
            d64TotalMs = itTotal->second;
        }
        for (szIdx = 0; szIdx < stEnv.m_vecDetections.size() && szIdx < kMaxLabelsInSummary;
             ++szIdx) {
            if (false == sLabels.empty()) {
                sLabels += ",";
            }
            sLabels += stEnv.m_vecDetections[szIdx].m_sLabel;
        }
        if (stEnv.m_vecDetections.size() > kMaxLabelsInSummary) {
            sLabels += ",+";
            sLabels += std::to_string(stEnv.m_vecDetections.size() - kMaxLabelsInSummary);
        }
        std::snprintf(achBuf, sizeof(achBuf), "[report] f=%llu %dx%d det=%zu %s %.1fms %s",
                      static_cast<unsigned long long>(stEnv.m_u64FrameId), stEnv.m_s32ImageWidth,
                      stEnv.m_s32ImageHeight, stEnv.m_vecDetections.size(),
                      (true == sLabels.empty()) ? "-" : sLabels.c_str(), d64TotalMs,
                      stEnv.m_sStatus.c_str());
        sRet = achBuf;
        if (false == stEnv.m_sError.empty()) {
            sRet += " err=";
            sRet += stEnv.m_sError;
        }
        return sRet;
    }

    bool m_bVerbose = false;
    int32_t m_s32EveryN = 30;
    uint64_t m_u64Seen = 0;
};

}  // namespace

/**
 * @fn createStdoutReporter
 * @brief 创建标准输出上报器
 * @param[in] bVerbose true = 完整 JSONL
 * @param[in] s32EveryN 每 N 帧输出一次；<=1 表示每帧
 * @return 上报器实例
 */
std::unique_ptr<IReporter> createStdoutReporter(bool bVerbose, int32_t s32EveryN) {
    std::unique_ptr<IReporter> upRet;

    upRet = std::make_unique<StdoutReporter>(bVerbose, s32EveryN);
    return upRet;
}

}  // namespace nawa
// [AI-END]
