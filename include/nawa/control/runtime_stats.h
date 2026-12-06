/**
 * @file runtime_stats.h
 * @brief 运行时统计快照：汇总各层计数、耗时与设备信息
 * @date 2026-12-06
 * @details 写入点在数据流线程，读取点在 HTTP 线程；统一由内部互斥量保护，避免撕裂读
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace nawa {

// 预览层计数快照（由 MjpegSink 提供原始值）
struct PreviewCounters {
    size_t m_szSubscribers = 0;
    uint64_t m_u64Encoded = 0;
    uint64_t m_u64Failures = 0;
    size_t m_szLastJpegBytes = 0;
};

/**
 * @class RuntimeStats
 * @brief 调试台读取的运行时统计聚合体
 */
class RuntimeStats {
public:
    /**
     * @fn onFrameCaptured
     * @brief 采集到一帧
     * @return 无
     */
    void onFrameCaptured();

    /**
     * @fn onFrameSubmitted
     * @brief 提交一帧到编排层
     * @return 无
     */
    void onFrameSubmitted();

    /**
     * @fn onFrameDropped
     * @brief 因背压丢弃一帧
     * @return 无
     */
    void onFrameDropped();

    /**
     * @fn onFrameCompleted
     * @brief 一帧处理完成
     * @return 无
     */
    void onFrameCompleted();

    /**
     * @fn setCompleted
     * @brief 同步已完成帧计数（以编排层为准）
     * @param[in] u64Count 已完成帧数
     * @return 无
     */
    void setCompleted(uint64_t u64Count);

    /**
     * @fn setBacklog
     * @brief 更新积压快照
     * @param[in] szInflight 在途帧数
     * @param[in] szQueueDepth 调度队列深度
     * @param[in] szPoolFree 帧池空闲槽位
     * @param[in] szPoolTotal 帧池槽位总数
     * @return 无
     */
    void setBacklog(size_t szInflight, size_t szQueueDepth, size_t szPoolFree, size_t szPoolTotal);

    /**
     * @fn setFps
     * @brief 更新每秒帧率
     * @param[in] d64Capture 采集帧率
     * @param[in] d64Submit 提交帧率
     * @return 无
     */
    void setFps(double d64Capture, double d64Submit);

    /**
     * @fn setFrameSize
     * @brief 更新当前图像尺寸
     * @param[in] s32Width 宽
     * @param[in] s32Height 高
     * @return 无
     */
    void setFrameSize(int32_t s32Width, int32_t s32Height);

    /**
     * @fn setDetectTiming
     * @brief 更新检测阶段耗时
     * @param[in] d64PreMs 预处理毫秒
     * @param[in] d64InferMs 推理毫秒
     * @param[in] d64PostMs 后处理毫秒
     * @return 无
     */
    void setDetectTiming(double d64PreMs, double d64InferMs, double d64PostMs);

    /**
     * @fn setDetections
     * @brief 更新当前帧检测统计
     * @param[in] szCount 检测框总数
     * @param[in] mapPerClass 按类别名计数
     * @return 无
     */
    void setDetections(size_t szCount, const std::map<std::string, int32_t>& mapPerClass);

    /**
     * @fn setSource
     * @brief 更新采集源信息
     * @param[in] sType 源类型
     * @param[in] s32Index 设备索引
     * @param[in] sName 流标识
     * @return 无
     */
    void setSource(const std::string& sType, int32_t s32Index, const std::string& sName);

    /**
     * @fn setSourceState
     * @brief 更新采集源状态
     * @param[in] sState ok | opening | error
     * @param[in] sError 错误信息
     * @return 无
     */
    void setSourceState(const std::string& sState, const std::string& sError);

    /**
     * @fn setSourceModes
     * @brief 更新采集设备支持的原生分辨率列表
     * @param[in] vecModes 分辨率列表，元素为 (宽, 高)
     * @return 无
     */
    void setSourceModes(const std::vector<std::pair<int32_t, int32_t>>& vecModes);

    /**
     * @fn setPreview
     * @brief 更新预览层计数
     * @param[in] stCounters 预览计数
     * @return 无
     */
    void setPreview(const PreviewCounters& stCounters);

    /**
     * @fn setReport
     * @brief 更新上报层类型
     * @param[in] sType 上报类型
     * @return 无
     */
    void setReport(const std::string& sType);

    /**
     * @fn setUptime
     * @brief 更新运行时长
     * @param[in] s64Seconds 秒数
     * @return 无
     */
    void setUptime(int64_t s64Seconds);

    /**
     * @fn getCounters
     * @brief 读取累计计数（供主循环计算帧率增量）
     * @param[out] u64Captured 采集帧数
     * @param[out] u64Submitted 提交帧数
     * @return 无
     */
    void getCounters(uint64_t& u64Captured, uint64_t& u64Submitted) const;

    /**
     * @fn toJson
     * @brief 序列化为调试台 JSON
     * @return JSON 字符串
     */
    std::string toJson() const;

private:
    mutable std::mutex m_mu;
    uint64_t m_u64Captured = 0;
    uint64_t m_u64Submitted = 0;
    uint64_t m_u64Completed = 0;
    uint64_t m_u64Dropped = 0;
    size_t m_szInflight = 0;
    size_t m_szQueueDepth = 0;
    size_t m_szPoolFree = 0;
    size_t m_szPoolTotal = 0;
    double m_d64FpsCapture = 0.0;
    double m_d64FpsSubmit = 0.0;
    int32_t m_s32Width = 0;
    int32_t m_s32Height = 0;
    double m_d64PreMs = 0.0;
    double m_d64InferMs = 0.0;
    double m_d64PostMs = 0.0;
    size_t m_szDetCount = 0;
    std::map<std::string, int32_t> m_mapPerClass;
    std::string m_sSourceType = "camera";
    int32_t m_s32SourceIndex = 0;
    std::string m_sSourceName;
    std::string m_sSourceState = "idle";
    std::string m_sSourceError;
    std::vector<std::pair<int32_t, int32_t>> m_vecSourceModes;
    PreviewCounters m_stPreview;
    std::string m_sReportType = "http";
    int64_t m_s64UptimeSec = 0;
};

}  // namespace nawa
