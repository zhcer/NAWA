/**
 * @file h264_encoder.h
 * @brief Media Foundation H.264 编码器封装
 * @date 2026-12-06
 * @details MFT 为异步模型，必须用事件驱动 ProcessInput/ProcessOutput
 */
// [AI-BEGIN]
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nawa {

// 一帧 H.264 Annex-B 码流
struct H264Frame {
    std::vector<uint8_t> m_vecAnnexB;
    bool m_bKeyFrame = false;
    int64_t m_s64Timestamp = 0;  // 100ns 单位
};

// 基于 Media Foundation 的 H.264 编码器（系统自带，硬件加速优先）。
class MfH264Encoder {
public:
    /**
     * @fn MfH264Encoder
     * @brief 构造编码器
     * @return 无
     */
    MfH264Encoder();

    /**
     * @fn ~MfH264Encoder
     * @brief 析构函数
     * @return 无
     */
    ~MfH264Encoder();

    /**
     * @fn open
     * @brief 初始化编码器
     * @param[in] s32Width 宽（需为偶数）
     * @param[in] s32Height 高（需为偶数）
     * @param[in] s32Fps 帧率
     * @param[in] s32BitrateKbps 目标码率
     * @param[in] s32GopFrames GOP 长度
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool open(int32_t s32Width, int32_t s32Height, int32_t s32Fps, int32_t s32BitrateKbps,
              int32_t s32GopFrames, std::string& sErr);

    /**
     * @fn encode
     * @brief 编码一帧 BGR24 图像
     * @param[in] pBgr BGR 数据
     * @param[in] s32Stride 行字节数
     * @param[in] s64Timestamp 时间戳（100ns）
     * @param[out] stOut 输出码流（可能为空，表示编码器仍在缓冲）
     * @param[out] sErr 错误信息
     * @return true 调用成功（不代表一定有输出）
     */
    bool encode(const uint8_t* pBgr, int32_t s32Stride, int64_t s64Timestamp, H264Frame& stOut,
                std::string& sErr);

    /**
     * @fn close
     * @brief 关闭编码器
     * @return 无
     */
    void close();

    /**
     * @fn getWidth
     * @brief 获取编码宽度
     * @return 宽度
     */
    int32_t getWidth() const { return m_s32Width; }

    /**
     * @fn getHeight
     * @brief 获取编码高度
     * @return 高度
     */
    int32_t getHeight() const { return m_s32Height; }

    /**
     * @fn getCodecName
     * @brief 获取底层 MFT 名称（调试用）
     * @return 名称
     */
    const std::string& getCodecName() const { return m_sCodecName; }

private:
    struct Impl;
    std::unique_ptr<Impl> m_upImpl;
    int32_t m_s32Width = 0;
    int32_t m_s32Height = 0;
    std::string m_sCodecName;
};

}  // namespace nawa
// [AI-END]
