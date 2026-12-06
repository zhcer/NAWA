/**
 * @file command_queue.h
 * @brief 控制面到主循环的单向命令通道（当前仅采集源切换）
 * @date 2026-12-06
 * @details HTTP 线程只入队，Media Foundation 资源仍由主循环线程独占，避免跨线程操作设备
 */
#pragma once

#include <cstdint>
#include <mutex>
#include <string>

#include "nawa/config/config.h"

namespace nawa {

struct SourceCommand {
    uint64_t m_u64Seq = 0;
    SourceConfig m_stCfg;
};

/**
 * @class CommandQueue
 * @brief 采集源切换命令与执行状态
 */
class CommandQueue {
public:
    /**
     * @fn pushSource
     * @brief 投递一次切源请求（覆盖尚未执行的旧请求）
     * @param[in] stCfg 目标源配置
     * @param[out] u64Seq 请求序号
     * @return true 已入队
     */
    bool pushSource(const SourceConfig& stCfg, uint64_t& u64Seq);

    /**
     * @fn takeSource
     * @brief 取出待执行请求（主循环调用）
     * @param[out] stCmd 请求内容
     * @return true 取到请求
     */
    bool takeSource(SourceCommand& stCmd);

    /**
     * @fn reportResult
     * @brief 回报执行结果
     * @param[in] u64Seq 请求序号
     * @param[in] bOk 是否成功
     * @param[in] sErr 失败原因
     * @return 无
     */
    void reportResult(uint64_t u64Seq, bool bOk, const std::string& sErr);

    /**
     * @fn stateJson
     * @brief 输出当前状态
     * @return JSON 字符串
     */
    std::string stateJson() const;

private:
    mutable std::mutex m_mu;
    bool m_bPending = false;
    uint64_t m_u64NextSeq = 0;
    uint64_t m_u64LastSeq = 0;
    SourceCommand m_stPending;
    std::string m_sState = "idle";
    std::string m_sError;
};

}  // namespace nawa
