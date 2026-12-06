/**
 * @file types.cpp
 * @brief 公共类型辅助函数实现：时钟、状态名、Buffer 与 ImageView
 * @date 2026-12-06
 */
// [AI-BEGIN]
#include "nawa/common/types.h"

#include "nawa/common/result.h"

namespace nawa {

/**
 * @fn getArea
 * @brief 计算包围盒面积
 * @return 面积
 */
float BBox::getArea() const {
    float f32Ret = 0.f;

    f32Ret = (m_f32X2 - m_f32X1) * (m_f32Y2 - m_f32Y1);
    return f32Ret;
}

/**
 * @fn toNs
 * @brief 将单调时钟时间点转换为纳秒计数
 * @param[in] tpTime 输入时间点
 * @return 纳秒时间戳
 */
int64_t toNs(TimePoint tpTime) {
    int64_t s64Ret = 0;

    s64Ret = std::chrono::duration_cast<std::chrono::nanoseconds>(tpTime.time_since_epoch()).count();
    return s64Ret;
}

/**
 * @fn now
 * @brief 获取当前单调时钟时间点
 * @return 当前时间点
 */
TimePoint now() {
    TimePoint tpRet;

    tpRet = Clock::now();
    return tpRet;
}

/**
 * @fn getStatusName
 * @brief 获取状态枚举对应的字符串名称
 * @param[in] enStatus 状态枚举
 * @return 状态字符串
 */
const char* getStatusName(Status enStatus) {
    const char* pName = "unknown";

    switch (enStatus) {
        case Status::NAWA_STATUS_OK:
            pName = "ok";
            break;
        case Status::NAWA_STATUS_DEGRADED:
            pName = "degraded";
            break;
        case Status::NAWA_STATUS_ERROR:
            pName = "error";
            break;
        default:
            pName = "unknown";
            break;
    }
    return pName;
}

/**
 * @fn Buffer
 * @brief 按字节数分配缓冲
 * @param[in] szSize 字节数
 * @return 无
 */
Buffer::Buffer(size_t szSize) : m_vecData(szSize) { return; }

/**
 * @fn getPtr
 * @brief 获取可写数据指针
 * @return 数据指针
 */
uint8_t* Buffer::getPtr() {
    uint8_t* pRet = nullptr;

    pRet = m_vecData.data();
    return pRet;
}

/**
 * @fn getPtr
 * @brief 获取只读数据指针
 * @return 数据指针
 */
const uint8_t* Buffer::getPtr() const {
    const uint8_t* pRet = nullptr;

    pRet = m_vecData.data();
    return pRet;
}

/**
 * @fn getSize
 * @brief 获取缓冲字节数
 * @return 字节数
 */
size_t Buffer::getSize() const {
    size_t szRet = 0;

    szRet = m_vecData.size();
    return szRet;
}

/**
 * @fn isEmpty
 * @brief 判断视图是否为空
 * @return true 为空
 */
bool ImageView::isEmpty() const {
    bool bEmpty = true;

    if (m_pData != nullptr && 0 < m_s32Width && 0 < m_s32Height) {
        bEmpty = false;
    }
    return bEmpty;
}

/**
 * @fn getChannels
 * @brief 获取像素通道数
 * @return 通道数
 */
int32_t ImageView::getChannels() const {
    int32_t s32Channels = 0;

    switch (m_enFormat) {
        case PixelFormat::NAWA_PIXEL_FORMAT_BGR8:
        case PixelFormat::NAWA_PIXEL_FORMAT_RGB8:
            s32Channels = 3;
            break;
        case PixelFormat::NAWA_PIXEL_FORMAT_BGRA8:
            s32Channels = 4;
            break;
        case PixelFormat::NAWA_PIXEL_FORMAT_GRAY8:
        case PixelFormat::NAWA_PIXEL_FORMAT_NV12:
            s32Channels = 1;
            break;
        default:
            s32Channels = 0;
            break;
    }
    return s32Channels;
}

}  // namespace nawa
// [AI-END]
