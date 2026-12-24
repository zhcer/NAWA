/**
 * @file wasapi_capture.cpp
 * @brief WASAPI 共享模式采集实现
 * @date 2026-12-13
 * @details 用 AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 让系统重采样到 16k/mono/16bit，
 *          采集线程内把 int16 转成 float 后回调
 */
// [AI-BEGIN]
#include "nawa/audio/iaudio_capture.h"

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>

#include "nawa/common/log.h"
#include "nawa/common/thread_name.h"

namespace nawa {
namespace {

/// 采集线程轮询间隔
constexpr int32_t kPollIntervalMs = 10;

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

int64_t steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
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

/**
 * @class WasapiCapture
 * @brief WASAPI 采集器实现
 */
class WasapiCapture final : public IAudioCapture {
public:
    /**
     * @fn ~WasapiCapture
     * @brief 停止并释放
     * @return 无
     */
    ~WasapiCapture() override { stop(); }

    /**
     * @fn start
     * @brief 打开设备并启动采集线程
     * @param[in] stCfg 配置
     * @param[in] fnHandler PCM 回调
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool start(const AudioCaptureConfig& stCfg, PcmHandler fnHandler, std::string& sErr) override {
        bool bRet = false;

        do {
            if (true == m_bRunning.load()) {
                bRet = true;
                break;
            }
            m_stCfg = stCfg;
            m_fnHandler = std::move(fnHandler);
            if (true == m_stCfg.m_bEnabled && false == openDevice(stCfg, sErr)) {
                break;
            }
            ++m_u32Generation;
            m_stPosConverter.configure(stCfg.m_s32SampleRate, m_s32DeviceSampleRate);
            m_stPosConverter.reset();
            m_stTimeline.configure(stCfg.m_s32SampleRate, qpcFrequency());
            m_stTimeline.reset(m_u32Generation);
            m_bStop = false;
            m_bRunning = true;
            m_upThread = std::make_unique<std::thread>(&WasapiCapture::captureLoop, this);
            bRet = true;
        } while (0);

        return bRet;
    }

    /**
     * @fn stop
     * @brief 停止采集并释放设备
     * @return 无
     */
    void stop() override {
        std::unique_ptr<std::thread> upThread;

        {
            std::lock_guard<std::mutex> stLock(m_muLife);
            if (true == m_bRunning.load()) {
                m_bStop = true;
                upThread = std::move(m_upThread);
                m_bRunning = false;
            }
        }
        if (nullptr != upThread.get()) {
            if (true == upThread->joinable()) {
                upThread->join();
            }
        }
        closeDevice();
        return;
    }

    /**
     * @fn running
     * @brief 是否运行中
     * @return true 运行中
     */
    bool running() const override { return m_bRunning.load(); }

private:
    /**
     * @fn openDevice
     * @brief 打开采集设备并初始化 IAudioClient
     * @param[in] stCfg 配置
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool openDevice(const AudioCaptureConfig& stCfg, std::string& sErr) {
        bool bRet = false;
        HRESULT hRes = E_FAIL;
        IMMDeviceEnumerator* pEnum = nullptr;
        IMMDevice* pDevice = nullptr;
        IMMDeviceCollection* pDevices = nullptr;
        WAVEFORMATEX stFmt;
        WAVEFORMATEX* pMixFmt = nullptr;
        REFERENCE_TIME rtBuffer = 0;
        int32_t s32DeviceRate = stCfg.m_s32SampleRate;

        do {
            hRes = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    __uuidof(IMMDeviceEnumerator),
                                    reinterpret_cast<void**>(&pEnum));
            if (FAILED(hRes) || nullptr == pEnum) {
                sErr = "create device enumerator failed";
                break;
            }
            if (0 <= stCfg.m_s32DeviceIndex) {
                hRes = pEnum->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &pDevices);
                if (FAILED(hRes) || nullptr == pDevices) {
                    sErr = "enum capture devices failed";
                    break;
                }
                hRes = pDevices->Item(static_cast<UINT>(stCfg.m_s32DeviceIndex), &pDevice);
                if (FAILED(hRes) || nullptr == pDevice) {
                    sErr = "capture device index out of range";
                    break;
                }
            } else {
                hRes = pEnum->GetDefaultAudioEndpoint(eCapture, eConsole, &pDevice);
                if (FAILED(hRes) || nullptr == pDevice) {
                    sErr = "no default capture device";
                    break;
                }
            }
            hRes = pDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                     reinterpret_cast<void**>(&m_pClient));
            if (FAILED(hRes) || nullptr == m_pClient) {
                sErr = "activate IAudioClient failed";
                break;
            }
            hRes = m_pClient->GetMixFormat(&pMixFmt);
            if (SUCCEEDED(hRes) && nullptr != pMixFmt && 0 < pMixFmt->nSamplesPerSec) {
                s32DeviceRate = static_cast<int32_t>(pMixFmt->nSamplesPerSec);
            }
            if (nullptr != pMixFmt) {
                CoTaskMemFree(pMixFmt);
                pMixFmt = nullptr;
            }
            std::memset(&stFmt, 0, sizeof(stFmt));
            stFmt.wFormatTag = WAVE_FORMAT_PCM;
            stFmt.nChannels = static_cast<WORD>(stCfg.m_s32Channels);
            stFmt.nSamplesPerSec = static_cast<DWORD>(stCfg.m_s32SampleRate);
            stFmt.wBitsPerSample = 16;
            stFmt.nBlockAlign = static_cast<WORD>(stFmt.nChannels * stFmt.wBitsPerSample / 8);
            stFmt.nAvgBytesPerSec = stFmt.nSamplesPerSec * stFmt.nBlockAlign;
            stFmt.cbSize = 0;
            rtBuffer = 10000000LL;  // 1s
            hRes = m_pClient->Initialize(
                AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                rtBuffer, 0, &stFmt, nullptr);
            if (FAILED(hRes)) {
                sErr = "IAudioClient::Initialize failed: " + std::to_string(static_cast<long>(hRes));
                break;
            }
            hRes = m_pClient->GetService(__uuidof(IAudioCaptureClient),
                                         reinterpret_cast<void**>(&m_pCapture));
            if (FAILED(hRes) || nullptr == m_pCapture) {
                sErr = "GetService(IAudioCaptureClient) failed";
                break;
            }
            hRes = m_pClient->Start();
            if (FAILED(hRes)) {
                sErr = "IAudioClient::Start failed";
                break;
            }
            m_s32Channels = stCfg.m_s32Channels;
            m_s32SampleRate = stCfg.m_s32SampleRate;
            m_s32DeviceSampleRate = std::max(1, s32DeviceRate);
            bRet = true;
        } while (0);

        if (nullptr != pMixFmt) {
            CoTaskMemFree(pMixFmt);
        }
        if (nullptr != pDevices) {
            pDevices->Release();
        }
        if (nullptr != pDevice) {
            pDevice->Release();
        }
        if (nullptr != pEnum) {
            pEnum->Release();
        }
        if (false == bRet) {
            closeDevice();
        }
        return bRet;
    }

    /**
     * @fn closeDevice
     * @brief 停止并释放 COM 对象
     * @return 无
     */
    void closeDevice() {
        if (nullptr != m_pClient) {
            m_pClient->Stop();
            m_pClient->Release();
            m_pClient = nullptr;
        }
        if (nullptr != m_pCapture) {
            m_pCapture->Release();
            m_pCapture = nullptr;
        }
        return;
    }

    /**
     * @fn captureLoop
     * @brief 采集线程主循环
     * @return 无
     */
    void captureLoop() {
        HRESULT hRes = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool bComReady = SUCCEEDED(hRes);
        std::vector<float> vecFloats;
        UINT32 u32Packet = 0;
        BYTE* pData = nullptr;
        UINT32 u32Frames = 0;
        DWORD u32Flags = 0;
        int16_t* pInt16 = nullptr;
        size_t szIdx = 0;
        UINT64 u64DevicePosition = 0;
        UINT64 u64QpcPosition = 0;
        int64_t s64NowQpc = 0;
        int64_t s64NowSteadyMs = 0;
        AudioMappedPacket stMapped;
        AudioCaptureChunk stChunk;
        uint32_t u32MappedFlags = 0;
        bool bPosReset = false;
        int64_t s64ClientPosition = 0;

        setCurrentThreadName("nawa-audio");
        while (false == m_bStop.load()) {
            u32Packet = 0;
            hRes = m_pCapture->GetNextPacketSize(&u32Packet);
            if (FAILED(hRes)) {
                break;
            }
            if (0 == u32Packet) {
                std::this_thread::sleep_for(std::chrono::milliseconds(kPollIntervalMs));
                continue;
            }
            pData = nullptr;
            u32Frames = 0;
            u32Flags = 0;
            u64DevicePosition = 0;
            u64QpcPosition = 0;
            hRes = m_pCapture->GetBuffer(&pData, &u32Frames, &u32Flags, &u64DevicePosition,
                                         &u64QpcPosition);
            if (FAILED(hRes) || nullptr == pData) {
                std::this_thread::sleep_for(std::chrono::milliseconds(kPollIntervalMs));
                continue;
            }
            if (0 != (AUDCLNT_BUFFERFLAGS_SILENT & u32Flags)) {
                vecFloats.assign(static_cast<size_t>(u32Frames) * m_s32Channels, 0.0F);
            } else {
                pInt16 = reinterpret_cast<int16_t*>(pData);
                vecFloats.resize(static_cast<size_t>(u32Frames) * m_s32Channels);
                for (szIdx = 0; szIdx < vecFloats.size(); ++szIdx) {
                    vecFloats[szIdx] = static_cast<float>(pInt16[szIdx]) / 32768.0F;
                }
            }
            s64NowQpc = qpcNowTicks();
            s64NowSteadyMs = steadyNowMs();
            u32MappedFlags = mapWasapiFlags(u32Flags);
            bPosReset = false;
            s64ClientPosition = m_stPosConverter.convert(u64DevicePosition, u32Frames,
                                                         u32MappedFlags, bPosReset);
            if (true == bPosReset) {
                u32MappedFlags |= NAWA_AUDIO_FLAG_DISCONTINUITY;
            }
            stMapped = m_stTimeline.mapPacket(static_cast<uint64_t>(s64ClientPosition),
                                              u64QpcPosition, s64NowQpc, s64NowSteadyMs,
                                              u32MappedFlags, u32Frames);
            m_pCapture->ReleaseBuffer(u32Frames);
            m_u64Frames += u32Frames;
            if (true == static_cast<bool>(m_fnHandler) && false == vecFloats.empty()) {
                stChunk.m_pSamples = vecFloats.data();
                stChunk.m_s32Count = static_cast<int32_t>(u32Frames);
                stChunk.m_s64StartFrame = stMapped.m_s64StartFrame;
                stChunk.m_s64SteadyMs = stMapped.m_s64SteadyMs;
                stChunk.m_u32Flags = stMapped.m_u32Flags;
                stChunk.m_u32Generation = m_stTimeline.generation();
                m_fnHandler(stChunk);
            }
        }
        if (true == bComReady) {
            CoUninitialize();
        }
        return;
    }

    AudioCaptureConfig m_stCfg;
    PcmHandler m_fnHandler;
    IAudioClient* m_pClient = nullptr;
    IAudioCaptureClient* m_pCapture = nullptr;
    std::unique_ptr<std::thread> m_upThread;
    std::mutex m_muLife;
    std::atomic<bool> m_bStop{false};
    std::atomic<bool> m_bRunning{false};
    std::atomic<uint64_t> m_u64Frames{0};
    AudioDeviceTimeline m_stTimeline;
    AudioPositionConverter m_stPosConverter;
    uint32_t m_u32Generation = 0;
    int32_t m_s32Channels = 1;
    int32_t m_s32SampleRate = 16000;
    int32_t m_s32DeviceSampleRate = 16000;
};

}  // namespace

/**
 * @fn createWasapiCapture
 * @brief 创建 WASAPI 采集器
 * @return 实例
 */
std::unique_ptr<IAudioCapture> createWasapiCapture() {
    std::unique_ptr<IAudioCapture> upRet;

    upRet = std::make_unique<WasapiCapture>();
    return upRet;
}

}  // namespace nawa
// [AI-END]
