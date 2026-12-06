/**
 * @file config.h
 * @brief 全局配置 schema 与加载/序列化接口
 * @date 2026-12-06
 * @details 合并顺序：内置默认值 -> 配置文件 -> 环境变量 -> 命令行
 */
// [AI-BEGIN]
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "nawa/sched/thread_pool.h"

namespace nawa {

// ---------------------------------------------------------------------------
// 配置层：全局唯一配置。合并顺序（后者覆盖前者）：
//   内置默认值 -> 配置文件 -> 环境变量 -> 命令行
// ---------------------------------------------------------------------------

struct AudioConfig {
    bool m_bEnabled = false;  // TODO(audio): 预留字段，当前加载时强制关闭
};

struct SourceConfig {
    std::string m_sType = "camera";  // camera | file | rtsp
    int32_t m_s32Index = 0;
    std::string m_sUri;
    int32_t m_s32Width = 1280;
    int32_t m_s32Height = 720;
    int32_t m_s32Fps = 30;
    AudioConfig m_stAudio;
};

struct PreprocessConfig {
    int32_t m_s32InputWidth = 640;
    int32_t m_s32InputHeight = 640;
    int32_t m_s32PadValue = 114;
};

struct ModelConfig {
    std::string m_sName;
    std::string m_sPath;
    int32_t m_s32InputWidth = 640;
    int32_t m_s32InputHeight = 640;
    std::string m_sOutputLayout = "v8";  // v8 | end2end
    std::string m_sLabelFile;
};

struct DeviceConfig {
    int32_t m_s32GpuId = 0;
    int32_t m_s32MaxInflightPerGpu = 1;
};

struct StageConfig {
    std::string m_sId;
    std::string m_sType;  // yolo_detect | report
    std::vector<std::string> m_vecInputs;
    std::string m_sModel;
    std::string m_sBackend = "onnxruntime";
    std::string m_sDevice = "gpu";  // gpu | cpu
    float m_f32Conf = 0.25f;
    float m_f32Iou = 0.45f;
    int32_t m_s32MaxDet = 300;
    int32_t m_s32EveryNFrames = 1;
};

struct PipelineConfig {
    std::vector<StageConfig> m_vecStages;
};

struct HttpReportConfig {
    std::string m_sUrl;
    int32_t m_s32BatchMax = 16;
    int32_t m_s32FlushIntervalMs = 100;
    int32_t m_s32ConnectTimeoutMs = 500;
    int32_t m_s32TotalTimeoutMs = 2000;
    int32_t m_s32MaxRetries = 3;
    int32_t m_s32RetryBackoffMs = 200;
    int32_t m_s32QueueCapacity = 256;
    std::string m_sDropPolicy = "drop_oldest";  // drop_oldest | block
    std::string m_sAuthBearer;
    std::string m_sFallbackFile;
};

struct ReportConfig {
    std::string m_sType = "http";  // http | stdout
    HttpReportConfig m_stHttp;
};

struct LoggingConfig {
    std::string m_sLevel = "info";
    bool m_bFileEnabled = true;        // 是否落盘
    std::string m_sFileDir = "../logs";  // 相对路径按配置文件所在目录展开
    int32_t m_s32BufferLines = 2000;   // 内存环形缓冲行数（供网页实时日志）
};

// 预览/推流层配置（旁路，不影响主流水线）
struct PreviewConfig {
    bool m_bEnabled = false;
    int32_t m_s32Width = 0;   // 0 = 跟随采集分辨率
    int32_t m_s32Height = 0;
    int32_t m_s32Fps = 30;    // 编码节流上限
    bool m_bOverlay = true;   // 叠加检测框
    int32_t m_s32JpegQuality = 70;
    int32_t m_s32HttpPort = 8081;
    bool m_bRtpEnabled = false;
    std::string m_sRtpHost = "127.0.0.1";
    int32_t m_s32RtpPort = 5004;
    std::string m_sRtpSdpFile;
    int32_t m_s32RtpBitrateKbps = 4000;
    int32_t m_s32RtpGopFrames = 60;
    bool m_bWebRtcEnabled = false;
    int32_t m_s32WebRtcPort = 8082;
    std::string m_sStun = "stun:stun.l.google.com:19302";
    int32_t m_s32WebRtcBitrateKbps = 3000;
};

struct AppConfig {
    SourceConfig m_stSource;
    PreprocessConfig m_stPreprocess;
    DeviceConfig m_stDevice;
    SchedulerConfig m_stScheduler;
    PipelineConfig m_stPipeline;
    std::vector<ModelConfig> m_vecModels;
    ReportConfig m_stReport;
    PreviewConfig m_stPreview;
    LoggingConfig m_stLogging;

    /**
     * @fn findModel
     * @brief 按名称查找模型配置
     * @param[in] sName 模型名
     * @return 命中返回配置指针，否则返回 nullptr
     */
    const ModelConfig* findModel(const std::string& sName) const;
};

/**
 * @fn loadConfig
 * @brief 加载配置：先取默认值，再叠加 JSON 文件与环境变量覆盖
 * @param[in] sPath 配置文件路径
 * @param[out] stOut 输出配置
 * @param[out] sErr 错误或警告信息
 * @return true 成功
 */
bool loadConfig(const std::string& sPath, AppConfig& stOut, std::string& sErr);

/**
 * @fn configToJson
 * @brief 序列化生效配置（用于启动快照日志）
 * @param[in] stCfg 配置对象
 * @return JSON 字符串
 */
std::string configToJson(const AppConfig& stCfg);

}  // namespace nawa
// [AI-END]
