/**
 * @file result.h
 * @brief 结果基础类型：BBox、Detection、Track、Classification、AudioEvent
 * @date 2026-12-06
 */
// [AI-BEGIN]
#pragma once

#include <cstdint>
#include <string>

namespace nawa {

struct BBox {
    float m_f32X1 = 0.f;
    float m_f32Y1 = 0.f;
    float m_f32X2 = 0.f;
    float m_f32Y2 = 0.f;

    /**
     * @fn getArea
     * @brief 计算包围盒面积
     * @return 面积
     */
    float getArea() const;
};

struct Detection {
    BBox m_stBox;
    float m_f32Score = 0.f;
    int32_t m_s32ClassId = -1;
    std::string m_sLabel;
    int32_t m_s32TrackId = -1;  // 跟踪 ID，-1 表示未关联（未启用跟踪或首帧失败）
    float m_f32AgeSec = 0.f;    // 该目标已持续的时间（秒），由跟踪器维护
};

struct Track {
    int32_t m_s32TrackId = -1;
    BBox m_stBox;
    int32_t m_s32ClassId = -1;
};

struct Classification {
    int32_t m_s32ClassId = -1;
    float m_f32Score = 0.f;
    std::string m_sLabel;
    BBox m_stBox;
    bool m_bHasBox = false;
};

// TODO(audio): 待音频事件实现后填充
struct AudioEvent {
    std::string m_sType;
    float m_f32Score = 0.f;
    int64_t m_s64StartNs = 0;
    int64_t m_s64EndNs = 0;
};

}  // namespace nawa
// [AI-END]
