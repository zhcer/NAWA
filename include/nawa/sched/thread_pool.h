/**
 * @file thread_pool.h
 * @brief 有界任务队列线程池，含调度配置与统计
 * @date 2026-12-06
 * @details 空闲 worker 每轮取局部任务，避免持有上一帧句柄
 */
// [AI-BEGIN]
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace nawa {

struct SchedulerConfig {
    int32_t m_s32CpuThreads = 4;
    int32_t m_s32IoThreads = 2;
    int32_t m_s32QueueCapacity = 64;
    std::string m_sDropPolicy = "block";  // block | drop_oldest
};

struct ThreadPoolStats {
    uint64_t m_u64Submitted = 0;
    uint64_t m_u64Executed = 0;
    uint64_t m_u64Rejected = 0;
    size_t m_szQueued = 0;
};

// 有界任务队列 + 固定工作线程组。背压策略显式可选：
// 阻塞生产者（离线）或拒绝任务（实时）。
class ThreadPool {
public:
    /**
     * @fn ThreadPool
     * @brief 构造线程池并启动工作线程
     * @param[in] s32Threads 工作线程数
     * @param[in] szCapacity 队列容量
     * @param[in] bBlockWhenFull 队列满时是否阻塞生产者
     * @return 无
     */
    ThreadPool(int32_t s32Threads, size_t szCapacity, bool bBlockWhenFull);

    /**
     * @fn ~ThreadPool
     * @brief 析构函数，停止并回收工作线程
     * @return 无
     */
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    /**
     * @fn submit
     * @brief 提交一个任务
     * @param[in] fnTask 任务函数
     * @return true 提交成功
     */
    bool submit(std::function<void()> fnTask);

    /**
     * @fn shutdown
     * @brief 停止线程池并等待工作线程退出
     * @return 无
     */
    void shutdown();

    /**
     * @fn getStats
     * @brief 获取运行统计
     * @return 统计快照
     */
    ThreadPoolStats getStats() const;

    /**
     * @fn isRunning
     * @brief 判断线程池是否仍在运行
     * @return true 运行中
     */
    bool isRunning() const;

private:
    /**
     * @fn workerLoop
     * @brief 工作线程主循环
     * @return 无
     */
    void workerLoop();

    std::vector<std::thread> m_vecWorkers;
    std::deque<std::function<void()>> m_dqQueue;
    mutable std::mutex m_mu;
    std::condition_variable m_cvTask;
    std::condition_variable m_cvSpace;
    size_t m_szCapacity;
    bool m_bBlock;
    std::atomic<bool> m_bStop{false};
    std::atomic<uint64_t> m_u64Submitted{0};
    std::atomic<uint64_t> m_u64Executed{0};
    std::atomic<uint64_t> m_u64Rejected{0};
};

}  // namespace nawa
// [AI-END]
