/**
 * @file config.cpp
 * @brief 配置加载、环境变量覆盖、校验与序列化实现
 * @date 2026-12-06
 */
// [AI-BEGIN]
#include "nawa/config/config.h"

#include <cstdlib>
#include <fstream>
#include <sstream>

#include "nlohmann/json.hpp"

namespace nawa {
namespace {

using Json = nlohmann::json;

/**
 * @fn readValue
 * @brief 从 JSON 节点读取指定键的值，缺失或类型不符时保持默认值
 * @param[in] jNode JSON 节点
 * @param[in] pKey 键名
 * @param[out] tDst 目标变量
 * @return 无
 */
template <typename T>
void readValue(const Json& jNode, const char* pKey, T& tDst) {
    Json::const_iterator itNode = jNode.find(pKey);

    if (itNode != jNode.end() && false == itNode->is_null()) {
        try {
            tDst = itNode->get<T>();
        } catch (...) {
            // 类型不符时保留默认值
        }
    }
    return;
}

/**
 * @fn parseSource
 * @brief 解析数据源配置
 * @param[in] jNode JSON 节点
 * @param[out] stCfg 数据源配置
 * @return 无
 */
void parseSource(const Json& jNode, SourceConfig& stCfg) {
    Json jAudio;

    readValue(jNode, "type", stCfg.m_sType);
    readValue(jNode, "index", stCfg.m_s32Index);
    readValue(jNode, "uri", stCfg.m_sUri);
    readValue(jNode, "width", stCfg.m_s32Width);
    readValue(jNode, "height", stCfg.m_s32Height);
    readValue(jNode, "fps", stCfg.m_s32Fps);
    if (jNode.contains("audio")) {
        jAudio = jNode["audio"];
        readValue(jAudio, "enabled", stCfg.m_stAudio.m_bEnabled);
    }
    return;
}

/**
 * @fn parsePreprocess
 * @brief 解析预处理配置
 * @param[in] jNode JSON 节点
 * @param[out] stCfg 预处理配置
 * @return 无
 */
void parsePreprocess(const Json& jNode, PreprocessConfig& stCfg) {
    readValue(jNode, "input_width", stCfg.m_s32InputWidth);
    readValue(jNode, "input_height", stCfg.m_s32InputHeight);
    readValue(jNode, "pad_value", stCfg.m_s32PadValue);
    return;
}

/**
 * @fn parseScheduler
 * @brief 解析调度配置
 * @param[in] jNode JSON 节点
 * @param[out] stCfg 调度配置
 * @return 无
 */
void parseScheduler(const Json& jNode, SchedulerConfig& stCfg) {
    readValue(jNode, "cpu_threads", stCfg.m_s32CpuThreads);
    readValue(jNode, "io_threads", stCfg.m_s32IoThreads);
    readValue(jNode, "queue_capacity", stCfg.m_s32QueueCapacity);
    readValue(jNode, "drop_policy", stCfg.m_sDropPolicy);
    return;
}

/**
 * @fn parseStage
 * @brief 解析单个阶段配置
 * @param[in] jNode JSON 节点
 * @param[out] stCfg 阶段配置
 * @return 无
 */
void parseStage(const Json& jNode, StageConfig& stCfg) {
    readValue(jNode, "id", stCfg.m_sId);
    readValue(jNode, "type", stCfg.m_sType);
    readValue(jNode, "model", stCfg.m_sModel);
    readValue(jNode, "backend", stCfg.m_sBackend);
    readValue(jNode, "device", stCfg.m_sDevice);
    readValue(jNode, "conf", stCfg.m_f32Conf);
    readValue(jNode, "iou", stCfg.m_f32Iou);
    readValue(jNode, "max_det", stCfg.m_s32MaxDet);
    readValue(jNode, "every_n_frames", stCfg.m_s32EveryNFrames);
    if (jNode.contains("inputs")) {
        stCfg.m_vecInputs.clear();
        for (const auto& jItem : jNode["inputs"]) {
            stCfg.m_vecInputs.push_back(jItem.get<std::string>());
        }
    }
    return;
}

/**
 * @fn parseHttp
 * @brief 解析 HTTP 上报配置
 * @param[in] jNode JSON 节点
 * @param[out] stCfg HTTP 上报配置
 * @return 无
 */
void parseHttp(const Json& jNode, HttpReportConfig& stCfg) {
    readValue(jNode, "url", stCfg.m_sUrl);
    readValue(jNode, "batch_max", stCfg.m_s32BatchMax);
    readValue(jNode, "flush_interval_ms", stCfg.m_s32FlushIntervalMs);
    readValue(jNode, "connect_timeout_ms", stCfg.m_s32ConnectTimeoutMs);
    readValue(jNode, "total_timeout_ms", stCfg.m_s32TotalTimeoutMs);
    readValue(jNode, "max_retries", stCfg.m_s32MaxRetries);
    readValue(jNode, "retry_backoff_ms", stCfg.m_s32RetryBackoffMs);
    readValue(jNode, "queue_capacity", stCfg.m_s32QueueCapacity);
    readValue(jNode, "drop_policy", stCfg.m_sDropPolicy);
    readValue(jNode, "auth_bearer", stCfg.m_sAuthBearer);
    readValue(jNode, "fallback_file", stCfg.m_sFallbackFile);
    return;
}

/**
 * @fn parsePreview
 * @brief 解析预览/推流配置
 * @param[in] jNode JSON 节点
 * @param[out] stCfg 预览配置
 * @return 无
 */
void parsePreview(const Json& jNode, PreviewConfig& stCfg) {
    readValue(jNode, "enabled", stCfg.m_bEnabled);
    readValue(jNode, "width", stCfg.m_s32Width);
    readValue(jNode, "height", stCfg.m_s32Height);
    readValue(jNode, "fps", stCfg.m_s32Fps);
    readValue(jNode, "overlay", stCfg.m_bOverlay);
    readValue(jNode, "jpeg_quality", stCfg.m_s32JpegQuality);
    readValue(jNode, "http_port", stCfg.m_s32HttpPort);
    readValue(jNode, "rtp_enabled", stCfg.m_bRtpEnabled);
    readValue(jNode, "rtp_host", stCfg.m_sRtpHost);
    readValue(jNode, "rtp_port", stCfg.m_s32RtpPort);
    readValue(jNode, "rtp_sdp_file", stCfg.m_sRtpSdpFile);
    readValue(jNode, "rtp_bitrate_kbps", stCfg.m_s32RtpBitrateKbps);
    readValue(jNode, "rtp_gop_frames", stCfg.m_s32RtpGopFrames);
    readValue(jNode, "webrtc_enabled", stCfg.m_bWebRtcEnabled);
    readValue(jNode, "webrtc_port", stCfg.m_s32WebRtcPort);
    readValue(jNode, "webrtc_stun", stCfg.m_sStun);
    readValue(jNode, "webrtc_bitrate_kbps", stCfg.m_s32WebRtcBitrateKbps);
    return;
}

}  // namespace

/**
 * @fn findModel
 * @brief 按名称查找模型配置
 * @param[in] sName 模型名
 * @return 命中返回配置指针，否则返回 nullptr
 */
const ModelConfig* AppConfig::findModel(const std::string& sName) const {
    const ModelConfig* pRet = nullptr;

    for (const auto& stModel : m_vecModels) {
        if (stModel.m_sName == sName) {
            pRet = &stModel;
            break;
        }
    }
    return pRet;
}

/**
 * @fn loadConfig
 * @brief 加载配置：先取默认值，再叠加 JSON 文件与环境变量覆盖
 * @param[in] sPath 配置文件路径
 * @param[out] stOut 输出配置
 * @param[out] sErr 错误或警告信息
 * @return true 成功
 */
bool loadConfig(const std::string& sPath, AppConfig& stOut, std::string& sErr) {
    bool bRet = false;
    std::ifstream ifsFile;
    std::stringstream ssBuf;
    Json jRoot;
    Json jEmpty;
    const char* pEnv = nullptr;

    do {
        if (true == sPath.empty()) {
            bRet = true;
            break;
        }

        ifsFile.open(sPath);
        if (false == ifsFile.is_open()) {
            sErr = "config file not found: " + sPath;
            break;
        }
        ssBuf << ifsFile.rdbuf();
        ifsFile.close();

        try {
            jRoot = Json::parse(ssBuf.str());
        } catch (const std::exception& stEx) {
            sErr = std::string("config parse error: ") + stEx.what();
            break;
        }

        jEmpty = Json::object();
        parseSource(jRoot.value("source", jEmpty), stOut.m_stSource);
        parsePreprocess(jRoot.value("preprocess", jEmpty), stOut.m_stPreprocess);
        if (jRoot.contains("device")) {
            readValue(jRoot["device"], "gpu_id", stOut.m_stDevice.m_s32GpuId);
            readValue(jRoot["device"], "max_inflight_per_gpu", stOut.m_stDevice.m_s32MaxInflightPerGpu);
        }
        parseScheduler(jRoot.value("scheduler", jEmpty), stOut.m_stScheduler);

        if (jRoot.contains("models")) {
            for (const auto& jItem : jRoot["models"]) {
                ModelConfig stModel;
                readValue(jItem, "name", stModel.m_sName);
                readValue(jItem, "path", stModel.m_sPath);
                readValue(jItem, "input_width", stModel.m_s32InputWidth);
                readValue(jItem, "input_height", stModel.m_s32InputHeight);
                readValue(jItem, "output_layout", stModel.m_sOutputLayout);
                readValue(jItem, "label_file", stModel.m_sLabelFile);
                stOut.m_vecModels.push_back(std::move(stModel));
            }
        }

        if (jRoot.contains("pipeline") && jRoot["pipeline"].contains("stages")) {
            stOut.m_stPipeline.m_vecStages.clear();
            for (const auto& jItem : jRoot["pipeline"]["stages"]) {
                StageConfig stStage;
                parseStage(jItem, stStage);
                stOut.m_stPipeline.m_vecStages.push_back(std::move(stStage));
            }
        }

        if (jRoot.contains("report")) {
            readValue(jRoot["report"], "type", stOut.m_stReport.m_sType);
            parseHttp(jRoot["report"].value("http", jEmpty), stOut.m_stReport.m_stHttp);
        }
        if (jRoot.contains("preview")) {
            parsePreview(jRoot["preview"], stOut.m_stPreview);
        }
        if (jRoot.contains("logging")) {
            readValue(jRoot["logging"], "level", stOut.m_stLogging.m_sLevel);
            readValue(jRoot["logging"], "file_enabled", stOut.m_stLogging.m_bFileEnabled);
            readValue(jRoot["logging"], "file_dir", stOut.m_stLogging.m_sFileDir);
            readValue(jRoot["logging"], "buffer_lines", stOut.m_stLogging.m_s32BufferLines);
        }
        bRet = true;
    } while (0);

    if (false == bRet) {
        return bRet;
    }

    // 环境变量覆盖（第三层）
    pEnv = std::getenv("NAWA_HTTP_URL");
    if (nullptr != pEnv) {
        stOut.m_stReport.m_stHttp.m_sUrl = pEnv;
    }
    pEnv = std::getenv("NAWA_SOURCE_URI");
    if (nullptr != pEnv) {
        stOut.m_stSource.m_sUri = pEnv;
    }
    pEnv = std::getenv("NAWA_LOG_LEVEL");
    if (nullptr != pEnv) {
        stOut.m_stLogging.m_sLevel = pEnv;
    }

    // 校验
    if (stOut.m_stSource.m_stAudio.m_bEnabled) {
        stOut.m_stSource.m_stAudio.m_bEnabled = false;
        sErr = "audio is not implemented yet (TODO); forced disabled";
    }
    if (stOut.m_stReport.m_sType == "http" && stOut.m_stReport.m_stHttp.m_sUrl.empty()) {
        sErr = "report.type=http requires report.http.url";
        bRet = false;
    }
    if (stOut.m_stPipeline.m_vecStages.empty()) {
        sErr = "pipeline.stages must not be empty";
        bRet = false;
    }
    return bRet;
}

/**
 * @fn configToJson
 * @brief 序列化生效配置（用于启动快照日志）
 * @param[in] stCfg 配置对象
 * @return JSON 字符串
 */
std::string configToJson(const AppConfig& stCfg) {
    Json jRoot;
    Json jModels = Json::array();
    Json jStages = Json::array();

    for (const auto& stModel : stCfg.m_vecModels) {
        jModels.push_back({{"name", stModel.m_sName},
                           {"path", stModel.m_sPath},
                           {"input_width", stModel.m_s32InputWidth},
                           {"input_height", stModel.m_s32InputHeight},
                           {"output_layout", stModel.m_sOutputLayout},
                           {"label_file", stModel.m_sLabelFile}});
    }
    for (const auto& stStage : stCfg.m_stPipeline.m_vecStages) {
        jStages.push_back({{"id", stStage.m_sId},
                           {"type", stStage.m_sType},
                           {"inputs", stStage.m_vecInputs},
                           {"model", stStage.m_sModel},
                           {"backend", stStage.m_sBackend},
                           {"device", stStage.m_sDevice},
                           {"conf", stStage.m_f32Conf},
                           {"iou", stStage.m_f32Iou},
                           {"max_det", stStage.m_s32MaxDet},
                           {"every_n_frames", stStage.m_s32EveryNFrames}});
    }

    jRoot["source"] = {{"type", stCfg.m_stSource.m_sType},
                       {"index", stCfg.m_stSource.m_s32Index},
                       {"uri", stCfg.m_stSource.m_sUri},
                       {"width", stCfg.m_stSource.m_s32Width},
                       {"height", stCfg.m_stSource.m_s32Height},
                       {"fps", stCfg.m_stSource.m_s32Fps},
                       {"audio", {{"enabled", stCfg.m_stSource.m_stAudio.m_bEnabled}}}};
    jRoot["preprocess"] = {{"input_width", stCfg.m_stPreprocess.m_s32InputWidth},
                           {"input_height", stCfg.m_stPreprocess.m_s32InputHeight},
                           {"pad_value", stCfg.m_stPreprocess.m_s32PadValue}};
    jRoot["device"] = {{"gpu_id", stCfg.m_stDevice.m_s32GpuId},
                       {"max_inflight_per_gpu", stCfg.m_stDevice.m_s32MaxInflightPerGpu}};
    jRoot["scheduler"] = {{"cpu_threads", stCfg.m_stScheduler.m_s32CpuThreads},
                          {"io_threads", stCfg.m_stScheduler.m_s32IoThreads},
                          {"queue_capacity", stCfg.m_stScheduler.m_s32QueueCapacity},
                          {"drop_policy", stCfg.m_stScheduler.m_sDropPolicy}};
    jRoot["models"] = std::move(jModels);
    jRoot["pipeline"] = {{"stages", std::move(jStages)}};
    jRoot["report"] = {
        {"type", stCfg.m_stReport.m_sType},
        {"http", {{"url", stCfg.m_stReport.m_stHttp.m_sUrl},
                  {"batch_max", stCfg.m_stReport.m_stHttp.m_s32BatchMax},
                  {"flush_interval_ms", stCfg.m_stReport.m_stHttp.m_s32FlushIntervalMs},
                  {"connect_timeout_ms", stCfg.m_stReport.m_stHttp.m_s32ConnectTimeoutMs},
                  {"total_timeout_ms", stCfg.m_stReport.m_stHttp.m_s32TotalTimeoutMs},
                  {"max_retries", stCfg.m_stReport.m_stHttp.m_s32MaxRetries},
                  {"queue_capacity", stCfg.m_stReport.m_stHttp.m_s32QueueCapacity}}}};
    jRoot["logging"] = {{"level", stCfg.m_stLogging.m_sLevel},
                        {"file_enabled", stCfg.m_stLogging.m_bFileEnabled},
                        {"file_dir", stCfg.m_stLogging.m_sFileDir},
                        {"buffer_lines", stCfg.m_stLogging.m_s32BufferLines}};
    jRoot["preview"] = {{"enabled", stCfg.m_stPreview.m_bEnabled},
                        {"width", stCfg.m_stPreview.m_s32Width},
                        {"height", stCfg.m_stPreview.m_s32Height},
                        {"fps", stCfg.m_stPreview.m_s32Fps},
                        {"overlay", stCfg.m_stPreview.m_bOverlay},
                        {"jpeg_quality", stCfg.m_stPreview.m_s32JpegQuality},
                        {"http_port", stCfg.m_stPreview.m_s32HttpPort},
                        {"rtp_enabled", stCfg.m_stPreview.m_bRtpEnabled},
                        {"rtp_host", stCfg.m_stPreview.m_sRtpHost},
                        {"rtp_port", stCfg.m_stPreview.m_s32RtpPort},
                        {"webrtc_enabled", stCfg.m_stPreview.m_bWebRtcEnabled},
                        {"webrtc_port", stCfg.m_stPreview.m_s32WebRtcPort}};
    return jRoot.dump(2);
}

}  // namespace nawa
// [AI-END]
