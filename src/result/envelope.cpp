/**
 * @file envelope.cpp
 * @brief 结果报文 JSON 组装实现
 * @date 2026-12-06
 */
// [AI-BEGIN]
#include "nawa/result/envelope.h"

#include "nlohmann/json.hpp"

namespace nawa {
namespace {

/**
 * @fn bboxToJson
 * @brief 将包围盒序列化为 JSON
 * @param[in] stBox 包围盒
 * @return JSON 对象
 */
nlohmann::json bboxToJson(const BBox& stBox) {
    nlohmann::json jRet;

    jRet = {{"x1", stBox.m_f32X1},
            {"y1", stBox.m_f32Y1},
            {"x2", stBox.m_f32X2},
            {"y2", stBox.m_f32Y2}};
    return jRet;
}

}  // namespace

/**
 * @fn envelopeToJson
 * @brief 将结果报文序列化为单行 JSON
 * @param[in] stEnv 结果报文
 * @return JSON 字符串
 */
std::string envelopeToJson(const ResultEnvelope& stEnv) {
    using nlohmann::json;
    json jRoot;
    json jDets = json::array();
    json jTracks = json::array();
    json jClasses = json::array();
    json jAudio = json::array();
    json jItem;

    jRoot["schema"] = stEnv.m_sSchema;
    jRoot["stream_id"] = stEnv.m_sStreamId;
    jRoot["frame_id"] = stEnv.m_u64FrameId;
    jRoot["ts_ns"] = stEnv.m_s64TsNs;
    jRoot["image"] = {{"width", stEnv.m_s32ImageWidth}, {"height", stEnv.m_s32ImageHeight}};
    jRoot["latency_ms"] = stEnv.m_mapLatencyMs;
    jRoot["status"] = stEnv.m_sStatus;
    if (false == stEnv.m_sError.empty()) {
        jRoot["error"] = stEnv.m_sError;
    }

    for (const auto& stDet : stEnv.m_vecDetections) {
        jItem = {{"class_id", stDet.m_s32ClassId},
                 {"label", stDet.m_sLabel},
                 {"score", stDet.m_f32Score},
                 {"bbox", bboxToJson(stDet.m_stBox)}};
        // 仅在启用跟踪时输出，保持旧字段对下游完全兼容
        if (0 <= stDet.m_s32TrackId) {
            jItem["track_id"] = stDet.m_s32TrackId;
            jItem["age_ms"] = static_cast<int64_t>(stDet.m_f32AgeSec * 1000.f);
        }
        jDets.push_back(std::move(jItem));
    }
    jRoot["detections"] = std::move(jDets);

    for (const auto& stTrack : stEnv.m_vecTracks) {
        jTracks.push_back({{"track_id", stTrack.m_s32TrackId},
                           {"class_id", stTrack.m_s32ClassId},
                           {"bbox", bboxToJson(stTrack.m_stBox)}});
    }
    jRoot["tracks"] = std::move(jTracks);

    for (const auto& stCls : stEnv.m_vecClassifications) {
        jItem = {{"class_id", stCls.m_s32ClassId},
                 {"label", stCls.m_sLabel},
                 {"score", stCls.m_f32Score}};
        if (true == stCls.m_bHasBox) {
            jItem["bbox"] = bboxToJson(stCls.m_stBox);
        }
        jClasses.push_back(std::move(jItem));
    }
    jRoot["classifications"] = std::move(jClasses);

    // TODO(audio): 始终输出空数组，保证下游 schema 稳定
    for (const auto& stEvent : stEnv.m_vecAudioEvents) {
        jAudio.push_back({{"type", stEvent.m_sType},
                          {"score", stEvent.m_f32Score},
                          {"start_ns", stEvent.m_s64StartNs},
                          {"end_ns", stEvent.m_s64EndNs}});
    }
    jRoot["audio_events"] = std::move(jAudio);

    return jRoot.dump();
}

}  // namespace nawa
// [AI-END]
