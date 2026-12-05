// [AI-BEGIN]
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "nawa/config/config.h"
#include "nawa/preview/preview_hub.h"

namespace httplib {
class Server;
}  // namespace httplib

namespace nawa {

// MJPEG / 快照预览：HTTP multipart/x-mixed-replace + 单帧 JPEG。
class MjpegSink {
public:
    /**
     * @fn MjpegSink
     * @brief 构造 MJPEG 输出
     * @param[in] spHub 预览中枢
     * @param[in] stCfg 预览配置
     * @return 无
     */
    MjpegSink(std::shared_ptr<PreviewHub> spHub, const PreviewConfig& stCfg);

    /**
     * @fn ~MjpegSink
     * @brief 析构函数
     * @return 无
     */
    ~MjpegSink();

    /**
     * @fn start
     * @brief 启动编码线程与 HTTP 服务
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool start(std::string& sErr);

    /**
     * @fn stop
     * @brief 停止服务并回收线程
     * @return 无
     */
    void stop();

private:
    /**
     * @fn encodeLoop
     * @brief 编码线程：有订阅者时把最新快照编码为 JPEG
     * @return 无
     */
    void encodeLoop();

    /**
     * @fn waitJpeg
     * @brief 等待比 u64LastSeq 更新的 JPEG
     * @param[out] vecJpeg 输出 JPEG
     * @param[inout] u64LastSeq 已发送序号
     * @param[in] s32TimeoutMs 超时毫秒
     * @return true 拿到新图
     */
    bool waitJpeg(std::vector<uint8_t>& vecJpeg, uint64_t& u64LastSeq, int32_t s32TimeoutMs);

    std::shared_ptr<PreviewHub> m_spHub;
    PreviewConfig m_stCfg;
    std::unique_ptr<httplib::Server> m_upServer;
    std::thread m_thEncode;
    std::thread m_thServer;
    std::atomic<bool> m_bStop{false};
    std::atomic<bool> m_bRunning{false};
    std::mutex m_muJpeg;
    std::condition_variable m_cvJpeg;
    std::vector<uint8_t> m_vecLatestJpeg;
    uint64_t m_u64JpegSeq = 0;
    std::atomic<uint64_t> m_u64EncodeFailures{0};
    std::atomic<uint64_t> m_u64FramesEncoded{0};
};

}  // namespace nawa
// [AI-END]
