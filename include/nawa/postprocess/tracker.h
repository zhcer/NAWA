/**
 * @file tracker.h
 * @brief 轻量多目标关联：按 IoU 贪心匹配，为每个目标维护独立 ID 与存活时长
 * @date 2026-12-06
 * @details 只做「同一目标跨帧关联」，不含卡尔曼滤波与外观特征，供叠加显示与报文使用
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "nawa/common/result.h"

namespace nawa {

// 单个跟踪目标的状态
struct TrackState {
    int32_t m_s32Id = -1;
    int32_t m_s32ClassId = -1;
    BBox m_stBox;
    double m_d64FirstSec = 0.0;   // 首次出现时间
    double m_d64LastSec = 0.0;    // 最近命中时间
    int32_t m_s32Hits = 0;        // 累计命中帧数
    int32_t m_s32Missed = 0;      // 连续丢失帧数
};

/**
 * @class SimpleTracker
 * @brief 贪心 IoU 关联器：给检测框分配稳定 ID，并计算目标已持续时间
 */
class SimpleTracker {
public:
    /**
     * @fn SimpleTracker
     * @brief 构造跟踪器
     * @param[in] f32IouThresh 关联所需的最小 IoU
     * @param[in] s32MaxMissed 连续丢失多少帧后删除目标
     * @return 无
     */
    explicit SimpleTracker(float f32IouThresh = 0.3f, int32_t s32MaxMissed = 15);

    /**
     * @fn update
     * @brief 用当前帧检测结果更新跟踪状态，并回写 trackId / ageSec
     * @param[inout] vecDets 当前帧检测（原地写入 m_s32TrackId 与 m_f32AgeSec）
     * @param[in] d64NowSec 当前帧时间（秒，单调递增）
     * @return 无
     */
    void update(std::vector<Detection>& vecDets, double d64NowSec);

    /**
     * @fn reset
     * @brief 清空所有目标（切换数据源时调用）
     * @return 无
     */
    void reset();

    /**
     * @fn getTrackCount
     * @brief 获取当前存活目标数
     * @return 目标数
     */
    size_t getTrackCount() const;

    /**
     * @fn getActiveTracks
     * @brief 获取当前存活目标（只读，供调试或上报使用）
     * @return 目标列表
     */
    const std::vector<TrackState>& getActiveTracks() const;

private:
    std::vector<TrackState> m_vecTracks;
    float m_f32IouThresh = 0.3f;
    int32_t m_s32MaxMissed = 15;
    int32_t m_s32NextId = 1;
};

/**
 * @fn computeIou
 * @brief 计算两个包围盒的交并比
 * @param[in] stA 包围盒 A
 * @param[in] stB 包围盒 B
 * @return IoU，无交集时返回 0
 */
float computeIou(const BBox& stA, const BBox& stB);

}  // namespace nawa
