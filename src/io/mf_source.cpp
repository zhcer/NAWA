/**
 * @file mf_source.cpp
 * @brief Media Foundation 采集源：设备/文件打开、RGB32 协商、逐帧拷贝
 * @date 2026-12-06
 * @details 不主动调用 MFShutdown：驱动可能阻塞且与进程退出组合会挂死
 */
// [AI-BEGIN]
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <shlwapi.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "nawa/common/log.h"
#include "nawa/io/frame_pool.h"
#include "nawa/io/frame_source.h"
#include "nawa/io/mf_runtime.h"

using Microsoft::WRL::ComPtr;

namespace nawa {
namespace {

std::mutex g_muMf;
int32_t g_s32MfRef = 0;

}  // namespace

/**
 * @fn mfAcquire
 * @brief Media Foundation 引用计数式初始化
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool mfAcquire(std::string& sErr) {
    bool bRet = false;
    HRESULT hResult = S_OK;

    do {
        std::lock_guard<std::mutex> stLock(g_muMf);
        if (0 == g_s32MfRef) {
            hResult = MFStartup(MF_VERSION, MFSTARTUP_FULL);
            if (FAILED(hResult)) {
                sErr = "MFStartup failed: 0x" + std::to_string(static_cast<unsigned>(hResult));
                break;
            }
        }
        ++g_s32MfRef;
        bRet = true;
    } while (0);

    return bRet;
}

/**
 * @fn mfRelease
 * @brief Media Foundation 引用计数释放
 * @return 无
 */
void mfRelease() {
    std::lock_guard<std::mutex> stLock(g_muMf);

    if (0 < g_s32MfRef) {
        --g_s32MfRef;
        // 不主动调用 MFShutdown()：
        //   1) 个别摄像头驱动下它会长时间阻塞；
        //   2) 与 CoUninitialize()/进程 detach 组合时会导致进程退出挂死。
        // 进程退出时系统会回收 Media Foundation 资源。
    }
    return;
}

namespace {

// 单个流可枚举的原生媒体类型上限，避免个别驱动异常时死循环
constexpr DWORD kMaxNativeTypes = 128;
// 未匹配到任何原生媒体类型时的哨兵下标
constexpr size_t kInvalidIndex = static_cast<size_t>(-1);

/**
 * @fn getElapsedMs
 * @brief 计算自某个时间点以来的毫秒数（用于诊断耗时分布）
 * @param[in] tpStart 起始时间点
 * @return 毫秒数
 */
double getElapsedMs(std::chrono::steady_clock::time_point tpStart) {
    double d64Ret = 0.0;

    d64Ret = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tpStart)
                 .count();
    return d64Ret;
}

/**
 * @fn widen
 * @brief UTF-8 转宽字符串
 * @param[in] sText 输入字符串
 * @return 宽字符串
 */
std::wstring widen(const std::string& sText) {
    std::wstring wsRet;
    int32_t s32Len = 0;

    if (true == sText.empty()) {
        return wsRet;
    }
    s32Len = MultiByteToWideChar(CP_UTF8, 0, sText.c_str(), static_cast<int>(sText.size()),
                                 nullptr, 0);
    wsRet.resize(static_cast<size_t>(s32Len));
    MultiByteToWideChar(CP_UTF8, 0, sText.c_str(), static_cast<int>(sText.size()),
                        wsRet.data(), s32Len);
    return wsRet;
}

class MfFrameSource : public IFrameSource {
public:
    /**
     * @fn ~MfFrameSource
     * @brief 析构函数
     * @return 无
     */
    ~MfFrameSource() override {
        close();
        return;
    }

    /**
     * @fn open
     * @brief 打开相机或视频文件并协商 RGB32 输出
     * @param[in] stCfg 数据源配置
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool open(const SourceConfig& stCfg, std::string& sErr) override {
        bool bRet = false;

        do {
            close();
            if (false == mfAcquire(sErr)) {
                break;
            }
            m_bMfStarted = true;

            if ("file" == stCfg.m_sType) {
                if (false == openFile(stCfg.m_sUri, sErr)) {
                    break;
                }
                m_sStreamId = stCfg.m_sUri;
            } else {
                if (false == openDevice(stCfg.m_s32Index, sErr)) {
                    break;
                }
                m_sStreamId = "cam" + std::to_string(stCfg.m_s32Index);
            }

            if (false == configureOutput(stCfg, sErr)) {
                break;
            }
            bRet = true;
        } while (0);

        if (false == bRet) {
            close();
        }
        return bRet;
    }

    /**
     * @fn readNext
     * @brief 读取下一帧并拷贝到帧池槽位
     * @return 帧句柄，无可用帧时返回 nullptr
     */
    FrameHandle readNext() override {
        FrameHandle spRet;
        DWORD u32Flags = 0;
        LONGLONG s64Ts = 0;
        ComPtr<IMFSample> spSample;
        ComPtr<IMFMediaBuffer> spMediaBuffer;
        BYTE* pData = nullptr;
        DWORD u32MaxLen = 0;
        DWORD u32CurLen = 0;
        HRESULT hResult = S_OK;
        size_t szDstStride = 0;
        size_t szSrcStride = 0;
        size_t szRowBytes = 0;
        size_t szRows = 0;
        size_t szY = 0;
        size_t szSy = 0;
        const uint8_t* pSrcRow = nullptr;
        uint8_t* pDstRow = nullptr;
        size_t szAvail = 0;

        do {
            if (nullptr == m_spReader.Get() || true == m_bEof) {
                break;
            }

            hResult = m_spReader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
                                             0, nullptr, &u32Flags, &s64Ts, &spSample);
            if (FAILED(hResult)) {
                if (false == m_bErrorReported) {
                    NAWA_LOGW("mf: ReadSample failed 0x%08x", static_cast<unsigned>(hResult));
                    m_bErrorReported = true;
                }
                break;
            }
            if (0 != (u32Flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
                m_bEof = true;
                break;
            }
            if (nullptr == spSample.Get()) {
                break;
            }
            if (FAILED(spSample->ConvertToContiguousBuffer(&spMediaBuffer))) {
                break;
            }
            if (FAILED(spMediaBuffer->Lock(&pData, &u32MaxLen, &u32CurLen))) {
                break;
            }

            spRet = (nullptr != m_upPool.get()) ? m_upPool->acquire() : FrameHandle();
            if (nullptr == spRet.get()) {
                spMediaBuffer->Unlock();
                // 帧池耗尽：定期提示，便于发现下游未归还帧
                TimePoint tpNowLog = now();
                if (tpNowLog - m_tpLastPoolWarn >= std::chrono::seconds(5)) {
                    NAWA_LOGD("mf: frame pool saturated (free=%zu/%d)",
                              (nullptr != m_upPool.get()) ? m_upPool->getFreeCount() : 0,
                              (nullptr != m_upPool.get()) ? m_upPool->getSlotCount() : 0);
                    m_tpLastPoolWarn = tpNowLog;
                }
                break;  // 帧池耗尽：丢弃该帧，由上层背压处理
            }

            // 逐行拷贝，兼容负 stride（自底向上）
            szDstStride = static_cast<size_t>(m_s32Width) * 4;
            szSrcStride = (0 < m_s32Stride) ? static_cast<size_t>(m_s32Stride)
                                            : static_cast<size_t>(-m_s32Stride);
            szRowBytes = std::min(szDstStride, szSrcStride);
            szRows = static_cast<size_t>(m_s32Height);
            for (szY = 0; szY < szRows; ++szY) {
                szSy = (0 < m_s32Stride) ? szY : (szRows - 1 - szY);
                pSrcRow = pData + szSy * szSrcStride;
                pDstRow = spRet->m_spBuffer->getPtr() + szY * szDstStride;
                szAvail = (u32CurLen > szSy * szSrcStride) ? (u32CurLen - szSy * szSrcStride) : 0;
                std::memcpy(pDstRow, pSrcRow, std::min(szRowBytes, szAvail));
            }
            spMediaBuffer->Unlock();

            spRet->m_u64Id = ++m_u64FrameId;
            spRet->m_sStreamId = m_sStreamId;
            spRet->m_tpCapture = now();
            spRet->m_s32Width = m_s32Width;
            spRet->m_s32Height = m_s32Height;
            spRet->m_s32Stride = static_cast<int32_t>(szDstStride);
            spRet->m_enFormat = PixelFormat::NAWA_PIXEL_FORMAT_BGRA8;
        } while (0);

        return spRet;
    }

    /**
     * @fn close
     * @brief 关闭数据源并释放 Media Foundation 引用
     * @return 无
     */
    void close() override {
        m_spReader.Reset();
        m_spSource.Reset();
        m_upPool.reset();
        if (true == m_bMfStarted) {
            mfRelease();
            m_bMfStarted = false;
        }
        m_bEof = false;
        m_bErrorReported = false;
        return;
    }

    /**
     * @fn isEof
     * @brief 判断数据源是否已结束
     * @return true 已结束
     */
    bool isEof() const override { return m_bEof; }

    /**
     * @fn getStreamId
     * @brief 获取流标识
     * @return 流标识
     */
    const std::string& getStreamId() const override { return m_sStreamId; }

    /**
     * @fn getFreeSlots
     * @brief 获取帧池空闲槽位数
     * @return 空闲槽位数
     */
    size_t getFreeSlots() const override {
        return (nullptr != m_upPool.get()) ? m_upPool->getFreeCount() : 0;
    }

    /**
     * @fn getSlotCount
     * @brief 获取帧池槽位总数
     * @return 槽位总数
     */
    size_t getSlotCount() const override {
        return (nullptr != m_upPool.get()) ? static_cast<size_t>(m_upPool->getSlotCount()) : 0;
    }

private:
    /**
     * @fn openDevice
     * @brief 按索引激活视频采集设备
     * @param[in] s32Index 设备索引
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool openDevice(int32_t s32Index, std::string& sErr) {
        bool bRet = false;
        bool bActivated = false;
        ComPtr<IMFAttributes> spAttrs;
        IMFActivate** ppDevices = nullptr;
        UINT32 u32Count = 0;
        UINT32 u32Idx = 0;

        do {
            if (FAILED(MFCreateAttributes(&spAttrs, 1))) {
                sErr = "MFCreateAttributes failed";
                break;
            }
            spAttrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                             MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);

            if (FAILED(MFEnumDeviceSources(spAttrs.Get(), &ppDevices, &u32Count)) ||
                0 == u32Count || nullptr == ppDevices) {
                sErr = "no video capture devices found";
                break;
            }
            if (0 <= s32Index && u32Count > static_cast<UINT32>(s32Index)) {
                bActivated = SUCCEEDED(
                    ppDevices[s32Index]->ActivateObject(IID_PPV_ARGS(m_spSource.ReleaseAndGetAddressOf())));
            }
            if (false == bActivated) {
                sErr = "failed to activate camera index " + std::to_string(s32Index) + " (found " +
                       std::to_string(u32Count) + ")";
                break;
            }
            bRet = true;
        } while (0);

        if (nullptr != ppDevices) {
            for (u32Idx = 0; u32Idx < u32Count; ++u32Idx) {
                ppDevices[u32Idx]->Release();
            }
            CoTaskMemFree(ppDevices);
        }
        return bRet;
    }

    /**
     * @fn openFile
     * @brief 记录视频文件路径
     * @param[in] sUri 文件路径
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool openFile(const std::string& sUri, std::string& sErr) {
        bool bRet = false;

        if (true == sUri.empty()) {
            sErr = "source.uri is empty for type=file";
        } else {
            m_sUriHint = sUri;
            m_bFileMode = true;
            bRet = true;
        }
        return bRet;
    }

    /**
     * @fn collectNativeTypes
     * @brief 收集当前流的全部设备原生媒体类型（保持驱动给出的原始子类型与尺寸）
     * @param[out] vecTypes 原生媒体类型列表
     * @return 收集到的个数；0 表示无原生格式；-1 表示读取器不可用
     */
    int32_t collectNativeTypes(std::vector<ComPtr<IMFMediaType>>& vecTypes) {
        int32_t s32Ret = -1;
        DWORD u32Stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
        DWORD u32Idx = 0;
        HRESULT hResult = S_OK;
        ComPtr<IMFMediaType> spType;

        vecTypes.clear();
        do {
            if (nullptr == m_spReader.Get()) {
                break;
            }
            s32Ret = 0;
            for (u32Idx = 0; u32Idx < kMaxNativeTypes; ++u32Idx) {
                spType.Reset();
                hResult = m_spReader->GetNativeMediaType(u32Stream, u32Idx, spType.GetAddressOf());
                if (FAILED(hResult) || nullptr == spType.Get()) {
                    break;  // 越界索引即枚举结束
                }
                vecTypes.push_back(spType);
            }
            s32Ret = static_cast<int32_t>(vecTypes.size());
        } while (0);

        return s32Ret;
    }

    /**
     * @fn configureOutput
     * @brief 创建 SourceReader 并协商 RGB32 输出格式
     * @param[in] stCfg 数据源配置
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool configureOutput(const SourceConfig& stCfg, std::string& sErr) {
        bool bRet = false;
        ComPtr<IMFAttributes> spAttrs;
        ComPtr<IMFMediaType> spMediaType;
        ComPtr<IMFMediaType> spCurrentType;
        HRESULT hResult = S_OK;
        UINT32 u32Width = 0;
        UINT32 u32Height = 0;
        UINT32 u32StrideAttr = 0;
        DWORD u32Stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
        std::chrono::steady_clock::time_point tpMark = std::chrono::steady_clock::now();
        std::vector<ComPtr<IMFMediaType>> vecNativeTypes;
        std::vector<std::pair<uint32_t, uint32_t>> vecNativeSizes;
        std::pair<uint32_t, uint32_t> stWantSize{0, 0};
        std::pair<uint32_t, uint32_t> stNativeSize{0, 0};
        ComPtr<IMFMediaType> spNativeMatched;
        std::string sSizes;
        int32_t s32NativeCount = 0;
        UINT32 u32NativeWidth = 0;
        UINT32 u32NativeHeight = 0;
        size_t szIdx = 0;
        size_t szMatched = kInvalidIndex;
        bool bWantSize = false;
        bool bSizeNative = false;
        bool bSizeIsDefault = false;
        bool bNegotiate = false;
        bool bDuplicated = false;
        auto setUpMediaType = [this, &stCfg, u32Stream](bool bWithSize) {
            ComPtr<IMFMediaType> spType;

            MFCreateMediaType(&spType);
            spType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            spType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
            spType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            if (true == bWithSize && 0 < stCfg.m_s32Width && 0 < stCfg.m_s32Height) {
                MFSetAttributeSize(spType.Get(), MF_MT_FRAME_SIZE,
                                   static_cast<UINT32>(stCfg.m_s32Width),
                                   static_cast<UINT32>(stCfg.m_s32Height));
            }
            return m_spReader->SetCurrentMediaType(u32Stream, nullptr, spType.Get());
        };

        do {
            MFCreateAttributes(&spAttrs, 4);
            spAttrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
            spAttrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);

            tpMark = std::chrono::steady_clock::now();
            if (true == m_bFileMode) {
                hResult = MFCreateSourceReaderFromURL(widen(m_sUriHint).c_str(), spAttrs.Get(),
                                                      m_spReader.GetAddressOf());
            } else {
                hResult = MFCreateSourceReaderFromMediaSource(m_spSource.Get(), spAttrs.Get(),
                                                              m_spReader.GetAddressOf());
            }
            NAWA_LOGD("mf: CreateSourceReader %.0f ms", getElapsedMs(tpMark));
            if (FAILED(hResult)) {
                sErr = "MFCreateSourceReader failed: 0x" +
                       std::to_string(static_cast<unsigned>(hResult));
                break;
            }
            if (FAILED(m_spReader->SetStreamSelection(u32Stream, TRUE))) {
                sErr = "source has no video stream";
                break;
            }

            // 先枚举设备真实支持的原生模式：部分 USB 相机对「RGB32 + 非原生尺寸」直接返回
            // S_OK 却静默忽略 MF_MT_FRAME_SIZE，白白付出 5 秒掉流重配代价且毫无效果。
            // 因此改为两步协商：① 先把上游流切到目标尺寸的设备原生类型（保留 MJPG/NV12 等
            // 原生子类型）；② 再在同一尺寸上请求 RGB32，仅由 Video Processor 做色彩转换。
            // 请求尺寸不在原生列表里时不动采集，缩放交给预览层（preview.width/height 可热改）。
            vecNativeTypes.clear();
            s32NativeCount = collectNativeTypes(vecNativeTypes);
            bWantSize = (0 < stCfg.m_s32Width && 0 < stCfg.m_s32Height);
            if (true == bWantSize) {
                stWantSize = std::make_pair(static_cast<uint32_t>(stCfg.m_s32Width),
                                            static_cast<uint32_t>(stCfg.m_s32Height));
                for (szIdx = 0; szIdx < vecNativeTypes.size(); ++szIdx) {
                    u32NativeWidth = 0;
                    u32NativeHeight = 0;
                    if (FAILED(MFGetAttributeSize(vecNativeTypes[szIdx].Get(), MF_MT_FRAME_SIZE,
                                                  &u32NativeWidth, &u32NativeHeight))) {
                        continue;
                    }
                    if (stWantSize.first == u32NativeWidth && stWantSize.second == u32NativeHeight) {
                        szMatched = szIdx;
                        break;
                    }
                }
                bSizeNative = (kInvalidIndex != szMatched);
                bSizeIsDefault = (0 == szMatched);
                if (true == bSizeNative) {
                    spNativeMatched = vecNativeTypes[szMatched];
                }
            }
            if (0 < s32NativeCount) {
                vecNativeSizes.clear();
                for (const auto& spType : vecNativeTypes) {
                    u32NativeWidth = 0;
                    u32NativeHeight = 0;
                    if (FAILED(MFGetAttributeSize(spType.Get(), MF_MT_FRAME_SIZE, &u32NativeWidth,
                                                  &u32NativeHeight)) ||
                        0 == u32NativeWidth || 0 == u32NativeHeight) {
                        continue;
                    }
                    stNativeSize = std::make_pair(u32NativeWidth, u32NativeHeight);
                    bDuplicated = false;
                    for (const auto& stExist : vecNativeSizes) {
                        if (stExist == stNativeSize) {
                            bDuplicated = true;
                            break;
                        }
                    }
                    if (false == bDuplicated) {
                        vecNativeSizes.push_back(stNativeSize);
                    }
                }
                sSizes.clear();
                for (const auto& stSize : vecNativeSizes) {
                    if (false == sSizes.empty()) {
                        sSizes += ", ";
                    }
                    sSizes += std::to_string(stSize.first) + "x" + std::to_string(stSize.second);
                }
                NAWA_LOGD("mf: native modes %d format(s), %zu size(s): %s", s32NativeCount,
                          vecNativeSizes.size(), sSizes.c_str());
            }
            if (true == bSizeNative) {
                NAWA_LOGD("mf: requested %ux%u found in native modes (index=%zu, is_default=%d)",
                          stWantSize.first, stWantSize.second, szMatched,
                          (true == bSizeIsDefault) ? 1 : 0);
            } else if (true == bWantSize && 0 < s32NativeCount) {
                NAWA_LOGW("mf: requested %dx%d not offered by device (%d native mode(s)); "
                          "keep native output and downscale via preview.width/height instead",
                          stCfg.m_s32Width, stCfg.m_s32Height, s32NativeCount);
            }
            // 枚举失败（<0）或无原生格式（==0）时退回旧的“先试请求尺寸”策略
            bNegotiate = (true == bWantSize) &&
                         ((0 >= s32NativeCount) || (true == bSizeNative && false == bSizeIsDefault));

            tpMark = std::chrono::steady_clock::now();
            if (true == bNegotiate) {
                hResult = S_OK;
                if (kInvalidIndex != szMatched) {
                    // 第一步：上游切到目标尺寸的原生类型（这一步才会真正重新协商 USB 带宽）
                    hResult = m_spReader->SetCurrentMediaType(u32Stream, nullptr,
                                                              spNativeMatched.Get());
                    NAWA_LOGD("mf: SetCurrentMediaType(native %ux%u) hr=0x%08x %.0f ms",
                              stWantSize.first, stWantSize.second,
                              static_cast<unsigned>(hResult), getElapsedMs(tpMark));
                }
                if (SUCCEEDED(hResult)) {
                    // 第二步：同尺寸转 RGB32，仅由 Video Processor 做色彩空间转换
                    tpMark = std::chrono::steady_clock::now();
                    hResult = setUpMediaType(true);
                    NAWA_LOGD("mf: SetCurrentMediaType(rgb32 %dx%d) hr=0x%08x %.0f ms",
                              stCfg.m_s32Width, stCfg.m_s32Height,
                              static_cast<unsigned>(hResult), getElapsedMs(tpMark));
                }
                if (FAILED(hResult)) {
                    tpMark = std::chrono::steady_clock::now();
                    hResult = setUpMediaType(false);  // 协商失败时退回原生尺寸
                    NAWA_LOGD("mf: SetCurrentMediaType(native) hr=0x%08x %.0f ms",
                              static_cast<unsigned>(hResult), getElapsedMs(tpMark));
                }
            } else {
                hResult = setUpMediaType(false);
                NAWA_LOGD("mf: SetCurrentMediaType(native) hr=0x%08x %.0f ms (resize skipped)",
                          static_cast<unsigned>(hResult), getElapsedMs(tpMark));
            }
            if (FAILED(hResult)) {
                sErr = "cannot negotiate RGB32 output: 0x" +
                       std::to_string(static_cast<unsigned>(hResult));
                break;
            }

            if (FAILED(m_spReader->GetCurrentMediaType(u32Stream, &spCurrentType))) {
                sErr = "GetCurrentMediaType failed";
                break;
            }
            MFGetAttributeSize(spCurrentType.Get(), MF_MT_FRAME_SIZE, &u32Width, &u32Height);
            if (0 == u32Width || 0 == u32Height) {
                sErr = "source reported zero frame size";
                break;
            }
            m_s32Width = static_cast<int32_t>(u32Width);
            m_s32Height = static_cast<int32_t>(u32Height);
            m_s32Stride = SUCCEEDED(spCurrentType->GetUINT32(MF_MT_DEFAULT_STRIDE, &u32StrideAttr))
                              ? static_cast<int32_t>(u32StrideAttr)
                              : static_cast<int32_t>(u32Width * 4);
            if (0 == m_s32Stride) {
                m_s32Stride = static_cast<int32_t>(u32Width * 4);
            }

            m_upPool = std::make_unique<FramePool>(4, static_cast<size_t>(m_s32Width) * m_s32Height * 4);
            {
                // 打印协商结果里的名义帧率，便于区分「设备上限」与「实际交付速率」
                UINT32 u32RateNum = 0;
                UINT32 u32RateDen = 0;

                if (SUCCEEDED(MFGetAttributeRatio(spCurrentType.Get(), MF_MT_FRAME_RATE,
                                                  &u32RateNum, &u32RateDen)) &&
                    0 != u32RateDen) {
                    NAWA_LOGI("mf: opened %s %dx%d stride=%d nominal=%.1ffps", m_sStreamId.c_str(),
                              m_s32Width, m_s32Height, m_s32Stride,
                              static_cast<double>(u32RateNum) / static_cast<double>(u32RateDen));
                } else {
                    NAWA_LOGI("mf: opened %s %dx%d stride=%d nominal=unknown", m_sStreamId.c_str(),
                              m_s32Width, m_s32Height, m_s32Stride);
                }
            }
            bRet = true;
        } while (0);

        return bRet;
    }

    ComPtr<IMFSourceReader> m_spReader;
    ComPtr<IMFMediaSource> m_spSource;
    std::unique_ptr<FramePool> m_upPool;
    std::string m_sStreamId;
    std::string m_sUriHint;
    bool m_bFileMode = false;
    bool m_bMfStarted = false;
    bool m_bEof = false;
    bool m_bErrorReported = false;
    int32_t m_s32Width = 0;
    int32_t m_s32Height = 0;
    int32_t m_s32Stride = 0;
    uint64_t m_u64FrameId = 0;
    TimePoint m_tpLastPoolWarn{};
};

}  // namespace

/**
 * @fn IFrameSource::isEof
 * @brief 数据源结束标志默认实现
 * @return 恒为 false
 */
bool IFrameSource::isEof() const { return false; }

/**
 * @fn getFreeSlots
 * @brief 获取帧池空闲槽位数（默认 0）
 * @return 空闲槽位数
 */
size_t IFrameSource::getFreeSlots() const { return 0; }

/**
 * @fn getSlotCount
 * @brief 获取帧池槽位总数（默认 0）
 * @return 槽位总数
 */
size_t IFrameSource::getSlotCount() const { return 0; }

/**
 * @fn createMediaFoundationSource
 * @brief 创建 Windows Media Foundation 图像源
 * @return 图像源实例
 */
std::unique_ptr<IFrameSource> createMediaFoundationSource() {
    std::unique_ptr<IFrameSource> upRet;

    upRet = std::make_unique<MfFrameSource>();
    return upRet;
}

}  // namespace nawa
// [AI-END]
