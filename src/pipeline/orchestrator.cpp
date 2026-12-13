/**
 * @file orchestrator.cpp
 * @brief 中枢实现：五类有界消息队列、单泵派发、看门狗
 * @date 2026-12-13
 * @details post 恒不阻塞；派发在泵线程执行，处理器不得做 IO 或长耗时计算
 */
// [AI-BEGIN]
#include "nawa/pipeline/orchestrator.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "nawa/common/thread_name.h"

namespace nawa {
namespace {

/// 消息类别总数
constexpr size_t kMsgKindCount = 6;

/**
 * @fn kindToIndex
 * @brief 消息类别转队列下标
 * @param[in] enKind 类别
 * @return 下标
 */
size_t kindToIndex(EMsgKind enKind) {
    size_t szRet = 0;

    szRet = static_cast<size_t>(enKind);
    if (szRet >= kMsgKindCount) {
        szRet = 0;
    }
    return szRet;
}

/**
 * @fn nowMs
 * @brief 单调时钟毫秒
 * @return 毫秒
 */
int64_t nowMs() {
    int64_t s64Ret = 0;
    std::chrono::steady_clock::time_point tpNow = std::chrono::steady_clock::now();

    s64Ret = std::chrono::duration_cast<std::chrono::milliseconds>(tpNow.time_since_epoch()).count();
    return s64Ret;
}

/**
 * @struct MsgQueue
 * @brief 单个类别的有界消息队列
 */
struct MsgQueue {
    mutable std::mutex m_mu;
    std::condition_variable m_cv;
    std::deque<OrchestratorMessage> m_deq;
    size_t m_szCapacity = 64;
    std::atomic<uint64_t> m_u64Dropped{0};

    /**
     * @fn push
     * @brief 入队；满则丢最旧
     * @param[in] stMsg 消息
     * @return true 入队成功（可能伴随丢弃）
     */
    bool push(const OrchestratorMessage& stMsg) {
        bool bRet = false;

        {
            std::lock_guard<std::mutex> stLock(m_mu);
            while (m_deq.size() >= m_szCapacity && false == m_deq.empty()) {
                m_deq.pop_front();
                m_u64Dropped.fetch_add(1);
            }
            m_deq.push_back(stMsg);
            bRet = true;
        }
        m_cv.notify_one();
        return bRet;
    }

    /**
     * @fn pop
     * @brief 出队一条
     * @param[out] stMsg 消息
     * @return true 取到
     */
    bool pop(OrchestratorMessage& stMsg) {
        bool bRet = false;

        {
            std::lock_guard<std::mutex> stLock(m_mu);
            if (false == m_deq.empty()) {
                stMsg = std::move(m_deq.front());
                m_deq.pop_front();
                bRet = true;
            }
        }
        return bRet;
    }

    /**
     * @fn size
     * @brief 当前积压条数
     * @return 条数
     */
    size_t size() const {
        size_t szRet = 0;

        {
            std::lock_guard<std::mutex> stLock(m_mu);
            szRet = m_deq.size();
        }
        return szRet;
    }
};

/**
 * @class OrchestratorImpl
 * @brief 中枢的线程安全实现
 */
class OrchestratorImpl final : public IOrchestrator {
public:
    /**
     * @fn OrchestratorImpl
     * @brief 构造并按配置初始化队列容量
     * @param[in] stCfg 配置
     * @return 无
     */
    explicit OrchestratorImpl(const OrchestratorConfig& stCfg) {
        m_arrQueue[0].m_szCapacity = static_cast<size_t>(std::max(1, stCfg.m_s32MailboxCapacity));
        m_arrQueue[1].m_szCapacity = static_cast<size_t>(std::max(1, stCfg.m_s32MailboxCapacity));
        m_arrQueue[2].m_szCapacity = static_cast<size_t>(std::max(1, stCfg.m_s32QueryCapacity));
        m_arrQueue[3].m_szCapacity = static_cast<size_t>(std::max(1, stCfg.m_s32StateQueueCapacity));
        m_arrQueue[4].m_szCapacity = static_cast<size_t>(std::max(1, stCfg.m_s32ObservationCapacity));
        m_arrQueue[5].m_szCapacity = static_cast<size_t>(std::max(1, stCfg.m_s32MailboxCapacity));
        m_s32WatchdogMs = std::max(100, stCfg.m_s32WatchdogMs);
        m_s32BatchMax = std::max(1, stCfg.m_s32BatchMax);
        m_s64LastPumpMs = nowMs();
    }

    /**
     * @fn ~OrchestratorImpl
     * @brief 析构时确保泵线程已停止
     * @return 无
     */
    ~OrchestratorImpl() override { stop(); }

    /**
     * @fn start
     * @brief 启动泵线程
     * @return true 成功
     */
    bool start() override {
        bool bRet = false;

        do {
            std::lock_guard<std::mutex> stLock(m_muLife);
            if (true == m_bRunning) {
                bRet = true;
                break;
            }
            m_bStop = false;
            m_bRunning = true;
            m_upPump = std::make_unique<std::thread>(&OrchestratorImpl::pumpLoop, this);
            bRet = true;
        } while (0);

        return bRet;
    }

    /**
     * @fn stop
     * @brief 停止泵线程
     * @return 无
     */
    void stop() override {
        std::unique_ptr<std::thread> upPump;

        {
            std::lock_guard<std::mutex> stLock(m_muLife);
            if (true == m_bRunning) {
                m_bStop = true;
                upPump = std::move(m_upPump);
                m_bRunning = false;
            }
        }
        if (nullptr != upPump.get()) {
            for (size_t szIdx = 0; szIdx < kMsgKindCount; ++szIdx) {
                m_arrQueue[szIdx].m_cv.notify_all();
            }
            if (true == upPump->joinable()) {
                upPump->join();
            }
        }
        return;
    }

    /**
     * @fn post
     * @brief 非阻塞投递
     * @param[in] stMsg 消息
     * @return true 已入队
     */
    bool post(const OrchestratorMessage& stMsg) override {
        bool bRet = false;

        bRet = m_arrQueue[kindToIndex(stMsg.m_enKind)].push(stMsg);
        return bRet;
    }

    /**
     * @fn setHandler
     * @brief 注册回调
     * @param[in] enKind 类别
     * @param[in] sTopic 主题
     * @param[in] fnHandler 回调
     * @return true 已注册
     */
    bool setHandler(EMsgKind enKind, const std::string& sTopic, MessageHandler fnHandler) override {
        bool bRet = false;
        std::lock_guard<std::mutex> stLock(m_muHandler);

        do {
            if (false == static_cast<bool>(fnHandler)) {
                break;
            }
            m_mapHandlers[makeKey(enKind, sTopic)] = std::move(fnHandler);
            bRet = true;
        } while (0);

        return bRet;
    }

    /**
     * @fn pumpOnce
     * @brief 按优先级处理至多 s32MaxMsgs 条消息
     * @param[in] s32MaxMsgs 上限
     * @return 实际处理条数
     */
    int32_t pumpOnce(int32_t s32MaxMsgs) override {
        int32_t s32Ret = 0;
        int32_t s32Left = std::max(0, s32MaxMsgs);
        size_t szIdx = 0;
        OrchestratorMessage stMsg;

        // 优先级：COMMAND > EVENT > QUERY > STATE_UPDATE > OBSERVATION > DATA_READY
        const size_t arrOrder[kMsgKindCount] = {0, 1, 2, 3, 4, 5};
        while (s32Left > 0) {
            bool bTook = false;

            for (szIdx = 0; szIdx < kMsgKindCount && s32Left > 0; ++szIdx) {
                if (false == m_arrQueue[arrOrder[szIdx]].pop(stMsg)) {
                    continue;
                }
                dispatch(stMsg);
                ++s32Ret;
                --s32Left;
                bTook = true;
                break;
            }
            if (false == bTook) {
                break;
            }
        }
        m_s64LastPumpMs.store(nowMs());
        return s32Ret;
    }

    /**
     * @fn getStats
     * @brief 取统计（含看门狗状态）
     * @return 统计
     */
    OrchestratorStats getStats() const override {
        OrchestratorStats stRet;
        int64_t s64Heartbeat = nowMs() - m_s64LastPumpMs.load();

        stRet.m_szQueuedCommand = m_arrQueue[0].size();
        stRet.m_szQueuedEvent = m_arrQueue[1].size();
        stRet.m_szQueuedQuery = m_arrQueue[2].size();
        stRet.m_szQueuedState = m_arrQueue[3].size();
        stRet.m_szQueuedObservation = m_arrQueue[4].size();
        stRet.m_szQueuedData = m_arrQueue[5].size();
        stRet.m_szCapCommand = m_arrQueue[0].m_szCapacity;
        stRet.m_szCapEvent = m_arrQueue[1].m_szCapacity;
        stRet.m_szCapQuery = m_arrQueue[2].m_szCapacity;
        stRet.m_szCapState = m_arrQueue[3].m_szCapacity;
        stRet.m_szCapObservation = m_arrQueue[4].m_szCapacity;
        stRet.m_szCapData = m_arrQueue[5].m_szCapacity;
        stRet.m_s32HeartbeatMs = static_cast<int32_t>(s64Heartbeat);
        stRet.m_u64Dispatched = m_u64Dispatched.load();
        stRet.m_u64NoHandler = m_u64NoHandler.load();
        stRet.m_u64Dropped = m_u64Dropped.load();
        for (size_t szIdx = 0; szIdx < kMsgKindCount; ++szIdx) {
            stRet.m_u64Dropped += m_arrQueue[szIdx].m_u64Dropped.load();
        }
        if (true == m_bRunning) {
            stRet.m_sState =
                (s64Heartbeat > m_s32WatchdogMs) ? std::string("stalled") : std::string("running");
        } else {
            stRet.m_sState = "stopped";
        }
        return stRet;
    }

private:
    /**
     * @fn makeKey
     * @brief 生成回调索引键
     * @param[in] enKind 类别
     * @param[in] sTopic 主题
     * @return 键
     */
    static std::string makeKey(EMsgKind enKind, const std::string& sTopic) {
        std::string sRet;

        sRet = std::to_string(static_cast<int32_t>(enKind)) + "|" + sTopic;
        return sRet;
    }

    /**
     * @fn dispatch
     * @brief 派发单条消息（先精确主题，再类别通配）
     * @param[in] stMsg 消息
     * @return 无
     */
    void dispatch(const OrchestratorMessage& stMsg) {
        MessageHandler fnHandler;

        {
            std::lock_guard<std::mutex> stLock(m_muHandler);
            std::map<std::string, MessageHandler>::iterator itExact =
                m_mapHandlers.find(makeKey(stMsg.m_enKind, stMsg.m_sTopic));
            if (m_mapHandlers.end() != itExact) {
                fnHandler = itExact->second;
            } else {
                std::map<std::string, MessageHandler>::iterator itAny =
                    m_mapHandlers.find(makeKey(stMsg.m_enKind, std::string()));
                if (m_mapHandlers.end() != itAny) {
                    fnHandler = itAny->second;
                }
            }
        }
        m_u64Dispatched.fetch_add(1);
        if (true == static_cast<bool>(fnHandler)) {
            fnHandler(stMsg);  // 在泵线程执行：处理器不得做 IO 或长耗时计算
        } else {
            m_u64NoHandler.fetch_add(1);
        }
        return;
    }

    /**
     * @fn pumpLoop
     * @brief 泵线程主循环
     * @return 无
     */
    void pumpLoop() {
        setCurrentThreadName("nawa-orch");
        while (false == m_bStop.load()) {
            {
                std::unique_lock<std::mutex> stLock(m_arrQueue[0].m_mu);
                m_arrQueue[0].m_cv.wait_for(stLock, std::chrono::milliseconds(20));
            }
            pumpOnce(m_s32BatchMax);
        }
        return;
    }

    mutable std::mutex m_muLife;
    mutable std::mutex m_muHandler;
    std::map<std::string, MessageHandler> m_mapHandlers;
    std::array<MsgQueue, kMsgKindCount> m_arrQueue;
    std::unique_ptr<std::thread> m_upPump;
    std::atomic<bool> m_bStop{false};
    std::atomic<bool> m_bRunning{false};
    std::atomic<int64_t> m_s64LastPumpMs{0};
    std::atomic<uint64_t> m_u64Dispatched{0};
    std::atomic<uint64_t> m_u64NoHandler{0};
    std::atomic<uint64_t> m_u64Dropped{0};
    int32_t m_s32WatchdogMs = 2000;
    int32_t m_s32BatchMax = 64;
};

}  // namespace

/**
 * @fn createOrchestrator
 * @brief 创建中枢
 * @param[in] stCfg 配置
 * @return 中枢实例
 */
std::unique_ptr<IOrchestrator> createOrchestrator(const OrchestratorConfig& stCfg) {
    std::unique_ptr<IOrchestrator> upRet;

    upRet = std::make_unique<OrchestratorImpl>(stCfg);
    return upRet;
}

}  // namespace nawa
// [AI-END]
