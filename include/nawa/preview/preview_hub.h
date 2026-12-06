/**
 * @file preview_hub.h
 * @brief 预览分发中枢：只保留最新快照的信箱与订阅计数
 * @date 2026-12-06
 * @details 无订阅者时不缩放、不拷贝，零开销
 */
// [AI-BEGIN]
#pragma once

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "nawa/common/result.h"
#include "nawa/common/types.h"
#include "nawa/config/config.h"

namespace nawa {

// 预览快照：与帧池解耦的独立缓冲（BGR24），避免长时间占用采集槽位。
struct PreviewSnapshot {
    std::vector<uint8_t> m_vecBgr;
    int32_t m_s32Width = 0;
    int32_t m_s32Height = 0;
    int32_t m_s32Stride = 0;
    uint64_t m_u64Seq = 0;
    int64_t m_s64TsNs = 0;
    std::vector<Detection> m_vecDetections;
};

using PreviewSnapshotPtr = std::shared_ptr<PreviewSnapshot>;

// 预览分发中枢：采集侧 publish，推流侧 waitSnapshot。
// 无订阅者时不缩放、不拷贝，仅一次计数判断。
class PreviewHub {
public:
    /**
     * @fn PreviewHub
     * @brief 构造预览中枢
     * @param[in] stCfg 预览配置
     * @return 无
     */
    explicit PreviewHub(const PreviewConfig& stCfg);

    /**
     * @fn publish
     * @brief 发布一帧（缩放 + 叠加框），非阻塞
     * @param[in] stSrc 源图像视图
     * @param[in] vecDets 当前帧检测结果（原图坐标）
     * @return 无
     */
    void publish(const ImageView& stSrc, const std::vector<Detection>& vecDets);

    /**
     * @fn waitSnapshot
     * @brief 等待比 u64LastSeq 更新的快照
     * @param[inout] u64LastSeq 已收到的最大序号
     * @param[in] s32TimeoutMs 超时毫秒
     * @return 快照指针；超时或停止返回 nullptr
     */
    PreviewSnapshotPtr waitSnapshot(uint64_t& u64LastSeq, int32_t s32TimeoutMs);

    /**
     * @fn addSubscriber
     * @brief 订阅者 +1
     * @return 无
     */
    void addSubscriber();

    /**
     * @fn removeSubscriber
     * @brief 订阅者 -1
     * @return 无
     */
    void removeSubscriber();

    /**
     * @fn getSubscriberCount
     * @brief 获取当前订阅者数量
     * @return 订阅者数量
     */
    size_t getSubscriberCount() const;

    /**
     * @fn hasSubscribers
     * @brief 是否有订阅者
     * @return true 有
     */
    bool hasSubscribers() const;

    /**
     * @fn getConfig
     * @brief 获取预览配置
     * @return 配置引用
     */
    const PreviewConfig& getConfig() const;

    /**
     * @fn updateConfig
     * @brief 热更新预览参数（缩放尺寸、节流帧率、是否叠加框）
     * @param[in] stCfg 新配置，下一个发布周期生效
     * @return 无
     */
    void updateConfig(const PreviewConfig& stCfg);

    /**
     * @fn stop
     * @brief 停止分发并唤醒等待者
     * @return 无
     */
    void stop();

private:
    PreviewConfig m_stCfg;
    mutable std::mutex m_mu;
    std::condition_variable m_cv;
    PreviewSnapshotPtr m_spLatest;
    size_t m_szSubscribers = 0;
    bool m_bStop = false;
    int64_t m_s64LastPublishNs = 0;
    uint64_t m_u64Seq = 0;
};

}  // namespace nawa
// [AI-END]
