/**
 * @file thread_pool.cpp
 * @brief 工作线程循环、背压与幂等关闭实现
 * @date 2026-12-06
 * @details fnTask 必须是每轮局部变量，否则空闲 worker 会拖住上一帧
 */
// [AI-BEGIN]
#include "nawa/sched/thread_pool.h"

#include <string>
#include <utility>

#include "nawa/common/log.h"
#include "nawa/common/thread_name.h"

namespace nawa {

/**
 * @fn ThreadPool
 * @brief 构造线程池并启动工作线程
 * @param[in] s32Threads 工作线程数
 * @param[in] szCapacity 队列容量
 * @param[in] bBlockWhenFull 队列满时是否阻塞生产者
 * @return 无
 */
ThreadPool::ThreadPool(int32_t s32Threads, size_t szCapacity, bool bBlockWhenFull)
    : m_szCapacity(0 == szCapacity ? 1 : szCapacity), m_bBlock(bBlockWhenFull) {
    int32_t s32Count = s32Threads;
    int32_t s32Idx = 0;

    if (1 > s32Count) {
        s32Count = 1;
    }
    m_vecWorkers.reserve(static_cast<size_t>(s32Count));
    for (s32Idx = 0; s32Idx < s32Count; ++s32Idx) {
        m_vecWorkers.emplace_back([this, s32Idx] {
            setCurrentThreadName("nawa-pool-" + std::to_string(s32Idx));
            workerLoop();
        });
    }
    return;
}

/**
 * @fn ~ThreadPool
 * @brief 析构函数，停止并回收工作线程
 * @return 无
 */
ThreadPool::~ThreadPool() {
    shutdown();
    return;
}

/**
 * @fn submit
 * @brief 提交一个任务
 * @param[in] fnTask 任务函数
 * @return true 提交成功
 */
bool ThreadPool::submit(std::function<void()> fnTask) {
    bool bRet = false;
    std::unique_lock<std::mutex> stLock(m_mu);

    do {
        if (true == m_bStop.load()) {
            break;
        }
        if (m_szCapacity <= m_dqQueue.size()) {
            if (false == m_bBlock) {
                m_u64Rejected.fetch_add(1);
                break;
            }
            m_cvSpace.wait(stLock, [this] {
                return (m_dqQueue.size() < m_szCapacity) || (true == m_bStop.load());
            });
            if (true == m_bStop.load()) {
                break;
            }
        }
        m_dqQueue.push_back(std::move(fnTask));
        m_u64Submitted.fetch_add(1);
        bRet = true;
    } while (0);

    if (true == bRet) {
        m_cvTask.notify_one();
    }
    return bRet;
}

/**
 * @fn workerLoop
 * @brief 工作线程主循环
 * @return 无
 */
void ThreadPool::workerLoop() {
    for (;;) {
        // 任务必须每轮都是局部变量：否则空闲线程会一直持有上个任务的捕获
        // （例如流式上下文里的帧），导致帧池槽位无法归还。
        std::function<void()> fnTask;

        {
            std::unique_lock<std::mutex> stLock(m_mu);
            m_cvTask.wait(stLock, [this] {
                return (true == m_bStop.load()) || (false == m_dqQueue.empty());
            });
            if (true == m_dqQueue.empty()) {
                if (true == m_bStop.load()) {
                    break;
                }
                continue;
            }
            fnTask = std::move(m_dqQueue.front());
            m_dqQueue.pop_front();
        }
        m_cvSpace.notify_one();
        try {
            if (fnTask) {
                fnTask();
            }
        } catch (...) {
            // 阶段内部负责上报错误，异常不得拖垮工作线程
        }
        fnTask = nullptr;
        m_u64Executed.fetch_add(1);
    }
    return;
}

/**
 * @fn shutdown
 * @brief 停止线程池并等待工作线程退出
 * @return 无
 */
void ThreadPool::shutdown() {
    bool bExpected = false;

    if (false == m_bStop.compare_exchange_strong(bExpected, true)) {
        for (auto& stWorker : m_vecWorkers) {
            if (true == stWorker.joinable()) {
                stWorker.join();
            }
        }
        return;
    }
    m_cvTask.notify_all();
    m_cvSpace.notify_all();
    for (auto& stWorker : m_vecWorkers) {
        if (true == stWorker.joinable()) {
            stWorker.join();
        }
    }
    m_vecWorkers.clear();
    return;
}

/**
 * @fn getStats
 * @brief 获取运行统计
 * @return 统计快照
 */
ThreadPoolStats ThreadPool::getStats() const {
    ThreadPoolStats stStats;

    stStats.m_u64Submitted = m_u64Submitted.load();
    stStats.m_u64Executed = m_u64Executed.load();
    stStats.m_u64Rejected = m_u64Rejected.load();
    {
        std::lock_guard<std::mutex> stLock(m_mu);
        stStats.m_szQueued = m_dqQueue.size();
    }
    return stStats;
}

/**
 * @fn isRunning
 * @brief 判断线程池是否仍在运行
 * @return true 运行中
 */
bool ThreadPool::isRunning() const { return false == m_bStop.load(); }

}  // namespace nawa
// [AI-END]
