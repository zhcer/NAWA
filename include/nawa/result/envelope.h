/**
 * @file envelope.h
 * @brief 结果报文 ResultEnvelope 与 JSON 序列化
 * @date 2026-12-06
 * @details schema 带版本号，字段稳定，供外部模块对接
 */
// [AI-BEGIN]
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "nawa/common/result.h"

namespace nawa {

// 结果封装层：交给上报层的唯一报文格式。
struct ResultEnvelope {
    std::string m_sSchema = "nawa.result/1";
    std::string m_sStreamId;
    uint64_t m_u64FrameId = 0;
    int64_t m_s64TsNs = 0;
    int32_t m_s32ImageWidth = 0;
    int32_t m_s32ImageHeight = 0;
    std::map<std::string, double> m_mapLatencyMs;
    std::string m_sStatus = "ok";
    std::string m_sError;
    std::vector<Detection> m_vecDetections;
    std::vector<Track> m_vecTracks;
    std::vector<Classification> m_vecClassifications;
    std::vector<AudioEvent> m_vecAudioEvents;  // TODO(audio): 序列化为 []
};

/**
 * @fn envelopeToJson
 * @brief 将结果报文序列化为单行 JSON
 * @param[in] stEnv 结果报文
 * @return JSON 字符串
 */
std::string envelopeToJson(const ResultEnvelope& stEnv);

}  // namespace nawa
// [AI-END]
