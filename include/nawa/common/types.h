/**
 * @file types.h
 * @brief 公共基础类型：时钟、状态枚举、像素格式、Buffer 与 ImageView
 * @date 2026-12-06
 * @details ImageView 不拥有内存，核心组件不依赖 cv::Mat
 */
// [AI-BEGIN]
#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nawa {

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

/**
 * @fn toNs
 * @brief 将单调时钟时间点转换为纳秒计数
 * @param[in] tpTime 输入时间点
 * @return 纳秒时间戳
 */
int64_t toNs(TimePoint tpTime);

/**
 * @fn now
 * @brief 获取当前单调时钟时间点
 * @return 当前时间点
 */
TimePoint now();

enum class Status {
    NAWA_STATUS_OK = 0,
    NAWA_STATUS_DEGRADED = 1,
    NAWA_STATUS_ERROR = 2
};

enum class PixelFormat {
    NAWA_PIXEL_FORMAT_BGR8 = 0,
    NAWA_PIXEL_FORMAT_BGRA8 = 1,
    NAWA_PIXEL_FORMAT_RGB8 = 2,
    NAWA_PIXEL_FORMAT_GRAY8 = 3,
    NAWA_PIXEL_FORMAT_NV12 = 4
};

/**
 * @fn getStatusName
 * @brief 获取状态枚举对应的字符串名称
 * @param[in] enStatus 状态枚举
 * @return 状态字符串
 */
const char* getStatusName(Status enStatus);

// 拥有内存的字节缓冲，帧通过帧池获取其槽位
struct Buffer {
    std::vector<uint8_t> m_vecData;

    /**
     * @fn Buffer
     * @brief 默认构造函数
     * @return 无
     */
    Buffer() = default;

    /**
     * @fn Buffer
     * @brief 按字节数分配缓冲
     * @param[in] szSize 字节数
     * @return 无
     */
    explicit Buffer(size_t szSize);

    /**
     * @fn getPtr
     * @brief 获取可写数据指针
     * @return 数据指针
     */
    uint8_t* getPtr();

    /**
     * @fn getPtr
     * @brief 获取只读数据指针
     * @return 数据指针
     */
    const uint8_t* getPtr() const;

    /**
     * @fn getSize
     * @brief 获取缓冲字节数
     * @return 字节数
     */
    size_t getSize() const;
};

// 非拥有内存的图像视图，核心组件不依赖 cv::Mat
struct ImageView {
    uint8_t* m_pData = nullptr;
    int32_t m_s32Width = 0;
    int32_t m_s32Height = 0;
    int32_t m_s32Stride = 0;
    PixelFormat m_enFormat = PixelFormat::NAWA_PIXEL_FORMAT_BGR8;

    /**
     * @fn isEmpty
     * @brief 判断视图是否为空
     * @return true 为空
     */
    bool isEmpty() const;

    /**
     * @fn getChannels
     * @brief 获取像素通道数
     * @return 通道数
     */
    int32_t getChannels() const;
};

}  // namespace nawa
// [AI-END]
