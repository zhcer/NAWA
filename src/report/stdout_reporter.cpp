/**
 * @file stdout_reporter.cpp
 * @brief JSON Lines 调试上报：直接打印到标准输出
 * @date 2026-12-06
 */
// [AI-BEGIN]
#include <cstdio>
#include <memory>
#include <string>

#include "nawa/report/reporter.h"

namespace nawa {
namespace {

class StdoutReporter : public IReporter {
public:
    /**
     * @fn report
     * @brief 将结果报文以 JSONL 形式输出到标准输出
     * @param[in] stEnv 结果报文
     * @return 无
     */
    void report(const ResultEnvelope& stEnv) override {
        std::string sJson;

        sJson = envelopeToJson(stEnv);
        std::fwrite(sJson.data(), 1, sJson.size(), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
        return;
    }

    /**
     * @fn getName
     * @brief 获取上报器名称
     * @return 名称
     */
    std::string getName() const override { return "stdout"; }
};

}  // namespace

/**
 * @fn createStdoutReporter
 * @brief 创建标准输出上报器
 * @return 上报器实例
 */
std::unique_ptr<IReporter> createStdoutReporter() {
    std::unique_ptr<IReporter> upRet;

    upRet = std::make_unique<StdoutReporter>();
    return upRet;
}

}  // namespace nawa
// [AI-END]
