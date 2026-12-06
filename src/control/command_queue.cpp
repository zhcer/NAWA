/**
 * @file command_queue.cpp
 * @brief 采集源切换命令通道的实现
 * @date 2026-12-06
 */
#include "nawa/control/command_queue.h"

#include "nlohmann/json.hpp"

namespace nawa {

/**
 * @fn pushSource
 * @brief 投递一次切源请求（覆盖尚未执行的旧请求）
 * @param[in] stCfg 目标源配置
 * @param[out] u64Seq 请求序号
 * @return true 已入队
 */
bool CommandQueue::pushSource(const SourceConfig& stCfg, uint64_t& u64Seq) {
    bool bRet = false;

    {
        std::lock_guard<std::mutex> stLock(m_mu);
        ++m_u64NextSeq;
        m_stPending.m_u64Seq = m_u64NextSeq;
        m_stPending.m_stCfg = stCfg;
        m_bPending = true;
        m_sState = "opening";
        m_sError.clear();
        u64Seq = m_u64NextSeq;
        bRet = true;
    }
    return bRet;
}

/**
 * @fn takeSource
 * @brief 取出待执行请求（主循环调用）
 * @param[out] stCmd 请求内容
 * @return true 取到请求
 */
bool CommandQueue::takeSource(SourceCommand& stCmd) {
    bool bRet = false;

    {
        std::lock_guard<std::mutex> stLock(m_mu);
        if (true == m_bPending) {
            m_bPending = false;
            m_u64LastSeq = m_stPending.m_u64Seq;
            stCmd = m_stPending;
            bRet = true;
        }
    }
    return bRet;
}

/**
 * @fn reportResult
 * @brief 回报执行结果
 * @param[in] u64Seq 请求序号
 * @param[in] bOk 是否成功
 * @param[in] sErr 失败原因
 * @return 无
 */
void CommandQueue::reportResult(uint64_t u64Seq, bool bOk, const std::string& sErr) {
    std::lock_guard<std::mutex> stLock(m_mu);

    // 已被更新的请求取代时丢弃过期结果
    if (u64Seq == m_u64LastSeq) {
        m_sState = (true == bOk) ? "ok" : "error";
        m_sError = sErr;
    }
    return;
}

/**
 * @fn stateJson
 * @brief 输出当前状态
 * @return JSON 字符串
 */
std::string CommandQueue::stateJson() const {
    nlohmann::json jRoot;
    std::string sRet;

    {
        std::lock_guard<std::mutex> stLock(m_mu);
        jRoot["state"] = m_sState;
        jRoot["error"] = m_sError;
        jRoot["pending"] = m_bPending;
        jRoot["seq"] = m_u64LastSeq;
    }
    sRet = jRoot.dump();
    return sRet;
}

}  // namespace nawa
