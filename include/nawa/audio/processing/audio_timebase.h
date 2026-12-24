/**
 * @file audio_timebase.h
 * @brief 音频时间基：WASAPI 设备位置/QPC 到单调毫秒的映射、连续性/漂移统计与采集块元数据
 * @date 2026-12-20
 * @details QPC 是采集/回环/播放参考的共同时基；设备位置只用于断流与漂移判断，不替代 QPC 时间戳
 */
#pragma once

#include <cstdint>

namespace nawa {

/// 音频包标志位
enum EAudioPacketFlag : uint32_t {
    NAWA_AUDIO_FLAG_NONE = 0,
    NAWA_AUDIO_FLAG_SILENT = 1u << 0,
    NAWA_AUDIO_FLAG_TIMESTAMP_INVALID = 1u << 1,
    NAWA_AUDIO_FLAG_DISCONTINUITY = 1u << 2,
    NAWA_AUDIO_FLAG_DEVICE_ERROR = 1u << 3
};

/**
 * @struct AudioCaptureChunk
 * @brief 采集回调块元数据；m_pSamples 仅在回调期间有效
 */
struct AudioCaptureChunk {
    const float* m_pSamples = nullptr;
    int32_t m_s32Count = 0;
    int64_t m_s64StartFrame = 0;  ///< 设备流内的起始采样帧
    int64_t m_s64SteadyMs = 0;    ///< 首采样对应的单调毫秒
    uint32_t m_u32Flags = NAWA_AUDIO_FLAG_NONE;
    uint32_t m_u32Generation = 0;
};

/**
 * @struct AudioMappedPacket
 * @brief 一个 WASAPI 包映射后的时间/位置/标志
 */
struct AudioMappedPacket {
    int64_t m_s64StartFrame = 0;
    int64_t m_s64SteadyMs = 0;
    uint32_t m_u32Flags = NAWA_AUDIO_FLAG_NONE;
    double m_d64DriftMs = 0.0;  ///< 本包相对上一连续包的时钟漂移
};

/**
 * @class AudioPositionConverter
 * @brief 把 WASAPI 设备位置换算成连续的客户端采样帧位置
 * @details 仅用于麦克风等需要归一化的采集；依据相邻设备位置差与上一包交付帧数
 *          自动选择设备坐标（按混音率缩放）或客户端坐标，容忍取整 1 帧及首包 SRC 预热差。
 *          首次无歧义差值匹配后锁定坐标模式直到 configure/reset；
 *          位置回退、真实跳跃/丢包以及原始断流标志会触发重置。
 */
class AudioPositionConverter {
public:
    /**
     * @fn configure
     * @brief 设置客户端采样率与设备混音采样率
     * @param[in] s32ClientRate 客户端采样率
     * @param[in] s32DeviceRate 设备混音采样率
     * @return 无
     */
    void configure(int32_t s32ClientRate, int32_t s32DeviceRate);
    /**
     * @fn reset
     * @brief 重建转换状态；下一包按首包处理
     * @return 无
     */
    void reset();
    /**
     * @fn convert
     * @brief 转换单包设备位置
     * @param[in] u64DevicePosition GetBuffer 设备位置
     * @param[in] u32Frames 本包交付的客户端帧数
     * @param[in] u32Flags 已转换的 NAWA_AUDIO_FLAG_* 标志
     * @param[out] bReset 是否因首包/回退/跳跃/丢包/原始断流而重置
     * @return 连续的客户端起始帧位置
     */
    int64_t convert(uint64_t u64DevicePosition, uint32_t u32Frames, uint32_t u32Flags,
                    bool& bReset);
    /// 当前是否按设备坐标缩放
    bool usingDeviceCoordinates() const { return m_bUseDeviceScale; }

private:
    int64_t scalePosition(uint64_t u64DevicePosition) const;

    int32_t m_s32ClientRate = 16000;
    int32_t m_s32DeviceRate = 16000;
    bool m_bHasPrev = false;
    bool m_bPrevWasFirst = false;
    bool m_bModeLocked = false;
    bool m_bUseDeviceScale = true;
    uint64_t m_u64PrevDevicePos = 0;
    int64_t m_s64PrevOutStart = 0;
    uint32_t m_u32PrevFrames = 0;
};

/**
 * @class AudioDeviceTimeline
 * @brief 采集/回环共用时间轴：QPC 映射、首包/代次重建断流、设备位置缺口与漂移统计
 */
class AudioDeviceTimeline {
public:
    /**
     * @fn configure
     * @brief 设置采样率与 QPC 频率
     * @param[in] s32SampleRate 设备采样率
     * @param[in] u64QpcFrequency QPC 每秒计数
     * @return 无
     */
    void configure(int32_t s32SampleRate, uint64_t u64QpcFrequency);
    /**
     * @fn reset
     * @brief 重建时间轴（新流/新代次）；下一包带 DISCONTINUITY
     * @param[in] u32Generation 流代次
     * @return 无
     */
    void reset(uint32_t u32Generation);
    /**
     * @fn mapPacket
     * @brief 用设备位置/QPC/标志映射包起点
     * @param[in] u64DevicePosition GetBuffer 设备位置（首采样帧）
     * @param[in] u64QpcPosition GetBuffer QPC（首采样）
     * @param[in] s64NowQpc 当前 QPC
     * @param[in] s64NowSteadyMs 当前单调毫秒
     * @param[in] u32Flags 已转换为 NAWA_AUDIO_FLAG_* 的标志
     * @param[in] s32Frames 包采样数
     * @return 映射结果
     */
    AudioMappedPacket mapPacket(uint64_t u64DevicePosition, uint64_t u64QpcPosition,
                                int64_t s64NowQpc, int64_t s64NowSteadyMs, uint32_t u32Flags,
                                int32_t s32Frames);
    /// 当前流代次
    uint32_t generation() const { return m_u32Generation; }
    /// 累计断流次数
    uint64_t discontinuities() const { return m_u64Discontinuities; }
    /// 最近一次连续包漂移（毫秒）
    double driftMs() const { return m_d64DriftMs; }

private:
    int32_t m_s32SampleRate = 16000;
    uint64_t m_u64QpcFrequency = 10000000ULL;
    uint32_t m_u32Generation = 0;
    bool m_bFirst = true;
    bool m_bHasPrev = false;
    bool m_bPrevTimestampValid = false;
    uint64_t m_u64PrevDeviceEnd = 0;
    int64_t m_s64PrevDeviceStart = 0;
    int64_t m_s64PrevSteadyMs = 0;
    double m_d64DriftMs = 0.0;
    uint64_t m_u64Discontinuities = 0;
};

}  // namespace nawa
