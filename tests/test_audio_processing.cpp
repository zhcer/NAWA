/**
 * @file test_audio_processing.cpp
 * @brief 通用音频处理基础设施单测：队列/分帧/参考时间轴/旁路/后端解析/指标/会话
 * @date 2026-12-20
 * @details 不依赖声卡、网络；系统回环仅在硬件测试中验证
 */
// [AI-BEGIN]
#include "nawa/audio/processing/audio_processing.h"
#include "nawa/audio/wake_runtime.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_s32Failed = 0;
int g_s32Total = 0;

void check(const char* pName, bool bOk) {
    ++g_s32Total;
    if (false == bOk) {
        ++g_s32Failed;
        std::printf("[FAIL] %s\n", pName);
    }
}

int64_t nowSteadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

nawa::AudioPacket makePacket(int64_t s64StartFrame, int32_t s32Frames, int64_t s64SteadyMs,
                             float f32Value, uint32_t u32Flags = 0, uint32_t u32Gen = 1) {
    nawa::AudioPacket stPkt;

    stPkt.m_u32Generation = u32Gen;
    stPkt.m_s64StartFrame = s64StartFrame;
    stPkt.m_s64SteadyMs = s64SteadyMs;
    stPkt.m_s32Frames = s32Frames;
    stPkt.m_u32Flags = u32Flags;
    stPkt.m_vecPcm.assign(static_cast<size_t>(s32Frames), f32Value);
    return stPkt;
}

void testQueue() {
    nawa::AudioPacketQueue stQ;

    stQ.configure(1000);
    check("queue: push 600", stQ.push(makePacket(0, 600, 0, 0.1F)));
    check("queue: push 600 over capacity", stQ.push(makePacket(600, 600, 100, 0.2F)));
    check("queue: depth is second packet", stQ.depthFrames() == 600);
    check("queue: dropped one packet", stQ.droppedPackets() == 1);
    check("queue: dropped 600 frames", stQ.droppedFrames() == 600);
    {
        nawa::AudioPacket stOut;

        check("queue: pop ok", stQ.tryPop(stOut));
        check("queue: pop keeps newest", stOut.m_s64StartFrame == 600);
    }
    check("queue: oversized packet rejected",
          false == stQ.push(makePacket(0, 1200, 0, 0.0F)));
    check("queue: oversized counted", stQ.droppedFrames() == 1800);
}

void testAssembler() {
    nawa::AudioFrameAssembler stAsm;
    std::vector<nawa::AudioFrame> vecFrames;

    stAsm.configure(160);
    stAsm.push(makePacket(0, 100, 1000, 0.5F), vecFrames);
    check("assembler: no frame before full", vecFrames.empty());
    stAsm.push(makePacket(100, 200, 1006, 0.5F), vecFrames);
    check("assembler: one frame from carry+new", vecFrames.size() == 1);
    if (false == vecFrames.empty()) {
        check("assembler: frame start frame", vecFrames[0].m_s64StartFrame == 0);
        check("assembler: frame size 160", vecFrames[0].m_vecPcm.size() == 160);
    }
    {
        std::vector<nawa::AudioFrame> vecMore;

        stAsm.push(makePacket(300, 200, 1012, 0.5F), vecMore);
        check("assembler: completes two frames from 140+200", vecMore.size() == 2);
        if (2 == vecMore.size()) {
            check("assembler: second frame start", vecMore[0].m_s64StartFrame == 160);
            check("assembler: third frame start", vecMore[1].m_s64StartFrame == 320);
        }
    }
    {
        std::vector<nawa::AudioFrame> vecDisc;

        stAsm.push(makePacket(0, 100, 2000, 0.5F, nawa::NAWA_AUDIO_FLAG_DISCONTINUITY, 2),
                   vecDisc);
        check("assembler: discontinuity drops partial", 0 < stAsm.droppedPartial());
        check("assembler: no frame after short discontinuous packet", vecDisc.empty());
    }
    {
        nawa::AudioFrameAssembler stBad;
        std::vector<nawa::AudioFrame> vecOut;

        stBad.configure(160);
        stBad.push(makePacket(0, 320, 0, 0.5F), vecOut);
        check("assembler: exact 320 gives two frames", vecOut.size() == 2);
    }
}

void testTimeline() {
    nawa::AudioReferenceTimeline stLine;
    std::vector<float> vecOut;

    stLine.configure(1000);
    {
        nawa::AudioPacket stPkt = makePacket(0, 1600, 1000, 0.25F);

        stLine.add(stPkt);
    }
    check("timeline: slice covered", stLine.slice(1000, 1100, vecOut));
    check("timeline: slice size", vecOut.size() == 1600);
    check("timeline: sample value", false == vecOut.empty() && std::fabs(vecOut[0] - 0.25F) < 1e-6F);
    check("timeline: gap not covered", false == stLine.slice(1200, 1300, vecOut));
    check("timeline: zero-fill gap", vecOut.size() == 1600 && 0.0F == vecOut[0]);
    check("timeline: recent", stLine.hasRecent(1100, 500));
    check("timeline: newest", stLine.newestMs() == 1100);
    check("timeline: old not recent", false == stLine.hasRecent(5000, 500));
    check("timeline: frames kept", stLine.frames() == 1600);
}

void testBypassAndResolution() {
    nawa::AudioProcessingConfig stCfg;
    std::string sReason;
    std::string sErr;

    check("resolve: not configured -> legacy",
          nawa::EAudioBackend::LEGACY == nawa::resolveAudioBackend(stCfg, true, sReason));
    stCfg.m_bConfigured = true;
    stCfg.m_sBackend = "bypass";
    check("resolve: echo off -> legacy",
          nawa::EAudioBackend::LEGACY == nawa::resolveAudioBackend(stCfg, false, sReason));
    check("resolve: bypass", nawa::EAudioBackend::BYPASS ==
                              nawa::resolveAudioBackend(stCfg, true, sReason));
    stCfg.m_sBackend = "auto";
    const bool bApm = nawa::isWebrtcApmAvailable();
    check("resolve: auto selects webrtc when linked, else legacy",
          (bApm ? nawa::EAudioBackend::WEBRTC : nawa::EAudioBackend::LEGACY) ==
              nawa::resolveAudioBackend(stCfg, true, sReason));
    check("resolve: auto gives reason only when falling back", bApm == sReason.empty());
    stCfg.m_sBackend = "webrtc";
    check("resolve: webrtc requested maps to availability",
          (bApm ? nawa::EAudioBackend::WEBRTC : nawa::EAudioBackend::LEGACY) ==
              nawa::resolveAudioBackend(stCfg, true, sReason));
    {
        std::unique_ptr<nawa::IAudioProcessor> upNone = nawa::createAudioProcessor(
            nawa::EAudioBackend::WEBRTC, sReason);

        if (bApm) {
            check("processor: webrtc created", nullptr != upNone.get() &&
                                                   std::string("webrtc") == upNone->name());
        } else {
            check("processor: webrtc unavailable",
                  nullptr == upNone.get() && false == sReason.empty());
        }
    }
    {
        auto upP = nawa::createAudioProcessor(nawa::EAudioBackend::BYPASS, sReason);

        check("processor: bypass created", nullptr != upP.get());
        if (nullptr != upP.get()) {
            std::vector<float> vecIn = {0.1F, -0.2F, 0.3F, -0.4F};
            std::vector<float> vecRef(vecIn.size(), 0.0F);
            std::vector<float> vecOut(vecIn.size(), 0.0F);
            int32_t s32Rate = 16000;
            int32_t s32Frame = 160;

            check("bypass: init", upP->init(stCfg, s32Rate, s32Frame, sErr));
            check("bypass: process",
                  upP->process(vecIn.data(), vecRef.data(), static_cast<int32_t>(vecIn.size()),
                               vecOut.data()));
            check("bypass: passthrough exact", vecIn == vecOut);
            std::vector<float> vecZero(vecIn.size(), 0.0F);

            upP->process(vecZero.data(), vecRef.data(), static_cast<int32_t>(vecZero.size()),
                         vecOut.data());
            check("bypass: silence stays silent", vecZero == vecOut);
            check("bypass: name", std::string("bypass") == upP->name());
        }
    }
}

void testMetrics() {
    nawa::AudioMetrics stM;
    std::vector<float> vecIn(160, 0.01F);
    std::vector<float> vecRef(160, 0.5F);
    std::vector<float> vecOut(160, 0.005F);

    stM.reset();
    stM.configure("webrtc", "none", "", 4800);
    stM.recordFrame(vecIn.data(), vecRef.data(), vecOut.data(), 160, 1.5, true, false);
    {
        nawa::AudioMetricsSnapshot stSnap = stM.snapshot();

        check("metrics: rms input", std::fabs(stSnap.m_f32InputRms - 0.01F) < 1e-5F);
        check("metrics: rms ref", std::fabs(stSnap.m_f32ReferenceRms - 0.5F) < 1e-5F);
        check("metrics: erle valid & value", stSnap.m_bErleValid &&
                                                 std::fabs(stSnap.m_d64ErleDb - 6.0206) < 0.02);
        check("metrics: e2e valid & value", stSnap.m_bEndToEndValid &&
                                               std::fabs(stSnap.m_d64EndToEndAttenuationDb - 6.0206) <
                                                   0.02);
        check("metrics: proc p50", std::fabs(stSnap.m_d64ProcP50Ms - 1.5) < 1e-9);
        check("metrics: source playback_tap", "playback_tap" == stSnap.m_sReferenceSource);
        check("metrics: frames counted", 1 == stSnap.m_u64FramesProcessed);
        check("metrics: erle valid frames", 1 == stSnap.m_u64ErleValidFrames);
        check("metrics: reference active ratio full", std::fabs(stSnap.m_f32ReferenceActiveRatio - 1.0F) <
                                                          1e-6F);
        check("metrics: input rms p50", std::fabs(stSnap.m_f32InputRmsP50 - 0.01F) < 1e-6F);
        check("metrics: output rms p95", std::fabs(stSnap.m_f32OutputRmsP95 - 0.005F) < 1e-6F);
        check("metrics: no clip warning", false == stSnap.m_bClipWarning);
    }
    stM.recordFrame(vecIn.data(), vecRef.data(), vecOut.data(), 160, 2.5, false, false);
    {
        nawa::AudioMetricsSnapshot stSnap = stM.snapshot();

        check("metrics: erle window keeps prior valid frame", stSnap.m_bErleValid &&
                                                                  1 == stSnap.m_u64ErleValidFrames);
        check("metrics: source none without ref", "none" == stSnap.m_sReferenceSource);
        check("metrics: reference active ratio half", std::fabs(stSnap.m_f32ReferenceActiveRatio - 0.5F) <
                                                          1e-6F);
        check("metrics: p50 two samples", std::fabs(stSnap.m_d64ProcP50Ms - 1.5) < 1e-9);
        check("metrics: p95 two samples", std::fabs(stSnap.m_d64ProcP95Ms - 2.5) < 1e-9);
    }
}

void testMetricsP1() {
    nawa::AudioMetrics stM;
    std::vector<float> vecIn(160, 0.01F);
    std::vector<float> vecRef(160, 0.5F);
    std::vector<float> vecOut(160, 0.005F);

    {
        // 旁路不做 AEC：erle 必须为空，端到端衰减另列
        stM.reset();
        stM.configure("bypass", "none", "", 4800);
        stM.recordFrame(vecIn.data(), vecRef.data(), vecOut.data(), 160, 1.0, true, false);
        nawa::AudioMetricsSnapshot stSnap = stM.snapshot();

        check("p1: bypass erle null", false == stSnap.m_bErleValid);
        check("p1: bypass e2e valid", stSnap.m_bEndToEndValid &&
                                          std::fabs(stSnap.m_d64EndToEndAttenuationDb - 6.0206) < 0.02);
        check("p1: bypass flags default", false == stSnap.m_bNsEnabled && false == stSnap.m_bAgc2Enabled);
    }
    {
        // NS/AGC2 开启时不得把增强算进纯 AEC 指标
        stM.reset();
        stM.configure("webrtc", "none", "", 4800);
        stM.setEnhancements(true, false);
        stM.recordFrame(vecIn.data(), vecRef.data(), vecOut.data(), 160, 1.0, true, false);
        nawa::AudioMetricsSnapshot stSnap = stM.snapshot();

        check("p1: ns erle null", false == stSnap.m_bErleValid && 0 == stSnap.m_u64ErleValidFrames);
        check("p1: ns e2e valid", stSnap.m_bEndToEndValid);
        check("p1: ns flag", true == stSnap.m_bNsEnabled && false == stSnap.m_bAgc2Enabled);
        stM.reset();
        stM.configure("webrtc", "none", "", 4800);
        stM.setEnhancements(false, true);
        stM.recordFrame(vecIn.data(), vecRef.data(), vecOut.data(), 160, 1.0, true, false);
        stSnap = stM.snapshot();
        check("p1: agc2 erle null", false == stSnap.m_bErleValid);
        check("p1: agc2 flag", true == stSnap.m_bAgc2Enabled);
    }
    {
        // 参考/近端条件按帧过滤，但窗口比例按全部帧统计
        std::vector<float> vecRefQuiet(160, 0.0005F);
        std::vector<float> vecZero(160, 0.0F);

        stM.reset();
        stM.configure("webrtc", "none", "", 4800);
        stM.recordFrame(vecIn.data(), vecRefQuiet.data(), vecOut.data(), 160, 1.0, true, false);
        stM.recordFrame(vecZero.data(), vecRef.data(), vecOut.data(), 160, 1.0, true, false);
        stM.recordFrame(vecIn.data(), vecRef.data(), vecOut.data(), 160, 1.0, true, false);
        {
            nawa::AudioMetricsSnapshot stSnap = stM.snapshot();

            check("p1: quiet ref/zero near excluded from erle",
                  1 == stSnap.m_u64ErleValidFrames && stSnap.m_bErleValid &&
                      std::fabs(stSnap.m_d64ErleDb - 6.0206) < 0.02);
            check("p1: ref active ratio 2 of 3",
                  std::fabs(stSnap.m_f32ReferenceActiveRatio - 0.666667F) < 1e-5F);
        }
        {
            std::vector<float> vecLoud(160, 1.0F);

            stM.recordFrame(vecLoud.data(), vecRef.data(), vecLoud.data(), 160, 1.0, true, false);
            nawa::AudioMetricsSnapshot stSnap = stM.snapshot();

            check("p1: clip rate window", std::fabs(stSnap.m_f32ClipRate - 0.25F) < 1e-5F);
            check("p1: clip warning", true == stSnap.m_bClipWarning);
        }
    }
    {
        // 窗口只保留最近 6 秒；erle_valid_frames 为累计计数，二者分离
        std::vector<float> vecLoud(160, 0.03F);

        stM.reset();
        stM.configure("webrtc", "none", "", 4800);
        for (int32_t s32I = 0; s32I < 600; ++s32I) {
            stM.recordFrame(vecIn.data(), vecRef.data(), vecOut.data(), 160, 1.0, true, false);
        }
        for (int32_t s32I = 0; s32I < 600; ++s32I) {
            stM.recordFrame(vecLoud.data(), vecRef.data(), vecLoud.data(), 160, 1.0, true, false);
        }
        {
            nawa::AudioMetricsSnapshot stSnap = stM.snapshot();

            check("p1: erle_valid_frames cumulative", 600 == stSnap.m_u64ErleValidFrames);
            check("p1: erle window expired after loud frames", false == stSnap.m_bErleValid);
            check("p1: window input rms p50", std::fabs(stSnap.m_f32InputRmsP50 - 0.03F) < 1e-5F);
            check("p1: window output rms p95", std::fabs(stSnap.m_f32OutputRmsP95 - 0.03F) < 1e-5F);
        }
    }
}

void testWebrtcAecIfAvailable() {
    if (false == nawa::isWebrtcApmAvailable()) {
        std::printf("[info] WebRTC APM not linked; AEC3 synthetic test skipped\n");
        return;
    }
    nawa::AudioProcessingConfig stCfg;
    std::string sReason;
    auto upProc = nawa::createAudioProcessor(nawa::EAudioBackend::WEBRTC, sReason);

    check("webrtc: processor created", nullptr != upProc.get());
    if (nullptr == upProc.get()) {
        return;
    }
    stCfg.m_bConfigured = true;
    stCfg.m_sBackend = "webrtc";
    check("webrtc: init", upProc->init(stCfg, 16000, 160, sReason));
    {
        // 合成远端参考（伪随机多频），采集 = 参考延迟 3 帧 * 0.5 + 少量本底噪声
        constexpr int32_t kFrames = 200;
        std::vector<float> vecRef(static_cast<size_t>(kFrames + 8) * 160, 0.0F);

        for (size_t szI = 0; szI < vecRef.size(); ++szI) {
            const double d64T = static_cast<double>(szI) / 16000.0;

            vecRef[szI] = static_cast<float>(0.25 * std::sin(2.0 * 3.141592653589793 * 440.0 * d64T) +
                                             0.15 * std::sin(2.0 * 3.141592653589793 * 1370.0 * d64T));
        }
        double d64InE = 0.0;
        double d64OutE = 0.0;
        bool bAllOk = true;

        for (int32_t s32F = 0; s32F < kFrames; ++s32F) {
            std::vector<float> vecCap(160, 0.0F);
            std::vector<float> vecOut(160, 0.0F);
            const size_t szRefIdx = static_cast<size_t>(s32F) * 160;

            for (int32_t s32I = 0; s32I < 160; ++s32I) {
                const int64_t s64Delay = static_cast<int64_t>(s32I) - 480;
                const float f32Echo =
                    (0 <= s64Delay && szRefIdx + static_cast<size_t>(s64Delay) < vecRef.size())
                        ? 0.5F * vecRef[szRefIdx + static_cast<size_t>(s64Delay)]
                        : 0.0F;

                vecCap[s32I] = static_cast<float>(f32Echo + 0.002F * std::sin(0.01 * (s32F * 160 + s32I)));
            }
            const float* pRef[1] = {nullptr};
            std::vector<float> vecRefFrame(160, 0.0F);

            for (int32_t s32I = 0; s32I < 160; ++s32I) {
                vecRefFrame[s32I] = vecRef[szRefIdx + s32I];
            }
            pRef[0] = vecRefFrame.data();
            if (false == upProc->process(vecCap.data(), pRef[0], 160, vecOut.data())) {
                bAllOk = false;
                break;
            }
            for (int32_t s32I = 0; s32I < 160; ++s32I) {
                if (false == std::isfinite(vecOut[s32I])) {
                    bAllOk = false;
                }
            }
            if (100 <= s32F) {
                for (int32_t s32I = 0; s32I < 160; ++s32I) {
                    d64InE += static_cast<double>(vecCap[s32I]) * vecCap[s32I];
                    d64OutE += static_cast<double>(vecOut[s32I]) * vecOut[s32I];
                }
            }
        }
        check("webrtc: all frames processed", bAllOk);
        check("webrtc: output finite", bAllOk);
        check("webrtc: echo energy reduced", d64OutE < 0.5 * d64InE);
        std::printf("[info] webrtc synthetic AEC energy in=%.6g out=%.6g\n", d64InE, d64OutE);
    }
    {
        // P1 开关冒烟：NS + AGC2 开启时 APM 正常工作、输出有限（只验证接线，不代表质量验收）
        nawa::AudioProcessingConfig stFx = stCfg;
        std::unique_ptr<nawa::IAudioProcessor> upFx =
            nawa::createAudioProcessor(nawa::EAudioBackend::WEBRTC, sReason);
        bool bRun = nullptr != upFx.get();

        stFx.m_bNoiseSuppression = true;
        stFx.m_bAgc2 = true;
        if (bRun) {
            bRun = upFx->init(stFx, 16000, 160, sReason);
        }
        check("webrtc: ns+agc2 init", bRun);
        if (bRun) {
            std::vector<float> vecCap(160, 0.0F);
            std::vector<float> vecRef(160, 0.0F);
            std::vector<float> vecOut(160, 0.0F);
            bool bFinite = true;

            for (int32_t s32F = 0; s32F < 100; ++s32F) {
                for (int32_t s32I = 0; s32I < 160; ++s32I) {
                    const double d64T = static_cast<double>(s32F * 160 + s32I) / 16000.0;

                    vecRef[s32I] = static_cast<float>(0.2 * std::sin(2.0 * 3.141592653589793 * 300.0 * d64T));
                    vecCap[s32I] = static_cast<float>(
                        0.02 * std::sin(2.0 * 3.141592653589793 * 300.0 * d64T) +
                        0.001 * std::sin(2.0 * 3.141592653589793 * 5000.0 * d64T));
                }
                if (false == upFx->process(vecCap.data(), vecRef.data(), 160, vecOut.data())) {
                    bRun = false;
                    break;
                }
                for (const float f32V : vecOut) {
                    if (false == std::isfinite(f32V)) {
                        bFinite = false;
                    }
                }
            }
            check("webrtc: ns+agc2 runs", bRun);
            check("webrtc: ns+agc2 output finite", bFinite);
        }
    }
}

void testSessionBypass() {
    nawa::AudioProcessingConfig stCfg;
    std::string sErr;

    stCfg.m_bConfigured = true;
    stCfg.m_sBackend = "bypass";
    stCfg.m_sReference = "playback";
    stCfg.m_s32FrameMs = 10;
    stCfg.m_s32QueueMs = 300;
    stCfg.m_s32ReferenceHistoryMs = 2000;
    {
        std::atomic<int32_t> s32Processed{0};
        std::atomic<int64_t> s64FirstTs{-1};
        nawa::AudioProcessingSession stSession;
        nawa::AudioProcessingCallbacks stCb;

        stCb.m_fnProcessed = [&s32Processed, &s64FirstTs](const float*, int32_t s32Frames,
                                                          int64_t s64Ms) {
            s32Processed.fetch_add(s32Frames);
            if (0 > s64FirstTs.load()) {
                s64FirstTs = s64Ms;
            }
        };
        check("session: start",
              stSession.start(nawa::EAudioBackend::BYPASS, stCfg, 16000, stCb, sErr));
        check("session: running", stSession.running());
        const int64_t s64Now = nowSteadyMs();
        std::vector<int16_t> vecTap(480, 0);  // 24 kHz 20ms 白噪声式脉冲

        for (size_t szI = 0; szI < vecTap.size(); ++szI) {
            vecTap[szI] = static_cast<int16_t>(8000 * std::sin(0.1 * static_cast<double>(szI)));
        }
        nawa::publishPlaybackTap(vecTap.data(), static_cast<int32_t>(vecTap.size()), 24000);
        nawa::AudioPacket stPkt = makePacket(0, 320, s64Now, 0.5F);

        stSession.pushCapture(std::move(stPkt));
        for (int32_t s32Wait = 0; s32Wait < 50 && s32Processed.load() < 320; ++s32Wait) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check("session: bypass processed all", 320 == s32Processed.load());
        {
            nawa::AudioMetricsSnapshot stSnap = stSession.metrics();

            check("session: backend bypass", "bypass" == stSnap.m_sBackend);
            check("session: processed 2 frames", 2 == stSnap.m_u64FramesProcessed);
        }
        const std::string sJson = stSession.snapshotJson();

        check("session: snapshot available", std::string::npos != sJson.find("\"available\": true"));
        check("session: snapshot bypass", std::string::npos != sJson.find("\"bypass\""));
        check("session: snapshot p1 fields",
              std::string::npos != sJson.find("\"ns_enabled\"") &&
                  std::string::npos != sJson.find("\"reference_active_ratio\"") &&
                  std::string::npos != sJson.find("\"erle_valid_frames\"") &&
                  std::string::npos != sJson.find("\"clip_warning\"") &&
                  std::string::npos != sJson.find("\"end_to_end_attenuation_db\""));
        stSession.stop();
        check("session: stopped", false == stSession.running());
        check("session: tap cleared",
              std::string::npos != nawa::audioRuntimeSnapshotJson().find("\"running\": false"));
    }
}

void testBargeIn() {
    nawa::AudioBargeInConfig stCfg;
    nawa::BargeInController stCtl;
    std::vector<nawa::BargeInAction> vecActs;

    stCfg.m_bEnabled = true;
    stCfg.m_s32CandidateMs = 120;
    stCfg.m_s32DuckDb = -12;
    stCfg.m_s32ConfirmTimeoutMs = 1200;
    stCfg.m_s32RestoreMs = 150;
    auto mk = [](int64_t s64Ms, uint64_t u64Gen, bool bPlay, bool bEv, bool bKw) {
        nawa::BargeInInput stIn;

        stIn.m_s64NowMs = s64Ms;
        stIn.m_u64Generation = u64Gen;
        stIn.m_bPlaybackActive = bPlay;
        stIn.m_bNearEndEvidence = bEv;
        stIn.m_bKeywordHit = bKw;
        return stIn;
    };
    stCtl.configure(stCfg, false);
    stCtl.update(mk(0, 1, true, false, false), vecActs);
    check("barge: listening", nawa::EBargeState::LISTENING == stCtl.state() && vecActs.empty());
    stCtl.update(mk(100, 1, true, true, false), vecActs);
    check("barge: candidate", nawa::EBargeState::CANDIDATE == stCtl.state() && vecActs.empty());
    stCtl.update(mk(200, 1, true, true, false), vecActs);
    check("barge: no duck before candidate_ms", vecActs.empty());
    stCtl.update(mk(220, 1, true, true, false), vecActs);
    check("barge: duck then stop in natural mode",
          2 == vecActs.size() &&
              nawa::EBargeActionKind::DUCK == vecActs[0].m_enKind &&
              nawa::EBargeActionKind::STOP == vecActs[1].m_enKind &&
              std::fabs(vecActs[0].m_f32GainDb + 12.0F) < 1e-4F &&
              nawa::EBargeState::DUCKED == stCtl.state());
    vecActs.clear();
    stCtl.update(mk(300, 1, true, true, false), vecActs);
    check("barge: stop not repeated", vecActs.empty());
    vecActs.clear();
    stCtl.update(mk(400, 1, false, false, false), vecActs);
    check("barge: restore on playback end",
          1 == vecActs.size() &&
              nawa::EBargeActionKind::RESTORE == vecActs[0].m_enKind &&
              nawa::EBargeState::IDLE == stCtl.state() && 0.0F == stCtl.gainDb());
    // 严格模式：duck 后需关键词确认，超时恢复
    nawa::BargeInController stKey;

    stKey.configure(stCfg, true);
    vecActs.clear();
    stKey.update(mk(0, 1, true, true, false), vecActs);
    stKey.update(mk(120, 1, true, true, false), vecActs);
    check("barge: strict mode ducks without stop",
          1 == vecActs.size() &&
              nawa::EBargeActionKind::DUCK == vecActs[0].m_enKind &&
              nawa::EBargeState::DUCKED == stKey.state());
    vecActs.clear();
    stKey.update(mk(500, 1, true, true, false), vecActs);
    check("barge: no action before confirm timeout", vecActs.empty());
    stKey.update(mk(1500, 1, true, true, false), vecActs);
    check("barge: restore on confirm timeout",
          1 == vecActs.size() &&
              nawa::EBargeActionKind::RESTORE == vecActs[0].m_enKind &&
              nawa::EBargeState::LISTENING == stKey.state());
    // 关键词直接确认
    {
        nawa::BargeInController stKw;

        stKw.configure(stCfg, true);
        vecActs.clear();
        stKw.update(mk(0, 1, true, false, true), vecActs);
        check("barge: keyword triggers duck and stop",
              2 == vecActs.size() &&
                  nawa::EBargeActionKind::DUCK == vecActs[0].m_enKind &&
                  nawa::EBargeActionKind::STOP == vecActs[1].m_enKind);
    }
    // 代次切换：旧句的 duck 恢复，不作用到下一句
    {
        nawa::BargeInController stGen;

        stGen.configure(stCfg, true);
        vecActs.clear();
        stGen.update(mk(0, 5, true, true, false), vecActs);
        stGen.update(mk(130, 5, true, true, false), vecActs);
        vecActs.clear();
        stGen.update(mk(140, 6, true, true, false), vecActs);
        check("barge: generation change restores duck",
              false == vecActs.empty() &&
                  nawa::EBargeActionKind::RESTORE == vecActs[0].m_enKind &&
                  6 == stGen.generation());
    }
}

void testTimebase() {
    nawa::AudioDeviceTimeline stTimeline;

    stTimeline.configure(16000, 10000000ULL);
    stTimeline.reset(1);
    {
        nawa::AudioMappedPacket stPkt = stTimeline.mapPacket(0, 1000000ULL, 1500000, 1000, 0, 160);

        check("timebase: latency maps to packet start", 950 == stPkt.m_s64SteadyMs);
        check("timebase: start frame from device position", 0 == stPkt.m_s64StartFrame);
        check("timebase: first packet discontinuity",
              0 != (stPkt.m_u32Flags & nawa::NAWA_AUDIO_FLAG_DISCONTINUITY));
    }
    {
        nawa::AudioMappedPacket stPkt =
            stTimeline.mapPacket(160, 1100000ULL, 1600000, 1010, 0, 160);

        check("timebase: continuous packet start", 960 == stPkt.m_s64SteadyMs);
        check("timebase: no discontinuity for contiguous packet",
              0 == (stPkt.m_u32Flags & nawa::NAWA_AUDIO_FLAG_DISCONTINUITY));
    }
    {
        nawa::AudioMappedPacket stPkt =
            stTimeline.mapPacket(320, 1200000ULL, 1700000, 1013, 0, 160);

        check("timebase: drift reported", std::fabs(stPkt.m_d64DriftMs + 7.0) < 1e-6);
        check("timebase: drift packet mapped", 963 == stPkt.m_s64SteadyMs);
    }
    {
        nawa::AudioMappedPacket stPkt = stTimeline.mapPacket(
            480, 1300000ULL, 1800000, 1023, nawa::NAWA_AUDIO_FLAG_SILENT, 160);

        check("timebase: silent flag preserved", 0 != (stPkt.m_u32Flags & nawa::NAWA_AUDIO_FLAG_SILENT));
        check("timebase: silent packet continuous",
              0 == (stPkt.m_u32Flags & nawa::NAWA_AUDIO_FLAG_DISCONTINUITY));
    }
    {
        nawa::AudioMappedPacket stPkt =
            stTimeline.mapPacket(800, 1400000ULL, 1900000, 1033, 0, 160);

        check("timebase: device position gap discontinuity",
              0 != (stPkt.m_u32Flags & nawa::NAWA_AUDIO_FLAG_DISCONTINUITY));
        check("timebase: discontinuity counted", 2 == stTimeline.discontinuities());
        check("timebase: gap packet start", 983 == stPkt.m_s64SteadyMs);
    }
    {
        nawa::AudioMappedPacket stPkt = stTimeline.mapPacket(960, 0, 1900000, 1043, 0, 160);

        check("timebase: missing qpc flags invalid", 0 != (stPkt.m_u32Flags & nawa::NAWA_AUDIO_FLAG_TIMESTAMP_INVALID));
        check("timebase: invalid timestamp extrapolated", 993 == stPkt.m_s64SteadyMs);
    }
    stTimeline.reset(2);
    {
        nawa::AudioMappedPacket stPkt = stTimeline.mapPacket(0, 2000000ULL, 2500000, 2000, 0, 160);

        check("timebase: generation reset", 2 == stTimeline.generation());
        check("timebase: new stream discontinuity",
              0 != (stPkt.m_u32Flags & nawa::NAWA_AUDIO_FLAG_DISCONTINUITY));
        check("timebase: new stream discontinuity count", 1 == stTimeline.discontinuities());
    }
}

void testPositionConverter() {
    nawa::AudioPositionConverter stConv;
    bool bReset = false;

    // 48k 混音 -> 16k 客户端：首包 129 帧 SRC 预热，设备位置每 10ms 增长 480
    stConv.configure(16000, 48000);
    stConv.reset();
    {
        int64_t s64Pos = stConv.convert(0, 129, 0, bReset);

        check("conv 48k: first packet reset", true == bReset);
        check("conv 48k: first packet output", 0 == s64Pos);
        s64Pos = stConv.convert(480, 160, 0, bReset);
        check("conv 48k: second packet continuous", false == bReset);
        check("conv 48k: second packet follows 129", 129 == s64Pos);
        check("conv 48k: device coordinate selected", stConv.usingDeviceCoordinates());
        s64Pos = stConv.convert(960, 160, 0, bReset);
        check("conv 48k: third packet continuous", false == bReset && 289 == s64Pos);
        s64Pos = stConv.convert(1440, 160, 0, bReset);
        check("conv 48k: fourth packet continuous", false == bReset && 449 == s64Pos);
    }
    // 44.1k 混音 -> 16k 客户端，容忍取整 1 帧
    stConv.configure(16000, 44100);
    stConv.reset();
    {
        int64_t s64Pos = stConv.convert(0, 160, 0, bReset);

        check("conv 44.1k: first packet reset", true == bReset && 0 == s64Pos);
        s64Pos = stConv.convert(441, 160, 0, bReset);
        check("conv 44.1k: continuous", false == bReset && 160 == s64Pos);
        s64Pos = stConv.convert(881, 160, 0, bReset);
        check("conv 44.1k: rounding -1 accepted", false == bReset && 320 == s64Pos);
        s64Pos = stConv.convert(1323, 160, 0, bReset);
        check("conv 44.1k: rounding +1 accepted", false == bReset && 480 == s64Pos);
    }
    // 设备本身就是 16k
    stConv.configure(16000, 16000);
    stConv.reset();
    {
        int64_t s64Pos = stConv.convert(0, 160, 0, bReset);

        check("conv 16k: first packet reset", true == bReset && 0 == s64Pos);
        s64Pos = stConv.convert(160, 160, 0, bReset);
        check("conv 16k: continuous", false == bReset && 160 == s64Pos);
        s64Pos = stConv.convert(320, 160, 0, bReset);
        check("conv 16k: continuous next", false == bReset && 320 == s64Pos);
    }
    // 设备混音率 48k，但位置本来就是客户端坐标：应自动选择客户端坐标
    stConv.configure(16000, 48000);
    stConv.reset();
    {
        int64_t s64Pos = stConv.convert(0, 160, 0, bReset);

        check("conv client: first packet reset", true == bReset && 0 == s64Pos);
        s64Pos = stConv.convert(160, 160, 0, bReset);
        check("conv client: client coordinate selected",
              false == bReset && 160 == s64Pos && false == stConv.usingDeviceCoordinates());
        s64Pos = stConv.convert(320, 160, 0, bReset);
        check("conv client: continuous", false == bReset && 320 == s64Pos);
        // 已锁定客户端坐标后，真实丢两包（160*3=480）不能被误判成设备模式
        s64Pos = stConv.convert(800, 160, 0, bReset);
        check("conv client: locked loss delta 480 resets",
              true == bReset && 800 == s64Pos && false == stConv.usingDeviceCoordinates());
        s64Pos = stConv.convert(960, 160, 0, bReset);
        check("conv client: stays locked after loss",
              false == bReset && 960 == s64Pos && false == stConv.usingDeviceCoordinates());
    }
    // 已锁定设备坐标后，客户端单位差值 160 必须视为错误缺口
    stConv.configure(16000, 48000);
    stConv.reset();
    {
        int64_t s64Pos = stConv.convert(0, 160, 0, bReset);

        check("conv device lock: first packet reset", true == bReset && 0 == s64Pos);
        s64Pos = stConv.convert(480, 160, 0, bReset);
        check("conv device lock: locks device mode",
              false == bReset && 160 == s64Pos && stConv.usingDeviceCoordinates());
        s64Pos = stConv.convert(640, 160, 0, bReset);
        check("conv device lock: delta 160 resets",
              true == bReset && 213 == s64Pos && stConv.usingDeviceCoordinates());
        s64Pos = stConv.convert(1120, 160, 0, bReset);
        check("conv device lock: stays locked after reset",
              false == bReset && 373 == s64Pos && stConv.usingDeviceCoordinates());
    }
    // 真实丢包：位置一次跳两个包，必须重置；随后可恢复正常连续
    stConv.configure(16000, 48000);
    stConv.reset();
    {
        int64_t s64Pos = stConv.convert(0, 160, 0, bReset);

        check("conv loss: first packet reset", true == bReset && 0 == s64Pos);
        s64Pos = stConv.convert(480, 160, 0, bReset);
        check("conv loss: continuous before loss", false == bReset && 160 == s64Pos);
        s64Pos = stConv.convert(1440, 160, 0, bReset);
        check("conv loss: real gap resets", true == bReset && 480 == s64Pos);
        s64Pos = stConv.convert(1920, 160, 0, bReset);
        check("conv loss: recovers continuous", false == bReset && 640 == s64Pos);
    }
    // 真实回退：位置小于上一包，必须重置
    stConv.configure(16000, 48000);
    stConv.reset();
    {
        stConv.convert(0, 160, 0, bReset);
        stConv.convert(480, 160, 0, bReset);
        int64_t s64Pos = stConv.convert(240, 160, 0, bReset);

        check("conv backward: resets", true == bReset && 80 == s64Pos);
    }
    // 原始 WASAPI 断流标志必须重置；静音标志不应破坏连续
    stConv.configure(16000, 48000);
    stConv.reset();
    {
        stConv.convert(0, 160, 0, bReset);
        int64_t s64Pos = stConv.convert(480, 160, nawa::NAWA_AUDIO_FLAG_SILENT, bReset);

        check("conv flag: silent stays continuous", false == bReset && 160 == s64Pos);
        s64Pos = stConv.convert(960, 160, nawa::NAWA_AUDIO_FLAG_DISCONTINUITY, bReset);
        check("conv flag: raw discontinuity resets", true == bReset && 320 == s64Pos);
    }
    // 默认 AudioDeviceTimeline 不受影响，仍按原始位置检测缺口
    {
        nawa::AudioDeviceTimeline stTimeline;

        stTimeline.configure(16000, 10000000ULL);
        stTimeline.reset(1);
        stTimeline.mapPacket(0, 1000000ULL, 1500000, 1000, 0, 160);
        nawa::AudioMappedPacket stPkt = stTimeline.mapPacket(480, 1100000ULL, 1600000, 1010, 0, 160);

        check("conv: default timeline unchanged gap detection",
              0 != (stPkt.m_u32Flags & nawa::NAWA_AUDIO_FLAG_DISCONTINUITY));
    }
}

void testPlaybackVolumeAndController() {
    float f32Vol = 0.25F;
    nawa::PlaybackVolume stVol;

    stVol.bind([&f32Vol]() { return f32Vol; }, [&f32Vol](float f32Val) { f32Vol = f32Val; });
    check("volume: preserves 25% base", std::fabs(stVol.baseGain() - 0.25F) < 1e-6F);
    stVol.setRelativeGain(0.2511886F);
    check("volume: duck relative to base",
          std::fabs(f32Vol - 0.25F * 0.2511886F) < 1e-4F);
    stVol.setRelativeGain(1.0F);
    check("volume: restore returns base", std::fabs(f32Vol - 0.25F) < 1e-5F);
    stVol.setRelativeGain(0.2511886F);
    f32Vol = 0.6F;  // 用户中途手动调节
    stVol.setRelativeGain(1.0F);
    check("volume: user manual adjustment preserved",
          std::fabs(f32Vol - 0.6F) < 1e-5F && std::fabs(stVol.baseGain() - 0.6F) < 1e-5F);
    stVol.setRelativeGain(0.5F);
    check("volume: duck from new base", std::fabs(f32Vol - 0.3F) < 1e-5F);
    f32Vol = 0.7F;
    stVol.unbind();
    check("volume: unbind preserves manual value", std::fabs(f32Vol - 0.7F) < 1e-5F);
    f32Vol = 0.25F;
    stVol.bind([&f32Vol]() { return f32Vol; }, [&f32Vol](float f32Val) { f32Vol = f32Val; });
    stVol.setRelativeGain(0.2511886F);
    stVol.unbind();
    check("volume: unbind while ducked restores base", std::fabs(f32Vol - 0.25F) < 1e-5F);
    f32Vol = 0.25F;
    stVol.bind([&f32Vol]() { return f32Vol; }, [&f32Vol](float f32Val) { f32Vol = f32Val; });
    f32Vol = 0.4F;  // 首次应用前用户手动调节
    stVol.setRelativeGain(0.5F);
    check("volume: manual change before first duck adopted",
          std::fabs(f32Vol - 0.2F) < 1e-5F && std::fabs(stVol.baseGain() - 0.4F) < 1e-5F);
    stVol.unbind();
    f32Vol = 0.25F;
    stVol.bind([&f32Vol]() { return f32Vol; }, [&f32Vol](float f32Val) { f32Vol = f32Val; });

    nawa::PlaybackGainRamp stRamp;

    stRamp.reset(1.0F);
    stRamp.startRamp(0.25F, 120, 1000);
    check("ramp: starts at current", std::fabs(stRamp.update(1000) - 1.0F) < 1e-6F);
    check("ramp: midpoint", std::fabs(stRamp.update(1060) - 0.625F) < 1e-5F && stRamp.active());
    check("ramp: reaches target", std::fabs(stRamp.update(1120) - 0.25F) < 1e-6F &&
                                     false == stRamp.active());

    // 正常结束 / 超时 / 切换 / 退出：均从 25% 基准出发
    nawa::AudioBargeInConfig stCfg;

    stCfg.m_bEnabled = true;
    stCfg.m_s32CandidateMs = 120;
    stCfg.m_s32DuckDb = -12;
    stCfg.m_s32ConfirmTimeoutMs = 1200;
    stCfg.m_s32RestoreMs = 150;
    auto makeInput = [](int64_t s64Now, uint64_t u64Gen, bool bPlay, bool bEvidence) {
        nawa::BargeInInput stIn;

        stIn.m_s64NowMs = s64Now;
        stIn.m_u64Generation = u64Gen;
        stIn.m_bPlaybackActive = bPlay;
        stIn.m_bNearEndEvidence = bEvidence;
        return stIn;
    };
    auto applyActions = [&stVol, &stRamp](nawa::BargeInController& stCtl,
                                          const nawa::BargeInInput& stIn, int64_t s64Now) {
        std::vector<nawa::BargeInAction> vecActs;

        stCtl.update(stIn, vecActs);
        for (const nawa::BargeInAction& stAct : vecActs) {
            if (nawa::EBargeActionKind::DUCK == stAct.m_enKind ||
                nawa::EBargeActionKind::RESTORE == stAct.m_enKind) {
                const float f32Target =
                    (nawa::EBargeActionKind::DUCK == stAct.m_enKind)
                        ? std::pow(10.0F, stAct.m_f32GainDb / 20.0F)
                        : 1.0F;

                stRamp.startRamp(f32Target, stAct.m_s32RampMs, s64Now);
            }
        }
        stVol.setRelativeGain(stRamp.update(s64Now));
        stVol.setRelativeGain(stRamp.update(s64Now + 1000));
    };
    const float f32Ducked = 0.25F * std::pow(10.0F, -12.0F / 20.0F);
    {
        nawa::BargeInController stCtl;

        stCtl.configure(stCfg, true);
        applyActions(stCtl, makeInput(0, 1, true, true), 0);
        applyActions(stCtl, makeInput(120, 1, true, true), 120);
        check("barge gain: normal duck", std::fabs(f32Vol - f32Ducked) < 1e-4F);
        applyActions(stCtl, makeInput(300, 1, false, false), 300);
        check("barge gain: normal end restores base", std::fabs(f32Vol - 0.25F) < 1e-5F);
        stCtl.configure(stCfg, true);
        applyActions(stCtl, makeInput(0, 2, true, true), 0);
        applyActions(stCtl, makeInput(120, 2, true, true), 120);
        applyActions(stCtl, makeInput(1320, 2, true, true), 1320);
        check("barge gain: confirm timeout restores base", std::fabs(f32Vol - 0.25F) < 1e-5F);
        stCtl.configure(stCfg, true);
        applyActions(stCtl, makeInput(0, 3, true, true), 0);
        applyActions(stCtl, makeInput(120, 3, true, true), 120);
        applyActions(stCtl, makeInput(200, 4, true, true), 200);
        check("barge gain: generation switch restores base", std::fabs(f32Vol - 0.25F) < 1e-5F);
        stCtl.configure(stCfg, true);
        applyActions(stCtl, makeInput(0, 5, true, true), 0);
        applyActions(stCtl, makeInput(120, 5, true, true), 120);
        f32Vol = 0.7F;  // 退出前用户手动调节
        stVol.unbind();
        check("barge gain: exit keeps manual value", std::fabs(f32Vol - 0.7F) < 1e-5F);
    }
}

void testNearEndEvidence() {
    check("evidence: echo residual rejected",
          false == nawa::hasNearEndEvidence(0.03, 0.30, true, true));
    check("evidence: near-end speech accepted",
          true == nawa::hasNearEndEvidence(0.03, 0.05, true, true));
    check("evidence: quiet near-end rejected",
          false == nawa::hasNearEndEvidence(0.01, 0.001, true, true));
    check("evidence: no playback rejected",
          false == nawa::hasNearEndEvidence(0.10, 0.001, false, true));
    check("evidence: no reference rejected",
          false == nawa::hasNearEndEvidence(0.10, 0.001, true, false));
}

void testCallbackLifetime() {
    std::mutex mu;
    std::condition_variable cv;
    bool bEntered = false;
    bool bRelease = false;
    std::atomic<int32_t> s32TapCalls{0};
    std::atomic<bool> bTapClearDone{false};
    int16_t vecTap[4] = {0, 0, 0, 0};

    nawa::setPlaybackTap([&](const int16_t*, int32_t, int32_t, int64_t) {
        std::unique_lock<std::mutex> stLock(mu);

        bEntered = true;
        cv.notify_all();
        cv.wait(stLock, [&bRelease]() { return bRelease; });
        ++s32TapCalls;
    });
    {
        std::thread thPublish([&]() {
            nawa::publishPlaybackTap(vecTap, 4, 16000, nowSteadyMs());
        });
        {
            std::unique_lock<std::mutex> stLock(mu);
            cv.wait(stLock, [&bEntered]() { return bEntered; });
        }
        std::thread thClear([&]() {
            nawa::setPlaybackTap(nullptr);
            bTapClearDone = true;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        check("callback: tap unregister waits in-flight", false == bTapClearDone.load());
        {
            std::lock_guard<std::mutex> stLock(mu);
            bRelease = true;
        }
        cv.notify_all();
        thClear.join();
        thPublish.join();
        check("callback: tap publish finished once", 1 == s32TapCalls.load());
        nawa::publishPlaybackTap(vecTap, 4, 16000, nowSteadyMs());
        check("callback: tap detached after clear", 1 == s32TapCalls.load());
    }

    std::mutex muGain;
    std::condition_variable cvGain;
    bool bGainEntered = false;
    bool bGainRelease = false;
    std::atomic<int32_t> s32GainCalls{0};
    std::atomic<bool> bGainClearDone{false};

    nawa::setPlaybackGainHook([&](float) {
        std::unique_lock<std::mutex> stLock(muGain);

        bGainEntered = true;
        cvGain.notify_all();
        cvGain.wait(stLock, [&bGainRelease]() { return bGainRelease; });
        ++s32GainCalls;
    });
    {
        std::thread thApply([&]() { nawa::applyPlaybackGain(0.5F); });
        {
            std::unique_lock<std::mutex> stLock(muGain);
            cvGain.wait(stLock, [&bGainEntered]() { return bGainEntered; });
        }
        std::thread thClear([&]() {
            nawa::setPlaybackGainHook(nullptr);
            bGainClearDone = true;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        check("callback: gain unregister waits in-flight", false == bGainClearDone.load());
        {
            std::lock_guard<std::mutex> stLock(muGain);
            bGainRelease = true;
        }
        cvGain.notify_all();
        thClear.join();
        thApply.join();
        check("callback: gain publish finished once", 1 == s32GainCalls.load());
        nawa::applyPlaybackGain(0.5F);
        check("callback: gain detached after clear", 1 == s32GainCalls.load());
    }

    // 播放中反复停止/重启，同时持续发布参考 tap
    std::atomic<bool> bStopPublisher{false};
    std::thread thPublisher([&]() {
        while (false == bStopPublisher.load()) {
            nawa::publishPlaybackTap(vecTap, 4, 16000, nowSteadyMs());
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    nawa::AudioProcessingConfig stCfg;

    stCfg.m_bConfigured = true;
    stCfg.m_sBackend = "bypass";
    stCfg.m_sReference = "playback";
    for (int32_t s32I = 0; s32I < 20; ++s32I) {
        nawa::AudioProcessingSession stSession;
        nawa::AudioProcessingCallbacks stCb;
        std::string sErr;

        if (stSession.start(nawa::EAudioBackend::BYPASS, stCfg, 16000, stCb, sErr)) {
            nawa::publishPlaybackTap(vecTap, 4, 16000, nowSteadyMs());
            stSession.stop();
        }
    }
    bStopPublisher = true;
    thPublisher.join();
}

void testStrictBargeInIntegration() {
    if (false == nawa::isWebrtcApmAvailable()) {
        std::printf("[info] WebRTC APM not linked; strict barge-in integration skipped\n");
        return;
    }
    nawa::AudioProcessingConfig stCfg;
    std::string sErr;
    std::atomic<int32_t> s32Stops{0};
    nawa::AudioProcessingCallbacks stCb;
    nawa::AudioProcessingSession stSession;
    auto& stWake = nawa::wakeRuntime();

    stCfg.m_bConfigured = true;
    stCfg.m_sBackend = "webrtc";
    stCfg.m_sReference = "playback";
    stCfg.m_s32FrameMs = 10;
    stCfg.m_s32QueueMs = 300;
    stCfg.m_s32ReferenceHistoryMs = 2000;
    stCfg.m_stBargeIn.m_bEnabled = true;
    stCfg.m_stBargeIn.m_s32CandidateMs = 60;
    stCfg.m_stBargeIn.m_s32DuckDb = -12;
    stCfg.m_stBargeIn.m_s32ConfirmTimeoutMs = 600;
    stCfg.m_stBargeIn.m_s32RestoreMs = 50;
    stCb.m_fnBargeInStop = [&s32Stops](const std::string&) { ++s32Stops; };
    stWake.speaking = true;
    stWake.playbackGeneration = 7;
    stWake.ttsStart = nowSteadyMs();
    const bool bStarted =
        stSession.start(nawa::EAudioBackend::WEBRTC, stCfg, 16000, stCb, sErr, true);

    check("barge-it: started", bStarted);
    if (true == bStarted) {
        auto feedFrames = [&]() {
            const uint64_t u64Before = stSession.metrics().m_u64FramesProcessed;
            const int64_t s64Now = nowSteadyMs();
            std::vector<int16_t> vecTap(320);

            for (int32_t s32I = 0; s32I < 320; ++s32I) {
                vecTap[static_cast<size_t>(s32I)] =
                    static_cast<int16_t>(5000.0 * std::sin(0.05 * static_cast<double>(s32I)));
            }
            nawa::publishPlaybackTap(vecTap.data(), 320, 16000, s64Now);
            nawa::AudioPacket stPkt = makePacket(0, 320, s64Now, 0.0F);

            for (int32_t s32I = 0; s32I < 320; ++s32I) {
                stPkt.m_vecPcm[static_cast<size_t>(s32I)] = static_cast<float>(
                    0.5 * std::sin(0.4 * static_cast<double>(s32I)));
            }

            stSession.pushCapture(std::move(stPkt));
            for (int32_t s32Wait = 0; s32Wait < 200; ++s32Wait) {
                if (stSession.metrics().m_u64FramesProcessed >= u64Before + 2) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        };
        feedFrames();
        stSession.notifyBargeInConfirmed(6);
        feedFrames();
        check("barge-it: stale confirmation ignored", 0 == s32Stops.load());
        stSession.notifyBargeInConfirmed(7);
        feedFrames();
        check("barge-it: matching generation stops once", 1 == s32Stops.load());
        stSession.notifyBargeInConfirmed(7);
        feedFrames();
        check("barge-it: same generation does not repeat stop", 1 == s32Stops.load());
        stWake.playbackGeneration = 8;
        feedFrames();
        stSession.notifyBargeInConfirmed(7);
        feedFrames();
        check("barge-it: old generation event after switch ignored", 1 == s32Stops.load());
        stSession.notifyBargeInConfirmed(8);
        feedFrames();
        check("barge-it: new generation stops", 2 == s32Stops.load());
        check("barge-it: task path keeps running",
              true == stSession.running() &&
                  stSession.metrics().m_u64FramesProcessed >= 8);
        stSession.stop();
    }
    stWake.speaking = false;
    stWake.playbackGeneration = 0;
}

void testRecognitionQueue() {
    nawa::AudioProcessingConfig stCfg;

    stCfg.m_bConfigured = true;
    stCfg.m_sBackend = "bypass";
    stCfg.m_sReference = "none";
    stCfg.m_s32FrameMs = 10;
    stCfg.m_s32QueueMs = 2000;
    stCfg.m_s32PrerollMs = 200;
    std::mutex mu;
    std::condition_variable cv;
    bool bEntered = false;
    bool bRelease = false;
    std::atomic<int32_t> s32Callbacks{0};
    std::atomic<int32_t> s32Discontinuities{0};
    nawa::AudioProcessingCallbacks stCb;

    stCb.m_fnProcessed = [&](const float*, int32_t, int64_t) {
        std::unique_lock<std::mutex> stLock(mu);

        if (false == bEntered) {
            bEntered = true;
            cv.notify_all();
            cv.wait(stLock, [&bRelease]() { return bRelease; });
        }
        ++s32Callbacks;
    };
    stCb.m_fnDiscontinuity = [&](const std::string&) { ++s32Discontinuities; };
    nawa::AudioProcessingSession stSession;
    std::string sErr;
    const bool bStarted =
        stSession.start(nawa::EAudioBackend::BYPASS, stCfg, 16000, stCb, sErr);

    check("recognition: started", bStarted);
    if (true == bStarted) {
        const int64_t s64Now = nowSteadyMs();

        stSession.pushCapture(makePacket(0, 320, s64Now, 0.1F));
        {
            std::unique_lock<std::mutex> stLock(mu);

            cv.wait_for(stLock, std::chrono::seconds(2), [&bEntered]() { return bEntered; });
        }
        check("recognition: first callback entered", bEntered);
        for (int32_t s32I = 0; s32I < 60; ++s32I) {
            stSession.pushCapture(
                makePacket(320 + s32I * 160, 160, s64Now + 20 + s32I * 10, 0.1F));
        }
        for (int32_t s32Wait = 0; s32Wait < 500; ++s32Wait) {
            if (stSession.metrics().m_u64FramesProcessed >= 62) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        nawa::AudioMetricsSnapshot stSnap = stSession.metrics();

        check("recognition: DSP processed while callback blocked",
              62 <= stSnap.m_u64FramesProcessed);
        check("recognition: bounded queue dropped frames",
              0 < stSnap.m_u64RecognitionDroppedFrames);
        check("recognition: queue capacity from preroll", 3200 == stSnap.m_szRecognitionQueueCapacity);
        check("recognition: queue peak recorded", 0 < stSnap.m_szRecognitionQueuePeakFrames);
        {
            std::lock_guard<std::mutex> stLock(mu);
            bRelease = true;
        }
        cv.notify_all();
        for (int32_t s32Wait = 0; s32Wait < 200; ++s32Wait) {
            if (2 <= s32Callbacks.load() && 0 < s32Discontinuities.load()) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        check("recognition: callback resumed", 2 <= s32Callbacks.load());
        check("recognition: overflow notifies discontinuity", 0 < s32Discontinuities.load());
        stSession.stop();
    }
}

}  // namespace

int main() {
    testQueue();
    testAssembler();
    testTimeline();
    testBypassAndResolution();
    testMetrics();
    testMetricsP1();
    testWebrtcAecIfAvailable();
    testSessionBypass();
    testBargeIn();
    testTimebase();
    testPositionConverter();
    testPlaybackVolumeAndController();
    testNearEndEvidence();
    testCallbackLifetime();
    testStrictBargeInIntegration();
    testRecognitionQueue();
    std::printf("audio processing tests: %d/%d passed\n", g_s32Total - g_s32Failed, g_s32Total);
    return (0 == g_s32Failed) ? 0 : 1;
}
// [AI-END]
