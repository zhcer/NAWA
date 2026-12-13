/**
 * @file runtime.h
 * @brief 编排层：按配置构建阶段 DAG 并派发到调度层
 * @date 2026-12-06
 * @details fan-out / fan-in 由图形状自然表达，构建时做环检测
 */
// [AI-BEGIN]
#pragma once

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "nawa/common/context.h"
#include "nawa/config/config.h"
#include "nawa/pipeline/stage.h"
#include "nawa/sched/thread_pool.h"

namespace nawa {

/**
 * @struct StageNodeSnapshot
 * @brief 单个帧图节点的运行指标快照（供调试台架构图展示）
 * @details 写方在 worker 线程，读方在 HTTP 线程；结构体内原子量保证无撕裂读
 */
struct StageNodeSnapshot {
    std::string m_sId;
    std::string m_sType;
    std::vector<std::string> m_vecInputs;
    uint64_t m_u64Runs = 0;
    uint64_t m_u64Errors = 0;
    int64_t m_s64LastMs = 0;
    int64_t m_s64LastTsMs = 0;
    int64_t m_s64AvgMs = 0;
};

// 编排层：从配置构建阶段 DAG，并把就绪阶段派发到调度层。
// fan-out / fan-in 由图的形状自然表达。
class PipelineRuntime {
public:
    /**
     * @fn PipelineRuntime
     * @brief 构造运行时
     * @param[in] stPool 调度线程池
     * @return 无
     */
    explicit PipelineRuntime(ThreadPool& stPool) : m_stPool(stPool) {}

    /**
     * @fn ~PipelineRuntime
     * @brief 析构函数，等待在途帧处理完成
     * @return 无
     */
    ~PipelineRuntime();

    /**
     * @fn build
     * @brief 按配置构建阶段图（含环检测）
     * @param[in] stCfg 流水线配置
     * @param[in] stSvc 阶段服务集合
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool build(const PipelineConfig& stCfg, StageServices& stSvc, std::string& sErr);

    /**
     * @fn submit
     * @brief 提交一帧上下文，接管其所有权
     * @param[in] spCtx 帧上下文
     * @return 无
     */
    void submit(PipelineContextPtr spCtx);

    /**
     * @fn waitIdle
     * @brief 阻塞直到所有在途帧处理完成
     * @return 无
     */
    void waitIdle();

    /**
     * @fn getInflight
     * @brief 获取在途帧数量
     * @return 在途帧数
     */
    size_t getInflight() const;

    /**
     * @fn getCompletedFrames
     * @brief 获取已完成帧计数
     * @return 已完成帧数
     */
    uint64_t getCompletedFrames() const;

    /**
     * @fn getNodeSnapshots
     * @brief 取全部节点的运行指标快照
     * @return 节点快照列表（顺序与配置中的 stages 一致）
     */
    std::vector<StageNodeSnapshot> getNodeSnapshots() const;

private:
    /// 节点运行指标：仅原子计数，不做锁，避免拖慢每帧路径
    struct NodeMetrics {
        std::atomic<uint64_t> m_u64Runs{0};
        std::atomic<uint64_t> m_u64Errors{0};
        std::atomic<int64_t> m_s64LastMs{0};
        std::atomic<int64_t> m_s64LastTsMs{0};
        std::atomic<int64_t> m_s64SumMs{0};
    };

    struct Node {
        std::string m_sId;
        std::string m_sType;
        std::vector<std::string> m_vecInputs;
        std::unique_ptr<IStage> m_upStage;
        std::unique_ptr<NodeMetrics> m_upMetrics;
        std::vector<int32_t> m_vecChildren;
        int32_t m_s32Indegree = 0;
    };

    struct FrameExec {
        PipelineContextPtr m_spCtx;
        std::vector<int32_t> m_vecPending;
        std::atomic<int32_t> m_s32Remaining{0};
        std::mutex m_mu;
    };

    /**
     * @fn runNode
     * @brief 派发单个节点执行
     * @param[in] spExec 帧执行状态
     * @param[in] s32NodeIndex 节点下标
     * @return 无
     */
    void runNode(const std::shared_ptr<FrameExec>& spExec, int32_t s32NodeIndex);

    /**
     * @fn finishNode
     * @brief 节点完成回调，推进后继节点与完成计数
     * @param[in] spExec 帧执行状态
     * @param[in] s32NodeIndex 节点下标
     * @return 无
     */
    void finishNode(const std::shared_ptr<FrameExec>& spExec, int32_t s32NodeIndex);

    ThreadPool& m_stPool;
    std::vector<Node> m_vecNodes;
    std::vector<int32_t> m_vecRoots;
    std::atomic<size_t> m_szInflight{0};
    std::atomic<uint64_t> m_u64Completed{0};
    std::mutex m_mu;
    std::condition_variable m_cv;
};

}  // namespace nawa
// [AI-END]
