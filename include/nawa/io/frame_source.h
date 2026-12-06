/**
 * @file frame_source.h
 * @brief 图像输入层接口：打开/取帧/关闭与流标识
 * @date 2026-12-06
 */
// [AI-BEGIN]
#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "nawa/common/frame.h"
#include "nawa/config/config.h"

namespace nawa {

// 图像输入层：资源调度。实现负责设备采集与断流重连，
// 上层只看到 FrameHandle。
class IFrameSource {
public:
    /**
     * @fn ~IFrameSource
     * @brief 析构函数
     * @return 无
     */
    virtual ~IFrameSource() = default;

    /**
     * @fn open
     * @brief 打开图像源
     * @param[in] stCfg 数据源配置
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    virtual bool open(const SourceConfig& stCfg, std::string& sErr) = 0;

    /**
     * @fn readNext
     * @brief 读取下一帧
     * @return 帧句柄，无可用帧时返回 nullptr
     */
    virtual FrameHandle readNext() = 0;

    /**
     * @fn isEof
     * @brief 判断数据源是否已结束（文件源有效）
     * @return true 已结束
     */
    virtual bool isEof() const;

    /**
     * @fn close
     * @brief 关闭图像源
     * @return 无
     */
    virtual void close() = 0;

    /**
     * @fn getStreamId
     * @brief 获取流标识
     * @return 流标识字符串
     */
    virtual const std::string& getStreamId() const = 0;

    /**
     * @fn getFreeSlots
     * @brief 获取帧池空闲槽位数
     * @return 空闲槽位数
     */
    virtual size_t getFreeSlots() const;

    /**
     * @fn getSlotCount
     * @brief 获取帧池槽位总数
     * @return 槽位总数
     */
    virtual size_t getSlotCount() const;

    /**
     * @fn getNativeModes
     * @brief 获取设备原生支持的分辨率列表（供调试台下拉框）
     * @return 分辨率列表，元素为 (宽, 高)；未知时为空
     */
    virtual const std::vector<std::pair<int32_t, int32_t>>& getNativeModes() const;
};

/**
 * @fn createMediaFoundationSource
 * @brief 创建 Windows Media Foundation 图像源（无第三方依赖）
 * @return 图像源实例
 */
std::unique_ptr<IFrameSource> createMediaFoundationSource();

}  // namespace nawa
// [AI-END]
