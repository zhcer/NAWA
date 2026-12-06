/**
 * @file frame.h
 * @brief 采集帧 Frame 与句柄：图像视图 + 帧池槽位共享所有权
 * @date 2026-12-06
 * @details 零拷贝：句柄析构时槽位自动归还帧池
 */
// [AI-BEGIN]
#pragma once

#include <memory>

#include "nawa/common/types.h"

namespace nawa {

// 采集帧：生命周期由 shared_ptr 管理，帧池通过自定义删除器回收槽位
struct Frame {
    uint64_t m_u64Id = 0;
    std::string m_sStreamId;
    TimePoint m_tpCapture{};
    int32_t m_s32Width = 0;
    int32_t m_s32Height = 0;
    int32_t m_s32Stride = 0;
    PixelFormat m_enFormat = PixelFormat::NAWA_PIXEL_FORMAT_BGR8;
    std::shared_ptr<Buffer> m_spBuffer;

    /**
     * @fn getView
     * @brief 获取该帧的可写图像视图
     * @return 图像视图
     */
    ImageView getView() {
        ImageView stView;

        if (m_spBuffer.get() != nullptr) {
            stView.m_pData = m_spBuffer->getPtr();
            stView.m_s32Width = m_s32Width;
            stView.m_s32Height = m_s32Height;
            stView.m_s32Stride = m_s32Stride;
            stView.m_enFormat = m_enFormat;
        }
        return stView;
    }

    /**
     * @fn getView
     * @brief 获取该帧的只读图像视图
     * @return 图像视图
     */
    ImageView getView() const {
        ImageView stView;

        if (m_spBuffer.get() != nullptr) {
            stView.m_pData = const_cast<uint8_t*>(m_spBuffer->getPtr());
            stView.m_s32Width = m_s32Width;
            stView.m_s32Height = m_s32Height;
            stView.m_s32Stride = m_s32Stride;
            stView.m_enFormat = m_enFormat;
        }
        return stView;
    }
};

using FrameHandle = std::shared_ptr<Frame>;

}  // namespace nawa
// [AI-END]
