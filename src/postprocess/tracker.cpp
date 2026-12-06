/**
 * @file tracker.cpp
 * @brief 贪心 IoU 多目标关联实现
 * @date 2026-12-06
 * @details 复杂度 O(N*M)，检测数在几十量级时足够；不做状态预测，快速移动目标会出现 ID 切换
 */
#include "nawa/postprocess/tracker.h"

#include <algorithm>

namespace nawa {

/**
 * @fn computeIou
 * @brief 计算两个包围盒的交并比
 * @param[in] stA 包围盒 A
 * @param[in] stB 包围盒 B
 * @return IoU，无交集时返回 0
 */
float computeIou(const BBox& stA, const BBox& stB) {
    float f32Ret = 0.f;
    float f32InterW = 0.f;
    float f32InterH = 0.f;
    float f32Inter = 0.f;
    float f32Union = 0.f;

    do {
        f32InterW = std::min(stA.m_f32X2, stB.m_f32X2) - std::max(stA.m_f32X1, stB.m_f32X1);
        f32InterH = std::min(stA.m_f32Y2, stB.m_f32Y2) - std::max(stA.m_f32Y1, stB.m_f32Y1);
        if (f32InterW <= 0.f || f32InterH <= 0.f) {
            break;
        }
        f32Inter = f32InterW * f32InterH;
        f32Union = stA.getArea() + stB.getArea() - f32Inter;
        if (f32Union <= 0.f) {
            break;
        }
        f32Ret = f32Inter / f32Union;
    } while (0);

    return f32Ret;
}

/**
 * @fn SimpleTracker
 * @brief 构造跟踪器
 * @param[in] f32IouThresh 关联所需的最小 IoU
 * @param[in] s32MaxMissed 连续丢失多少帧后删除目标
 * @return 无
 */
SimpleTracker::SimpleTracker(float f32IouThresh, int32_t s32MaxMissed)
    : m_f32IouThresh((0.f < f32IouThresh) ? f32IouThresh : 0.3f),
      m_s32MaxMissed((0 < s32MaxMissed) ? s32MaxMissed : 15) {
    return;
}

/**
 * @fn update
 * @brief 用当前帧检测结果更新跟踪状态，并回写 trackId / ageSec
 * @param[inout] vecDets 当前帧检测
 * @param[in] d64NowSec 当前帧时间（秒）
 * @return 无
 */
void SimpleTracker::update(std::vector<Detection>& vecDets, double d64NowSec) {
    std::vector<bool> vecTrackUsed;
    std::vector<bool> vecDetUsed;
    size_t szTrack = 0;
    size_t szDet = 0;
    size_t szBestDet = 0;
    size_t szOldTrackCount = 0;
    float f32BestIou = 0.f;
    float f32Iou = 0.f;
    TrackState stNew;

    do {
        szOldTrackCount = m_vecTracks.size();
        vecTrackUsed.assign(m_vecTracks.size(), false);
        vecDetUsed.assign(vecDets.size(), false);

        // 贪心：每个目标挑一个同类且 IoU 最大的未占用检测
        for (szTrack = 0; szTrack < m_vecTracks.size(); ++szTrack) {
            szBestDet = vecDets.size();
            f32BestIou = m_f32IouThresh;
            for (szDet = 0; szDet < vecDets.size(); ++szDet) {
                if (true == vecDetUsed[szDet]) {
                    continue;
                }
                if (vecDets[szDet].m_s32ClassId != m_vecTracks[szTrack].m_s32ClassId) {
                    continue;
                }
                f32Iou = computeIou(m_vecTracks[szTrack].m_stBox, vecDets[szDet].m_stBox);
                if (f32Iou >= f32BestIou) {
                    f32BestIou = f32Iou;
                    szBestDet = szDet;
                }
            }
            if (vecDets.size() == szBestDet) {
                continue;
            }
            vecTrackUsed[szTrack] = true;
            vecDetUsed[szBestDet] = true;
            m_vecTracks[szTrack].m_stBox = vecDets[szBestDet].m_stBox;
            m_vecTracks[szTrack].m_d64LastSec = d64NowSec;
            ++m_vecTracks[szTrack].m_s32Hits;
            m_vecTracks[szTrack].m_s32Missed = 0;
            vecDets[szBestDet].m_s32TrackId = m_vecTracks[szTrack].m_s32Id;
            vecDets[szBestDet].m_f32AgeSec =
                static_cast<float>(d64NowSec - m_vecTracks[szTrack].m_d64FirstSec);
        }

        // 未匹配的检测 → 新建目标
        for (szDet = 0; szDet < vecDets.size(); ++szDet) {
            if (true == vecDetUsed[szDet]) {
                continue;
            }
            stNew = TrackState();
            stNew.m_s32Id = m_s32NextId;
            stNew.m_s32ClassId = vecDets[szDet].m_s32ClassId;
            stNew.m_stBox = vecDets[szDet].m_stBox;
            stNew.m_d64FirstSec = d64NowSec;
            stNew.m_d64LastSec = d64NowSec;
            stNew.m_s32Hits = 1;
            ++m_s32NextId;
            m_vecTracks.push_back(stNew);
            vecDets[szDet].m_s32TrackId = stNew.m_s32Id;
            vecDets[szDet].m_f32AgeSec = 0.f;
        }

        // 未匹配的目标累计丢失，超限后删除
        // 注意：只遍历本轮开始前就存在的目标（新建目标刚命中过，不能计入丢失）
        for (szTrack = 0; szTrack < szOldTrackCount; ++szTrack) {
            if (true == vecTrackUsed[szTrack]) {
                continue;
            }
            ++m_vecTracks[szTrack].m_s32Missed;
        }
        m_vecTracks.erase(std::remove_if(m_vecTracks.begin(), m_vecTracks.end(),
                                         [this](const TrackState& stState) {
                                             return stState.m_s32Missed > m_s32MaxMissed;
                                         }),
                          m_vecTracks.end());
    } while (0);

    return;
}

/**
 * @fn reset
 * @brief 清空所有目标
 * @return 无
 */
void SimpleTracker::reset() {
    m_vecTracks.clear();
    m_s32NextId = 1;
    return;
}

/**
 * @fn getTrackCount
 * @brief 获取当前存活目标数
 * @return 目标数
 */
size_t SimpleTracker::getTrackCount() const { return m_vecTracks.size(); }

/**
 * @fn getActiveTracks
 * @brief 获取当前存活目标
 * @return 目标列表
 */
const std::vector<TrackState>& SimpleTracker::getActiveTracks() const { return m_vecTracks; }

}  // namespace nawa
