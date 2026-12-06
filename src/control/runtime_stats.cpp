/**
 * @file runtime_stats.cpp
 * @brief 运行时统计快照的实现：互斥保护写入与 JSON 序列化
 * @date 2026-12-06
 */
#include "nawa/control/runtime_stats.h"

#include "nlohmann/json.hpp"

namespace nawa {
namespace {

using Json = nlohmann::json;

/**
 * @fn round1
 * @brief 保留一位小数，便于调试台直接展示
 * @param[in] d64Value 输入值
 * @return 处理后数值
 */
double round1(double d64Value) {
    double d64Ret = 0.0;

    d64Ret = static_cast<double>(static_cast<int64_t>(d64Value * 10.0 + 0.5)) / 10.0;
    return d64Ret;
}

}  // namespace

/**
 * @fn onFrameCaptured
 * @brief 采集到一帧
 * @return 无
 */
void RuntimeStats::onFrameCaptured() {
    std::lock_guard<std::mutex> stLock(m_mu);

    ++m_u64Captured;
    return;
}

/**
 * @fn onFrameSubmitted
 * @brief 提交一帧到编排层
 * @return 无
 */
void RuntimeStats::onFrameSubmitted() {
    std::lock_guard<std::mutex> stLock(m_mu);

    ++m_u64Submitted;
    return;
}

/**
 * @fn onFrameDropped
 * @brief 因背压丢弃一帧
 * @return 无
 */
void RuntimeStats::onFrameDropped() {
    std::lock_guard<std::mutex> stLock(m_mu);

    ++m_u64Dropped;
    return;
}

/**
 * @fn onFrameCompleted
 * @brief 一帧处理完成
 * @return 无
 */
void RuntimeStats::onFrameCompleted() {
    std::lock_guard<std::mutex> stLock(m_mu);

    ++m_u64Completed;
    return;
}

/**
 * @fn setCompleted
 * @brief 同步已完成帧计数（以编排层为准）
 * @param[in] u64Count 已完成帧数
 * @return 无
 */
void RuntimeStats::setCompleted(uint64_t u64Count) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_u64Completed = u64Count;
    return;
}

/**
 * @fn setBacklog
 * @brief 更新积压快照
 * @param[in] szInflight 在途帧数
 * @param[in] szQueueDepth 调度队列深度
 * @param[in] szPoolFree 帧池空闲槽位
 * @param[in] szPoolTotal 帧池槽位总数
 * @return 无
 */
void RuntimeStats::setBacklog(size_t szInflight, size_t szQueueDepth, size_t szPoolFree,
                             size_t szPoolTotal) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_szInflight = szInflight;
    m_szQueueDepth = szQueueDepth;
    m_szPoolFree = szPoolFree;
    m_szPoolTotal = szPoolTotal;
    return;
}

/**
 * @fn setFps
 * @brief 更新每秒帧率
 * @param[in] d64Capture 采集帧率
 * @param[in] d64Submit 提交帧率
 * @return 无
 */
void RuntimeStats::setFps(double d64Capture, double d64Submit) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_d64FpsCapture = d64Capture;
    m_d64FpsSubmit = d64Submit;
    return;
}

/**
 * @fn setFrameSize
 * @brief 更新当前图像尺寸
 * @param[in] s32Width 宽
 * @param[in] s32Height 高
 * @return 无
 */
void RuntimeStats::setFrameSize(int32_t s32Width, int32_t s32Height) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_s32Width = s32Width;
    m_s32Height = s32Height;
    return;
}

/**
 * @fn setDetectTiming
 * @brief 更新检测阶段耗时
 * @param[in] d64PreMs 预处理毫秒
 * @param[in] d64InferMs 推理毫秒
 * @param[in] d64PostMs 后处理毫秒
 * @return 无
 */
void RuntimeStats::setDetectTiming(double d64PreMs, double d64InferMs, double d64PostMs) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_d64PreMs = d64PreMs;
    m_d64InferMs = d64InferMs;
    m_d64PostMs = d64PostMs;
    return;
}

/**
 * @fn setDetections
 * @brief 更新当前帧检测统计
 * @param[in] szCount 检测框总数
 * @param[in] mapPerClass 按类别名计数
 * @return 无
 */
void RuntimeStats::setDetections(size_t szCount, const std::map<std::string, int32_t>& mapPerClass) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_szDetCount = szCount;
    m_mapPerClass = mapPerClass;
    return;
}

/**
 * @fn setSource
 * @brief 更新采集源信息
 * @param[in] sType 源类型
 * @param[in] s32Index 设备索引
 * @param[in] sName 流标识
 * @return 无
 */
void RuntimeStats::setSource(const std::string& sType, int32_t s32Index, const std::string& sName) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_sSourceType = sType;
    m_s32SourceIndex = s32Index;
    m_sSourceName = sName;
    return;
}

/**
 * @fn setSourceState
 * @brief 更新采集源状态
 * @param[in] sState ok | opening | error
 * @param[in] sError 错误信息
 * @return 无
 */
void RuntimeStats::setSourceState(const std::string& sState, const std::string& sError) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_sSourceState = sState;
    m_sSourceError = sError;
    return;
}

/**
 * @fn setSourceModes
 * @brief 更新采集设备支持的原生分辨率列表
 * @param[in] vecModes 分辨率列表，元素为 (宽, 高)
 * @return 无
 */
void RuntimeStats::setSourceModes(const std::vector<std::pair<int32_t, int32_t>>& vecModes) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_vecSourceModes = vecModes;
    return;
}

/**
 * @fn setPreview
 * @brief 更新预览层计数
 * @param[in] stCounters 预览计数
 * @return 无
 */
void RuntimeStats::setPreview(const PreviewCounters& stCounters) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_stPreview = stCounters;
    return;
}

/**
 * @fn setReport
 * @brief 更新上报层类型
 * @param[in] sType 上报类型
 * @return 无
 */
void RuntimeStats::setReport(const std::string& sType) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_sReportType = sType;
    return;
}

/**
 * @fn setUptime
 * @brief 更新运行时长
 * @param[in] s64Seconds 秒数
 * @return 无
 */
void RuntimeStats::setUptime(int64_t s64Seconds) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_s64UptimeSec = s64Seconds;
    return;
}

/**
 * @fn getCounters
 * @brief 读取累计计数（供主循环计算帧率增量）
 * @param[out] u64Captured 采集帧数
 * @param[out] u64Submitted 提交帧数
 * @return 无
 */
void RuntimeStats::getCounters(uint64_t& u64Captured, uint64_t& u64Submitted) const {
    std::lock_guard<std::mutex> stLock(m_mu);

    u64Captured = m_u64Captured;
    u64Submitted = m_u64Submitted;
    return;
}

/**
 * @fn toJson
 * @brief 序列化为调试台 JSON
 * @return JSON 字符串
 */
std::string RuntimeStats::toJson() const {
    Json jRoot;
    Json jPerClass = Json::object();
    Json jModes = Json::array();
    std::string sRet;

    {
        std::lock_guard<std::mutex> stLock(m_mu);
        for (const auto& stPair : m_mapPerClass) {
            jPerClass[stPair.first] = stPair.second;
        }
        for (const auto& stMode : m_vecSourceModes) {
            jModes.push_back({stMode.first, stMode.second});
        }
        jRoot["uptime_s"] = m_s64UptimeSec;
        jRoot["fps"] = {{"capture", round1(m_d64FpsCapture)}, {"submit", round1(m_d64FpsSubmit)}};
        jRoot["frames"] = {{"captured", m_u64Captured},
                           {"submitted", m_u64Submitted},
                           {"completed", m_u64Completed},
                           {"dropped", m_u64Dropped}};
        jRoot["inflight"] = m_szInflight;
        jRoot["queue"] = {{"depth", m_szQueueDepth}};
        jRoot["pool"] = {{"free", m_szPoolFree}, {"slots", m_szPoolTotal}};
        jRoot["source"] = {{"state", m_sSourceState},
                           {"type", m_sSourceType},
                           {"index", m_s32SourceIndex},
                           {"name", m_sSourceName},
                           {"width", m_s32Width},
                           {"height", m_s32Height},
                           {"modes", jModes},
                           {"error", m_sSourceError}};
        jRoot["latency_ms"] = {{"pre", round1(m_d64PreMs)},
                               {"infer", round1(m_d64InferMs)},
                               {"post", round1(m_d64PostMs)},
                               {"e2e", round1(m_d64PreMs + m_d64InferMs + m_d64PostMs)}};
        jRoot["det"] = {{"count", m_szDetCount}, {"per_class", jPerClass}};
        jRoot["preview"] = {{"subscribers", m_stPreview.m_szSubscribers},
                            {"encoded", m_stPreview.m_u64Encoded},
                            {"failures", m_stPreview.m_u64Failures},
                            {"jpeg_bytes", m_stPreview.m_szLastJpegBytes}};
        jRoot["report"] = {{"type", m_sReportType}};
    }
    sRet = jRoot.dump();
    return sRet;
}

}  // namespace nawa
