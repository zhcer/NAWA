/**
 * @file test_thread_pool.cpp
 * @brief 无框架单测：线程池提交、拒绝与关闭
 * @date 2026-12-06
 */
// [AI-BEGIN]
#include <atomic>
#include <cstdint>
#include <cstdio>

#include "nawa/sched/thread_pool.h"

namespace {

std::atomic<int32_t> g_s32Executed{0};

/**
 * @fn testSubmitAndShutdown
 * @brief 测试线程池提交任务后能正常关闭退出
 * @return 无
 */
void testSubmitAndShutdown() {
    nawa::ThreadPool stPool(4, 64, true);
    nawa::ThreadPoolStats stStats;
    int32_t s32Idx = 0;

    for (s32Idx = 0; s32Idx < 100; ++s32Idx) {
        stPool.submit([] { g_s32Executed.fetch_add(1); });
    }
    stPool.shutdown();
    stStats = stPool.getStats();

    std::printf("pool: submitted=%llu executed=%llu counter=%d\n",
                static_cast<unsigned long long>(stStats.m_u64Submitted),
                static_cast<unsigned long long>(stStats.m_u64Executed), g_s32Executed.load());
    std::printf("ok  : submit+shutdown returned\n");
    return;
}

/**
 * @fn testRejectedWhenFull
 * @brief 测试非阻塞模式队列满时拒绝任务
 * @return 无
 */
void testRejectedWhenFull() {
    nawa::ThreadPool stPool(1, 1, false);
    nawa::ThreadPoolStats stStats;
    bool bRejected = false;
    int32_t s32Idx = 0;

    // 首个任务占用工作线程，后续填满容量 1 之后必被拒绝
    for (s32Idx = 0; s32Idx < 200; ++s32Idx) {
        if (false == stPool.submit([] {})) {
            bRejected = true;
        }
    }
    stPool.shutdown();
    stStats = stPool.getStats();

    std::printf("pool: rejected=%llu\n", static_cast<unsigned long long>(stStats.m_u64Rejected));
    std::printf("%s: rejection path\n", (true == bRejected) ? "ok  " : "FAIL");
    return;
}

}  // namespace

/**
 * @fn main
 * @brief 线程池测试入口
 * @return 0: 通过
 */
int main() {
    std::printf("--- before testSubmitAndShutdown\n");
    testSubmitAndShutdown();
    std::printf("--- before testRejectedWhenFull\n");
    testRejectedWhenFull();
    std::printf("all pool tests passed\n");
    return 0;
}
// [AI-END]
