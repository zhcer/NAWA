/**
 * @file frame_pool.h
 * @brief 帧缓冲池：槽位复用与零拷贝句柄回收
 * @date 2026-12-06
 */
// [AI-BEGIN]
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "nawa/common/frame.h"

namespace nawa {

// 预分配帧缓冲环。最后一个 FrameHandle 析构时槽位归还帧池（零拷贝所有权转移）。
class FramePool {
public:
    /**
     * @fn FramePool
     * @brief 构造帧池
     * @param[in] s32Slots 槽位数量
     * @param[in] szBytesPerSlot 每个槽位字节数
     * @return 无
     */
    FramePool(int32_t s32Slots, size_t szBytesPerSlot);

    /**
     * @fn acquire
     * @brief 获取一个空闲帧
     * @return 帧句柄，池耗尽时返回 nullptr（由调用方决定丢弃策略）
     */
    FrameHandle acquire();

    /**
     * @fn getFreeCount
     * @brief 获取空闲槽位数量
     * @return 空闲槽位数
     */
    size_t getFreeCount() const;

    /**
     * @fn getSlotCount
     * @brief 获取槽位总数
     * @return 槽位总数
     */
    int32_t getSlotCount() const;

private:
    /**
     * @fn release
     * @brief 归还槽位
     * @param[in] s32Idx 槽位下标
     * @return 无
     */
    void release(int32_t s32Idx);

    std::vector<std::shared_ptr<Buffer>> m_vecSlots;
    std::vector<int32_t> m_vecFree;
    mutable std::mutex m_mu;
};

}  // namespace nawa
// [AI-END]
