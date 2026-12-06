/**
 * @file frame_pool.cpp
 * @brief 帧池槽位分配与归还实现
 * @date 2026-12-06
 */
// [AI-BEGIN]
#include "nawa/io/frame_pool.h"

namespace nawa {

/**
 * @fn FramePool
 * @brief 构造帧池并预分配槽位
 * @param[in] s32Slots 槽位数量
 * @param[in] szBytesPerSlot 每个槽位字节数
 * @return 无
 */
FramePool::FramePool(int32_t s32Slots, size_t szBytesPerSlot) {
    int32_t s32Count = s32Slots;
    int32_t s32Idx = 0;

    if (1 > s32Count) {
        s32Count = 1;
    }
    m_vecSlots.reserve(static_cast<size_t>(s32Count));
    for (s32Idx = 0; s32Idx < s32Count; ++s32Idx) {
        m_vecSlots.push_back(std::make_shared<Buffer>(szBytesPerSlot));
        m_vecFree.push_back(s32Count - 1 - s32Idx);
    }
    return;
}

/**
 * @fn acquire
 * @brief 获取一个空闲帧
 * @return 帧句柄，池耗尽时返回 nullptr
 */
FrameHandle FramePool::acquire() {
    FrameHandle spRet;
    FramePool* pSelf = this;
    int32_t s32Idx = -1;
    bool bGot = false;

    do {
        {
            std::lock_guard<std::mutex> stLock(m_mu);
            if (m_vecFree.empty()) {
                break;
            }
            s32Idx = m_vecFree.back();
            m_vecFree.pop_back();
        }
        bGot = true;

        spRet = FrameHandle(new Frame(), [pSelf, s32Idx](Frame* pFrame) {
            pSelf->release(s32Idx);
            delete pFrame;
        });
        spRet->m_spBuffer = m_vecSlots[static_cast<size_t>(s32Idx)];
    } while (0);

    if (false == bGot) {
        spRet.reset();
    }
    return spRet;
}

/**
 * @fn release
 * @brief 归还槽位
 * @param[in] s32Idx 槽位下标
 * @return 无
 */
void FramePool::release(int32_t s32Idx) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_vecFree.push_back(s32Idx);
    return;
}

/**
 * @fn getFreeCount
 * @brief 获取空闲槽位数量
 * @return 空闲槽位数
 */
size_t FramePool::getFreeCount() const {
    size_t szRet = 0;

    {
        std::lock_guard<std::mutex> stLock(m_mu);
        szRet = m_vecFree.size();
    }
    return szRet;
}

/**
 * @fn getSlotCount
 * @brief 获取槽位总数
 * @return 槽位总数
 */
int32_t FramePool::getSlotCount() const {
    int32_t s32Ret = 0;

    s32Ret = static_cast<int32_t>(m_vecSlots.size());
    return s32Ret;
}

}  // namespace nawa
// [AI-END]
