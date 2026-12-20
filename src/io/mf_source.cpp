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

#include <emmintrin.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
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
// 相机释放后驱动真正停流所需时间（实测本机 USB 相机约 4~4.5 s）
constexpr int32_t kDeviceSettleMs = 4500;
/// 连续读不到样本多久后尝试重开设备（毫秒）
constexpr int32_t kReopenAfterFailMs = 2000;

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

/**
 * @enum ESourceFormat
 * @brief 读取器实际交付的像素格式（决定 readNext 走哪条转换路径）
 */
enum class ESourceFormat : uint8_t {
    NAWA_SRC_RGB32,  ///< 驱动/Video Processor 已转好 BGRA，直接逐行拷贝
    NAWA_SRC_NV12    ///< 驱动原生 NV12，由 nv12ToBgra 转换
};

/**
 * @fn nv12ToBgra
 * @brief NV12（Y 平面 + 交错 UV 平面）转 BGRA（SSE2 + limited range 展开）
 * @param[in] pSrc 源缓冲起始地址（Y 平面）
 * @param[in] szStrideY 源 Y/UV 平面行跨度（字节）
 * @param[out] pDst 目标 BGRA 起始地址
 * @param[in] szStrideDst 目标行跨度（字节，应为 宽度*4）
 * @param[in] s32Width 图像宽度（偶数）
 * @param[in] s32Height 图像高度（偶数）
 * @param[in] bBt709 true 用 BT.709 系数
 * @return 无
 */
void nv12ToBgra(const uint8_t* pSrc, size_t szStrideY, uint8_t* pDst, size_t szStrideDst,
                int32_t s32Width, int32_t s32Height, bool bBt709) {
    const int16_t kRv = (true == bBt709) ? 101 : 102;  ///< V→R 系数（>>6 定点）
    const int16_t kGu = 25;                            ///< U→G 系数
    const int16_t kGv = (true == bBt709) ? 52 : 50;    ///< V→G 系数
    const int16_t kBu = 129;                           ///< U→B 系数
    const __m128i stZero = _mm_setzero_si128();
    const __m128i stYOffset = _mm_set1_epi16(16);
    const __m128i stUvOffset = _mm_set1_epi16(128);
    const __m128i stYMul = _mm_set1_epi16(74);
    const __m128i stMulRv = _mm_set1_epi16(kRv);
    const __m128i stMulGu = _mm_set1_epi16(kGu);
    const __m128i stMulGv = _mm_set1_epi16(kGv);
    const __m128i stMulBu = _mm_set1_epi16(kBu);
    const __m128i stAlpha = _mm_set1_epi8(static_cast<char>(0xFF));
    const __m128i stByteMask = _mm_set1_epi16(0x00FF);
    const uint8_t* pPlaneUv = pSrc + szStrideY * static_cast<size_t>(s32Height);
    const uint8_t* pRowY = nullptr;
    const uint8_t* pRowUv = nullptr;
    uint8_t* pRowDst = nullptr;
    __m128i stY8 = stZero;
    __m128i stUv8 = stZero;
    __m128i stUt = stZero;
    __m128i stVt = stZero;
    __m128i stULo = stZero;
    __m128i stUHi = stZero;
    __m128i stVLo = stZero;
    __m128i stVHi = stZero;
    __m128i stYLo = stZero;
    __m128i stYHi = stZero;
    __m128i stRLo = stZero;
    __m128i stRHi = stZero;
    __m128i stGLo = stZero;
    __m128i stGHi = stZero;
    __m128i stBLo = stZero;
    __m128i stBHi = stZero;
    __m128i stR8 = stZero;
    __m128i stG8 = stZero;
    __m128i stB8 = stZero;
    __m128i stBgLo = stZero;
    __m128i stBgHi = stZero;
    __m128i stRaLo = stZero;
    __m128i stRaHi = stZero;
    int32_t s32X = 0;
    int32_t s32Y = 0;
    int32_t s32U = 0;
    int32_t s32V = 0;
    int32_t s32Tail = 0;
    int32_t s32C = 0;

    for (s32Y = 0; s32Y < s32Height; ++s32Y) {
        pRowY = pSrc + szStrideY * static_cast<size_t>(s32Y);
        pRowUv = pPlaneUv + szStrideY * static_cast<size_t>(s32Y / 2);
        pRowDst = pDst + szStrideDst * static_cast<size_t>(s32Y);
        // 一次处理 16 像素（8 组 UV）
        for (s32X = 0; s32X + 15 < s32Width; s32X += 16) {
            stY8 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pRowY + s32X));
            stUv8 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pRowUv + s32X));
            // 每个 16-bit 通道天然是 [U | V<<8]，分别取出即为 8 组 U/V
            stUt = _mm_sub_epi16(_mm_and_si128(stUv8, stByteMask), stUvOffset);
            stVt = _mm_sub_epi16(_mm_srli_epi16(stUv8, 8), stUvOffset);
            // 每个 UV 服务 2 个像素，因此把 8 组 UV 各自复制一份
            stUHi = _mm_unpackhi_epi16(stUt, stUt);
            stVHi = _mm_unpackhi_epi16(stVt, stVt);
            stULo = _mm_unpacklo_epi16(stUt, stUt);
            stVLo = _mm_unpacklo_epi16(stVt, stVt);
            stYLo = _mm_sub_epi16(_mm_max_epi16(_mm_unpacklo_epi8(stY8, stZero), stYOffset),
                                  stYOffset);
            stYHi = _mm_sub_epi16(_mm_max_epi16(_mm_unpackhi_epi8(stY8, stZero), stYOffset),
                                  stYOffset);
            stYLo = _mm_mullo_epi16(stYLo, stYMul);
            stYHi = _mm_mullo_epi16(stYHi, stYMul);

            stRLo = _mm_add_epi16(stYLo, _mm_mullo_epi16(stVLo, stMulRv));
            stRHi = _mm_add_epi16(stYHi, _mm_mullo_epi16(stVHi, stMulRv));
            stBLo = _mm_add_epi16(stYLo, _mm_mullo_epi16(stULo, stMulBu));
            stBHi = _mm_add_epi16(stYHi, _mm_mullo_epi16(stUHi, stMulBu));
            stGLo = _mm_sub_epi16(stYLo, _mm_mullo_epi16(stULo, stMulGu));
            stGLo = _mm_sub_epi16(stGLo, _mm_mullo_epi16(stVLo, stMulGv));
            stGHi = _mm_sub_epi16(stYHi, _mm_mullo_epi16(stUHi, stMulGu));
            stGHi = _mm_sub_epi16(stGHi, _mm_mullo_epi16(stVHi, stMulGv));

            stR8 = _mm_packus_epi16(_mm_srai_epi16(stRLo, 6), _mm_srai_epi16(stRHi, 6));
            stG8 = _mm_packus_epi16(_mm_srai_epi16(stGLo, 6), _mm_srai_epi16(stGHi, 6));
            stB8 = _mm_packus_epi16(_mm_srai_epi16(stBLo, 6), _mm_srai_epi16(stBHi, 6));

            stBgLo = _mm_unpacklo_epi8(stB8, stG8);
            stBgHi = _mm_unpackhi_epi8(stB8, stG8);
            stRaLo = _mm_unpacklo_epi8(stR8, stAlpha);
            stRaHi = _mm_unpackhi_epi8(stR8, stAlpha);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(pRowDst + s32X * 4),
                             _mm_unpacklo_epi16(stBgLo, stRaLo));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(pRowDst + s32X * 4 + 16),
                             _mm_unpackhi_epi16(stBgLo, stRaLo));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(pRowDst + s32X * 4 + 32),
                             _mm_unpacklo_epi16(stBgHi, stRaHi));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(pRowDst + s32X * 4 + 48),
                             _mm_unpackhi_epi16(stBgHi, stRaHi));
        }
        // 尾部不足 16 像素时用标量补足（每次 2 像素共用一组 UV）
        for (; s32X + 1 < s32Width; s32X += 2) {
            s32U = static_cast<int32_t>(pRowUv[s32X]) - 128;
            s32V = static_cast<int32_t>(pRowUv[s32X + 1]) - 128;
            for (s32Tail = 0; s32Tail < 2; ++s32Tail) {
                s32C = std::max(static_cast<int32_t>(pRowY[s32X + s32Tail]) - 16, 0) * 74;
                pRowDst[(s32X + s32Tail) * 4 + 0] = static_cast<uint8_t>(
                    std::clamp((s32C + s32U * kBu) >> 6, 0, 255));
                pRowDst[(s32X + s32Tail) * 4 + 1] = static_cast<uint8_t>(
                    std::clamp((s32C - s32U * kGu - s32V * kGv) >> 6, 0, 255));
                pRowDst[(s32X + s32Tail) * 4 + 2] = static_cast<uint8_t>(
                    std::clamp((s32C + s32V * kRv) >> 6, 0, 255));
                pRowDst[(s32X + s32Tail) * 4 + 3] = 0xFF;
            }
        }
    }
    return;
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
        bool bSoftReuse = false;
        bool bKeepOpen = false;
        bool bSameSize = false;

        do {
            // 同一台相机切换分辨率/帧率时不必释放设备：直接复用已有的设备源与读取器。
            // 原生 NV12 类型匹配耗时 ~0 ms，而硬重开（close→ActivateObject）后设备常常不再
            // 产出样本，必须等驱动停流数秒。
            bSoftReuse = (nullptr != m_spSource.Get()) && (nullptr != m_spReader.Get()) &&
                         (false == m_bFileMode) && ("camera" == stCfg.m_sType) &&
                         (stCfg.m_s32Index == m_s32Index);
            bSameSize = (stCfg.m_s32Width == m_s32Width && stCfg.m_s32Height == m_s32Height);
            if (true == bSoftReuse) {
                // 本机相机驱动在开始出流后无法安全地重配（改媒体类型或重建帧池都会导致
                // ReadSample 永久阻塞），因此同设备同尺寸时保持现状、完全不做动作。
                if (false == bSameSize) {
                    sErr = "runtime resolution change is not supported by this camera driver; "
                           "use preview.width/height to downscale, or restart with a new config";
                    NAWA_LOGW("mf: reject resize %dx%d -> %dx%d (use preview.width/height)",
                              m_s32Width, m_s32Height, stCfg.m_s32Width, stCfg.m_s32Height);
                    bKeepOpen = true;
                    break;
                }
                NAWA_LOGI("mf: keep current stream (cam%d %dx%d), nothing to reconfigure",
                          m_s32Index, m_s32Width, m_s32Height);
                bRet = true;
                break;
            }

            close();
            waitDeviceSettle();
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
                m_s32Index = stCfg.m_s32Index;
                m_sStreamId = "cam" + std::to_string(stCfg.m_s32Index);
            }

            if (false == configureOutput(stCfg, sErr)) {
                break;
            }
            bRet = true;
        } while (0);

        if (false == bRet && false == bKeepOpen) {
            close();
        } else if (true == bRet) {
            m_stOpenCfg = stCfg;
            m_bHasOpenCfg = true;
            m_bFailPending = false;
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
        size_t szPlaneY = 0;

        do {
            if (nullptr == m_spReader.Get() || true == m_bEof) {
                break;
            }

            hResult = m_spReader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
                                             0, nullptr, &u32Flags, &s64Ts, &spSample);
            if (FAILED(hResult)) {
                if (false == m_bErrorReported) {
                    NAWA_LOGW("mf: ReadSample failed 0x%08x（设备可能被其它程序占用，或驱动还没放开）",
                              static_cast<unsigned>(hResult));
                    m_bErrorReported = true;
                }
                if (false == m_bFailPending) {
                    m_bFailPending = true;
                    m_tpFirstFail = std::chrono::steady_clock::now();
                }
                // 起流失败（0xc00d3704 等）不会自己恢复：等一会儿仍读不到样本就重开设备
                if (true == tryReopen()) {
                    break;
                }
                break;
            }
            m_bFailPending = false;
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

            // 逐行拷贝或 NV12 转换
            szDstStride = static_cast<size_t>(m_s32Width) * 4;
            szSrcStride = (0 < m_s32Stride) ? static_cast<size_t>(m_s32Stride)
                                            : static_cast<size_t>(-m_s32Stride);
            if (ESourceFormat::NAWA_SRC_NV12 == m_enSourceFormat) {
                // NV12 缓冲 = Y 平面(stride*高) + UV 平面(stride*高/2)
                szPlaneY = szSrcStride * static_cast<size_t>(m_s32Height);
                if (u32CurLen < szPlaneY + szPlaneY / 2) {
                    if (false == m_bErrorReported) {
                        NAWA_LOGW("mf: short NV12 buffer (%u < %zu)", static_cast<unsigned>(u32CurLen),
                                  szPlaneY + szPlaneY / 2);
                        m_bErrorReported = true;
                    }
                    spRet.reset();  // 归还槽位
                } else {
                    std::chrono::steady_clock::time_point tpConv = std::chrono::steady_clock::now();
                    nv12ToBgra(pData, szSrcStride, spRet->m_spBuffer->getPtr(), szDstStride,
                               m_s32Width, m_s32Height, m_bBt709);
                    if (20 > m_u64FrameId) {
                        NAWA_LOGD("mf: nv12->bgra %.2f ms", getElapsedMs(tpConv));
                    }
                }
            } else {
                // RGB32：逐行拷贝，兼容负 stride（自底向上）
                szRowBytes = std::min(szDstStride, szSrcStride);
                szRows = static_cast<size_t>(m_s32Height);
                for (szY = 0; szY < szRows; ++szY) {
                    szSy = (0 < m_s32Stride) ? szY : (szRows - 1 - szY);
                    pSrcRow = pData + szSy * szSrcStride;
                    pDstRow = spRet->m_spBuffer->getPtr() + szY * szDstStride;
                    szAvail = (u32CurLen > szSy * szSrcStride) ? (u32CurLen - szSy * szSrcStride) : 0;
                    std::memcpy(pDstRow, pSrcRow, std::min(szRowBytes, szAvail));
                }
            }
            spMediaBuffer->Unlock();

            if (nullptr == spRet.get()) {
                break;  // 本帧转换失败（缓冲不足），已归还槽位
            }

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
     * @fn tryReopen
     * @brief 长时间读不到样本时重开设备
     * @return true 已重开
     * @details 典型场景：上一个进程刚退出、驱动还没放开设备，或别的程序短暂占用摄像头。
     *          这类失败（0xc00d3704）不会自己好，只能重开一次。
     */
    bool tryReopen() {
        bool bRet = false;
        std::string sErr;

        do {
            if (true == m_bFileMode || false == m_bHasOpenCfg) {
                break;
            }
            if (getElapsedMs(m_tpFirstFail) < static_cast<double>(kReopenAfterFailMs)) {
                break;
            }
            NAWA_LOGW("mf: 连续 %d ms 读不到样本，重开设备", kReopenAfterFailMs);
            m_tpFirstFail = std::chrono::steady_clock::now();
            if (false == open(m_stOpenCfg, sErr)) {
                NAWA_LOGW("mf: reopen failed: %s", sErr.c_str());
                break;
            }
            NAWA_LOGI("mf: device reopened");
            bRet = true;
        } while (0);

        return bRet;
    }

    /**
     * @fn waitDeviceSettle
     * @brief 若刚释放过设备，补齐驱动停流所需时间
     * @return 无
     */
    void waitDeviceSettle() {
        int32_t s32RemainMs = 0;

        if (false == m_bDeviceClosed) {
            return;
        }
        s32RemainMs = kDeviceSettleMs - static_cast<int32_t>(getElapsedMs(m_tpDeviceClosed));
        if (0 < s32RemainMs) {
            NAWA_LOGI("mf: wait device settle %d ms", s32RemainMs);
            std::this_thread::sleep_for(std::chrono::milliseconds(s32RemainMs));
        }
        m_bDeviceClosed = false;
        return;
    }

    /**
     * @fn close
     * @brief 关闭数据源并释放 Media Foundation 引用
     * @return 无
     */
    void close() override {
        bool bHadSource = (nullptr != m_spSource.Get());

        m_spReader.Reset();
        if (true == bHadSource) {
            // 先停流再 Shutdown，让驱动尽早开始释放设备
            m_spSource->Stop();
            m_spSource->Shutdown();
        }
        m_spSource.Reset();
        m_upPool.reset();
        if (true == m_bMfStarted) {
            mfRelease();
            m_bMfStarted = false;
        }
        if (true == bHadSource) {
            m_tpDeviceClosed = std::chrono::steady_clock::now();
            m_bDeviceClosed = true;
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

    /**
     * @fn getNativeModes
     * @brief 获取相机原生支持的分辨率列表
     * @return 分辨率列表
     */
    const std::vector<std::pair<int32_t, int32_t>>& getNativeModes() const override {
        return m_vecNativeModes;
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
        auto errorCode = [](HRESULT hr) {
            char code[32]{};
            std::snprintf(code, sizeof(code), " (HRESULT 0x%08lX)", static_cast<unsigned long>(hr));
            return std::string(code);
        };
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

            HRESULT hr = MFEnumDeviceSources(spAttrs.Get(), &ppDevices, &u32Count);
            if (FAILED(hr)) {
                sErr = "camera enumeration failed" + errorCode(hr);
                break;
            }
            if (0 == u32Count || nullptr == ppDevices) {
                sErr = "no video capture devices found";
                break;
            }
            if (s32Index < 0 || static_cast<UINT32>(s32Index) >= u32Count) {
                sErr = "invalid camera index " + std::to_string(s32Index) + " (found " +
                       std::to_string(u32Count) + ")";
                break;
            }
            hr = ppDevices[s32Index]->ActivateObject(IID_PPV_ARGS(m_spSource.ReleaseAndGetAddressOf()));
            if (FAILED(hr)) {
                sErr = "failed to activate camera index " + std::to_string(s32Index) + errorCode(hr);
                if (E_ACCESSDENIED == hr) {
                    sErr += ": access denied. Check Windows camera permissions for desktop apps "
                            "(ms-settings:privacy-webcam) and application restrictions.";
                }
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
     * @brief 创建 SourceReader 并协商输出格式（原生 NV12 优先）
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
        GUID stSubtype = GUID_NULL;
        std::string sSizes;
        int32_t s32NativeCount = 0;
        UINT32 u32NativeWidth = 0;
        UINT32 u32NativeHeight = 0;
        UINT32 u32Matrix = 0;
        size_t szIdx = 0;
        size_t szChosen = kInvalidIndex;
        size_t szFirstNv12 = kInvalidIndex;
        size_t szNv12Matched = kInvalidIndex;
        bool bWantSize = false;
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

            // 采集统一走设备原生格式（本机为 NV12），不再请求 RGB32。
            // 原因：RGB32 需要 MF 插入 Video Processor MFT；原生类型直接匹配几乎零耗时，
            // YUV→BGRA 由 nv12ToBgra 在 readNext 里完成（SSE2，1080p 约 3 ms）。
            s32NativeCount = collectNativeTypes(vecNativeTypes);
            bWantSize = (0 < stCfg.m_s32Width && 0 < stCfg.m_s32Height);
            stWantSize = std::make_pair(bWantSize ? static_cast<uint32_t>(stCfg.m_s32Width) : 0U,
                                        bWantSize ? static_cast<uint32_t>(stCfg.m_s32Height) : 0U);
            if (0 < s32NativeCount) {
                // 去重后打印原生尺寸清单，便于排查「请求尺寸是否被设备支持」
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

                // 优先选「原生 NV12 + 请求尺寸」，否则退而选第一个原生 NV12；
                // 同时记录 NV12 支持的尺寸清单，供调试台下拉框使用
                m_vecNativeModes.clear();
                for (szIdx = 0; szIdx < vecNativeTypes.size(); ++szIdx) {
                    stSubtype = GUID_NULL;
                    u32NativeWidth = 0;
                    u32NativeHeight = 0;
                    vecNativeTypes[szIdx]->GetGUID(MF_MT_SUBTYPE, &stSubtype);
                    MFGetAttributeSize(vecNativeTypes[szIdx].Get(), MF_MT_FRAME_SIZE,
                                       &u32NativeWidth, &u32NativeHeight);
                    if (FALSE == IsEqualGUID(stSubtype, MFVideoFormat_NV12)) {
                        continue;
                    }
                    if (kInvalidIndex == szFirstNv12) {
                        szFirstNv12 = szIdx;
                    }
                    bDuplicated = false;
                    for (const auto& stExist : m_vecNativeModes) {
                        if (stExist.first == static_cast<int32_t>(u32NativeWidth) &&
                            stExist.second == static_cast<int32_t>(u32NativeHeight)) {
                            bDuplicated = true;
                            break;
                        }
                    }
                    if (false == bDuplicated) {
                        m_vecNativeModes.push_back(std::make_pair(
                            static_cast<int32_t>(u32NativeWidth),
                            static_cast<int32_t>(u32NativeHeight)));
                    }
                    if (true == bWantSize && kInvalidIndex == szNv12Matched &&
                        stWantSize.first == u32NativeWidth &&
                        stWantSize.second == u32NativeHeight) {
                        szNv12Matched = szIdx;
                    }
                }
                szChosen = (kInvalidIndex != szNv12Matched) ? szNv12Matched : szFirstNv12;
            }

            tpMark = std::chrono::steady_clock::now();
            if (kInvalidIndex != szChosen) {
                hResult = m_spReader->SetCurrentMediaType(u32Stream, nullptr,
                                                          vecNativeTypes[szChosen].Get());
                NAWA_LOGD("mf: SetCurrentMediaType(native NV12[%zu]) hr=0x%08x %.0f ms", szChosen,
                          static_cast<unsigned>(hResult), getElapsedMs(tpMark));
            }
            if (kInvalidIndex == szChosen || FAILED(hResult)) {
                // 兜底：设备没有可用的原生 NV12（例如只有 MJPG 需要解码器）时退回 RGB32，
                // 此时会经过 Video Processor，切源可靠性下降但至少能出流
                tpMark = std::chrono::steady_clock::now();
                hResult = setUpMediaType(false);
                NAWA_LOGD("mf: SetCurrentMediaType(rgb32 fallback) hr=0x%08x %.0f ms",
                          static_cast<unsigned>(hResult), getElapsedMs(tpMark));
            }
            if (FAILED(hResult)) {
                sErr = "cannot set media type: 0x" + std::to_string(static_cast<unsigned>(hResult));
                break;
            }
            // 改过媒体类型后必须 Flush，丢弃旧格式的待决样本并清掉 STREAMTICK 状态
            m_spReader->Flush(u32Stream);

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
            stSubtype = GUID_NULL;
            spCurrentType->GetGUID(MF_MT_SUBTYPE, &stSubtype);
            m_enSourceFormat = (FALSE != IsEqualGUID(stSubtype, MFVideoFormat_NV12))
                                   ? ESourceFormat::NAWA_SRC_NV12
                                   : ESourceFormat::NAWA_SRC_RGB32;
            u32Matrix = MFVideoTransferMatrix_BT601;
            if (SUCCEEDED(spCurrentType->GetUINT32(MF_MT_YUV_MATRIX, &u32Matrix))) {
                m_bBt709 = (MFVideoTransferMatrix_BT709 == u32Matrix);
            } else {
                m_bBt709 = (720 <= m_s32Height);  // 无标注时按惯例：HD 用 BT.709
            }
            if (true == bWantSize &&
                (m_s32Width != stCfg.m_s32Width || m_s32Height != stCfg.m_s32Height)) {
                NAWA_LOGW("mf: capture size is %dx%d (requested %dx%d, device has %zu mode(s)); "
                          "use preview.width/height to downscale",
                          m_s32Width, m_s32Height, stCfg.m_s32Width, stCfg.m_s32Height,
                          vecNativeSizes.size());
            }
            if (ESourceFormat::NAWA_SRC_NV12 == m_enSourceFormat) {
                m_s32Stride = SUCCEEDED(spCurrentType->GetUINT32(MF_MT_DEFAULT_STRIDE,
                                                                 &u32StrideAttr)) &&
                                     0 != u32StrideAttr
                                  ? static_cast<int32_t>(u32StrideAttr)
                                  : static_cast<int32_t>(u32Width);
            } else {
                m_s32Stride = SUCCEEDED(spCurrentType->GetUINT32(MF_MT_DEFAULT_STRIDE,
                                                                 &u32StrideAttr)) &&
                                     0 != u32StrideAttr
                                  ? static_cast<int32_t>(u32StrideAttr)
                                  : static_cast<int32_t>(u32Width * 4);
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
    bool m_bFailPending = false;                                      ///< 正在连续读不到样本
    bool m_bHasOpenCfg = false;                                       ///< m_stOpenCfg 有效（重开用）
    SourceConfig m_stOpenCfg;                                         ///< 上次成功打开时的配置
    std::chrono::steady_clock::time_point m_tpFirstFail{};            ///< 本轮首次读失败的时刻
    int32_t m_s32Width = 0;
    int32_t m_s32Height = 0;
    int32_t m_s32Stride = 0;
    int32_t m_s32Index = -1;
    uint64_t m_u64FrameId = 0;
    TimePoint m_tpLastPoolWarn{};
    std::vector<std::pair<int32_t, int32_t>> m_vecNativeModes;
    std::chrono::steady_clock::time_point m_tpDeviceClosed{};
    bool m_bDeviceClosed = false;
    ESourceFormat m_enSourceFormat = ESourceFormat::NAWA_SRC_RGB32;
    bool m_bBt709 = true;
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
 * @fn getNativeModes
 * @brief 获取设备原生支持的分辨率列表（默认空）
 * @return 分辨率列表
 */
const std::vector<std::pair<int32_t, int32_t>>& IFrameSource::getNativeModes() const {
    static const std::vector<std::pair<int32_t, int32_t>> s_vecEmpty;

    return s_vecEmpty;
}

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
