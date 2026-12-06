/**
 * @file h264_encoder.cpp
 * @brief MFT 异步事件驱动编码与 BGR->NV12 转换
 * @date 2026-12-06
 * @details NV12 缓冲按 open 时尺寸分配，热改分辨率会让它越界
 */
// [AI-BEGIN]
#include "nawa/preview/h264_encoder.h"

#include <windows.h>

#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>

#include "nawa/common/log.h"

using Microsoft::WRL::ComPtr;

namespace nawa {
namespace {

/**
 * @fn bgrToNv12
 * @brief BGR24 转 NV12（BT.601 视频范围），奇数尺寸向下对齐
 * @param[in] pBgr BGR 数据
 * @param[in] s32Stride 行字节数
 * @param[in] s32Width 宽
 * @param[in] s32Height 高
 * @param[out] pNv12 NV12 目标缓冲
 * @param[in] s32Nv12Stride NV12 行字节数（= 宽）
 * @return 无
 */
void bgrToNv12(const uint8_t* pBgr, int32_t s32Stride, int32_t s32Width, int32_t s32Height,
               uint8_t* pNv12, int32_t s32Nv12Stride) {
    int32_t s32Y = 0;
    int32_t s32X = 0;
    int32_t s32C = 0;
    int32_t s32B = 0;
    int32_t s32G = 0;
    int32_t s32R = 0;
    int32_t s32Yv = 0;
    int32_t s32AccB = 0;
    int32_t s32AccG = 0;
    int32_t s32AccR = 0;
    uint8_t* pUvPlane = pNv12 + static_cast<size_t>(s32Nv12Stride) * s32Height;

    // 亮度平面
    for (s32Y = 0; s32Y < s32Height; ++s32Y) {
        const uint8_t* pRow = pBgr + static_cast<size_t>(s32Y) * s32Stride;
        uint8_t* pDst = pNv12 + static_cast<size_t>(s32Y) * s32Nv12Stride;
        for (s32X = 0; s32X < s32Width; ++s32X) {
            s32B = pRow[s32X * 3 + 0];
            s32G = pRow[s32X * 3 + 1];
            s32R = pRow[s32X * 3 + 2];
            s32Yv = ((66 * s32R + 129 * s32G + 25 * s32B + 128) >> 8) + 16;
            pDst[s32X] = static_cast<uint8_t>(std::clamp(s32Yv, 16, 235));
        }
    }
    // 色度平面（2x2 平均）
    for (s32Y = 0; s32Y + 1 < s32Height; s32Y += 2) {
        const uint8_t* pRow0 = pBgr + static_cast<size_t>(s32Y) * s32Stride;
        const uint8_t* pRow1 = pRow0 + s32Stride;
        uint8_t* pDst = pUvPlane + static_cast<size_t>(s32Y / 2) * s32Nv12Stride;
        for (s32X = 0; s32X + 1 < s32Width; s32X += 2) {
            s32AccB = 0;
            s32AccG = 0;
            s32AccR = 0;
            for (s32C = 0; s32C < 2; ++s32C) {
                s32AccB += pRow0[(s32X + s32C) * 3 + 0] + pRow1[(s32X + s32C) * 3 + 0];
                s32AccG += pRow0[(s32X + s32C) * 3 + 1] + pRow1[(s32X + s32C) * 3 + 1];
                s32AccR += pRow0[(s32X + s32C) * 3 + 2] + pRow1[(s32X + s32C) * 3 + 2];
            }
            s32AccB /= 4;
            s32AccG /= 4;
            s32AccR /= 4;
            int32_t s32U = ((-38 * s32AccR - 74 * s32AccG + 112 * s32AccB + 128) >> 8) + 128;
            int32_t s32V = ((112 * s32AccR - 94 * s32AccG - 18 * s32AccB + 128) >> 8) + 128;
            pDst[s32X] = static_cast<uint8_t>(std::clamp(s32U, 16, 240));
            pDst[s32X + 1] = static_cast<uint8_t>(std::clamp(s32V, 16, 240));
        }
    }
    return;
}

}  // namespace

struct MfH264Encoder::Impl {
    ComPtr<IMFTransform> m_spMft;
    ComPtr<IMFMediaEventGenerator> m_spEvents;
    ComPtr<IMFMediaType> m_spOutType;
    ComPtr<IMFMediaType> m_spInType;
    std::vector<uint8_t> m_vecNv12;
    int32_t m_s32Nv12Stride = 0;
    int32_t m_s32Gop = 60;
    int32_t m_s32FrameIndex = 0;
    bool m_bStarted = false;
    ComPtr<IMFSample> m_spPending;
};

/**
 * @fn MfH264Encoder
 * @brief 构造编码器
 * @return 无
 */
MfH264Encoder::MfH264Encoder() : m_upImpl(std::make_unique<Impl>()) { return; }

/**
 * @fn ~MfH264Encoder
 * @brief 析构函数
 * @return 无
 */
MfH264Encoder::~MfH264Encoder() { close(); }

/**
 * @fn open
 * @brief 初始化编码器
 * @param[in] s32Width 宽
 * @param[in] s32Height 高
 * @param[in] s32Fps 帧率
 * @param[in] s32BitrateKbps 目标码率
 * @param[in] s32GopFrames GOP 长度
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool MfH264Encoder::open(int32_t s32Width, int32_t s32Height, int32_t s32Fps,
                         int32_t s32BitrateKbps, int32_t s32GopFrames, std::string& sErr) {
    bool bRet = false;
    MFT_REGISTER_TYPE_INFO stInInfo = {MFMediaType_Video, MFVideoFormat_NV12};
    MFT_REGISTER_TYPE_INFO stOutInfo = {MFMediaType_Video, MFVideoFormat_H264};
    IMFActivate** ppActivate = nullptr;
    UINT32 u32Count = 0;
    UINT32 u32Idx = 0;
    HRESULT hResult = S_OK;
    UINT32 u32Size = 0;
    ComPtr<IMFAttributes> spAttrs;
    MFT_OUTPUT_STREAM_INFO stOutStreamInfo = {0};

    do {
        if (0 != (s32Width % 2) || 0 != (s32Height % 2) || 0 >= s32Width || 0 >= s32Height) {
            sErr = "h264: width/height must be positive even numbers";
            break;
        }
        m_s32Width = s32Width;
        m_s32Height = s32Height;
        m_upImpl->m_s32Gop = (0 < s32GopFrames) ? s32GopFrames : 60;

        hResult = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
                            MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_HARDWARE |
                                MFT_ENUM_FLAG_SORTANDFILTER,
                            &stInInfo, &stOutInfo, &ppActivate, &u32Count);
        if (FAILED(hResult) || 0 == u32Count || nullptr == ppActivate) {
            sErr = "h264: no encoder MFT found (NV12 -> H264)";
            break;
        }

        bRet = true;
        // 取第一个可用编码器（SORTANDFILTER 已按硬件优先排序）
        if (FAILED(ppActivate[0]->ActivateObject(IID_PPV_ARGS(m_upImpl->m_spMft.ReleaseAndGetAddressOf())))) {
            sErr = "h264: ActivateObject failed";
            bRet = false;
            break;
        }
        {
            wchar_t awchName[256] = {0};
            UINT32 u32Len = 0;
            if (SUCCEEDED(ppActivate[0]->GetString(MFT_FRIENDLY_NAME_Attribute, awchName,
                                                   static_cast<UINT32>(sizeof(awchName) / sizeof(wchar_t)),
                                                   &u32Len)) &&
                0 < u32Len) {
                char achName[512] = {0};
                WideCharToMultiByte(CP_UTF8, 0, awchName, -1, achName, sizeof(achName) - 1, nullptr, nullptr);
                m_sCodecName = achName;
            }
        }

        // 解锁异步模式后即可用同步 API 驱动
        if (SUCCEEDED(m_upImpl->m_spMft->GetAttributes(&spAttrs))) {
            spAttrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        }

        // 输出类型
        MFCreateMediaType(&m_upImpl->m_spOutType);
        m_upImpl->m_spOutType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        m_upImpl->m_spOutType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        m_upImpl->m_spOutType->SetUINT32(MF_MT_AVG_BITRATE,
                                         static_cast<UINT32>(std::max(1, s32BitrateKbps) * 1000));
        m_upImpl->m_spOutType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        m_upImpl->m_spOutType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
        MFSetAttributeSize(m_upImpl->m_spOutType.Get(), MF_MT_FRAME_SIZE, s32Width, s32Height);
        MFSetAttributeRatio(m_upImpl->m_spOutType.Get(), MF_MT_FRAME_RATE, s32Fps, 1);
        MFSetAttributeRatio(m_upImpl->m_spOutType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        if (true == m_sCodecName.empty()) {
            m_sCodecName = "h264-mft";
        }

        hResult = m_upImpl->m_spMft->SetOutputType(0, m_upImpl->m_spOutType.Get(), 0);
        if (FAILED(hResult)) {
            sErr = "h264: SetOutputType failed (0x" + std::to_string(static_cast<unsigned>(hResult)) + ")";
            break;
        }

        // 输入类型（NV12）
        MFCreateMediaType(&m_upImpl->m_spInType);
        m_upImpl->m_spInType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        m_upImpl->m_spInType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        m_upImpl->m_spInType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        m_upImpl->m_spInType->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
        MFSetAttributeSize(m_upImpl->m_spInType.Get(), MF_MT_FRAME_SIZE, s32Width, s32Height);
        MFSetAttributeRatio(m_upImpl->m_spInType.Get(), MF_MT_FRAME_RATE, s32Fps, 1);
        MFSetAttributeRatio(m_upImpl->m_spInType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        m_upImpl->m_s32Nv12Stride = s32Width;
        m_upImpl->m_spInType->SetUINT32(MF_MT_DEFAULT_STRIDE,
                                        static_cast<UINT32>(m_upImpl->m_s32Nv12Stride));
        hResult = m_upImpl->m_spMft->SetInputType(0, m_upImpl->m_spInType.Get(), 0);
        if (FAILED(hResult)) {
            sErr = "h264: SetInputType(NV12) failed (0x" +
                   std::to_string(static_cast<unsigned>(hResult)) + ")";
            break;
        }

        m_upImpl->m_vecNv12.resize(static_cast<size_t>(m_upImpl->m_s32Nv12Stride) * s32Height * 3 / 2);
        m_upImpl->m_spMft->GetOutputStreamInfo(0, &stOutStreamInfo);
        u32Size = stOutStreamInfo.cbSize;
        if (0 < u32Size) {
            NAWA_LOGI("h264: encoder=%s size-cbSize=%u", m_sCodecName.c_str(), u32Size);
        }

        hResult = m_upImpl->m_spMft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        hResult = m_upImpl->m_spMft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        hResult = m_upImpl->m_spMft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        if (FAILED(m_upImpl->m_spMft.As(&m_upImpl->m_spEvents))) {
            sErr = "h264: MFT has no event generator";
            break;
        }
        m_upImpl->m_bStarted = true;
        bRet = true;
        NAWA_LOGI("h264: opened %dx%d @%dfps %dkbps gop=%d", s32Width, s32Height, s32Fps,
                  s32BitrateKbps, m_upImpl->m_s32Gop);
    } while (0);

    if (nullptr != ppActivate) {
        for (u32Idx = 0; u32Idx < u32Count; ++u32Idx) {
            ppActivate[u32Idx]->Release();
        }
        CoTaskMemFree(ppActivate);
    }
    if (false == bRet) {
        close();
    }
    return bRet;
}

/**
 * @fn encode
 * @brief 编码一帧 BGR24 图像
 * @param[in] pBgr BGR 数据
 * @param[in] s32Stride 行字节数
 * @param[in] s64Timestamp 时间戳（100ns）
 * @param[out] stOut 输出码流
 * @param[out] sErr 错误信息
 * @return true 调用成功
 */
bool MfH264Encoder::encode(const uint8_t* pBgr, int32_t s32Stride, int64_t s64Timestamp,
                           H264Frame& stOut, std::string& sErr) {
    bool bRet = false;
    ComPtr<IMFMediaBuffer> spBuffer;
    ComPtr<IMFSample> spSample;
    ComPtr<IMFSample> spOutSample;
    ComPtr<IMFMediaBuffer> spOutBuffer;
    ComPtr<IMFMediaEvent> spEvent;
    MediaEventType enEventType = MEUnknown;
    MFT_OUTPUT_DATA_BUFFER stOutBuf = {0};
    DWORD u32Status = 0;
    HRESULT hResult = S_OK;
    BYTE* pDst = nullptr;
    DWORD u32MaxLen = 0;
    DWORD u32CurLen = 0;
    BYTE* pOutData = nullptr;
    DWORD u32OutMax = 0;
    DWORD u32OutLen = 0;
    UINT32 u32Clean = 0;
    bool bKeyFrame = false;
    bool bFed = false;
    bool bGotOutput = false;
    int32_t s32Iter = 0;

    stOut.m_vecAnnexB.clear();
    stOut.m_bKeyFrame = false;
    stOut.m_s64Timestamp = s64Timestamp;

    do {
        if (false == m_upImpl->m_bStarted) {
            sErr = "h264: encoder not open";
            break;
        }

        bgrToNv12(pBgr, s32Stride, m_s32Width, m_s32Height, m_upImpl->m_vecNv12.data(),
                  m_upImpl->m_s32Nv12Stride);

        hResult = MFCreateMemoryBuffer(static_cast<DWORD>(m_upImpl->m_vecNv12.size()), &spBuffer);
        if (FAILED(hResult)) {
            sErr = "h264: MFCreateMemoryBuffer failed";
            break;
        }
        spBuffer->Lock(&pDst, &u32MaxLen, &u32CurLen);
        std::memcpy(pDst, m_upImpl->m_vecNv12.data(), m_upImpl->m_vecNv12.size());
        spBuffer->Unlock();
        spBuffer->SetCurrentLength(static_cast<DWORD>(m_upImpl->m_vecNv12.size()));

        hResult = MFCreateSample(&spSample);
        spSample->AddBuffer(spBuffer.Get());
        spSample->SetSampleTime(s64Timestamp);
        spSample->SetSampleDuration(10000000LL / 30);
        bKeyFrame = (0 == (m_upImpl->m_s32FrameIndex % m_upImpl->m_s32Gop));
        if (true == bKeyFrame) {
            spSample->SetUINT32(MFSampleExtension_CleanPoint, 1);
        }
        ++m_upImpl->m_s32FrameIndex;
        m_upImpl->m_spPending = spSample;

        // 异步 MFT：NeedInput -> ProcessInput，HaveOutput -> ProcessOutput
        for (s32Iter = 0; s32Iter < 400 && false == bGotOutput; ++s32Iter) {
            spEvent.Reset();
            hResult = m_upImpl->m_spEvents->GetEvent(MF_EVENT_FLAG_NO_WAIT, &spEvent);
            if (MF_E_NO_EVENTS_AVAILABLE == hResult) {
                ::Sleep(2);
                continue;
            }
            if (FAILED(hResult)) {
                break;
            }
            enEventType = MEUnknown;
            spEvent->GetType(&enEventType);
            spEvent.Reset();

            if (METransformNeedInput == enEventType && false == bFed &&
                nullptr != m_upImpl->m_spPending.Get()) {
                hResult = m_upImpl->m_spMft->ProcessInput(0, m_upImpl->m_spPending.Get(), 0);
                if (FAILED(hResult)) {
                    sErr = "h264: ProcessInput failed (0x" +
                           std::to_string(static_cast<unsigned>(hResult)) + ")";
                    break;
                }
                m_upImpl->m_spPending.Reset();
                bFed = true;
                continue;
            }

            if (METransformHaveOutput == enEventType) {
                stOutBuf = MFT_OUTPUT_DATA_BUFFER{0};
                hResult = m_upImpl->m_spMft->ProcessOutput(0, 1, &stOutBuf, &u32Status);
                if (FAILED(hResult)) {
                    sErr = "h264: ProcessOutput failed (0x" +
                           std::to_string(static_cast<unsigned>(hResult)) + ")";
                    break;
                }
                if (nullptr != stOutBuf.pSample) {
                    spOutSample.Attach(stOutBuf.pSample);
                    stOutBuf.pSample = nullptr;
                    if (SUCCEEDED(spOutSample->ConvertToContiguousBuffer(&spOutBuffer)) &&
                        SUCCEEDED(spOutBuffer->Lock(&pOutData, &u32OutMax, &u32OutLen))) {
                        stOut.m_vecAnnexB.assign(pOutData, pOutData + u32OutLen);
                        spOutBuffer->Unlock();
                    }
                    if (SUCCEEDED(spOutSample->GetUINT32(MFSampleExtension_CleanPoint, &u32Clean))) {
                        stOut.m_bKeyFrame = (0 != u32Clean);
                    }
                    spOutSample.Reset();
                    spOutBuffer.Reset();
                    bGotOutput = true;
                }
                if (nullptr != stOutBuf.pEvents) {
                    stOutBuf.pEvents->Release();
                    stOutBuf.pEvents = nullptr;
                }
                continue;
            }

            if (METransformDrainComplete == enEventType) {
                break;
            }
        }
        if (FAILED(hResult)) {
            break;
        }
        bRet = true;
    } while (0);

    return bRet;
}
/**
 * @fn close
 * @brief 关闭编码器
 * @return 无
 */
void MfH264Encoder::close() {
    if (false == m_upImpl->m_bStarted) {
        return;
    }
    m_upImpl->m_spMft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    m_upImpl->m_spMft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    m_upImpl->m_spMft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    m_upImpl->m_spMft.Reset();
    m_upImpl->m_spInType.Reset();
    m_upImpl->m_spOutType.Reset();
    m_upImpl->m_bStarted = false;
    return;
}

}  // namespace nawa
// [AI-END]
