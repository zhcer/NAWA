/**
 * @file runtime.cpp
 * @brief 阶段 DAG 构建、环检测、就绪派发与在途计数实现
 * @date 2026-12-06
 */
// [AI-BEGIN]
#include "nawa/pipeline/runtime.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <exception>
#include <unordered_map>

#include "nawa/common/log.h"

namespace nawa {
namespace {

/**
 * @fn nowSteadyMs
 * @brief 单调时钟毫秒，与中枢/状态的时间戳同域，便于换算「多久以前」
 * @return 毫秒时间戳
 */
int64_t nowSteadyMs() {
    return static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

}  // namespace

/**
 * @fn ~PipelineRuntime
 * @brief 析构函数，等待在途帧处理完成
 * @return 无
 */
PipelineRuntime::~PipelineRuntime() {
    waitIdle();
    return;
}

/**
 * @fn build
 * @brief 按配置构建阶段图（含环检测）
 * @param[in] stCfg 流水线配置
 * @param[in] stSvc 阶段服务集合
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool PipelineRuntime::build(const PipelineConfig& stCfg, StageServices& stSvc,
                           std::string& sErr) {
    bool bRet = false;
    std::unordered_map<std::string, int32_t> mapIndex;
    std::vector<int32_t> vecIndegree;
    std::deque<int32_t> dqReady;
    std::unique_ptr<IStage> upStage;
    size_t szVisited = 0;
    size_t szIdx = 0;
    int32_t s32Idx = 0;

    m_vecNodes.clear();
    m_vecRoots.clear();

    do {
        for (const auto& stSpec : stCfg.m_vecStages) {
            if (true == stSpec.m_sId.empty()) {
                sErr = "stage id must not be empty";
                break;
            }
            if (mapIndex.end() != mapIndex.find(stSpec.m_sId)) {
                sErr = "duplicate stage id: " + stSpec.m_sId;
                break;
            }
            mapIndex[stSpec.m_sId] = static_cast<int32_t>(m_vecNodes.size());
            Node stNode;
            stNode.m_sId = stSpec.m_sId;
            stNode.m_sType = stSpec.m_sType;
            stNode.m_vecInputs = stSpec.m_vecInputs;
            stNode.m_upMetrics = std::make_unique<NodeMetrics>();
            m_vecNodes.push_back(std::move(stNode));
        }
        if (false == sErr.empty()) {
            break;
        }

        for (szIdx = 0; szIdx < stCfg.m_vecStages.size(); ++szIdx) {
            const StageConfig& stSpec = stCfg.m_vecStages[szIdx];
            s32Idx = static_cast<int32_t>(szIdx);

            upStage = createStage(stSpec, stSvc, sErr);
            if (nullptr == upStage.get()) {
                sErr = "stage '" + stSpec.m_sId + "': " + sErr;
                break;
            }
            m_vecNodes[szIdx].m_upStage = std::move(upStage);

            if (true == stSpec.m_vecInputs.empty()) {
                m_vecRoots.push_back(s32Idx);
            }
            for (const auto& sInput : stSpec.m_vecInputs) {
                auto itFound = mapIndex.find(sInput);
                if (mapIndex.end() == itFound) {
                    sErr = "stage '" + stSpec.m_sId + "' references unknown input '" + sInput + "'";
                    break;
                }
                m_vecNodes[static_cast<size_t>(itFound->second)].m_vecChildren.push_back(s32Idx);
                m_vecNodes[szIdx].m_s32Indegree++;
            }
            if (false == sErr.empty()) {
                break;
            }
        }
        if (false == sErr.empty()) {
            break;
        }

        if (true == m_vecRoots.empty()) {
            sErr = "pipeline graph has no root stage (cycle?)";
            break;
        }

        // Kahn 拓扑排序：配置错误在启动阶段暴露，而不是逐帧失败
        vecIndegree.resize(m_vecNodes.size());
        for (szIdx = 0; szIdx < m_vecNodes.size(); ++szIdx) {
            vecIndegree[szIdx] = m_vecNodes[szIdx].m_s32Indegree;
        }
        dqReady.assign(m_vecRoots.begin(), m_vecRoots.end());
        szVisited = 0;
        while (false == dqReady.empty()) {
            s32Idx = dqReady.front();
            dqReady.pop_front();
            ++szVisited;
            for (int32_t s32Child : m_vecNodes[static_cast<size_t>(s32Idx)].m_vecChildren) {
                if (0 == --vecIndegree[static_cast<size_t>(s32Child)]) {
                    dqReady.push_back(s32Child);
                }
            }
        }
        if (szVisited != m_vecNodes.size()) {
            sErr = "pipeline graph contains a cycle";
            break;
        }

        NAWA_LOGI("pipeline: %zu stages, %zu roots", m_vecNodes.size(), m_vecRoots.size());
        bRet = true;
    } while (0);

    return bRet;
}

/**
 * @fn submit
 * @brief 提交一帧上下文，接管其所有权
 * @param[in] spCtx 帧上下文
 * @return 无
 */
void PipelineRuntime::submit(PipelineContextPtr spCtx) {
    std::shared_ptr<FrameExec> spExec;
    size_t szIdx = 0;
    int32_t s32Root = 0;

    spExec = std::make_shared<FrameExec>();
    spExec->m_spCtx = std::move(spCtx);
    spExec->m_vecPending.resize(m_vecNodes.size());
    for (szIdx = 0; szIdx < m_vecNodes.size(); ++szIdx) {
        spExec->m_vecPending[szIdx] = m_vecNodes[szIdx].m_s32Indegree;
    }
    spExec->m_s32Remaining.store(static_cast<int32_t>(m_vecNodes.size()));
    m_szInflight.fetch_add(1);

    for (int32_t s32Root : m_vecRoots) {
        runNode(spExec, s32Root);
    }
    return;
}

/**
 * @fn runNode
 * @brief 派发单个节点执行
 * @param[in] spExec 帧执行状态
 * @param[in] s32NodeIndex 节点下标
 * @return 无
 */
void PipelineRuntime::runNode(const std::shared_ptr<FrameExec>& spExec, int32_t s32NodeIndex) {
    bool bAccepted = false;
    std::function<void()> fnTask;

    fnTask = [this, spExec, s32NodeIndex]() {
        Node& stNode = m_vecNodes[static_cast<size_t>(s32NodeIndex)];
        std::chrono::steady_clock::time_point tpBegin = std::chrono::steady_clock::now();
        int64_t s64CostMs = 0;

        try {
            stNode.m_upStage->run(*spExec->m_spCtx);
        } catch (const std::exception& stEx) {
            spExec->m_spCtx->setError("stage '" + stNode.m_sId + "' threw: " + stEx.what());
        } catch (...) {
            spExec->m_spCtx->setError("stage '" + stNode.m_sId + "' threw unknown exception");
        }
        s64CostMs = static_cast<int64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - tpBegin)
                .count() /
            1000);
        if (nullptr != stNode.m_upMetrics.get()) {
            stNode.m_upMetrics->m_u64Runs.fetch_add(1);
            stNode.m_upMetrics->m_s64LastMs.store(s64CostMs);
            stNode.m_upMetrics->m_s64LastTsMs.store(nowSteadyMs());
            stNode.m_upMetrics->m_s64SumMs.fetch_add(s64CostMs);
            if (Status::NAWA_STATUS_ERROR == spExec->m_spCtx->m_enStatus) {
                stNode.m_upMetrics->m_u64Errors.fetch_add(1);
            }
        }
        finishNode(spExec, s32NodeIndex);
    };

    bAccepted = m_stPool.submit(fnTask);
    if (false == bAccepted) {
        // 队列拒绝时本地执行，避免工作线程在依赖链中互相等待而死锁
        fnTask();
    }
    return;
}

/**
 * @fn finishNode
 * @brief 节点完成回调，推进后继节点与完成计数
 * @param[in] spExec 帧执行状态
 * @param[in] s32NodeIndex 节点下标
 * @return 无
 */
void PipelineRuntime::finishNode(const std::shared_ptr<FrameExec>& spExec, int32_t s32NodeIndex) {
    bool bReady = false;

    for (int32_t s32Child : m_vecNodes[static_cast<size_t>(s32NodeIndex)].m_vecChildren) {
        bReady = false;
        {
            std::lock_guard<std::mutex> stLock(spExec->m_mu);
            if (0 == --spExec->m_vecPending[static_cast<size_t>(s32Child)]) {
                bReady = true;
            }
        }
        if (true == bReady) {
            runNode(spExec, s32Child);
        }
    }

    if (1 == spExec->m_s32Remaining.fetch_sub(1)) {
        m_u64Completed.fetch_add(1);
        m_szInflight.fetch_sub(1);
        {
            std::lock_guard<std::mutex> stLock(m_mu);
        }
        m_cv.notify_all();
    }
    return;
}

/**
 * @fn waitIdle
 * @brief 阻塞直到所有在途帧处理完成
 * @return 无
 */
void PipelineRuntime::waitIdle() {
    std::unique_lock<std::mutex> stLock(m_mu);

    m_cv.wait(stLock, [this] { return 0 == m_szInflight.load(); });
    return;
}

/**
 * @fn getInflight
 * @brief 获取在途帧数量
 * @return 在途帧数
 */
size_t PipelineRuntime::getInflight() const { return m_szInflight.load(); }

/**
 * @fn getCompletedFrames
 * @brief 获取已完成帧计数
 * @return 已完成帧数
 */
uint64_t PipelineRuntime::getCompletedFrames() const { return m_u64Completed.load(); }

/**
 * @fn getNodeSnapshots
 * @brief 取全部节点的运行指标快照
 * @return 节点快照列表
 */
std::vector<StageNodeSnapshot> PipelineRuntime::getNodeSnapshots() const {
    std::vector<StageNodeSnapshot> vecRet;
    size_t szIdx = 0;
    const Node* pNode = nullptr;
    StageNodeSnapshot stSnap;
    uint64_t u64Runs = 0;

    vecRet.reserve(m_vecNodes.size());
    for (szIdx = 0; szIdx < m_vecNodes.size(); ++szIdx) {
        pNode = &m_vecNodes[szIdx];
        stSnap = StageNodeSnapshot();
        stSnap.m_sId = pNode->m_sId;
        stSnap.m_sType = pNode->m_sType;
        stSnap.m_vecInputs = pNode->m_vecInputs;
        if (nullptr != pNode->m_upMetrics.get()) {
            u64Runs = pNode->m_upMetrics->m_u64Runs.load();
            stSnap.m_u64Runs = u64Runs;
            stSnap.m_u64Errors = pNode->m_upMetrics->m_u64Errors.load();
            stSnap.m_s64LastMs = pNode->m_upMetrics->m_s64LastMs.load();
            stSnap.m_s64LastTsMs = pNode->m_upMetrics->m_s64LastTsMs.load();
            if (0 < u64Runs) {
                stSnap.m_s64AvgMs = pNode->m_upMetrics->m_s64SumMs.load() /
                                    static_cast<int64_t>(u64Runs);
            }
        }
        vecRet.push_back(std::move(stSnap));
    }
    return vecRet;
}

}  // namespace nawa
// [AI-END]
