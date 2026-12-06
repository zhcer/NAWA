/**
 * @file rtp_sink.h
 * @brief RTP/H.264 推流与 SDP 生成
 * @date 2026-12-06
 * @details 编码器尺寸在 open 时固定，尺寸不符的帧必须丢弃
 */
// [AI-BEGIN]
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "nawa/config/config.h"
#include "nawa/preview/h264_encoder.h"
#include "nawa/preview/preview_hub.h"

namespace nawa {

// RTP/H.264 推流（RFC 6184 打包，UDP 单播）。
class RtpSink {
public:
    /**
     * @fn RtpSink
     * @brief 构造 RTP 推流
     * @param[in] spHub 预览中枢
     * @param[in] stCfg 预览配置
     * @return 无
     */
    RtpSink(std::shared_ptr<PreviewHub> spHub, const PreviewConfig& stCfg);

    /**
     * @fn ~RtpSink
     * @brief 析构函数
     * @return 无
     */
    ~RtpSink();

    /**
     * @fn start
     * @brief 启动编码与 RTP 发送
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool start(std::string& sErr);

    /**
     * @fn stop
     * @brief 停止推流
     * @return 无
     */
    void stop();

private:
    /**
     * @fn loop
     * @brief 编码 + 打包发送线程
     * @return 无
     */
    void loop();

    /**
     * @fn sendFrame
     * @brief 把一帧 Annex-B 码流打包成 RTP 并发送
     * @param[in] stFrame H.264 帧
     * @return 无
     */
    void sendFrame(const H264Frame& stFrame);

    /**
     * @fn sendNal
     * @brief 发送单个 NAL（必要时 FU-A 分片）
     * @param[in] pNal NAL 数据
     * @param[in] szLen NAL 长度
     * @param[in] u32Ts RTP 时间戳
     * @param[in] bLast 是否为该帧最后一个 NAL
     * @return 无
     */
    void sendNal(const uint8_t* pNal, size_t szLen, uint32_t u32Ts, bool bLast);

    /**
     * @fn writeSdp
     * @brief 写出 SDP 文件（含 sprop-parameter-sets）
     * @return 无
     */
    void writeSdp();

    /**
     * @fn base64
     * @brief 标准 base64 编码
     * @param[in] pData 数据
     * @param[in] szLen 长度
     * @return 编码字符串
     */
    static std::string base64(const uint8_t* pData, size_t szLen);

    std::shared_ptr<PreviewHub> m_spHub;
    PreviewConfig m_stCfg;
    std::unique_ptr<MfH264Encoder> m_upEncoder;
    std::thread m_thLoop;
    std::atomic<bool> m_bStop{false};
    std::atomic<bool> m_bRunning{false};
    uintptr_t m_uSocket = static_cast<uintptr_t>(-1);
    uint32_t m_u32Ssrc = 0;
    uint16_t m_u16Seq = 0;
    uint32_t m_u32Timestamp = 0;
    uint32_t m_u32Fps = 30;
    int64_t m_s64FrameIndex = 0;
    std::vector<uint8_t> m_vecSps;
    std::vector<uint8_t> m_vecPps;
    bool m_bSpsInSdp = false;
    std::atomic<uint64_t> m_u64Packets{0};
    std::atomic<uint64_t> m_u64Frames{0};
    std::atomic<uint64_t> m_u64Dropped{0};
};

}  // namespace nawa
// [AI-END]
