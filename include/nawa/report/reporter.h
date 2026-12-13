/**
 * @file reporter.h
 * @brief 上报层接口：report / flush / getName
 * @date 2026-12-06
 */
// [AI-BEGIN]
#pragma once

#include <memory>
#include <string>

#include "nawa/config/config.h"
#include "nawa/result/envelope.h"

namespace nawa {

// 上报层：sink 接口。实现必须容忍传输缓慢或失败，不能阻塞流水线。
class IReporter {
public:
    /**
     * @fn ~IReporter
     * @brief 析构函数
     * @return 无
     */
    virtual ~IReporter() = default;

    /**
     * @fn report
     * @brief 上报一条结果报文
     * @param[in] stEnv 结果报文
     * @return 无
     */
    virtual void report(const ResultEnvelope& stEnv) = 0;

    /**
     * @fn flush
     * @brief 冲刷内部缓冲
     * @return 无
     */
    virtual void flush() {}

    /**
     * @fn getName
     * @brief 获取上报器名称
     * @return 名称
     */
    virtual std::string getName() const = 0;
};

/**
 * @fn createStdoutReporter
 * @brief 创建标准输出上报器（调试用）
 * @param[in] bVerbose true = 完整 JSONL；false = 一行摘要（默认）
 * @param[in] s32EveryN 每 N 帧输出一次；<=1 表示每帧
 * @return 上报器实例
 */
std::unique_ptr<IReporter> createStdoutReporter(bool bVerbose = false, int32_t s32EveryN = 30);

/**
 * @fn createHttpReporter
 * @brief 创建 HTTP 上报器
 * @param[in] stCfg HTTP 上报配置
 * @return 上报器实例
 */
std::unique_ptr<IReporter> createHttpReporter(const HttpReportConfig& stCfg);

}  // namespace nawa
// [AI-END]
