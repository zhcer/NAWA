/**
 * @file video_devices.h
 * @brief 视频采集设备枚举：为调试台提供可选输入源列表
 * @date 2026-12-06
 * @details 枚举在调用线程完成，内部自行处理 COM 初始化，可安全地在 HTTP 工作线程调用
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nawa {

struct VideoDeviceInfo {
    int32_t m_s32Index = -1;
    std::string m_sName;
    std::string m_sSymbolicLink;
};

/**
 * @fn enumerateVideoDevices
 * @brief 枚举当前系统的视频采集设备
 * @param[out] vecOut 设备列表（按索引顺序）
 * @param[out] sErr 错误信息
 * @return true 成功（设备数为 0 也算成功）
 */
bool enumerateVideoDevices(std::vector<VideoDeviceInfo>& vecOut, std::string& sErr);

}  // namespace nawa
