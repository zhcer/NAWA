/**
 * @file orchestrator.h
 * @brief 编排层中枢：跨模块消息的唯一入口
 * @date 2026-12-13
 * @details 除数据句柄订阅外，任何模块间交互都必须以消息形式投递到中枢，由中枢派发
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace nawa {

/**
 * @enum EMsgKind
 * @brief 消息类别；每类一条独立有界队列
 */
enum class EMsgKind : uint8_t {
    NAWA_MSG_COMMAND = 0,   ///< 切源 / 启停 / 取消 / 热改
    NAWA_MSG_EVENT,         ///< 语音起止 / ASR / TTS / 工具结果
    NAWA_MSG_QUERY,         ///< 同步查询：快照 / 统计
    NAWA_MSG_STATE_UPDATE,  ///< 字段级状态更新
    NAWA_MSG_OBSERVATION,   ///< 感知观测（驱动门控，可丢弃）
    NAWA_MSG_DATA_READY     ///< 数据面就绪（payload 携带句柄标识，不搬运数据）
};

/**
 * @struct OrchestratorMessage
 * @brief 中枢消息
 */
struct OrchestratorMessage {
    EMsgKind m_enKind = EMsgKind::NAWA_MSG_EVENT;
    int64_t m_s64TsMs = 0;
    std::string m_sTopic;      ///< 例如 "source.switch" / "speech.last_text" / "asr.final"
    std::string m_sPayload;    ///< JSON 或序列化后的状态值
    uint64_t m_u64RequestId = 0;
};

/**
 * @struct OrchestratorStats
 * @brief 中枢运行统计
 */
struct OrchestratorStats {
    std::string m_sState = "stopped";  ///< stopped / running / stalled
    int32_t m_s32HeartbeatMs = 0;
    size_t m_szQueuedCommand = 0;
    size_t m_szQueuedEvent = 0;
    size_t m_szQueuedQuery = 0;
    size_t m_szQueuedState = 0;
    size_t m_szQueuedObservation = 0;
    size_t m_szQueuedData = 0;
    // 容量：调试台用它算「队列深度占上限的几成」，否则光看数字不知道 8 算不算高
    size_t m_szCapCommand = 0;
    size_t m_szCapEvent = 0;
    size_t m_szCapQuery = 0;
    size_t m_szCapState = 0;
    size_t m_szCapObservation = 0;
    size_t m_szCapData = 0;
    uint64_t m_u64Dropped = 0;
    uint64_t m_u64Dispatched = 0;
    uint64_t m_u64NoHandler = 0;
};

/**
 * @struct OrchestratorConfig
 * @brief 中枢配置
 */
struct OrchestratorConfig {
    int32_t m_s32MailboxCapacity = 64;
    int32_t m_s32StateQueueCapacity = 256;
    int32_t m_s32ObservationCapacity = 64;
    int32_t m_s32QueryCapacity = 32;
    int32_t m_s32WatchdogMs = 2000;
    int32_t m_s32BatchMax = 64;
};

/// 消息处理回调
using MessageHandler = std::function<void(const OrchestratorMessage&)>;

/**
 * @class IOrchestrator
 * @brief 中枢接口：唯一入口 + 派发 + 看门狗
 */
class IOrchestrator {
public:
    /**
     * @fn ~IOrchestrator
     * @brief 析构函数
     * @return 无
     */
    virtual ~IOrchestrator() = default;

    /**
     * @fn start
     * @brief 启动泵线程
     * @return true 成功
     */
    virtual bool start() = 0;

    /**
     * @fn stop
     * @brief 停止泵线程并回收
     * @return 无
     */
    virtual void stop() = 0;

    /**
     * @fn post
     * @brief 非阻塞投递；队列满则丢最旧并计数
     * @param[in] stMsg 消息
     * @return true 已入队
     */
    virtual bool post(const OrchestratorMessage& stMsg) = 0;

    /**
     * @fn setHandler
     * @brief 注册处理回调；sTopic 为空表示该类别通配
     * @param[in] enKind 消息类别
     * @param[in] sTopic 主题
     * @param[in] fnHandler 回调
     * @return true 已注册
     */
    virtual bool setHandler(EMsgKind enKind, const std::string& sTopic,
                            MessageHandler fnHandler) = 0;

    /**
     * @fn pumpOnce
     * @brief 处理至多 s32MaxMsgs 条消息（测试可脱离线程直接调用）
     * @param[in] s32MaxMsgs 上限
     * @return 实际处理条数
     */
    virtual int32_t pumpOnce(int32_t s32MaxMsgs) = 0;

    /**
     * @fn getStats
     * @brief 取运行统计
     * @return 统计
     */
    virtual OrchestratorStats getStats() const = 0;
};

/**
 * @fn createOrchestrator
 * @brief 创建中枢
 * @param[in] stCfg 配置
 * @return 中枢实例
 */
std::unique_ptr<IOrchestrator> createOrchestrator(const OrchestratorConfig& stCfg);

}  // namespace nawa
// [AI-END]
