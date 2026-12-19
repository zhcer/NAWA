/**
 * @file loopback_capture.cpp
 * @brief WASAPI 系统回环采集：从默认渲染端点取播放参考（16 kHz 单声道 float）
 * @date 2026-12-20
 * @details 优先请求 16k/mono/float32（AUTOCONVERTPCM）；失败则用设备混音格式并自行转换/重采样
 */
// [AI-BEGIN]
#include "nawa/audio/processing/audio_processing.h"

#include <windows.h>
#include <audioclient.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>

namespace nawa {
namespace {

int64_t steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int64_t qpcNowTicks() {
    LARGE_INTEGER llCounter;

    QueryPerformanceCounter(&llCounter);
    return llCounter.QuadPart;
}

uint64_t qpcFrequency() {
    LARGE_INTEGER llFreq;

    QueryPerformanceFrequency(&llFreq);
    return (0 < llFreq.QuadPart) ? static_cast<uint64_t>(llFreq.QuadPart) : 10000000ULL;
}

uint32_t mapWasapiFlags(DWORD u32Flags) {
    uint32_t u32Ret = NAWA_AUDIO_FLAG_NONE;

    if (0 != (AUDCLNT_BUFFERFLAGS_SILENT & u32Flags)) {
        u32Ret |= NAWA_AUDIO_FLAG_SILENT;
    }
    if (0 != (AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY & u32Flags)) {
        u32Ret |= NAWA_AUDIO_FLAG_DISCONTINUITY;
    }
    if (0 != (AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR & u32Flags)) {
        u32Ret |= NAWA_AUDIO_FLAG_TIMESTAMP_INVALID;
    }
    return u32Ret;
}

/// 线性重采样到 16 kHz
void resampleTo16k(const float* pIn, int32_t s32InRate, int32_t s32Count, std::vector<float>& vecOut) {
    if (16000 == s32InRate || 0 >= s32Count) {
        vecOut.assign(pIn, pIn + std::max(0, s32Count));
        return;
    }
    const double d64Ratio = static_cast<double>(16000) / static_cast<double>(s32InRate);
    const size_t szOut = static_cast<size_t>(std::llround(s32Count * d64Ratio));

    vecOut.resize(szOut);
    for (size_t szI = 0; szI < szOut; ++szI) {
        const double d64Pos = static_cast<double>(szI) / d64Ratio;
        const size_t szI0 = std::min(static_cast<size_t>(d64Pos), static_cast<size_t>(s32Count - 1));
        const size_t szI1 = std::min(szI0 + 1, static_cast<size_t>(s32Count - 1));
        const double d64Frac = d64Pos - static_cast<double>(szI0);

        vecOut[szI] = static_cast<float>(pIn[szI0] * (1.0 - d64Frac) + pIn[szI1] * d64Frac);
    }
    return;
}

}  // namespace

struct LoopbackCapture::Impl {
    std::thread m_thThread;
    std::mutex m_muLife;
    std::atomic<bool> m_bStop{false};
    std::atomic<bool> m_bRunning{false};
    std::atomic<uint32_t> m_u32Generation{0};
    std::function<void(const AudioCaptureChunk&)> m_fnHandler;
    IAudioClient* m_pClient = nullptr;
    IAudioCaptureClient* m_pCapture = nullptr;
    WAVEFORMATEX* m_pMixFormat = nullptr;
    bool m_bComReady = false;
    bool m_bFloat32 = true;
    bool m_bPcm16 = false;
    int32_t m_s32Rate = 16000;
    int32_t m_s32Channels = 1;
    AudioDeviceTimeline m_stTimeline;

    bool open(std::string& sErr) {
        bool bRet = false;
        HRESULT hRes = E_FAIL;
        IMMDeviceEnumerator* pEnum = nullptr;
        IMMDevice* pDevice = nullptr;

        do {
            hRes = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (SUCCEEDED(hRes)) {
                m_bComReady = true;
            } else if (RPC_E_CHANGED_MODE != hRes) {
                sErr = "loopback CoInitializeEx failed";
                break;
            }
            hRes = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    __uuidof(IMMDeviceEnumerator),
                                    reinterpret_cast<void**>(&pEnum));
            if (FAILED(hRes) || nullptr == pEnum) {
                sErr = "loopback create device enumerator failed";
                break;
            }
            hRes = pEnum->GetDefaultAudioEndpoint(eRender, eConsole, &pDevice);
            if (FAILED(hRes) || nullptr == pDevice) {
                sErr = "loopback no default render endpoint";
                break;
            }
            hRes = pDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                     reinterpret_cast<void**>(&m_pClient));
            if (FAILED(hRes) || nullptr == m_pClient) {
                sErr = "loopback activate IAudioClient failed";
                break;
            }
            // 先尝试 16k 单声道 float32 + 系统重采样
            {
                WAVEFORMATEX stFmt;

                std::memset(&stFmt, 0, sizeof(stFmt));
                stFmt.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
                stFmt.nChannels = 1;
                stFmt.nSamplesPerSec = 16000;
                stFmt.wBitsPerSample = 32;
                stFmt.nBlockAlign = 4;
                stFmt.nAvgBytesPerSec = 64000;
                stFmt.cbSize = 0;
                hRes = m_pClient->Initialize(
                    AUDCLNT_SHAREMODE_SHARED,
                    AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                        AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                    10000000LL, 0, &stFmt, nullptr);
                if (SUCCEEDED(hRes)) {
                    m_bFloat32 = true;
                    m_bPcm16 = false;
                    m_s32Rate = 16000;
                    m_s32Channels = 1;
                } else {
                    // 回退：按设备混音格式采集，自行转换
                    if (nullptr != m_pMixFormat) {
                        CoTaskMemFree(m_pMixFormat);
                        m_pMixFormat = nullptr;
                    }
                    hRes = m_pClient->GetMixFormat(&m_pMixFormat);
                    if (FAILED(hRes) || nullptr == m_pMixFormat) {
                        sErr = "loopback GetMixFormat failed";
                        break;
                    }
                    hRes = m_pClient->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                                 AUDCLNT_STREAMFLAGS_LOOPBACK, 10000000LL, 0,
                                                 m_pMixFormat, nullptr);
                    if (FAILED(hRes)) {
                        sErr = "loopback Initialize failed: " +
                               std::to_string(static_cast<long>(hRes));
                        break;
                    }
                    m_s32Rate = static_cast<int32_t>(m_pMixFormat->nSamplesPerSec);
                    m_s32Channels = static_cast<int32_t>(m_pMixFormat->nChannels);
                    const bool bExtensible = (WAVE_FORMAT_EXTENSIBLE == m_pMixFormat->wFormatTag);
                    const WAVEFORMATEXTENSIBLE* pExt =
                        reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(m_pMixFormat);
                    const bool bFloat = (WAVE_FORMAT_IEEE_FLOAT == m_pMixFormat->wFormatTag) ||
                                        (bExtensible &&
                                         IsEqualGUID(pExt->SubFormat,
                                                     KSDATAFORMAT_SUBTYPE_IEEE_FLOAT));
                    const bool bPcm =
                        WAVE_FORMAT_PCM == m_pMixFormat->wFormatTag ||
                        (bExtensible &&
                         IsEqualGUID(pExt->SubFormat, KSDATAFORMAT_SUBTYPE_PCM));

                    m_bFloat32 = bFloat && 32 == m_pMixFormat->wBitsPerSample;
                    m_bPcm16 = bPcm && 16 == m_pMixFormat->wBitsPerSample;
                    if (false == m_bFloat32 && false == m_bPcm16) {
                        sErr = "loopback unsupported mix format";
                        break;
                    }
                }
            }
            hRes = m_pClient->GetService(__uuidof(IAudioCaptureClient),
                                         reinterpret_cast<void**>(&m_pCapture));
            if (FAILED(hRes) || nullptr == m_pCapture) {
                sErr = "loopback GetService(IAudioCaptureClient) failed";
                break;
            }
            hRes = m_pClient->Start();
            if (FAILED(hRes)) {
                sErr = "loopback IAudioClient::Start failed";
                break;
            }
            bRet = true;
        } while (0);

        if (nullptr != pDevice) {
            pDevice->Release();
        }
        if (nullptr != pEnum) {
            pEnum->Release();
        }
        if (false == bRet) {
            close();
        }
        return bRet;
    }

    void close() {
        if (nullptr != m_pClient) {
            m_pClient->Stop();
        }
        if (nullptr != m_pCapture) {
            m_pCapture->Release();
            m_pCapture = nullptr;
        }
        if (nullptr != m_pClient) {
            m_pClient->Release();
            m_pClient = nullptr;
        }
        if (nullptr != m_pMixFormat) {
            CoTaskMemFree(m_pMixFormat);
            m_pMixFormat = nullptr;
        }
        if (true == m_bComReady) {
            CoUninitialize();
            m_bComReady = false;
        }
        return;
    }

    void captureLoop() {
        const bool bCom = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        std::vector<float> vecMono;
        std::vector<float> vecOut;
        UINT32 u32Packet = 0;
        UINT32 u32Frames = 0;
        DWORD u32Flags = 0;
        BYTE* pData = nullptr;
        UINT64 u64DevicePosition = 0;
        UINT64 u64QpcPosition = 0;
        int64_t s64NowQpc = 0;
        int64_t s64NowSteadyMs = 0;
        AudioMappedPacket stMapped;
        AudioCaptureChunk stChunk;

        while (false == m_bStop.load()) {
            u32Packet = 0;
            if (FAILED(m_pCapture->GetNextPacketSize(&u32Packet))) {
                break;
            }
            if (0 == u32Packet) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            pData = nullptr;
            u32Frames = 0;
            u32Flags = 0;
            u64DevicePosition = 0;
            u64QpcPosition = 0;
            if (FAILED(m_pCapture->GetBuffer(&pData, &u32Frames, &u32Flags, &u64DevicePosition,
                                             &u64QpcPosition)) ||
                nullptr == pData) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            vecMono.assign(u32Frames, 0.0F);
            if (0 == (AUDCLNT_BUFFERFLAGS_SILENT & u32Flags)) {
                if (true == m_bFloat32) {
                    const float* pF = reinterpret_cast<const float*>(pData);

                    for (UINT32 u32I = 0; u32I < u32Frames; ++u32I) {
                        float f32Sum = 0.0F;

                        for (int32_t s32C = 0; s32C < m_s32Channels; ++s32C) {
                            f32Sum += pF[static_cast<size_t>(u32I) * m_s32Channels + s32C];
                        }
                        vecMono[u32I] = f32Sum / static_cast<float>(m_s32Channels);
                    }
                } else {
                    const int16_t* pS = reinterpret_cast<const int16_t*>(pData);

                    for (UINT32 u32I = 0; u32I < u32Frames; ++u32I) {
                        float f32Sum = 0.0F;

                        for (int32_t s32C = 0; s32C < m_s32Channels; ++s32C) {
                            f32Sum += static_cast<float>(
                                          pS[static_cast<size_t>(u32I) * m_s32Channels + s32C]) /
                                      32768.0F;
                        }
                        vecMono[u32I] = f32Sum / static_cast<float>(m_s32Channels);
                    }
                }
            }
            s64NowQpc = qpcNowTicks();
            s64NowSteadyMs = steadyNowMs();
            stMapped = m_stTimeline.mapPacket(u64DevicePosition, u64QpcPosition, s64NowQpc,
                                              s64NowSteadyMs, mapWasapiFlags(u32Flags), u32Frames);
            m_pCapture->ReleaseBuffer(u32Frames);
            resampleTo16k(vecMono.data(), m_s32Rate, static_cast<int32_t>(vecMono.size()), vecOut);
            if (true == static_cast<bool>(m_fnHandler) && false == vecOut.empty()) {
                stChunk.m_pSamples = vecOut.data();
                stChunk.m_s32Count = static_cast<int32_t>(vecOut.size());
                stChunk.m_s64StartFrame =
                    stMapped.m_s64StartFrame * static_cast<int64_t>(16000) / m_s32Rate;
                stChunk.m_s64SteadyMs = stMapped.m_s64SteadyMs;
                stChunk.m_u32Flags = stMapped.m_u32Flags;
                stChunk.m_u32Generation = m_stTimeline.generation();
                m_fnHandler(stChunk);
            }
        }
        if (true == bCom) {
            CoUninitialize();
        }
        return;
    }
};

LoopbackCapture::LoopbackCapture() : m_upImpl(std::make_unique<Impl>()) {}

LoopbackCapture::~LoopbackCapture() { stop(); }

bool LoopbackCapture::start(
    int32_t s32SampleRate,
    std::function<void(const AudioCaptureChunk&)> fnHandler,
    std::string& sErr) {
    bool bRet = false;

    do {
        if (nullptr == m_upImpl.get()) {
            sErr = "loopback impl missing";
            break;
        }
        if (true == m_upImpl->m_bRunning.load()) {
            sErr = "loopback already running";
            break;
        }
        if (16000 != s32SampleRate) {
            sErr = "loopback requires 16000 Hz target";
            break;
        }
        m_upImpl->m_fnHandler = std::move(fnHandler);
        if (false == m_upImpl->open(sErr)) {
            break;
        }
        ++m_upImpl->m_u32Generation;
        m_upImpl->m_stTimeline.configure(m_upImpl->m_s32Rate, qpcFrequency());
        m_upImpl->m_stTimeline.reset(m_upImpl->m_u32Generation);
        m_upImpl->m_bStop = false;
        m_upImpl->m_bRunning = true;
        m_upImpl->m_thThread = std::thread(&Impl::captureLoop, m_upImpl.get());
        bRet = true;
    } while (0);

    if (false == bRet && nullptr != m_upImpl.get()) {
        m_upImpl->m_bRunning = false;
        m_upImpl->close();
    }
    return bRet;
}

void LoopbackCapture::stop() {
    std::thread thJoin;

    if (nullptr == m_upImpl.get()) {
        return;
    }
    {
        std::lock_guard<std::mutex> stLock(m_upImpl->m_muLife);
        if (true == m_upImpl->m_bRunning.load()) {
            m_upImpl->m_bStop = true;
            thJoin = std::move(m_upImpl->m_thThread);
            m_upImpl->m_bRunning = false;
        }
    }
    if (true == thJoin.joinable()) {
        thJoin.join();
    }
    m_upImpl->close();
    return;
}

bool LoopbackCapture::running() const {
    bool bRet = false;

    if (nullptr != m_upImpl.get()) {
        bRet = m_upImpl->m_bRunning.load();
    }
    return bRet;
}

uint32_t LoopbackCapture::generation() const {
    uint32_t u32Ret = 0;

    if (nullptr != m_upImpl.get()) {
        u32Ret = m_upImpl->m_u32Generation.load();
    }
    return u32Ret;
}

}  // namespace nawa
// [AI-END]
