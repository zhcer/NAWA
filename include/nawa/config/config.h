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
};

struct AppConfig {
    SourceConfig m_stSource;
    PreprocessConfig m_stPreprocess;
    DeviceConfig m_stDevice;
    SchedulerConfig m_stScheduler;
    PipelineConfig m_stPipeline;
    std::vector<ModelConfig> m_vecModels;
    ReportConfig m_stReport;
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
