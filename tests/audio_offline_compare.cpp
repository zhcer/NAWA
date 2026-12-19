/**
 * @file audio_offline_compare.cpp
 * @brief P1 四组离线对照：旁路 / AEC3 / AEC3+NS / AEC3+NS+AGC2，同一输入与固定种子
 * @date 2026-12-20
 * @details 纯离线合成信号（参考 + 多抽头回声 + 近端轻声/双讲/大音量 + 本底噪声），
 *          不依赖声卡与网络；未链接 WebRTC APM 时只跑旁路并标注其余三组不可用。
 */
// [AI-BEGIN]
#include "nawa/audio/processing/audio_processing.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr int32_t kS32Rate = 16000;
constexpr int32_t kS32FrameSamples = 160;
constexpr double kD64TotalSeconds = 10.0;
constexpr int32_t kS32TotalFrames =
    static_cast<int32_t>(kD64TotalSeconds * 1000.0 / 10.0);
constexpr uint64_t kU64Seed = 20261220ULL;

int32_t g_s32Failed = 0;
int32_t g_s32Total = 0;

void check(const char* pName, bool bOk) {
    ++g_s32Total;
    if (false == bOk) {
        ++g_s32Failed;
        std::printf("[FAIL] %s\n", pName);
    }
    return;
}

struct VoiceSegment {
    double m_d64Begin = 0.0;
    double m_d64End = 0.0;
    double m_d64Amp = 0.0;
    double m_d64F0 = 0.0;
};

struct GroupConfig {
    const char* m_pName = "";
    nawa::EAudioBackend m_enBackend = nawa::EAudioBackend::BYPASS;
    const char* m_pConfigBackend = "bypass";
    bool m_bNs = false;
    bool m_bAgc2 = false;
};

struct SampleRange {
    size_t m_szBegin = 0;
    size_t m_szEnd = 0;
};

struct CorrelationResult {
    double m_d64Corr = 0.0;
    int32_t m_s32LagSamples = 0;
};

struct GroupResult {
    std::string m_sName;
    std::string m_sReason;
    bool m_bAvailable = false;
    nawa::AudioMetricsSnapshot m_stSnap;
    double m_d64MaxAbsDiff = 0.0;
    double m_d64FarAttenDb = 0.0;
    double m_d64QuietInRms = 0.0;
    double m_d64QuietOutRms = 0.0;
    double m_d64QuietCorr = 0.0;
    int32_t m_s32QuietLagSamples = 0;
    double m_d64DoubleTalkInRms = 0.0;
    double m_d64DoubleTalkOutRms = 0.0;
    double m_d64DoubleTalkCorr = 0.0;
    int32_t m_s32DoubleTalkLagSamples = 0;
};

/// 确定性 LCG（固定种子，跨平台可复现）
class DeterministicRng {
public:
    explicit DeterministicRng(uint64_t u64Seed) : m_u64State(u64Seed) {}

    double nextUniform() {
        m_u64State = m_u64State * 6364136223846793005ULL + 1442695040888963407ULL;
        const uint64_t u64Value = m_u64State >> 11;
        return static_cast<double>(u64Value) * (2.0 / 9007199254740992.0) - 1.0;
    }

private:
    uint64_t m_u64State = 0;
};

double rangeEnvelope(double d64T, const VoiceSegment& stSeg) {
    double d64Ret = 0.0;

    if (d64T >= stSeg.m_d64Begin && d64T < stSeg.m_d64End) {
        const double d64Fade = 0.03;
        const double d64In = (d64T - stSeg.m_d64Begin) / d64Fade;
        const double d64Out = (stSeg.m_d64End - d64T) / d64Fade;

        d64Ret = std::min(1.0, std::min(d64In, d64Out));
        d64Ret = std::max(0.0, d64Ret);
    }
    return d64Ret;
}

/// 合成类语音信号：多谐波 + 确定性噪声，按片段幅度门控
void synthesizeVoice(const std::vector<VoiceSegment>& vecSegments, uint64_t u64Seed,
                     std::vector<float>& vecOut) {
    const size_t szTotal = static_cast<size_t>(kS32TotalFrames) * kS32FrameSamples;
    DeterministicRng stRng(u64Seed);
    const double d64TwoPi = 6.283185307179586;

    vecOut.assign(szTotal, 0.0F);
    for (size_t szI = 0; szI < szTotal; ++szI) {
        const double d64T = static_cast<double>(szI) / kS32Rate;
        const double d64Noise = stRng.nextUniform();
        double d64Sig = 0.0;
        double d64Env = 0.0;
        double d64F0 = 0.0;

        for (const VoiceSegment& stSeg : vecSegments) {
            d64Env = rangeEnvelope(d64T, stSeg);
            if (0.0 < d64Env) {
                d64F0 = stSeg.m_d64F0;
                d64Env *= (0.70 + 0.30 * std::sin(d64TwoPi * 3.0 * d64T));
                d64Sig = 0.5 * d64Noise;
                for (int32_t s32K = 1; s32K <= 6; ++s32K) {
                    const double d64Phase = 0.7 * static_cast<double>(s32K);
                    const double d64Freq = d64F0 * (1.0 + 0.02 * std::sin(d64TwoPi * 0.8 * d64T));

                    d64Sig += 0.5 / static_cast<double>(s32K) *
                              std::sin(d64TwoPi * d64Freq * static_cast<double>(s32K) * d64T +
                                       d64Phase);
                }
                d64Sig *= d64Env * stSeg.m_d64Amp;
                break;
            }
        }
        vecOut[szI] = static_cast<float>(d64Sig);
    }
    return;
}

/// 多抽头回声路径：30/55/95 ms，系数 0.45/0.18/0.08
void buildEcho(const std::vector<float>& vecRef, std::vector<float>& vecEcho) {
    const int32_t s32Taps = 3;
    const int32_t s32Delay[s32Taps] = {480, 880, 1520};
    const double d64Gain[s32Taps] = {0.45, 0.18, 0.08};

    vecEcho.assign(vecRef.size(), 0.0F);
    for (size_t szI = 0; szI < vecRef.size(); ++szI) {
        double d64Sum = 0.0;

        for (int32_t s32Tap = 0; s32Tap < s32Taps; ++s32Tap) {
            if (static_cast<size_t>(s32Delay[s32Tap]) <= szI) {
                d64Sum += d64Gain[s32Tap] * vecRef[szI - static_cast<size_t>(s32Delay[s32Tap])];
            }
        }
        vecEcho[szI] = static_cast<float>(d64Sum);
    }
    return;
}

void accumulateRange(const std::vector<float>& vecIn, const std::vector<float>& vecOut,
                     const std::vector<float>& vecNear, double d64Begin, double d64End,
                     double& d64InP, double& d64OutP, double& d64NearP, double& d64Cross) {
    const size_t szBegin = static_cast<size_t>(d64Begin * kS32Rate);
    const size_t szEnd = std::min(static_cast<size_t>(d64End * kS32Rate), vecIn.size());

    for (size_t szI = szBegin; szI < szEnd; ++szI) {
        const double d64In = vecIn[szI];
        const double d64Out = vecOut[szI];
        const double d64Near = vecNear[szI];

        d64InP += d64In * d64In;
        d64OutP += d64Out * d64Out;
        d64NearP += d64Near * d64Near;
        d64Cross += d64Out * d64Near;
    }
    return;
}

CorrelationResult bestCorrelation(const std::vector<float>& vecOut,
                                  const std::vector<float>& vecNear,
                                  const std::vector<SampleRange>& vecRanges,
                                  int32_t s32MaxLagSamples) {
    CorrelationResult stRet;
    double d64Best = -2.0;

    for (int32_t s32Lag = -s32MaxLagSamples; s32Lag <= s32MaxLagSamples; ++s32Lag) {
        double d64OutP = 0.0;
        double d64NearP = 0.0;
        double d64Cross = 0.0;

        for (const SampleRange& stRange : vecRanges) {
            for (size_t szI = stRange.m_szBegin; szI < stRange.m_szEnd; ++szI) {
                const int64_t s64J = static_cast<int64_t>(szI) + s32Lag;

                if (0 <= s64J && static_cast<size_t>(s64J) < vecOut.size()) {
                    const double d64Out = vecOut[static_cast<size_t>(s64J)];
                    const double d64Near = vecNear[szI];

                    d64OutP += d64Out * d64Out;
                    d64NearP += d64Near * d64Near;
                    d64Cross += d64Out * d64Near;
                }
            }
        }
        if (0.0 < d64OutP && 0.0 < d64NearP) {
            const double d64Corr = d64Cross / std::sqrt(d64OutP * d64NearP);

            if (d64Best < d64Corr) {
                d64Best = d64Corr;
                stRet.m_d64Corr = d64Corr;
                stRet.m_s32LagSamples = s32Lag;
            }
        }
    }
    return stRet;
}

GroupResult runGroup(const GroupConfig& stGroup, const std::vector<float>& vecCapture,
                     const std::vector<float>& vecRef, const std::vector<float>& vecNear) {
    GroupResult stRes;
    std::string sReason;
    nawa::AudioProcessingConfig stCfg;
    std::unique_ptr<nawa::IAudioProcessor> upProc;
    nawa::AudioMetrics stMetrics;
    std::vector<float> vecOut(vecCapture.size(), 0.0F);
    bool bOk = false;
    double d64FarInP = 0.0;
    double d64FarOutP = 0.0;
    double d64QuietInP = 0.0;
    double d64QuietOutP = 0.0;
    double d64QuietNearP = 0.0;
    double d64QuietCross = 0.0;
    double d64DtInP = 0.0;
    double d64DtOutP = 0.0;
    double d64DtNearP = 0.0;
    double d64DtCross = 0.0;
    double d64DummyNearP = 0.0;
    double d64DummyCross = 0.0;
    const int32_t s32MaxLagSamples = 480;
    std::vector<SampleRange> vecQuietRanges = {
        {static_cast<size_t>(4.10 * kS32Rate), static_cast<size_t>(4.60 * kS32Rate)}};
    std::vector<SampleRange> vecDtRanges = {
        {static_cast<size_t>(2.60 * kS32Rate), static_cast<size_t>(4.00 * kS32Rate)},
        {static_cast<size_t>(8.20 * kS32Rate), static_cast<size_t>(9.00 * kS32Rate)}};
    size_t szQuietCount =
        static_cast<size_t>((4.60 - 4.10) * kS32Rate);
    size_t szDtCount = static_cast<size_t>((4.00 - 2.60) * kS32Rate) +
                       static_cast<size_t>((9.00 - 8.20) * kS32Rate);

    stRes.m_sName = stGroup.m_pName;
    do {
        stCfg.m_bConfigured = true;
        stCfg.m_sBackend = stGroup.m_pConfigBackend;
        stCfg.m_bNoiseSuppression = stGroup.m_bNs;
        stCfg.m_bAgc2 = stGroup.m_bAgc2;
        upProc = nawa::createAudioProcessor(stGroup.m_enBackend, sReason);
        if (nullptr == upProc.get()) {
            stRes.m_sReason = sReason;
            break;
        }
        if (false == upProc->init(stCfg, kS32Rate, kS32FrameSamples, sReason)) {
            stRes.m_sReason = sReason;
            break;
        }
        stMetrics.reset();
        stMetrics.configure(stGroup.m_pConfigBackend, "none", "", 4800);
        stMetrics.setEnhancements(stGroup.m_bNs, stGroup.m_bAgc2);
        bOk = true;
        for (int32_t s32F = 0; s32F < kS32TotalFrames; ++s32F) {
            const size_t szOff = static_cast<size_t>(s32F) * kS32FrameSamples;
            const auto tpBegin = std::chrono::steady_clock::now();
            const bool bFrameOk =
                upProc->process(vecCapture.data() + szOff, vecRef.data() + szOff,
                                kS32FrameSamples, vecOut.data() + szOff);
            const double d64ProcMs =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                           tpBegin)
                    .count();

            if (false == bFrameOk) {
                bOk = false;
                stRes.m_sReason = "process failed";
                break;
            }
            for (int32_t s32I = 0; s32I < kS32FrameSamples; ++s32I) {
                const size_t szIdx = szOff + static_cast<size_t>(s32I);
                const float f32Out = vecOut[szIdx];

                if (false == std::isfinite(f32Out)) {
                    bOk = false;
                    stRes.m_sReason = "non-finite output";
                }
                const double d64Diff = std::fabs(static_cast<double>(f32Out) - vecCapture[szIdx]);
                stRes.m_d64MaxAbsDiff = std::max(stRes.m_d64MaxAbsDiff, d64Diff);
            }
            stMetrics.recordFrame(vecCapture.data() + szOff, vecRef.data() + szOff,
                                  vecOut.data() + szOff, kS32FrameSamples, d64ProcMs, true, false);
            if (false == bOk) {
                break;
            }
        }
        if (false == bOk) {
            break;
        }
        stRes.m_stSnap = stMetrics.snapshot();
        accumulateRange(vecCapture, vecOut, vecNear, 1.00, 2.80, d64FarInP, d64FarOutP,
                        d64DummyNearP, d64DummyCross);
        accumulateRange(vecCapture, vecOut, vecNear, 5.40, 7.20, d64FarInP, d64FarOutP,
                        d64DummyNearP, d64DummyCross);
        accumulateRange(vecCapture, vecOut, vecNear, 4.10, 4.60, d64QuietInP, d64QuietOutP,
                        d64QuietNearP, d64QuietCross);
        accumulateRange(vecCapture, vecOut, vecNear, 2.60, 4.00, d64DtInP, d64DtOutP,
                        d64DtNearP, d64DtCross);
        accumulateRange(vecCapture, vecOut, vecNear, 8.20, 9.00, d64DtInP, d64DtOutP,
                        d64DtNearP, d64DtCross);
        if (0.0 < d64FarInP && 0.0 < d64FarOutP) {
            stRes.m_d64FarAttenDb = 10.0 * std::log10(d64FarInP / d64FarOutP);
        }
        stRes.m_d64QuietInRms = std::sqrt(d64QuietInP / static_cast<double>(szQuietCount));
        stRes.m_d64QuietOutRms = std::sqrt(d64QuietOutP / static_cast<double>(szQuietCount));
        {
            const CorrelationResult stCorr =
                bestCorrelation(vecOut, vecNear, vecQuietRanges, s32MaxLagSamples);

            stRes.m_d64QuietCorr = stCorr.m_d64Corr;
            stRes.m_s32QuietLagSamples = stCorr.m_s32LagSamples;
        }
        stRes.m_d64DoubleTalkInRms = std::sqrt(d64DtInP / static_cast<double>(szDtCount));
        stRes.m_d64DoubleTalkOutRms = std::sqrt(d64DtOutP / static_cast<double>(szDtCount));
        {
            const CorrelationResult stCorr =
                bestCorrelation(vecOut, vecNear, vecDtRanges, s32MaxLagSamples);

            stRes.m_d64DoubleTalkCorr = stCorr.m_d64Corr;
            stRes.m_s32DoubleTalkLagSamples = stCorr.m_s32LagSamples;
        }
        stRes.m_bAvailable = true;
    } while (0);
    return stRes;
}

void printResult(const GroupResult& stRes) {
    if (false == stRes.m_bAvailable) {
        std::printf("%-16s unavailable: %s\n", stRes.m_sName.c_str(), stRes.m_sReason.c_str());
        return;
    }
    const nawa::AudioMetricsSnapshot& stSnap = stRes.m_stSnap;

    std::printf(
        "%-16s far_att=%6.2f dB  erle=%7s  e2e=%6.2f dB  ref_active=%.3f  erle_frames=%llu  "
        "in_p50=%.5f in_p95=%.5f out_p50=%.5f out_p95=%.5f  clip=%.4f warn=%d  "
        "quiet_in=%.5f quiet_out=%.5f quiet_corr=%.3f@%dms  dt_in=%.5f dt_out=%.5f dt_corr=%.3f@%dms  "
        "proc_p50=%.4f ms\n",
        stRes.m_sName.c_str(), stRes.m_d64FarAttenDb,
        stSnap.m_bErleValid ? (std::to_string(stSnap.m_d64ErleDb)).c_str() : "null",
        stSnap.m_bEndToEndValid ? stSnap.m_d64EndToEndAttenuationDb : 0.0,
        stSnap.m_f32ReferenceActiveRatio,
        static_cast<unsigned long long>(stSnap.m_u64ErleValidFrames), stSnap.m_f32InputRmsP50,
        stSnap.m_f32InputRmsP95, stSnap.m_f32OutputRmsP50, stSnap.m_f32OutputRmsP95,
        stSnap.m_f32ClipRate, stSnap.m_bClipWarning ? 1 : 0, stRes.m_d64QuietInRms,
        stRes.m_d64QuietOutRms, stRes.m_d64QuietCorr,
        stRes.m_s32QuietLagSamples * 1000 / kS32Rate, stRes.m_d64DoubleTalkInRms,
        stRes.m_d64DoubleTalkOutRms, stRes.m_d64DoubleTalkCorr,
        stRes.m_s32DoubleTalkLagSamples * 1000 / kS32Rate, stSnap.m_d64ProcP50Ms);
    return;
}

}  // namespace

int main() {
    int32_t s32Ret = 0;
    std::vector<float> vecRef;
    std::vector<float> vecNear;
    std::vector<float> vecEcho;
    std::vector<float> vecCapture;
    std::vector<VoiceSegment> vecFarSegments = {
        {0.40, 2.80, 0.06, 180.0}, {5.00, 7.20, 0.06, 180.0}, {7.80, 9.60, 0.06, 180.0}};
    std::vector<VoiceSegment> vecNearSegments = {
        {2.40, 4.00, 0.05, 240.0},
        {4.10, 4.60, 0.012, 250.0},
        {7.25, 7.55, 0.95, 230.0},
        {8.10, 9.00, 0.05, 260.0}};
    const size_t szTotal = static_cast<size_t>(kS32TotalFrames) * kS32FrameSamples;
    DeterministicRng stNoiseRng(kU64Seed ^ 0x9E3779B97F4A7C15ULL);
    std::vector<GroupConfig> vecGroups = {
        {"bypass", nawa::EAudioBackend::BYPASS, "bypass", false, false},
        {"AEC3", nawa::EAudioBackend::WEBRTC, "webrtc", false, false},
        {"AEC3+NS", nawa::EAudioBackend::WEBRTC, "webrtc", true, false},
        {"AEC3+NS+AGC2", nawa::EAudioBackend::WEBRTC, "webrtc", true, true}};
    std::vector<GroupResult> vecResults;
    const bool bApm = nawa::isWebrtcApmAvailable();

    synthesizeVoice(vecFarSegments, kU64Seed, vecRef);
    synthesizeVoice(vecNearSegments, kU64Seed + 1ULL, vecNear);
    buildEcho(vecRef, vecEcho);
    vecCapture.assign(szTotal, 0.0F);
    for (size_t szI = 0; szI < szTotal; ++szI) {
        const double d64Noise = 0.003 * stNoiseRng.nextUniform();
        double d64Cap = static_cast<double>(vecEcho[szI]) + vecNear[szI] + d64Noise;

        d64Cap = std::max(-1.0, std::min(1.0, d64Cap));
        vecCapture[szI] = static_cast<float>(d64Cap);
    }
    for (const GroupConfig& stGroup : vecGroups) {
        vecResults.push_back(runGroup(stGroup, vecCapture, vecRef, vecNear));
    }
    std::printf("=== P1 offline four-group comparison (seed=%llu, %.1f s, %d Hz/%d samples) ===\n",
                static_cast<unsigned long long>(kU64Seed), kD64TotalSeconds, kS32Rate,
                kS32FrameSamples);
    for (const GroupResult& stRes : vecResults) {
        printResult(stRes);
        if (bApm || "bypass" == stRes.m_sName) {
            check("offline: group available", stRes.m_bAvailable);
        } else {
            check("offline: apm group reports unavailable",
                  false == stRes.m_bAvailable && false == stRes.m_sReason.empty());
        }
    }
    for (const GroupResult& stRes : vecResults) {
        if (false == stRes.m_bAvailable) {
            continue;
        }
        const nawa::AudioMetricsSnapshot& stSnap = stRes.m_stSnap;

        check("offline: e2e valid", stSnap.m_bEndToEndValid);
        check("offline: clip warning", true == stSnap.m_bClipWarning && 0.0F < stSnap.m_f32ClipRate);
        check("offline: reference active ratio", 0.4F < stSnap.m_f32ReferenceActiveRatio &&
                                                     stSnap.m_f32ReferenceActiveRatio < 0.9F);
        if ("bypass" == stRes.m_sName) {
            check("offline: bypass passthrough", stRes.m_d64MaxAbsDiff < 1e-7);
            check("offline: bypass far attenuation zero", std::fabs(stRes.m_d64FarAttenDb) < 0.01);
            check("offline: bypass e2e zero", std::fabs(stSnap.m_d64EndToEndAttenuationDb) < 0.01);
            check("offline: bypass erle null", false == stSnap.m_bErleValid);
        } else {
            check("offline: aec far attenuation > 10 dB", 10.0 < stRes.m_d64FarAttenDb);
            check("offline: quiet near correlation", 0.5 < stRes.m_d64QuietCorr);
            check("offline: double-talk correlation", 0.5 < stRes.m_d64DoubleTalkCorr);
            if ("AEC3" == stRes.m_sName) {
                check("offline: pure aec erle valid", stSnap.m_bErleValid &&
                                                          0 < stSnap.m_u64ErleValidFrames);
            } else {
                check("offline: enhanced erle null", false == stSnap.m_bErleValid);
            }
        }
    }
    std::printf("offline audio comparison: %d/%d passed\n", g_s32Total - g_s32Failed, g_s32Total);
    s32Ret = (0 == g_s32Failed) ? 0 : 1;
    return s32Ret;
}
// [AI-END]
