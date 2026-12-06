/**
 * @file mjpeg_sink.h
 * @brief MJPEG 与单帧快照的 HTTP 输出，并暴露路由注册钩子
 * @date 2026-12-06
 */
// [AI-BEGIN]
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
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

// MJPEG 输出计数快照（供调试台采集）
struct MjpegStats {
    size_t m_szSubscribers = 0;
    uint64_t m_u64Encoded = 0;
    uint64_t m_u64Failures = 0;
    size_t m_szLastJpegBytes = 0;
};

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

    /**
     * @fn setRouteRegistrar
     * @brief 注入额外路由注册回调（调试台 API 复用同一 HTTP 端口），必须在 start 前调用
     * @param[in] fnRegistrar 回调，参数为内部 HTTP 服务器
     * @return 无
     */
    void setRouteRegistrar(std::function<void(httplib::Server&)> fnRegistrar);

    /**
     * @fn updateConfig
     * @brief 热更新编码参数（JPEG 质量等）
     * @param[in] stCfg 新配置
     * @return 无
     */
    void updateConfig(const PreviewConfig& stCfg);

    /**
     * @fn getStats
     * @brief 获取 MJPEG 计数快照
     * @return 计数快照
     */
    MjpegStats getStats() const;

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

    /**
     * @fn getJpegQuality
     * @brief 读取当前 JPEG 质量
     * @return 质量值
     */
    int32_t getJpegQuality() const;

    std::shared_ptr<PreviewHub> m_spHub;
    PreviewConfig m_stCfg;
    mutable std::mutex m_muCfg;
    std::function<void(httplib::Server&)> m_fnRegistrar;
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
    std::atomic<size_t> m_szLastJpegBytes{0};
};

}  // namespace nawa
// [AI-END]
