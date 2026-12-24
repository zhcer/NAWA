/**
 * @file audio_processing.cpp
 * @brief 通用音频处理管线实现：队列、分帧、参考时间轴、后端正向、指标与会话
 * @date 2026-12-20
 */
// [AI-BEGIN]
#include "nawa/audio/processing/audio_processing.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>

#include "nlohmann/json.hpp"
#include "nawa/audio/wake_runtime.h"

namespace nawa {
namespace {

/// 指标滚动窗口时长（毫秒）
constexpr int32_t kMetricsWindowMs = 6000;

int64_t steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/**
 * @fn percentileValue
 * @brief 就近取百分位值（会就地排序传入数组）
 * @param[inout] vecValues 样本
 * @param[in] d64P 百分位（0..1）
 * @return 百分位值；空数组返回 0
 */
double percentileValue(std::vector<double>& vecValues, double d64P) {
    double d64Ret = 0.0;

    if (false == vecValues.empty()) {
        std::sort(vecValues.begin(), vecValues.end());
        size_t szIdx = static_cast<size_t>(std::ceil(d64P * vecValues.size())) - 1;
        szIdx = std::min(szIdx, vecValues.size() - 1);
        d64Ret = vecValues[szIdx];
    }
    return d64Ret;
}

}  // namespace

// ---------------- AudioPositionConverter ----------------
void AudioPositionConverter::configure(int32_t s32ClientRate, int32_t s32DeviceRate) {
    m_s32ClientRate = std::max(1, s32ClientRate);
    m_s32DeviceRate = std::max(1, s32DeviceRate);
    reset();
    return;
}

void AudioPositionConverter::reset() {
    m_bHasPrev = false;
    m_bPrevWasFirst = false;
    m_bModeLocked = false;
    m_bUseDeviceScale = (m_s32DeviceRate != m_s32ClientRate);
    m_u64PrevDevicePos = 0;
    m_s64PrevOutStart = 0;
    m_u32PrevFrames = 0;
    return;
}

int64_t AudioPositionConverter::scalePosition(uint64_t u64DevicePosition) const {
    int64_t s64Ret = static_cast<int64_t>(u64DevicePosition);

    if (true == m_bUseDeviceScale && m_s32DeviceRate != m_s32ClientRate) {
        const double d64Scaled = static_cast<double>(u64DevicePosition) *
                                 static_cast<double>(m_s32ClientRate) /
                                 static_cast<double>(m_s32DeviceRate);

        s64Ret = static_cast<int64_t>(std::llround(d64Scaled));
    }
    return s64Ret;
}

int64_t AudioPositionConverter::convert(uint64_t u64DevicePosition, uint32_t u32Frames,
                                        uint32_t u32Flags, bool& bReset) {
    int64_t s64OutStart = 0;
    const bool bSameRate = (m_s32DeviceRate == m_s32ClientRate);
    const bool bRawDisc = 0 != (u32Flags & NAWA_AUDIO_FLAG_DISCONTINUITY);
    bool bBackward = false;
    bool bMatchDevice = false;
    bool bMatchClient = false;

    bReset = false;
    if (false == m_bHasPrev) {
        bReset = true;
        m_bUseDeviceScale = false == bSameRate;
        s64OutStart = scalePosition(u64DevicePosition);
    } else {
        if (u64DevicePosition < m_u64PrevDevicePos) {
            bBackward = true;
        } else {
            const double d64Delta =
                static_cast<double>(u64DevicePosition - m_u64PrevDevicePos);
            const double d64PrevFrames = static_cast<double>(m_u32PrevFrames);
            const double d64CurFrames = static_cast<double>(u32Frames);
            auto nearFrame = [](double d64A, double d64B) {
                return std::fabs(d64A - d64B) <= 1.0 + 1e-6;
            };

            if (false == bSameRate) {
                const double d64InvRatio =
                    static_cast<double>(m_s32ClientRate) / static_cast<double>(m_s32DeviceRate);

                bMatchDevice =
                    nearFrame(d64Delta * d64InvRatio, d64PrevFrames) ||
                    (true == m_bPrevWasFirst &&
                     nearFrame(d64Delta * d64InvRatio, d64CurFrames));
                bMatchClient =
                    nearFrame(d64Delta, d64PrevFrames) ||
                    (true == m_bPrevWasFirst && nearFrame(d64Delta, d64CurFrames));
            } else {
                bMatchDevice = nearFrame(d64Delta, d64PrevFrames) ||
                               (true == m_bPrevWasFirst && nearFrame(d64Delta, d64CurFrames));
            }
        }
        if (true == m_bModeLocked && false == bSameRate) {
            // 坐标模式已锁定：不能用另一种单位把真实缺口伪装成连续
            if (true == m_bUseDeviceScale) {
                bMatchClient = false;
            } else {
                bMatchDevice = false;
            }
        }
        if (false == bRawDisc && false == bBackward && (true == bMatchDevice || true == bMatchClient)) {
            if (false == m_bModeLocked && false == bSameRate &&
                (bMatchDevice != bMatchClient)) {
                m_bUseDeviceScale = bMatchDevice;
                m_bModeLocked = true;
            }
            s64OutStart = m_s64PrevOutStart + static_cast<int64_t>(m_u32PrevFrames);
        } else {
            bReset = true;
            if (false == m_bModeLocked && false == bSameRate &&
                (bMatchDevice != bMatchClient)) {
                m_bUseDeviceScale = bMatchDevice;
            }
            s64OutStart = scalePosition(u64DevicePosition);
        }
    }
    // 首包及重置后的下一包允许出现 SRC 预热/收尾导致的帧数差
    m_bPrevWasFirst = bReset;
    m_bHasPrev = true;
    m_u64PrevDevicePos = u64DevicePosition;
    m_s64PrevOutStart = s64OutStart;
    m_u32PrevFrames = u32Frames;
    return s64OutStart;
}

// ---------------- AudioDeviceTimeline ----------------
void AudioDeviceTimeline::configure(int32_t s32SampleRate, uint64_t u64QpcFrequency) {
    m_s32SampleRate = std::max(1, s32SampleRate);
    m_u64QpcFrequency = std::max<uint64_t>(1, u64QpcFrequency);
    reset(m_u32Generation);
    return;
}

void AudioDeviceTimeline::reset(uint32_t u32Generation) {
    m_u32Generation = u32Generation;
    m_bFirst = true;
    m_bHasPrev = false;
    m_bPrevTimestampValid = false;
    m_u64PrevDeviceEnd = 0;
    m_s64PrevDeviceStart = 0;
    m_s64PrevSteadyMs = 0;
    m_d64DriftMs = 0.0;
    m_u64Discontinuities = 0;
    return;
}

AudioMappedPacket AudioDeviceTimeline::mapPacket(uint64_t u64DevicePosition, uint64_t u64QpcPosition,
                                                 int64_t s64NowQpc, int64_t s64NowSteadyMs,
                                                 uint32_t u32Flags, int32_t s32Frames) {
    AudioMappedPacket stRet;
    bool bTimestampValid = false;
    bool bDiscontinuity = false;

    stRet.m_s64StartFrame = static_cast<int64_t>(u64DevicePosition);
    bTimestampValid = (0 != u64QpcPosition) &&
                      (s64NowQpc >= static_cast<int64_t>(u64QpcPosition)) &&
                      (0 == (u32Flags & NAWA_AUDIO_FLAG_TIMESTAMP_INVALID));
    if (true == bTimestampValid) {
        const double d64DeltaMs =
            static_cast<double>(s64NowQpc - static_cast<int64_t>(u64QpcPosition)) * 1000.0 /
            static_cast<double>(m_u64QpcFrequency);

        stRet.m_s64SteadyMs =
            s64NowSteadyMs - static_cast<int64_t>(std::llround(d64DeltaMs));
    } else {
        stRet.m_u32Flags |= NAWA_AUDIO_FLAG_TIMESTAMP_INVALID;
        if (true == m_bHasPrev && true == m_bPrevTimestampValid) {
            const int64_t s64DeltaFrames =
                static_cast<int64_t>(u64DevicePosition) - m_s64PrevDeviceStart;

            stRet.m_s64SteadyMs =
                m_s64PrevSteadyMs + s64DeltaFrames * 1000 / m_s32SampleRate;
        } else {
            stRet.m_s64SteadyMs = s64NowSteadyMs;
        }
    }
    stRet.m_u32Flags |=
        (u32Flags & (NAWA_AUDIO_FLAG_SILENT | NAWA_AUDIO_FLAG_TIMESTAMP_INVALID |
                     NAWA_AUDIO_FLAG_DEVICE_ERROR));
    if (true == m_bFirst) {
        bDiscontinuity = true;
        m_bFirst = false;
    }
    if (true == m_bHasPrev && u64DevicePosition != m_u64PrevDeviceEnd) {
        bDiscontinuity = true;
    }
    if (0 != (u32Flags & NAWA_AUDIO_FLAG_DISCONTINUITY)) {
        bDiscontinuity = true;
    }
    if (true == bDiscontinuity) {
        stRet.m_u32Flags |= NAWA_AUDIO_FLAG_DISCONTINUITY;
        ++m_u64Discontinuities;
    }
    if (true == m_bHasPrev && true == bTimestampValid && true == m_bPrevTimestampValid &&
        false == bDiscontinuity) {
        const double d64ExpectedMs =
            static_cast<double>(m_s64PrevSteadyMs) +
            static_cast<double>(static_cast<int64_t>(u64DevicePosition) - m_s64PrevDeviceStart) *
                1000.0 / static_cast<double>(m_s32SampleRate);
        const double d64Drift = static_cast<double>(stRet.m_s64SteadyMs) - d64ExpectedMs;

        m_d64DriftMs = 0.9 * m_d64DriftMs + 0.1 * d64Drift;
        stRet.m_d64DriftMs = d64Drift;
    }
    m_bHasPrev = true;
    m_bPrevTimestampValid = bTimestampValid;
    m_u64PrevDeviceEnd = u64DevicePosition + static_cast<uint64_t>(std::max(0, s32Frames));
    m_s64PrevDeviceStart = static_cast<int64_t>(u64DevicePosition);
    m_s64PrevSteadyMs = stRet.m_s64SteadyMs;
    return stRet;
}

// ---------------- PlaybackVolume / PlaybackGainRamp ----------------
void PlaybackVolume::bind(std::function<float()> fnGet, std::function<void(float)> fnSet) {
    std::lock_guard<std::mutex> stLock(m_mu);
    float f32Current = 1.0F;

    m_fnGet = std::move(fnGet);
    m_fnSet = std::move(fnSet);
    if (true == static_cast<bool>(m_fnGet)) {
        f32Current = m_fnGet();
    }
    m_f32Base = std::max(0.0F, std::min(1.0F, f32Current));
    m_f32LastApplied = m_f32Base;
    m_bAttached = true;
    m_bHasApplied = false;
    return;
}

void PlaybackVolume::setRelativeGain(float f32Relative) {
    std::lock_guard<std::mutex> stLock(m_mu);

    if (true == m_bAttached && true == static_cast<bool>(m_fnSet)) {
        float f32Current = 1.0F;
        bool bHaveCurrent = false;

        if (true == static_cast<bool>(m_fnGet)) {
            f32Current = m_fnGet();
            bHaveCurrent = true;
        }
        if (true == bHaveCurrent &&
            ((true == m_bHasApplied && 0.01F < std::fabs(f32Current - m_f32LastApplied)) ||
             (false == m_bHasApplied && 0.01F < std::fabs(f32Current - m_f32Base)))) {
            // 用户中途手动调节：把当前值当作新基准，后续只做相对衰减/恢复
            m_f32Base = std::max(0.0F, std::min(1.0F, f32Current));
        }
        const float f32Target =
            std::max(0.0F, std::min(1.0F, m_f32Base * std::max(0.0F, std::min(1.0F, f32Relative))));

        m_fnSet(f32Target);
        m_f32LastApplied = f32Target;
        m_bHasApplied = true;
    }
    return;
}

void PlaybackVolume::unbind() {
    std::lock_guard<std::mutex> stLock(m_mu);

    if (true == m_bAttached) {
        float f32Current = 1.0F;
        bool bHaveCurrent = false;

        if (true == static_cast<bool>(m_fnGet)) {
            f32Current = m_fnGet();
            bHaveCurrent = true;
        }
        if (true == bHaveCurrent &&
            ((true == m_bHasApplied && 0.01F < std::fabs(f32Current - m_f32LastApplied)) ||
             (false == m_bHasApplied && 0.01F < std::fabs(f32Current - m_f32Base)))) {
            m_f32Base = std::max(0.0F, std::min(1.0F, f32Current));
        }
        if (true == static_cast<bool>(m_fnSet)) {
            m_fnSet(m_f32Base);
            m_f32LastApplied = m_f32Base;
        }
    }
    m_fnGet = nullptr;
    m_fnSet = nullptr;
    m_bAttached = false;
    m_bHasApplied = false;
    return;
}

float PlaybackVolume::baseGain() const {
    std::lock_guard<std::mutex> stLock(m_mu);

    return m_f32Base;
}

float PlaybackVolume::lastAppliedGain() const {
    std::lock_guard<std::mutex> stLock(m_mu);

    return m_f32LastApplied;
}

void PlaybackGainRamp::reset(float f32Gain) {
    const float f32Clamped = std::max(0.0F, std::min(1.0F, f32Gain));

    m_f32Current = f32Clamped;
    m_f32Start = f32Clamped;
    m_f32Target = f32Clamped;
    m_s64StartMs = 0;
    m_s32RampMs = 0;
    m_bActive = false;
    return;
}

void PlaybackGainRamp::startRamp(float f32Target, int32_t s32RampMs, int64_t s64NowMs) {
    m_f32Start = m_f32Current;
    m_f32Target = std::max(0.0F, std::min(1.0F, f32Target));
    m_s64StartMs = s64NowMs;
    m_s32RampMs = std::max(0, s32RampMs);
    if (0 == m_s32RampMs || 1e-6F > std::fabs(m_f32Target - m_f32Current)) {
        m_f32Current = m_f32Target;
        m_bActive = false;
    } else {
        m_bActive = true;
    }
    return;
}

float PlaybackGainRamp::update(int64_t s64NowMs) {
    if (true == m_bActive) {
        const int64_t s64Elapsed = std::max<int64_t>(0, s64NowMs - m_s64StartMs);

        if (s64Elapsed >= m_s32RampMs) {
            m_f32Current = m_f32Target;
            m_bActive = false;
        } else {
            const double d64T = static_cast<double>(s64Elapsed) / static_cast<double>(m_s32RampMs);

            m_f32Current =
                m_f32Start + (m_f32Target - m_f32Start) * static_cast<float>(d64T);
        }
    }
    return m_f32Current;
}

namespace {

/// 线性重采样（P0 参考路径用，够清晰且可测）
void resampleLinear(const float* pIn, int32_t s32InRate, int32_t s32Count, int32_t s32OutRate,
                    std::vector<float>& vecOut) {
    if (s32InRate == s32OutRate || s32Count <= 0) {
        vecOut.assign(pIn, pIn + std::max(0, s32Count));
        return;
    }
    const double d64Ratio = static_cast<double>(s32OutRate) / static_cast<double>(s32InRate);
    const size_t szOut = static_cast<size_t>(std::llround(s32Count * d64Ratio));
    vecOut.resize(szOut);
    for (size_t szI = 0; szI < szOut; ++szI) {
        const double d64Pos = static_cast<double>(szI) / d64Ratio;
        const size_t szI0 = std::min(static_cast<size_t>(d64Pos), static_cast<size_t>(s32Count - 1));
        const size_t szI1 = std::min(szI0 + 1, static_cast<size_t>(s32Count - 1));
        const double d64Frac = d64Pos - static_cast<double>(szI0);
        vecOut[szI] = static_cast<float>(pIn[szI0] * (1.0 - d64Frac) + pIn[szI1] * d64Frac);
    }
}

/// 旁路后端
class BypassProcessor final : public IAudioProcessor {
public:
    bool init(const AudioProcessingConfig&, int32_t s32SampleRate, int32_t s32FrameSamples,
              std::string& sErr) override {
        bool bRet = false;

        if (kAudioProcessRate == s32SampleRate && 0 < s32FrameSamples) {
            bRet = true;
        } else {
            sErr = "bypass requires 16000 Hz and positive frame size";
        }
        return bRet;
    }

    bool process(const float* pCapture, const float*, int32_t s32Frames, float* pOut) override {
        bool bRet = false;

        if (nullptr != pCapture && nullptr != pOut && 0 < s32Frames) {
            if (pCapture != pOut) {
                std::memmove(pOut, pCapture, static_cast<size_t>(s32Frames) * sizeof(float));
            }
            bRet = true;
        }
        return bRet;
    }

    void reset() override { return; }
    const char* name() const override { return "bypass"; }
};

const char* backendName(EAudioBackend enBackend) {
    const char* pRet = "legacy";

    if (EAudioBackend::BYPASS == enBackend) {
        pRet = "bypass";
    } else if (EAudioBackend::WEBRTC == enBackend) {
        pRet = "webrtc";
    }
    return pRet;
}

/// 带在途计数的回调登记项：注销时等待已复制的回调执行完
struct TapEntry {
    std::mutex m_mu;
    std::condition_variable m_cv;
    std::function<void(const int16_t*, int32_t, int32_t, int64_t)> m_fn;
    std::atomic<int32_t> m_s32InFlight{0};
};

struct GainEntry {
    std::mutex m_mu;
    std::condition_variable m_cv;
    std::function<void(float)> m_fn;
    std::atomic<int32_t> m_s32InFlight{0};
};

std::mutex g_tapMu;
std::shared_ptr<TapEntry> g_tap;
std::mutex g_gainMu;
std::shared_ptr<GainEntry> g_gainHook;
std::mutex g_snapMu;
std::string g_snapJson = "{\"available\":false,\"reason\":\"audio processing not started\"}";

}  // namespace

// ---------------- AudioPacketQueue ----------------
void AudioPacketQueue::configure(size_t szMaxFrames) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_szCapacity = std::max<size_t>(1, szMaxFrames);
    m_deq.clear();
    m_szDepth = 0;
    m_szPeakDepth = 0;
    return;
}

bool AudioPacketQueue::push(AudioPacket&& stPacket) {
    bool bRet = false;

    {
        std::lock_guard<std::mutex> stLock(m_mu);
        const size_t szFrames = stPacket.m_vecPcm.size();

        if (szFrames <= m_szCapacity) {
            while (false == m_deq.empty() && m_szCapacity < m_szDepth + szFrames) {
                const size_t szDrop = m_deq.front().m_vecPcm.size();

                m_szDepth -= szDrop;
                m_u64DroppedFrames += szDrop;
                m_deq.pop_front();
                ++m_u64DroppedPackets;
            }
            m_deq.push_back(std::move(stPacket));
            m_szDepth += szFrames;
            m_szPeakDepth = std::max(m_szPeakDepth, m_szDepth);
            bRet = true;
        } else {
            ++m_u64DroppedPackets;
            m_u64DroppedFrames += szFrames;
        }
    }
    return bRet;
}

bool AudioPacketQueue::tryPop(AudioPacket& stPacket) {
    bool bRet = false;

    {
        std::lock_guard<std::mutex> stLock(m_mu);

        if (false == m_deq.empty()) {
            stPacket = std::move(m_deq.front());
            m_deq.pop_front();
            m_szDepth -= stPacket.m_vecPcm.size();
            bRet = true;
        }
    }
    return bRet;
}

void AudioPacketQueue::clear() {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_deq.clear();
    m_szDepth = 0;
    return;
}

size_t AudioPacketQueue::depthFrames() const {
    std::lock_guard<std::mutex> stLock(m_mu);
    return m_szDepth;
}

uint64_t AudioPacketQueue::droppedPackets() const {
    std::lock_guard<std::mutex> stLock(m_mu);
    return m_u64DroppedPackets;
}

uint64_t AudioPacketQueue::droppedFrames() const {
    std::lock_guard<std::mutex> stLock(m_mu);
    return m_u64DroppedFrames;
}

// ---------------- AudioFrameAssembler ----------------
void AudioFrameAssembler::configure(int32_t s32FrameSamples) {
    m_s32FrameSamples = std::max(1, s32FrameSamples);
    reset();
    return;
}

void AudioFrameAssembler::reset() {
    m_vecCarry.clear();
    m_s64CarryStartFrame = 0;
    m_s64CarrySteadyMs = 0;
    m_u32Generation = 0;
    m_u32Flags = NAWA_AUDIO_FLAG_NONE;
    return;
}

void AudioFrameAssembler::push(const AudioPacket& stPacket, std::vector<AudioFrame>& vecOut) {
    const int32_t s32Rate = kAudioProcessRate;
    int32_t s32Frames = 0;

    if (stPacket.m_vecPcm.empty() || kAudioProcessRate != stPacket.m_s32SampleRate) {
        return;
    }
    // 不连续或代次切换：丢弃跨包余数，重新对齐，避免拼接出不连续语句
    if (0 != (stPacket.m_u32Flags & NAWA_AUDIO_FLAG_DISCONTINUITY) ||
        (false == m_vecCarry.empty() && stPacket.m_u32Generation != m_u32Generation)) {
        m_u64DroppedPartial += m_vecCarry.size();
        m_vecCarry.clear();
    }
    s32Frames = static_cast<int32_t>(stPacket.m_vecPcm.size());
    for (int32_t s32I = 0; s32I < s32Frames;) {
        if (m_vecCarry.empty()) {
            m_u32Generation = stPacket.m_u32Generation;
            m_u32Flags = stPacket.m_u32Flags &
                         (NAWA_AUDIO_FLAG_SILENT | NAWA_AUDIO_FLAG_TIMESTAMP_INVALID);
            m_s64CarryStartFrame = stPacket.m_s64StartFrame + s32I;
            if (0 != (stPacket.m_u32Flags & NAWA_AUDIO_FLAG_TIMESTAMP_INVALID)) {
                // 时间戳不可信：沿用上一帧外推（无上一帧则用包时间）
                m_s64CarrySteadyMs = 0 < stPacket.m_s64SteadyMs
                                         ? stPacket.m_s64SteadyMs +
                                               static_cast<int64_t>(s32I) * 1000 / s32Rate
                                         : steadyNowMs();
            } else {
                m_s64CarrySteadyMs =
                    stPacket.m_s64SteadyMs + static_cast<int64_t>(s32I) * 1000 / s32Rate;
            }
        }
        const size_t szNeed = static_cast<size_t>(m_s32FrameSamples - static_cast<int32_t>(m_vecCarry.size()));
        const size_t szTake = std::min(szNeed, static_cast<size_t>(s32Frames - s32I));

        m_vecCarry.insert(m_vecCarry.end(), stPacket.m_vecPcm.begin() + s32I,
                          stPacket.m_vecPcm.begin() + s32I + static_cast<int32_t>(szTake));
        s32I += static_cast<int32_t>(szTake);
        if (static_cast<int32_t>(m_vecCarry.size()) == m_s32FrameSamples) {
            AudioFrame stFrame;

            stFrame.m_s64StartFrame = m_s64CarryStartFrame;
            stFrame.m_s64SteadyMs = m_s64CarrySteadyMs;
            stFrame.m_u32Generation = m_u32Generation;
            stFrame.m_u32Flags = m_u32Flags;
            stFrame.m_vecPcm = std::move(m_vecCarry);
            m_vecCarry.clear();
            vecOut.push_back(std::move(stFrame));
        }
    }
    return;
}

// ---------------- AudioReferenceTimeline ----------------
void AudioReferenceTimeline::configure(int32_t s32HistoryMs) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_s32HistoryMs = std::max(100, s32HistoryMs);
    m_deq.clear();
    m_s64NewestMs = -1;
    m_szFrames = 0;
    return;
}

void AudioReferenceTimeline::clear() {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_deq.clear();
    m_s64NewestMs = -1;
    m_szFrames = 0;
    return;
}

void AudioReferenceTimeline::trim(int64_t s64NowMs) {
    while (false == m_deq.empty()) {
        const AudioPacket& stFront = m_deq.front();
        const int64_t s64End =
            stFront.m_s64SteadyMs +
            static_cast<int64_t>(stFront.m_vecPcm.size()) * 1000 / kAudioProcessRate;

        if (s64End < s64NowMs - m_s32HistoryMs) {
            m_szFrames -= stFront.m_vecPcm.size();
            m_deq.pop_front();
        } else {
            break;
        }
    }
    return;
}

void AudioReferenceTimeline::add(const AudioPacket& stPacket) {
    if (stPacket.m_vecPcm.empty()) {
        return;
    }
    std::lock_guard<std::mutex> stLock(m_mu);

    if (false == m_deq.empty() && stPacket.m_u32Generation != m_deq.back().m_u32Generation) {
        m_deq.clear();
        m_szFrames = 0;
        m_s64NewestMs = -1;
    }
    m_deq.push_back(stPacket);
    m_szFrames += stPacket.m_vecPcm.size();
    const int64_t s64End =
        stPacket.m_s64SteadyMs +
        static_cast<int64_t>(stPacket.m_vecPcm.size()) * 1000 / kAudioProcessRate;

    if (s64End > m_s64NewestMs) {
        m_s64NewestMs = s64End;
    }
    trim(s64End);
    return;
}

bool AudioReferenceTimeline::slice(int64_t s64BeginMs, int64_t s64EndMs,
                                   std::vector<float>& vecOut) const {
    bool bRet = false;
    const int64_t s64LenMs = std::max<int64_t>(0, s64EndMs - s64BeginMs);
    const size_t szOut =
        static_cast<size_t>(s64LenMs * kAudioProcessRate / 1000);

    vecOut.assign(szOut, 0.0F);
    {
        std::lock_guard<std::mutex> stLock(m_mu);

        for (const AudioPacket& stPkt : m_deq) {
            const int64_t s64PktBegin = stPkt.m_s64SteadyMs;
            const size_t szPktFrames = stPkt.m_vecPcm.size();
            const int64_t s64PktEnd = s64PktBegin + static_cast<int64_t>(szPktFrames) * 1000 / kAudioProcessRate;
            const int64_t s64OvBegin = std::max(s64BeginMs, s64PktBegin);
            const int64_t s64OvEnd = std::min(s64EndMs, s64PktEnd);

            if (s64OvBegin >= s64OvEnd) {
                continue;
            }
            const size_t szDstBegin =
                static_cast<size_t>((s64OvBegin - s64BeginMs) * kAudioProcessRate / 1000);
            const size_t szDstEnd =
                static_cast<size_t>((s64OvEnd - s64BeginMs) * kAudioProcessRate / 1000);
            const size_t szSrcBegin =
                static_cast<size_t>((s64OvBegin - s64PktBegin) * kAudioProcessRate / 1000);
            const size_t szCount =
                std::min({szDstEnd - szDstBegin, szPktFrames > szSrcBegin ? szPktFrames - szSrcBegin : 0,
                          szOut > szDstBegin ? szOut - szDstBegin : 0});

            if (0 < szCount) {
                std::memcpy(vecOut.data() + szDstBegin, stPkt.m_vecPcm.data() + szSrcBegin,
                            szCount * sizeof(float));
                bRet = true;
            }
        }
    }
    return bRet;
}

int64_t AudioReferenceTimeline::newestMs() const {
    std::lock_guard<std::mutex> stLock(m_mu);
    return m_s64NewestMs;
}

bool AudioReferenceTimeline::hasRecent(int64_t s64NowMs, int64_t s64WindowMs) const {
    std::lock_guard<std::mutex> stLock(m_mu);
    bool bRet = false;

    if (0 <= m_s64NewestMs) {
        bRet = (m_s64NewestMs >= s64NowMs - s64WindowMs) &&
               (m_s64NewestMs <= s64NowMs + s64WindowMs);
    }
    return bRet;
}

size_t AudioReferenceTimeline::frames() const {
    std::lock_guard<std::mutex> stLock(m_mu);
    return m_szFrames;
}

// ---------------- 后端正向 ----------------
std::unique_ptr<IAudioProcessor> createAudioProcessor(EAudioBackend enBackend, std::string& sReason) {
    std::unique_ptr<IAudioProcessor> upRet;

    sReason.clear();
    if (EAudioBackend::BYPASS == enBackend) {
        upRet = std::make_unique<BypassProcessor>();
    } else if (EAudioBackend::WEBRTC == enBackend) {
        upRet = createWebrtcProcessor(sReason);
    } else {
        sReason = "legacy backend is handled by the audio track path";
    }
    return upRet;
}

EAudioBackend resolveAudioBackend(const AudioProcessingConfig& stCfg, bool bEchoCancel,
                                  std::string& sReason) {
    EAudioBackend enRet = EAudioBackend::LEGACY;

    sReason.clear();
    do {
        if (false == stCfg.m_bConfigured) {
            break;
        }
        if (false == bEchoCancel) {
            sReason = "echo_cancel is false; audio processing disabled";
            break;
        }
        if ("bypass" == stCfg.m_sBackend) {
            enRet = EAudioBackend::BYPASS;
            break;
        }
        if ("legacy" == stCfg.m_sBackend) {
            break;
        }
        if ("webrtc" == stCfg.m_sBackend || "auto" == stCfg.m_sBackend) {
            if (true == isWebrtcApmAvailable()) {
                enRet = EAudioBackend::WEBRTC;
            } else if ("webrtc" == stCfg.m_sBackend) {
                sReason = "webrtc requested but AEC3 unavailable; falling back to legacy";
            } else {
                sReason = "auto: AEC3 unavailable; falling back to legacy";
            }
            break;
        }
        sReason = "unknown backend; falling back to legacy";
    } while (0);

    return enRet;
}

// ---------------- AudioMetrics ----------------
void AudioMetrics::reset() {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_bReferenceValid = false;
    m_bNsEnabled = false;
    m_bAgc2Enabled = false;
    m_s32Generation = 0;
    m_s64DelayMs = -1;
    m_f32InputRms = 0.0F;
    m_f32ReferenceRms = 0.0F;
    m_f32OutputRms = 0.0F;
    m_f32InputClipPct = 0.0F;
    m_f32OutputClipPct = 0.0F;
    m_szQueueFrames = 0;
    m_u64DroppedFrames = 0;
    m_u64DroppedPackets = 0;
    m_u64DroppedPartial = 0;
    m_u64FramesProcessed = 0;
    m_u64ErleValidFrames = 0;
    m_s64WindowSamples = 0;
    m_bLoopbackRunning = false;
    m_deqProcMs.clear();
    m_deqFrames.clear();
    return;
}

void AudioMetrics::configure(const std::string& sBackend, const std::string& sReferenceSource,
                             const std::string& sFallbackReason, size_t szQueueCapacity) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_sBackend = sBackend;
    m_sReferenceSource = sReferenceSource;
    m_sFallbackReason = sFallbackReason;
    m_szQueueCapacity = szQueueCapacity;
    return;
}

void AudioMetrics::setQueue(size_t szFrames, uint64_t u64DroppedFrames, uint64_t u64DroppedPackets) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_szQueueFrames = szFrames;
    m_u64DroppedFrames = u64DroppedFrames;
    m_u64DroppedPackets = u64DroppedPackets;
    return;
}

void AudioMetrics::setGeneration(uint32_t u32Generation) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_s32Generation = static_cast<int32_t>(u32Generation);
    return;
}

void AudioMetrics::setLoopbackRunning(bool bRunning) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_bLoopbackRunning = bRunning;
    return;
}

void AudioMetrics::setEnhancements(bool bNs, bool bAgc2) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_bNsEnabled = bNs;
    m_bAgc2Enabled = bAgc2;
    return;
}

void AudioMetrics::recordFrame(const float* pIn, const float* pRef, const float* pOut,
                               int32_t s32Frames, double d64ProcMs, bool bRefValid,
                               bool bRefLoopback) {
    double d64InP = 0.0;
    double d64RefP = 0.0;
    double d64OutP = 0.0;
    int32_t s32InClip = 0;
    int32_t s32OutClip = 0;
    const int64_t s64WindowSamples =
        static_cast<int64_t>(kMetricsWindowMs) * kAudioProcessRate / 1000;
    FrameStat stStat;

    do {
        if (nullptr == pIn || nullptr == pOut || 0 >= s32Frames) {
            break;
        }
        for (int32_t s32I = 0; s32I < s32Frames; ++s32I) {
            const float f32In = pIn[s32I];
            const float f32Out = pOut[s32I];

            d64InP += static_cast<double>(f32In) * f32In;
            d64OutP += static_cast<double>(f32Out) * f32Out;
            if (0.999F <= std::fabs(f32In)) {
                ++s32InClip;
            }
            if (0.999F <= std::fabs(f32Out)) {
                ++s32OutClip;
            }
            if (nullptr != pRef) {
                d64RefP += static_cast<double>(pRef[s32I]) * pRef[s32I];
            }
        }
        {
            std::lock_guard<std::mutex> stLock(m_mu);
            const double d64InRms = std::sqrt(d64InP / s32Frames);
            const double d64RefRms = std::sqrt(d64RefP / s32Frames);
            const double d64OutRms = std::sqrt(d64OutP / s32Frames);
            const bool bRefActive = bRefValid && d64RefRms > 1e-3;
            const bool bPureAec = ("webrtc" == m_sBackend) && false == m_bNsEnabled &&
                                  false == m_bAgc2Enabled;
            const bool bErleEligible = bPureAec && bRefValid && d64RefRms > 1e-3 &&
                                       d64InRms < 0.02 && d64InP > 0.0 && d64OutP > 0.0;

            m_bReferenceValid = bRefValid;
            m_sReferenceSource =
                bRefValid ? (bRefLoopback ? "loopback" : "playback_tap") : "none";
            m_f32InputRms = static_cast<float>(d64InRms);
            m_f32ReferenceRms = static_cast<float>(d64RefRms);
            m_f32OutputRms = static_cast<float>(d64OutRms);
            m_f32InputClipPct =
                100.0F * static_cast<float>(s32InClip) / static_cast<float>(s32Frames);
            m_f32OutputClipPct =
                100.0F * static_cast<float>(s32OutClip) / static_cast<float>(s32Frames);
            stStat.m_d64InP = d64InP;
            stStat.m_d64OutP = d64OutP;
            stStat.m_d64InRms = d64InRms;
            stStat.m_d64OutRms = d64OutRms;
            stStat.m_s32Samples = s32Frames;
            stStat.m_s32InClip = s32InClip;
            stStat.m_s32OutClip = s32OutClip;
            stStat.m_bRefActive = bRefActive;
            stStat.m_bErleEligible = bErleEligible;
            m_deqFrames.push_back(stStat);
            m_s64WindowSamples += s32Frames;
            while (s64WindowSamples < m_s64WindowSamples && 1 < m_deqFrames.size()) {
                m_s64WindowSamples -= m_deqFrames.front().m_s32Samples;
                m_deqFrames.pop_front();
            }
            if (true == bErleEligible) {
                ++m_u64ErleValidFrames;
            }
            m_deqProcMs.push_back(d64ProcMs);
            if (600 < m_deqProcMs.size()) {
                m_deqProcMs.pop_front();
            }
            ++m_u64FramesProcessed;
        }
    } while (0);
    return;
}

AudioMetricsSnapshot AudioMetrics::snapshot() const {
    AudioMetricsSnapshot stRet;
    std::vector<double> vecProc;
    std::vector<double> vecInRms;
    std::vector<double> vecOutRms;
    double d64ErleInP = 0.0;
    double d64ErleOutP = 0.0;
    double d64E2eInP = 0.0;
    double d64E2eOutP = 0.0;
    int64_t s64WindowSamples = 0;
    uint64_t u64RefActiveFrames = 0;
    uint64_t u64WindowFrames = 0;
    uint64_t u64ErleFrames = 0;
    uint64_t u64E2eFrames = 0;
    int64_t s64ClipSamples = 0;

    {
        std::lock_guard<std::mutex> stLock(m_mu);

        stRet.m_sBackend = m_sBackend;
        stRet.m_sReferenceSource = m_sReferenceSource;
        stRet.m_sFallbackReason = m_sFallbackReason;
        stRet.m_bReferenceValid = m_bReferenceValid;
        stRet.m_bNsEnabled = m_bNsEnabled;
        stRet.m_bAgc2Enabled = m_bAgc2Enabled;
        stRet.m_s32Generation = m_s32Generation;
        stRet.m_s64DelayMs = m_s64DelayMs;
        stRet.m_f32InputRms = m_f32InputRms;
        stRet.m_f32ReferenceRms = m_f32ReferenceRms;
        stRet.m_f32OutputRms = m_f32OutputRms;
        stRet.m_f32InputClipPct = m_f32InputClipPct;
        stRet.m_f32OutputClipPct = m_f32OutputClipPct;
        stRet.m_szQueueFrames = m_szQueueFrames;
        stRet.m_szQueueCapacity = m_szQueueCapacity;
        stRet.m_u64DroppedFrames = m_u64DroppedFrames;
        stRet.m_u64DroppedPackets = m_u64DroppedPackets;
        stRet.m_u64DroppedPartial = m_u64DroppedPartial;
        stRet.m_u64FramesProcessed = m_u64FramesProcessed;
        stRet.m_u64ErleValidFrames = m_u64ErleValidFrames;
        stRet.m_bLoopbackRunning = m_bLoopbackRunning;
        vecProc.assign(m_deqProcMs.begin(), m_deqProcMs.end());
        for (const FrameStat& stFrame : m_deqFrames) {
            vecInRms.push_back(stFrame.m_d64InRms);
            vecOutRms.push_back(stFrame.m_d64OutRms);
            s64WindowSamples += stFrame.m_s32Samples;
            ++u64WindowFrames;
            if (true == stFrame.m_bRefActive) {
                ++u64RefActiveFrames;
            }
            if (true == stFrame.m_bErleEligible) {
                ++u64ErleFrames;
                d64ErleInP += stFrame.m_d64InP;
                d64ErleOutP += stFrame.m_d64OutP;
            }
            // 端到端衰减与纯 AEC 同用「参考活跃且近端近静默」帧，但允许 NS/AGC2 参与
            if (true == stFrame.m_bRefActive && stFrame.m_d64InRms < 0.02 &&
                0.0 < stFrame.m_d64InP && 0.0 < stFrame.m_d64OutP) {
                ++u64E2eFrames;
                d64E2eInP += stFrame.m_d64InP;
                d64E2eOutP += stFrame.m_d64OutP;
            }
            s64ClipSamples += stFrame.m_s32InClip + stFrame.m_s32OutClip;
        }
    }
    if (0 < u64WindowFrames) {
        stRet.m_f32ReferenceActiveRatio =
            static_cast<float>(u64RefActiveFrames) / static_cast<float>(u64WindowFrames);
    }
    if (0 < s64WindowSamples) {
        stRet.m_f32ClipRate =
            static_cast<float>(s64ClipSamples) / static_cast<float>(2 * s64WindowSamples);
    }
    stRet.m_bClipWarning = 0.0F < stRet.m_f32ClipRate;
    stRet.m_bErleValid = 0 < u64ErleFrames && 0.0 < d64ErleInP && 0.0 < d64ErleOutP;
    if (true == stRet.m_bErleValid) {
        stRet.m_d64ErleDb = 10.0 * std::log10(d64ErleInP / d64ErleOutP);
    }
    stRet.m_bEndToEndValid = 0 < u64E2eFrames && 0.0 < d64E2eInP && 0.0 < d64E2eOutP;
    if (true == stRet.m_bEndToEndValid) {
        stRet.m_d64EndToEndAttenuationDb = 10.0 * std::log10(d64E2eInP / d64E2eOutP);
    }
    stRet.m_f32InputRmsP50 = static_cast<float>(percentileValue(vecInRms, 0.50));
    stRet.m_f32InputRmsP95 = static_cast<float>(percentileValue(vecInRms, 0.95));
    stRet.m_f32OutputRmsP50 = static_cast<float>(percentileValue(vecOutRms, 0.50));
    stRet.m_f32OutputRmsP95 = static_cast<float>(percentileValue(vecOutRms, 0.95));
    stRet.m_d64ProcP50Ms = percentileValue(vecProc, 0.50);
    stRet.m_d64ProcP95Ms = percentileValue(vecProc, 0.95);
    stRet.m_d64ProcP99Ms = percentileValue(vecProc, 0.99);
    return stRet;
}

// ---------------- 播放参考 hook ----------------
void setPlaybackTap(
    std::function<void(const int16_t*, int32_t, int32_t, int64_t)> fn) {
    std::shared_ptr<TapEntry> upOld;

    {
        std::lock_guard<std::mutex> stLock(g_tapMu);

        upOld = std::move(g_tap);
        if (true == static_cast<bool>(fn)) {
            std::shared_ptr<TapEntry> upNew = std::make_shared<TapEntry>();

            upNew->m_fn = std::move(fn);
            g_tap = std::move(upNew);
        }
    }
    if (nullptr != upOld.get()) {
        std::unique_lock<std::mutex> stLock(upOld->m_mu);

        upOld->m_cv.wait(stLock, [&upOld]() { return 0 == upOld->m_s32InFlight.load(); });
    }
    return;
}

void publishPlaybackTap(const int16_t* pPcm, int32_t s32Count, int32_t s32Rate,
                        int64_t s64PlayAtMs) {
    std::shared_ptr<TapEntry> upEntry;

    do {
        if (nullptr == pPcm || 0 >= s32Count || 0 >= s32Rate) {
            break;
        }
        {
            std::lock_guard<std::mutex> stLock(g_tapMu);

            upEntry = g_tap;
            if (nullptr != upEntry.get()) {
                upEntry->m_s32InFlight.fetch_add(1);
            }
        }
        if (nullptr != upEntry.get() && true == static_cast<bool>(upEntry->m_fn)) {
            upEntry->m_fn(pPcm, s32Count, s32Rate, s64PlayAtMs);
        }
        if (nullptr != upEntry.get()) {
            std::lock_guard<std::mutex> stLock(upEntry->m_mu);
            const int32_t s32Left = upEntry->m_s32InFlight.fetch_sub(1);

            if (1 == s32Left) {
                upEntry->m_cv.notify_all();
            }
        }
    } while (0);
    return;
}

void setAudioRuntimeSnapshot(const std::string& sJson) {
    std::lock_guard<std::mutex> stLock(g_snapMu);
    g_snapJson = sJson;
    return;
}

void setPlaybackGainHook(std::function<void(float)> fn) {
    std::shared_ptr<GainEntry> upOld;

    {
        std::lock_guard<std::mutex> stLock(g_gainMu);

        upOld = std::move(g_gainHook);
        if (true == static_cast<bool>(fn)) {
            std::shared_ptr<GainEntry> upNew = std::make_shared<GainEntry>();

            upNew->m_fn = std::move(fn);
            g_gainHook = std::move(upNew);
        }
    }
    if (nullptr != upOld.get()) {
        std::unique_lock<std::mutex> stLock(upOld->m_mu);

        upOld->m_cv.wait(stLock, [&upOld]() { return 0 == upOld->m_s32InFlight.load(); });
    }
    return;
}

void applyPlaybackGain(float f32Gain) {
    std::shared_ptr<GainEntry> upEntry;

    {
        std::lock_guard<std::mutex> stLock(g_gainMu);

        upEntry = g_gainHook;
        if (nullptr != upEntry.get()) {
            upEntry->m_s32InFlight.fetch_add(1);
        }
    }
    if (nullptr != upEntry.get()) {
        if (true == static_cast<bool>(upEntry->m_fn)) {
            upEntry->m_fn(std::max(0.0F, std::min(1.0F, f32Gain)));
        }
        std::lock_guard<std::mutex> stLock(upEntry->m_mu);
        const int32_t s32Left = upEntry->m_s32InFlight.fetch_sub(1);

        if (1 == s32Left) {
            upEntry->m_cv.notify_all();
        }
    }
    return;
}

std::string audioRuntimeSnapshotJson() {
    std::lock_guard<std::mutex> stLock(g_snapMu);
    return g_snapJson;
}

// ---------------- AudioProcessingSession ----------------
AudioProcessingSession::AudioProcessingSession() = default;

AudioProcessingSession::~AudioProcessingSession() { stop(); }

bool AudioProcessingSession::start(EAudioBackend enBackend, const AudioProcessingConfig& stCfg,
                                   int32_t s32SampleRate, AudioProcessingCallbacks stCb,
                                   std::string& sErr, bool bRequireKeyword) {
    bool bRet = false;

    do {
        if (true == m_bRunning.load()) {
            sErr = "audio processing session already running";
            break;
        }
        if (kAudioProcessRate != s32SampleRate) {
            sErr = "audio processing requires 16000 Hz input";
            break;
        }
        m_enBackend = enBackend;
        m_stCfg = stCfg;
        m_stCb = std::move(stCb);
        m_s32SampleRate = s32SampleRate;
        m_s32FrameSamples = std::max(1, kAudioProcessRate * std::max(5, stCfg.m_s32FrameMs) / 1000);
        m_upProcessor = createAudioProcessor(enBackend, sErr);
        if (nullptr == m_upProcessor.get()) {
            if (sErr.empty()) {
                sErr = "audio processor unavailable";
            }
            break;
        }
        if (false == m_upProcessor->init(stCfg, s32SampleRate, m_s32FrameSamples, sErr)) {
            break;
        }
        const size_t szQueueFrames =
            static_cast<size_t>(kAudioProcessRate) * static_cast<size_t>(std::max(50, stCfg.m_s32QueueMs)) / 1000;
        const size_t szRecognitionFrames =
            static_cast<size_t>(kAudioProcessRate) *
            static_cast<size_t>(std::max(200, stCfg.m_s32PrerollMs)) / 1000;

        m_stCaptureQueue.configure(szQueueFrames);
        m_stRecognitionQueue.configure(szRecognitionFrames);
        m_stAssembler.configure(m_s32FrameSamples);
        m_stLoopbackTimeline.configure(stCfg.m_s32ReferenceHistoryMs);
        m_stTapTimeline.configure(stCfg.m_s32ReferenceHistoryMs);
        m_stMetrics.reset();
        m_stMetrics.configure(backendName(enBackend), "none", "", szQueueFrames);
        m_stMetrics.setEnhancements(stCfg.m_bNoiseSuppression, stCfg.m_bAgc2);
        m_bBargeEnabled = (EAudioBackend::WEBRTC == enBackend) && stCfg.m_stBargeIn.m_bEnabled;
        m_stBargeIn.configure(stCfg.m_stBargeIn, bRequireKeyword);
        m_s64LastTapMs = 0;
        m_s64LastTapEndMs = 0;
        m_stGainRamp.reset(1.0F);
        m_f32LastAppliedGain = 1.0F;
        {
            std::lock_guard<std::mutex> stLock(m_muConfirm);

            m_deqConfirmGen.clear();
        }
        m_s32BargeActions = 0;
        m_bNearEvidence = false;
        m_sFallbackReason.clear();
        m_s64TapPackets = 0;
        m_s64LoopbackPackets = 0;
        // 参考选择：loopback > playback tap > 无参考
        bool bWantLoopback = false;
        bool bWantTap = false;

        if ("none" == stCfg.m_sReference) {
            bWantLoopback = false;
            bWantTap = false;
        } else if ("playback" == stCfg.m_sReference) {
            bWantTap = true;
        } else if ("loopback" == stCfg.m_sReference) {
            bWantLoopback = true;
            bWantTap = true;
        } else {
            bWantLoopback = stCfg.m_bSystemLoopback;
            bWantTap = true;
        }
        m_bUseLoopback = bWantLoopback;
        m_bUseTap = bWantTap;
        m_bLoopbackOk = false;
        if (true == bWantLoopback) {
            m_upLoopback = std::make_unique<LoopbackCapture>();
            std::string sLoopErr;

            if (true == m_upLoopback->start(
                            kAudioProcessRate,
                            [this](const AudioCaptureChunk& stChunk) {
                                AudioPacket stPkt;

                                stPkt.m_u32Generation = stChunk.m_u32Generation;
                                stPkt.m_s32SampleRate = kAudioProcessRate;
                                stPkt.m_s32Channels = 1;
                                stPkt.m_s32Frames = stChunk.m_s32Count;
                                stPkt.m_s64StartFrame = stChunk.m_s64StartFrame;
                                stPkt.m_s64SteadyMs = stChunk.m_s64SteadyMs;
                                stPkt.m_u32Flags = stChunk.m_u32Flags;
                                stPkt.m_vecPcm.assign(stChunk.m_pSamples,
                                                      stChunk.m_pSamples + stChunk.m_s32Count);
                                pushReferencePacket(stPkt, true);
                            },
                            sLoopErr)) {
                m_bLoopbackOk = true;
                ++m_s64LoopbackPackets;
            } else {
                m_sFallbackReason = "loopback unavailable: " + sLoopErr;
                m_upLoopback.reset();
                m_bUseTap = true;
                if (true == static_cast<bool>(m_stCb.m_fnNotice)) {
                    m_stCb.m_fnNotice(m_sFallbackReason);
                }
            }
        }
        if (true == m_bUseTap) {
            setPlaybackTap([this](const int16_t* pPcm, int32_t s32Count, int32_t s32Rate,
                                  int64_t s64PlayAtMs) {
                AudioPacket stPkt;
                std::vector<float> vecF32;

                vecF32.resize(static_cast<size_t>(s32Count));
                for (int32_t s32I = 0; s32I < s32Count; ++s32I) {
                    vecF32[static_cast<size_t>(s32I)] = static_cast<float>(pPcm[s32I]) / 32768.0F;
                }
                resampleLinear(vecF32.data(), s32Rate, s32Count, kAudioProcessRate, stPkt.m_vecPcm);
                stPkt.m_s32SampleRate = kAudioProcessRate;
                stPkt.m_s32Channels = 1;
                stPkt.m_s32Frames = static_cast<int32_t>(stPkt.m_vecPcm.size());
                stPkt.m_s64SteadyMs = (0 < s64PlayAtMs) ? s64PlayAtMs : steadyNowMs();
                stPkt.m_u32Generation =
                    static_cast<uint32_t>(wakeRuntime().playbackGeneration.load());
                m_s64LastTapMs = stPkt.m_s64SteadyMs;
                m_s64LastTapEndMs =
                    stPkt.m_s64SteadyMs + static_cast<int64_t>(stPkt.m_vecPcm.size()) * 1000 /
                                               kAudioProcessRate;
                pushReferencePacket(stPkt, false);
            });
        }
        m_bStop = false;
        m_bRunning = true;
        m_stMetrics.setLoopbackRunning(m_bLoopbackOk.load());
        m_thRecognition = std::thread(&AudioProcessingSession::recognitionLoop, this);
        m_thLoop = std::thread(&AudioProcessingSession::loop, this);
        setAudioRuntimeSnapshot(buildSnapshotJson());
        bRet = true;
    } while (0);

    if (false == bRet) {
        sErr = sErr.empty() ? "audio processing start failed" : sErr;
        stop();
    }
    return bRet;
}

void AudioProcessingSession::stop() {
    const bool bWasRunning = m_bRunning.exchange(false);

    m_bStop = true;
    if (true == m_thLoop.joinable()) {
        m_thLoop.join();
    }
    if (true == m_thRecognition.joinable()) {
        m_thRecognition.join();
    }
    if (nullptr != m_upLoopback.get()) {
        m_upLoopback->stop();
        m_upLoopback.reset();
    }
    setPlaybackTap(nullptr);
    m_stCaptureQueue.clear();
    m_stRecognitionQueue.clear();
    m_stLoopbackTimeline.clear();
    m_stTapTimeline.clear();
    m_bLoopbackOk = false;
    m_bUseLoopback = false;
    m_bUseTap = false;
    m_stBargeIn.reset();
    m_bBargeEnabled = false;
    m_stGainRamp.reset(1.0F);
    m_f32LastAppliedGain = 1.0F;
    {
        std::lock_guard<std::mutex> stLock(m_muConfirm);

        m_deqConfirmGen.clear();
    }
    applyPlaybackGain(1.0F);
    if (nullptr != m_upProcessor.get()) {
        m_upProcessor.reset();
    }
    if (true == bWasRunning) {
        setAudioRuntimeSnapshot(buildSnapshotJson());
    }
    return;
}

bool AudioProcessingSession::running() const { return m_bRunning.load(); }

void AudioProcessingSession::pushCapture(AudioPacket&& stPacket) {
    if (false == m_bRunning.load()) {
        return;
    }
    (void)m_stCaptureQueue.push(std::move(stPacket));
    return;
}

void AudioProcessingSession::pushReferencePacket(const AudioPacket& stPacket, bool bLoopback) {
    if (true == bLoopback) {
        if (true == m_bUseLoopback.load()) {
            m_stLoopbackTimeline.add(stPacket);
            ++m_s64LoopbackPackets;
        }
    } else if (true == m_bUseTap.load()) {
        m_stTapTimeline.add(stPacket);
        ++m_s64TapPackets;
    }
    return;
}

void AudioProcessingSession::notifyBargeInConfirmed(uint64_t u64Generation) {
    std::lock_guard<std::mutex> stLock(m_muConfirm);

    if (8 <= m_deqConfirmGen.size()) {
        m_deqConfirmGen.pop_front();
    }
    m_deqConfirmGen.push_back(u64Generation);
    return;
}

void AudioProcessingSession::recognitionLoop() {
    uint64_t u64SeenDroppedPackets = m_stRecognitionQueue.droppedPackets();

    while (false == m_bStop.load()) {
        AudioPacket stPkt;

        if (false == m_stRecognitionQueue.tryPop(stPkt)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        const uint64_t u64DroppedPackets = m_stRecognitionQueue.droppedPackets();

        if (u64DroppedPackets != u64SeenDroppedPackets) {
            u64SeenDroppedPackets = u64DroppedPackets;
            if (true == static_cast<bool>(m_stCb.m_fnDiscontinuity)) {
                m_stCb.m_fnDiscontinuity("recognition queue overflow");
            }
        }
        if (0 != (stPkt.m_u32Flags & NAWA_AUDIO_FLAG_DISCONTINUITY)) {
            if (true == static_cast<bool>(m_stCb.m_fnDiscontinuity)) {
                m_stCb.m_fnDiscontinuity("input discontinuity");
            }
        }
        if (true == static_cast<bool>(m_stCb.m_fnProcessed)) {
            m_stCb.m_fnProcessed(stPkt.m_vecPcm.data(), stPkt.m_s32Frames, stPkt.m_s64SteadyMs);
        }
    }
    return;
}

void AudioProcessingSession::loop() {
    std::vector<AudioFrame> vecFrames;
    int64_t s64LastSnap = 0;
    bool bPendingDiscontinuity = false;
    bool bHaveGeneration = false;
    uint32_t u32LastGeneration = 0;

    while (false == m_bStop.load()) {
        AudioPacket stPkt;

        if (false == m_stCaptureQueue.tryPop(stPkt)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } else {
            if (0 != (stPkt.m_u32Flags & NAWA_AUDIO_FLAG_DISCONTINUITY)) {
                bPendingDiscontinuity = true;
            }
            vecFrames.clear();
            m_stAssembler.push(stPkt, vecFrames);
            for (AudioFrame& stFrame : vecFrames) {
                const int64_t s64Begin = stFrame.m_s64SteadyMs;
                const int64_t s64End =
                    s64Begin + static_cast<int64_t>(stFrame.m_vecPcm.size()) * 1000 / m_s32SampleRate;
                std::vector<float> vecRef;
                std::vector<float> vecOut;
                bool bRefValid = false;
                bool bRefLoopback = false;

                if (true == bHaveGeneration && stFrame.m_u32Generation != u32LastGeneration) {
                    bPendingDiscontinuity = true;
                }
                u32LastGeneration = stFrame.m_u32Generation;
                bHaveGeneration = true;
                if (true == m_bUseLoopback.load() && true == m_bLoopbackOk.load() &&
                    true == m_stLoopbackTimeline.hasRecent(s64Begin, 500)) {
                    bRefValid = m_stLoopbackTimeline.slice(s64Begin, s64End, vecRef);
                    bRefLoopback = true;
                }
                if (false == bRefValid && true == m_bUseTap.load()) {
                    bRefValid = m_stTapTimeline.slice(s64Begin, s64End, vecRef);
                    bRefLoopback = false;
                }
                if (vecRef.size() != stFrame.m_vecPcm.size()) {
                    vecRef.resize(stFrame.m_vecPcm.size(), 0.0F);
                }
                vecOut.resize(stFrame.m_vecPcm.size());
                const auto tpBegin = std::chrono::steady_clock::now();

                if (false == m_upProcessor->process(stFrame.m_vecPcm.data(), vecRef.data(),
                                                    static_cast<int32_t>(stFrame.m_vecPcm.size()),
                                                    vecOut.data())) {
                    // 处理失败直接透传，绝不吞掉近端语音
                    vecOut = stFrame.m_vecPcm;
                }
                const double d64ProcMs =
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tpBegin)
                        .count();

                m_stMetrics.setGeneration(stFrame.m_u32Generation);
                m_stMetrics.setQueue(m_stCaptureQueue.depthFrames(),
                                     m_stCaptureQueue.droppedFrames(),
                                     m_stCaptureQueue.droppedPackets());
                m_stMetrics.recordFrame(stFrame.m_vecPcm.data(), vecRef.data(), vecOut.data(),
                                        static_cast<int32_t>(vecOut.size()), d64ProcMs, bRefValid,
                                        bRefLoopback);
                const int64_t s64Now = steadyNowMs();

                if (true == m_bBargeEnabled) {
                    const int64_t s64LastTapEnd = m_s64LastTapEndMs.load();
                    const bool bPlaybackActive =
                        static_cast<bool>(wakeRuntime().speaking.load()) ||
                        (0 < s64LastTapEnd && s64Now <= s64LastTapEnd + 250);
                    const uint64_t u64Gen = wakeRuntime().playbackGeneration.load();
                    double d64OutE = 0.0;
                    double d64RefE = 0.0;

                    for (const float f32V : vecOut) {
                        d64OutE += static_cast<double>(f32V) * f32V;
                    }
                    for (const float f32V : vecRef) {
                        d64RefE += static_cast<double>(f32V) * f32V;
                    }
                    const double d64OutRms =
                        std::sqrt(d64OutE / std::max<size_t>(1, vecOut.size()));
                    const double d64RefRms =
                        std::sqrt(d64RefE / std::max<size_t>(1, vecRef.size()));
                    const bool bEvidence =
                        hasNearEndEvidence(d64OutRms, d64RefRms, bPlaybackActive, bRefValid);
                    bool bKeywordHit = false;
                    BargeInInput stIn;
                    std::vector<BargeInAction> vecActs;

                    {
                        std::lock_guard<std::mutex> stLock(m_muConfirm);

                        for (const uint64_t u64ConfirmedGen : m_deqConfirmGen) {
                            if (u64ConfirmedGen == u64Gen) {
                                bKeywordHit = true;
                            }
                        }
                        m_deqConfirmGen.clear();
                    }
                    stIn.m_s64NowMs = s64Now;
                    stIn.m_u64Generation = u64Gen;
                    stIn.m_bPlaybackActive = bPlaybackActive;
                    stIn.m_bNearEndEvidence = bEvidence;
                    stIn.m_bKeywordHit = bKeywordHit;
                    m_bNearEvidence = bEvidence;
                    m_stBargeIn.update(stIn, vecActs);
                    for (const BargeInAction& stAct : vecActs) {
                        if (EBargeActionKind::DUCK == stAct.m_enKind ||
                            EBargeActionKind::RESTORE == stAct.m_enKind) {
                            const float f32Target =
                                (EBargeActionKind::DUCK == stAct.m_enKind)
                                    ? std::pow(10.0F, stAct.m_f32GainDb / 20.0F)
                                    : 1.0F;

                            m_stGainRamp.startRamp(f32Target, stAct.m_s32RampMs, s64Now);
                        }
                        if (EBargeActionKind::STOP == stAct.m_enKind &&
                            true == static_cast<bool>(m_stCb.m_fnBargeInStop)) {
                            m_stCb.m_fnBargeInStop(stAct.m_sReason);
                        }
                        if (EBargeActionKind::NONE != stAct.m_enKind) {
                            ++m_s32BargeActions;
                        }
                    }
                }
                {
                    const float f32Gain = m_stGainRamp.update(s64Now);

                    if (1e-6F < std::fabs(f32Gain - m_f32LastAppliedGain)) {
                        applyPlaybackGain(f32Gain);
                        m_f32LastAppliedGain = f32Gain;
                    }
                }
                if (true == static_cast<bool>(m_stCb.m_fnProcessed)) {
                    AudioPacket stProc;

                    stProc.m_u32Generation = stFrame.m_u32Generation;
                    stProc.m_s64StartFrame = stFrame.m_s64StartFrame;
                    stProc.m_s64SteadyMs = stFrame.m_s64SteadyMs;
                    stProc.m_s32Frames = static_cast<int32_t>(vecOut.size());
                    stProc.m_u32Flags = stFrame.m_u32Flags;
                    if (true == bPendingDiscontinuity) {
                        stProc.m_u32Flags |= NAWA_AUDIO_FLAG_DISCONTINUITY;
                        bPendingDiscontinuity = false;
                    }
                    stProc.m_vecPcm = std::move(vecOut);
                    (void)m_stRecognitionQueue.push(std::move(stProc));
                }
            }
        }
        const int64_t s64Now = steadyNowMs();

        if (s64Now - s64LastSnap >= 250) {
            s64LastSnap = s64Now;
            setAudioRuntimeSnapshot(buildSnapshotJson());
        }
    }
    return;
}

AudioMetricsSnapshot AudioProcessingSession::metrics() const {
    AudioMetricsSnapshot stRet = m_stMetrics.snapshot();

    stRet.m_sFallbackReason = m_sFallbackReason;
    stRet.m_bLoopbackRunning = m_bLoopbackOk.load() &&
                               (nullptr != m_upLoopback.get()) && m_upLoopback->running();
    stRet.m_szRecognitionQueueFrames = m_stRecognitionQueue.depthFrames();
    stRet.m_szRecognitionQueueCapacity = m_stRecognitionQueue.capacityFrames();
    stRet.m_szRecognitionQueuePeakFrames = m_stRecognitionQueue.peakDepthFrames();
    stRet.m_u64RecognitionDroppedFrames = m_stRecognitionQueue.droppedFrames();
    stRet.m_u64RecognitionDroppedPackets = m_stRecognitionQueue.droppedPackets();
    return stRet;
}

std::string AudioProcessingSession::buildSnapshotJson() const {
    const AudioMetricsSnapshot stSnap = metrics();
    nlohmann::json jOut;

    jOut["available"] = true;
    jOut["running"] = m_bRunning.load();
    jOut["backend"] = stSnap.m_sBackend;
    jOut["processor"] = (nullptr != m_upProcessor.get()) ? m_upProcessor->name() : "-";
    jOut["configured_backend"] = m_stCfg.m_sBackend;
    jOut["reference_config"] = m_stCfg.m_sReference;
    jOut["reference_source"] = stSnap.m_sReferenceSource;
    jOut["reference_valid"] = stSnap.m_bReferenceValid;
    jOut["fallback_reason"] = stSnap.m_sFallbackReason;
    jOut["loopback_enabled"] = m_bUseLoopback.load();
    jOut["loopback_running"] = stSnap.m_bLoopbackRunning;
    jOut["playback_tap"] = m_bUseTap.load();
    jOut["tap_packets"] = m_s64TapPackets.load();
    jOut["loopback_packets"] = m_s64LoopbackPackets.load();
    jOut["generation"] = stSnap.m_s32Generation;
    jOut["delay_ms"] = stSnap.m_s64DelayMs;
    jOut["input_rms"] = stSnap.m_f32InputRms;
    jOut["reference_rms"] = stSnap.m_f32ReferenceRms;
    jOut["output_rms"] = stSnap.m_f32OutputRms;
    jOut["input_clip_pct"] = stSnap.m_f32InputClipPct;
    jOut["output_clip_pct"] = stSnap.m_f32OutputClipPct;
    if (true == stSnap.m_bErleValid) {
        jOut["erle_db"] = stSnap.m_d64ErleDb;
    } else {
        jOut["erle_db"] = nullptr;
    }
    jOut["queue_frames"] = stSnap.m_szQueueFrames;
    jOut["queue_capacity"] = stSnap.m_szQueueCapacity;
    jOut["recognition_queue_frames"] = stSnap.m_szRecognitionQueueFrames;
    jOut["recognition_queue_capacity"] = stSnap.m_szRecognitionQueueCapacity;
    jOut["recognition_queue_peak_frames"] = stSnap.m_szRecognitionQueuePeakFrames;
    jOut["recognition_dropped_frames"] = stSnap.m_u64RecognitionDroppedFrames;
    jOut["recognition_dropped_packets"] = stSnap.m_u64RecognitionDroppedPackets;
    jOut["dropped_frames"] = stSnap.m_u64DroppedFrames;
    jOut["dropped_packets"] = stSnap.m_u64DroppedPackets;
    jOut["dropped_partial"] = m_stAssembler.droppedPartial();
    jOut["frames_processed"] = stSnap.m_u64FramesProcessed;
    jOut["proc_p50_ms"] = stSnap.m_d64ProcP50Ms;
    jOut["proc_p95_ms"] = stSnap.m_d64ProcP95Ms;
    jOut["proc_p99_ms"] = stSnap.m_d64ProcP99Ms;
    jOut["sample_rate"] = m_s32SampleRate;
    jOut["frame_ms"] = m_s32FrameSamples * 1000 / kAudioProcessRate;
    jOut["noise_suppression"] = m_stCfg.m_bNoiseSuppression;
    jOut["agc2"] = m_stCfg.m_bAgc2;
    jOut["ns_enabled"] = stSnap.m_bNsEnabled;
    jOut["agc2_enabled"] = stSnap.m_bAgc2Enabled;
    jOut["reference_active_ratio"] = stSnap.m_f32ReferenceActiveRatio;
    jOut["erle_valid_frames"] = stSnap.m_u64ErleValidFrames;
    jOut["input_rms_p50"] = stSnap.m_f32InputRmsP50;
    jOut["input_rms_p95"] = stSnap.m_f32InputRmsP95;
    jOut["output_rms_p50"] = stSnap.m_f32OutputRmsP50;
    jOut["output_rms_p95"] = stSnap.m_f32OutputRmsP95;
    jOut["clip_rate"] = stSnap.m_f32ClipRate;
    jOut["clip_warning"] = stSnap.m_bClipWarning;
    jOut["barge_enabled"] = m_bBargeEnabled;
    jOut["barge_state"] = m_stBargeIn.stateName();
    jOut["barge_duck_db"] = m_stBargeIn.gainDb();
    jOut["barge_actions"] = m_s32BargeActions.load();
    jOut["near_end_evidence"] = m_bNearEvidence.load();
    jOut["barge_generation"] = m_stBargeIn.generation();
    if (true == stSnap.m_bEndToEndValid) {
        jOut["end_to_end_attenuation_db"] = stSnap.m_d64EndToEndAttenuationDb;
    } else {
        jOut["end_to_end_attenuation_db"] = nullptr;
    }
    return jOut.dump(2);
}

std::string AudioProcessingSession::snapshotJson() const { return buildSnapshotJson(); }

}  // namespace nawa
// [AI-END]
