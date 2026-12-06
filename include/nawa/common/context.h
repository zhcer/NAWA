/**
 * @file context.h
 * @brief 每帧结果上下文 PipelineContext：各阶段写入自己的槽位
 * @date 2026-12-06
 * @details 每个阶段只写自己的字段，并行分支不争用
 */
// [AI-BEGIN]
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "nawa/common/audio.h"
#include "nawa/common/frame.h"
#include "nawa/common/result.h"
#include "nawa/common/types.h"

namespace nawa {

struct StageTrace {
    std::string m_sStage;
    double m_d64Ms = 0.0;
    int64_t m_s64StartNs = 0;
};

// 结果数据流载体：每帧创建，各阶段逐步完善；每个阶段只写自己的槽位，
// 因此并行分支不会争用同一字段。
struct PipelineContext {
    uint64_t m_u64FrameId = 0;
    std::string m_sStreamId;
    TimePoint m_tpCapture{};
    FrameHandle m_spImage;

    // TODO(audio): NAWA_WITH_AUDIO 关闭时恒为空
    std::vector<AudioChunk> m_vecAudio;

    std::vector<Detection> m_vecDetections;
    std::vector<Track> m_vecTracks;
    std::vector<Classification> m_vecClassifications;
    std::vector<AudioEvent> m_vecAudioEvents;

    std::vector<StageTrace> m_vecTrace;
    Status m_enStatus = Status::NAWA_STATUS_OK;
    std::string m_sError;
    int64_t m_s64LatencyTotalUs = 0;

    mutable std::mutex m_mu;

    /**
     * @fn addTrace
     * @brief 追加一条阶段耗时记录
     * @param[in] sStage 阶段名
     * @param[in] d64Ms 耗时毫秒
     * @param[in] s64StartNs 起始纳秒时间戳
     * @return 无
     */
    void addTrace(const std::string& sStage, double d64Ms, int64_t s64StartNs) {
        std::lock_guard<std::mutex> stLock(m_mu);
        StageTrace stTrace;

        stTrace.m_sStage = sStage;
        stTrace.m_d64Ms = d64Ms;
        stTrace.m_s64StartNs = s64StartNs;
        m_vecTrace.push_back(std::move(stTrace));
        return;
    }

    /**
     * @fn setError
     * @brief 设置错误状态与错误信息
     * @param[in] sMsg 错误信息
     * @return 无
     */
    void setError(const std::string& sMsg) {
        std::lock_guard<std::mutex> stLock(m_mu);

        m_enStatus = Status::NAWA_STATUS_ERROR;
        m_sError = sMsg;
        return;
    }

    /**
     * @fn PipelineContext
     * @brief 默认构造函数
     * @return 无
     */
    PipelineContext() = default;

    /**
     * @fn PipelineContext
     * @brief 拷贝构造函数（互斥量不参与拷贝）
     * @param[in] stOther 源对象
     * @return 无
     */
    PipelineContext(const PipelineContext& stOther) : m_mu() { copyFrom(stOther); }

    /**
     * @fn operator=
     * @brief 拷贝赋值运算符
     * @param[in] stOther 源对象
     * @return 自身引用
     */
    PipelineContext& operator=(const PipelineContext& stOther) {
        if (this != &stOther) {
            copyFrom(stOther);
        }
        return *this;
    }

private:
    /**
     * @fn copyFrom
     * @brief 从源对象复制全部数据字段
     * @param[in] stOther 源对象
     * @return 无
     */
    void copyFrom(const PipelineContext& stOther) {
        std::lock_guard<std::mutex> stLock(stOther.m_mu);

        m_u64FrameId = stOther.m_u64FrameId;
        m_sStreamId = stOther.m_sStreamId;
        m_tpCapture = stOther.m_tpCapture;
        m_spImage = stOther.m_spImage;
        m_vecAudio = stOther.m_vecAudio;
        m_vecDetections = stOther.m_vecDetections;
        m_vecTracks = stOther.m_vecTracks;
        m_vecClassifications = stOther.m_vecClassifications;
        m_vecAudioEvents = stOther.m_vecAudioEvents;
        m_vecTrace = stOther.m_vecTrace;
        m_enStatus = stOther.m_enStatus;
        m_sError = stOther.m_sError;
        m_s64LatencyTotalUs = stOther.m_s64LatencyTotalUs;
        return;
    }
};

using PipelineContextPtr = std::shared_ptr<PipelineContext>;

}  // namespace nawa
// [AI-END]
