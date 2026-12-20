/**
 * @file control_api.cpp
 * @brief 调试台 HTTP 接口实现：请求解析、校验与响应序列化
 * @date 2026-12-06
 * @details 所有写操作只落到 RuntimeTunables 与 CommandQueue，不改动 AppConfig 本体
 */
#include "nawa/audio/wake_runtime.h"
#include "nawa/audio/ispeech_recognizer.h"
#include "nawa/audio/processing/audio_processing.h"
#include "nawa/control/control_api.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#include "httplib.h"
#include "nlohmann/json.hpp"
#include "nawa/common/log.h"
#include "nawa/config/config.h"
#include "nawa/control/command_queue.h"
#include "nawa/control/runtime_stats.h"
#include "nawa/control/runtime_tunables.h"
#include "nawa/control/topology.h"
#include "nawa/dialog/context_builder.h"
#include "nawa/dialog/dialog_engine.h"
#include "nawa/workspace/workspace_journal.h"
#include "nawa/io/video_devices.h"
#include "nawa/pipeline/orchestrator.h"
#include "nawa/pipeline/runtime.h"
#include "nawa/preview/mjpeg_sink.h"
#include "nawa/preview/preview_hub.h"
#include "nawa/sched/thread_pool.h"
#include "nawa/state/iperson_state_store.h"

namespace nawa {
namespace {

/**
 * @fn nowMs
 * @brief 单调时钟毫秒
 * @return 毫秒
 */
int64_t nowMs() {
    int64_t s64Ret = 0;

    s64Ret = std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now().time_since_epoch())
                 .count();
    return s64Ret;
}

using Json = nlohmann::json;

/**
 * @fn getContentType
 * @brief 调试台统一响应类型
 * @return MIME 字符串
 */
const char* getContentType() { return "application/json; charset=utf-8"; }

/**
 * @fn toLogLevel
 * @brief 日志级别名称转枚举
 * @param[in] sLevel 级别名称
 * @return 日志级别
 */
LogLevel toLogLevel(const std::string& sLevel) {
    LogLevel enRet = LogLevel::NAWA_LOG_LEVEL_INFO;

    if ("debug" == sLevel) {
        enRet = LogLevel::NAWA_LOG_LEVEL_DEBUG;
    } else if ("warn" == sLevel) {
        enRet = LogLevel::NAWA_LOG_LEVEL_WARN;
    } else if ("error" == sLevel) {
        enRet = LogLevel::NAWA_LOG_LEVEL_ERROR;
    } else {
        enRet = LogLevel::NAWA_LOG_LEVEL_INFO;
    }
    return enRet;
}

/**
 * @fn readIntField
 * @brief 读取可选整型字段并做范围校验
 * @param[in] jNode JSON 节点
 * @param[in] pKey 字段名
 * @param[in] s32Min 下界（含）
 * @param[in] s32Max 上界（含）
 * @param[inout] s32Value 读取成功时写入
 * @param[out] vecRejected 拒绝原因集合
 * @param[in] sPath 字段路径前缀
 * @return 无
 */
void readIntField(const Json& jNode, const char* pKey, int32_t s32Min, int32_t s32Max,
                  int32_t& s32Value, std::vector<std::string>& vecRejected,
                  const std::string& sPath) {
    double d64Value = 0.0;

    do {
        if (false == jNode.contains(pKey)) {
            break;
        }
        if (false == jNode[pKey].is_number()) {
            vecRejected.push_back(sPath + "." + pKey + ": expects a number");
            break;
        }
        d64Value = jNode[pKey].get<double>();
        if (0 != std::isnan(d64Value) || d64Value != std::floor(d64Value)) {
            vecRejected.push_back(sPath + "." + pKey + ": expects an integer");
            break;
        }
        if (d64Value < static_cast<double>(s32Min) || d64Value > static_cast<double>(s32Max)) {
            vecRejected.push_back(sPath + "." + pKey + ": out of range [" +
                                  std::to_string(s32Min) + "," + std::to_string(s32Max) + "]");
            break;
        }
        s32Value = static_cast<int32_t>(d64Value);
    } while (0);

    return;
}

/**
 * @fn buildSourceConfig
 * @brief 在当前源配置基础上应用 JSON 补丁
 * @param[in] stBase 当前源配置
 * @param[in] jSource source 节点
 * @param[out] stOut 目标源配置
 * @param[out] vecRejected 拒绝原因集合
 * @return true 无字段被拒绝
 */
bool buildSourceConfig(const SourceConfig& stBase, const Json& jSource, SourceConfig& stOut,
                       std::vector<std::string>& vecRejected) {
    bool bRet = false;

    do {
        if (false == jSource.is_object()) {
            vecRejected.push_back("source: expects an object");
            break;
        }
        stOut = stBase;
        if (true == jSource.contains("type")) {
            if (false == jSource["type"].is_string()) {
                vecRejected.push_back("source.type: expects a string");
            } else {
                stOut.m_sType = jSource["type"].get<std::string>();
                if ("camera" != stOut.m_sType && "file" != stOut.m_sType) {
                    vecRejected.push_back("source.type: expects camera|file");
                }
            }
        }
        if (true == jSource.contains("uri")) {
            if (false == jSource["uri"].is_string()) {
                vecRejected.push_back("source.uri: expects a string");
            } else {
                stOut.m_sUri = jSource["uri"].get<std::string>();
            }
        }
        readIntField(jSource, "index", 0, 63, stOut.m_s32Index, vecRejected, "source");
        readIntField(jSource, "width", 0, 7680, stOut.m_s32Width, vecRejected, "source");
        readIntField(jSource, "height", 0, 4320, stOut.m_s32Height, vecRejected, "source");
        readIntField(jSource, "fps", 1, 240, stOut.m_s32Fps, vecRejected, "source");
        if ("file" == stOut.m_sType && true == stOut.m_sUri.empty()) {
            vecRejected.push_back("source.uri: required when type=file");
        }
        bRet = vecRejected.empty();
    } while (0);

    return bRet;
}

/**
 * @fn pushPreviewUpdates
 * @brief 把热改后的预览参数下发给中枢与编码器
 * @param[in] stCtx 控制面上下文
 * @return 无
 */
void pushPreviewUpdates(ControlContext& stCtx) {
    PreviewConfig stCfg;

    do {
        if (nullptr == stCtx.m_pTunables || nullptr == stCtx.m_pCfg) {
            break;
        }
        stCfg = stCtx.m_pCfg->m_stPreview;
        stCfg.m_bOverlay = stCtx.m_pTunables->getOverlay();
        stCfg.m_s32JpegQuality = stCtx.m_pTunables->getJpegQuality();
        stCfg.m_s32Fps = stCtx.m_pTunables->getPreviewFps();
        stCfg.m_s32Width = stCtx.m_pTunables->getPreviewWidth();
        stCfg.m_s32Height = stCtx.m_pTunables->getPreviewHeight();
        if (nullptr != stCtx.m_pHub) {
            stCtx.m_pHub->updateConfig(stCfg);
        }
        if (nullptr != stCtx.m_pMjpeg) {
            stCtx.m_pMjpeg->updateConfig(stCfg);
        }
    } while (0);

    return;
}

/**
 * @fn handleStats
 * @brief 处理 /api/stats
 * @param[in] stCtx 控制面上下文
 * @return 响应体
 */
std::string handleStats(ControlContext& stCtx) {
    std::string sRet = "{}";

    if (nullptr != stCtx.m_pStats) {
        sRet = stCtx.m_pStats->toJson();
    }
    return sRet;
}

/**
 * @fn handleGetConfig
 * @brief 处理 GET /api/config
 * @param[in] stCtx 控制面上下文
 * @return 响应体
 */
std::string handleGetConfig(ControlContext& stCtx) {
    Json jResp;
    AppConfig stCopy;
    std::string sRet;

    do {
        jResp["hot"] = Json::array({"pipeline.stages[].conf", "pipeline.stages[].iou",
                                    "pipeline.stages[].max_det", "pipeline.stages[].every_n_frames",
                                    "preview.overlay", "preview.jpeg_quality", "preview.fps",
                                    "preview.width", "preview.height", "logging.level",
                                    "source.index", "source.width", "source.height", "source.fps"});
        jResp["requires_restart"] =
            Json::array({"pipeline topology", "models", "device", "backend", "scheduler",
                         "preprocess", "report", "preview.http_port", "preview.rtp_*",
                         "preview.webrtc_*"});
        if (nullptr == stCtx.m_pCfg) {
            jResp["config"] = Json::object();
            break;
        }
        stCopy = *stCtx.m_pCfg;
        if (nullptr != stCtx.m_pTunables) {
            stCtx.m_pTunables->applyToConfig(stCopy);
        }
        jResp["config"] = Json::parse(configToJson(stCopy));
    } while (0);

    sRet = jResp.dump();
    return sRet;
}

/**
 * @fn handlePostConfig
 * @brief 处理 POST /api/config
 * @param[in] stCtx 控制面上下文
 * @param[in] sBody 请求体
 * @return 响应体
 */
std::string handlePostConfig(ControlContext& stCtx, const std::string& sBody) {
    Json jResp;
    Json jBody;
    Json jPatch;
    Json jHot = Json::object();
    PatchResult stResult;
    std::string sRet;
    bool bOk = false;

    do {
        try {
            jBody = Json::parse(sBody);
        } catch (const std::exception& stEx) {
            jResp["error"] = std::string("invalid json: ") + stEx.what();
            break;
        }
        if (false == jBody.is_object()) {
            jResp["error"] = "body must be a json object";
            break;
        }
        jPatch = jBody.value("patch", Json::object());
        if (false == jPatch.is_object()) {
            jResp["error"] = "patch must be a json object";
            break;
        }

        for (auto itItem = jPatch.begin(); itItem != jPatch.end(); ++itItem) {
            const std::string sKey = itItem.key();

            if ("source" == sKey) {
                SourceConfig stNew;
                std::vector<std::string> vecRejected;

                if (nullptr == stCtx.m_pQueue || nullptr == stCtx.m_pCfg) {
                    stResult.m_vecRejected.push_back("source: control plane not ready");
                    continue;
                }
                if (true == buildSourceConfig(stCtx.m_pCfg->m_stSource, itItem.value(), stNew,
                                              vecRejected)) {
                    uint64_t u64Seq = 0;

                    stCtx.m_pQueue->pushSource(stNew, u64Seq);
                    stResult.m_vecApplied.push_back("source (queued)");
                } else {
                    for (const auto& sLine : vecRejected) {
                        stResult.m_vecRejected.push_back(sLine);
                    }
                }
            } else if ("pipeline" == sKey || "preview" == sKey || "logging" == sKey) {
                jHot[sKey] = itItem.value();
            } else {
                stResult.m_vecNeedRestart.push_back(sKey);
            }
        }
        if (false == jHot.empty() && nullptr != stCtx.m_pTunables) {
            bOk = stCtx.m_pTunables->applyPatch(jHot.dump(), stResult);
        } else {
            bOk = stResult.m_vecRejected.empty();
        }
        if (true == bOk) {
            pushPreviewUpdates(stCtx);
            if (nullptr != stCtx.m_pTunables) {
                setLogLevel(toLogLevel(stCtx.m_pTunables->getLogLevel()));
            }
        }
        jResp["ok"] = bOk;
        jResp["applied"] = stResult.m_vecApplied;
        jResp["requires_restart"] = stResult.m_vecNeedRestart;
        jResp["rejected"] = stResult.m_vecRejected;
    } while (0);

    sRet = jResp.dump();
    return sRet;
}

/**
 * @fn handleDevices
 * @brief 处理 /api/devices
 * @return 响应体
 */
std::string handleDevices() {
    Json jResp;
    Json jDevices = Json::array();
    std::vector<VideoDeviceInfo> vecDevices;
    std::string sErr;
    std::string sRet;

    if (true == enumerateVideoDevices(vecDevices, sErr)) {
        for (const auto& stInfo : vecDevices) {
            jDevices.push_back({{"index", stInfo.m_s32Index},
                                {"name", stInfo.m_sName},
                                {"id", stInfo.m_sSymbolicLink}});
        }
    } else {
        jResp["error"] = sErr;
    }
    jResp["devices"] = std::move(jDevices);
    sRet = jResp.dump();
    return sRet;
}

/**
 * @fn handleGetSource
 * @brief 处理 GET /api/source
 * @param[in] stCtx 控制面上下文
 * @return 响应体
 */
std::string handleGetSource(ControlContext& stCtx) {
    Json jResp;
    std::string sRet;

    do {
        if (nullptr == stCtx.m_pQueue) {
            jResp["state"] = "idle";
            break;
        }
        jResp = Json::parse(stCtx.m_pQueue->stateJson());
    } while (0);

    sRet = jResp.dump();
    return sRet;
}

/**
 * @fn handlePostSource
 * @brief 处理 POST /api/source
 * @param[in] stCtx 控制面上下文
 * @param[in] sBody 请求体
 * @return 响应体
 */
std::string handlePostSource(ControlContext& stCtx, const std::string& sBody) {
    Json jResp;
    Json jBody;
    SourceConfig stNew;
    std::vector<std::string> vecRejected;
    std::string sRet;

    do {
        try {
            jBody = Json::parse(sBody);
        } catch (const std::exception& stEx) {
            jResp["error"] = std::string("invalid json: ") + stEx.what();
            break;
        }
        if (nullptr == stCtx.m_pQueue || nullptr == stCtx.m_pCfg) {
            jResp["error"] = "control plane not ready";
            break;
        }
        if (false == buildSourceConfig(stCtx.m_pCfg->m_stSource, jBody, stNew, vecRejected)) {
            jResp["error"] = "invalid request";
            jResp["rejected"] = vecRejected;
            break;
        }
        {
            uint64_t u64Seq = 0;

            stCtx.m_pQueue->pushSource(stNew, u64Seq);
            jResp["accepted"] = true;
            jResp["seq"] = u64Seq;
        }
    } while (0);

    sRet = jResp.dump();
    return sRet;
}

/**
 * @fn readWholeFile
 * @brief 读取整个文件
 * @param[in] sPath 路径
 * @return 内容（失败时为空）
 */
std::string readWholeFile(const std::string& sPath) {
    std::string sRet;
    std::ifstream ifsFile;
    std::stringstream ssBuf;

    do {
        ifsFile.open(std::filesystem::u8path(sPath), std::ios::binary);
        if (false == ifsFile.is_open()) {
            break;
        }
        ssBuf << ifsFile.rdbuf();
        ifsFile.close();
        sRet = ssBuf.str();
    } while (0);

    return sRet;
}

/**
 * @fn readTailLines
 * @brief 读取文件尾部若干行
 * @param[in] sPath 路径
 * @param[in] szLines 行数
 * @return 文本内容
 */
std::string readTailLines(const std::string& sPath, size_t szLines) {
    std::string sRet;
    std::string sAll;
    std::deque<std::string> dequeLines;
    size_t szStart = 0;
    size_t szPos = 0;
    std::string sLine;

    do {
        sAll = readWholeFile(sPath);
        if (true == sAll.empty()) {
            break;
        }
        while (szPos < sAll.size()) {
            szStart = szPos;
            szPos = sAll.find('\n', szStart);
            if (std::string::npos == szPos) {
                dequeLines.push_back(sAll.substr(szStart));
                break;
            }
            dequeLines.push_back(sAll.substr(szStart, szPos - szStart));
            ++szPos;
        }
        while (dequeLines.size() > szLines) {
            dequeLines.pop_front();
        }
        for (const auto& sItem : dequeLines) {
            sRet += sItem;
            sRet += "\n";
        }
    } while (0);

    return sRet;
}

/**
 * @fn fileTimeToUnixMs
 * @brief 取文件的最后写入时间（毫秒）
 * @param[in] pathFile 文件路径
 * @return 毫秒时间戳（失败返回 0）
 */
int64_t fileTimeToUnixMs(const std::filesystem::path& pathFile) {
    int64_t s64Ret = 0;
    std::error_code stEc;
    auto tpFile = std::filesystem::last_write_time(pathFile, stEc);

    do {
        if (true == static_cast<bool>(stEc)) {
            break;
        }
        s64Ret = std::chrono::duration_cast<std::chrono::milliseconds>(tpFile.time_since_epoch()).count();
    } while (0);

    return s64Ret;
}

/**
 * @fn isSafeFileName
 * @brief 拒绝路径穿越的文件名
 * @param[in] sName 文件名
 * @return true 安全
 */
bool isSafeFileName(const std::string& sName) {
    bool bRet = true;

    if (true == sName.empty() || "." == sName || ".." == sName) {
        bRet = false;
    } else if (std::string::npos != sName.find("..") || std::string::npos != sName.find('/') ||
               std::string::npos != sName.find('\\') || std::string::npos != sName.find(':')) {
        bRet = false;
    }
    return bRet;
}

/**
 * @fn handleLogs
 * @brief 处理 /api/logs?since=<seq>&max=<n>
 * @param[in] stReq HTTP 请求
 * @return 响应体
 */
std::string handleLogs(const httplib::Request& stReq) {
    Json jResp;
    Json jLines = Json::array();
    std::vector<LogEntry> vecEntries;
    uint64_t u64Since = 0;
    uint64_t u64LastSeq = 0;
    int32_t s32Max = 500;
    std::string sRet;

    do {
        if (true == stReq.has_param("since")) {
            u64Since = std::strtoull(stReq.get_param_value("since").c_str(), nullptr, 10);
        }
        if (true == stReq.has_param("max")) {
            s32Max = std::atoi(stReq.get_param_value("max").c_str());
            s32Max = (1 > s32Max) ? 500 : ((2000 < s32Max) ? 2000 : s32Max);
        }
        getLogEntries(u64Since, static_cast<size_t>(s32Max), vecEntries, u64LastSeq);
        for (const auto& stEntry : vecEntries) {
            jLines.push_back({{"seq", stEntry.m_u64Seq},
                              {"ts", stEntry.m_s64TsMs},
                              {"level", getLogLevelName(stEntry.m_enLevel)},
                              {"text", stEntry.m_sText}});
        }
        jResp["seq"] = u64LastSeq;
        jResp["lines"] = std::move(jLines);
        jResp["file"] = getLogFilePath();
    } while (0);

    sRet = jResp.dump();
    return sRet;
}

/**
 * @fn handleLogFiles
 * @brief 处理 /api/logfiles：列出日志目录下的 .log
 * @return 响应体
 */
std::string handleLogFiles() {
    Json jResp;
    Json jFiles = Json::array();
    std::string sDir = getLogDir();
    std::string sCurrent = getLogFilePath();
    std::error_code stEc;
    std::string sRet;

    do {
        jResp["dir"] = sDir;
        jResp["current"] = sCurrent;
        if (true == sDir.empty()) {
            break;
        }
        std::filesystem::path pathDir = std::filesystem::u8path(sDir);
        if (false == std::filesystem::is_directory(pathDir, stEc)) {
            break;
        }
        for (const auto& stItem : std::filesystem::directory_iterator(pathDir, stEc)) {
            if (false == stItem.is_regular_file(stEc)) {
                continue;
            }
            if (".log" != stItem.path().extension().string()) {
                continue;
            }
            jFiles.push_back({{"name", stItem.path().filename().u8string()},
                              {"size", static_cast<uint64_t>(stItem.file_size(stEc))},
                              {"mtime", fileTimeToUnixMs(stItem.path())},
                              {"current", stItem.path().u8string() == sCurrent}});
        }
    } while (0);

    jResp["files"] = std::move(jFiles);
    sRet = jResp.dump();
    return sRet;
}

/**
 * @fn handleLogFileRead
 * @brief 读取日志文件内容（默认尾部 500 行）
 * @param[in] stReq HTTP 请求
 * @param[out] sBody 响应体
 * @param[out] sName 文件名
 * @param[out] bDownload 是否为下载请求
 * @return 200 成功；400 参数非法；404 文件不存在
 */
int32_t handleLogFileRead(const httplib::Request& stReq, std::string& sBody, std::string& sName,
                          bool& bDownload) {
    int32_t s32Ret = 400;
    std::string sDir = getLogDir();
    int32_t s32Tail = 500;
    std::error_code stEc;
    std::filesystem::path pathFile;

    do {
        if (false == stReq.has_param("name")) {
            sBody = "{\"error\":\"name is required\"}";
            break;
        }
        sName = stReq.get_param_value("name");
        if (false == isSafeFileName(sName) || true == sDir.empty()) {
            sBody = "{\"error\":\"invalid name\"}";
            break;
        }
        if (true == stReq.has_param("tail")) {
            s32Tail = std::atoi(stReq.get_param_value("tail").c_str());
            s32Tail = (1 > s32Tail) ? 500 : ((5000 < s32Tail) ? 5000 : s32Tail);
        }
        bDownload = (true == stReq.has_param("download"));
        pathFile = std::filesystem::u8path(sDir) / std::filesystem::u8path(sName);
        if (false == std::filesystem::is_regular_file(pathFile, stEc)) {
            sBody = "{\"error\":\"not found\"}";
            s32Ret = 404;
            break;
        }
        sBody = (true == bDownload) ? readWholeFile(pathFile.u8string())
                                    : readTailLines(pathFile.u8string(), static_cast<size_t>(s32Tail));
        s32Ret = 200;
    } while (0);

    return s32Ret;
}

/**
 * @fn handleLogFileDelete
 * @brief 删除指定日志文件（当前正在写入的除外）
 * @param[in] stReq HTTP 请求
 * @return 响应体
 */
std::string handleLogFileDelete(const httplib::Request& stReq) {
    Json jResp;
    std::string sDir = getLogDir();
    std::string sName;
    std::error_code stEc;
    std::filesystem::path pathFile;
    std::string sRet;

    do {
        if (false == stReq.has_param("name")) {
            jResp["error"] = "name is required";
            break;
        }
        sName = stReq.get_param_value("name");
        if (false == isSafeFileName(sName) || true == sDir.empty()) {
            jResp["error"] = "invalid name";
            break;
        }
        if (sName == std::filesystem::u8path(getLogFilePath()).filename().u8string()) {
            jResp["error"] = "current log file is in use";
            break;
        }
        pathFile = std::filesystem::u8path(sDir) / std::filesystem::u8path(sName);
        if (false == std::filesystem::remove(pathFile, stEc)) {
            jResp["error"] = "remove failed: " + stEc.message();
            break;
        }
        jResp["ok"] = true;
    } while (0);

    sRet = jResp.dump();
    return sRet;
}

}  // namespace

/**
 * @fn stateValueToJson
 * @brief 把状态值转成 JSON（只输出有效字段）
 * @param[in] stValue 状态值
 * @return JSON 节点
 */
nlohmann::json stateValueToJson(const StateValue& stValue) {
    nlohmann::json jRet;

    jRet["source"] = stValue.m_sSource;
    jRet["conf"] = stValue.m_f32Conf;
    jRet["ts_ms"] = stValue.m_s64TsMs;
    if (EStateType::NAWA_STATE_BOOL == stValue.m_enType) {
        jRet["value"] = stValue.m_bBool;
    } else if (EStateType::NAWA_STATE_INT == stValue.m_enType) {
        jRet["value"] = stValue.m_s64Int;
    } else if (EStateType::NAWA_STATE_FLOAT == stValue.m_enType) {
        jRet["value"] = stValue.m_d64Float;
    } else {
        jRet["value"] = stValue.m_sText;
    }
    return jRet;
}

/**
 * @fn findStageSnapshot
 * @brief 从运行时的节点快照里按阶段 id 查找
 * @param[in] vecNodes 节点快照列表
 * @param[in] sStageId 阶段 id
 * @return 找到返回副本，否则返回空快照
 */
StageNodeSnapshot findStageSnapshot(const std::vector<StageNodeSnapshot>& vecNodes,
                                    const std::string& sStageId) {
    StageNodeSnapshot stRet;
    size_t szIdx = 0;

    for (szIdx = 0; szIdx < vecNodes.size(); ++szIdx) {
        if (sStageId == vecNodes[szIdx].m_sId) {
            stRet = vecNodes[szIdx];
            break;
        }
    }
    return stRet;
}

/**
 * @fn makeGraphNodeMetrics
 * @brief 组装单个节点的运行指标
 * @param[in] stCtx 控制面上下文
 * @param[in] sNodeId 节点 id
 * @param[in] jStats /api/stats 已解析结果（避免重复序列化）
 * @param[in] vecStages 帧图节点快照
 * @param[in] jOrch 中枢统计
 * @param[in] stPool 线程池统计
 * @return 指标 JSON
 */
nlohmann::json makeGraphNodeMetrics(ControlContext& stCtx, const std::string& sNodeId,
                                   const nlohmann::json& jStats,
                                   const std::vector<StageNodeSnapshot>& vecStages,
                                   const nlohmann::json& jOrch, const ThreadPoolStats& stPool) {
    nlohmann::json jRet = nlohmann::json::object();
    StageNodeSnapshot stStage;
    std::string sStageId;

    do {
        if (0 == sNodeId.compare(0, 6, "stage:")) {
            sStageId = sNodeId.substr(6);
            stStage = findStageSnapshot(vecStages, sStageId);
            jRet["runs"] = stStage.m_u64Runs;
            jRet["errors"] = stStage.m_u64Errors;
            jRet["ms_last"] = stStage.m_s64LastMs;
            jRet["ms_avg"] = stStage.m_s64AvgMs;
            jRet["last_ts_ms"] = stStage.m_s64LastTsMs;
            break;
        }
        if ("src.camera" == sNodeId) {
            jRet["fps_capture"] = jStats.value("fps", nlohmann::json::object())
                                      .value("capture", 0.0);
            jRet["state"] = jStats.value("source", nlohmann::json::object())
                                .value("state", std::string());
            break;
        }
        if ("pre.nv12" == sNodeId) {
            jRet["fps_submit"] = jStats.value("fps", nlohmann::json::object()).value("submit", 0.0);
            break;
        }
        if ("sched.pool" == sNodeId) {
            jRet["submitted"] = stPool.m_u64Submitted;
            jRet["executed"] = stPool.m_u64Executed;
            jRet["rejected"] = stPool.m_u64Rejected;
            jRet["queued"] = stPool.m_szQueued;
            break;
        }
        if ("sched.dag" == sNodeId) {
            jRet["inflight"] = (nullptr != stCtx.m_pRuntime) ? stCtx.m_pRuntime->getInflight() : 0;
            jRet["completed"] =
                (nullptr != stCtx.m_pRuntime) ? stCtx.m_pRuntime->getCompletedFrames() : 0;
            break;
        }
        if ("orch.pump" == sNodeId) {
            jRet = jOrch;
            break;
        }
        if ("gate" == sNodeId) {
            if (nullptr != stCtx.m_pPerception) {
                std::lock_guard<std::mutex> stLock(stCtx.m_pPerception->m_mu);

                jRet["decision"] = stCtx.m_pPerception->m_sGateDecision;
                jRet["score"] = stCtx.m_pPerception->m_f32GateScore;
                jRet["utt_seq"] = stCtx.m_pPerception->m_u64UttSeq;
            }
            break;
        }
        if (0 == sNodeId.compare(0, 2, "q.")) {
            size_t szCap = 0;

            jRet["queued"] = jOrch.value("queued", nlohmann::json::object()).value(sNodeId, 0);
            jRet["dropped"] = jOrch.value("dropped", 0ULL);
            if ("q.cmd" == sNodeId) {
                szCap = jOrch.value("cap_cmd", 0ULL);
            } else if ("q.event" == sNodeId) {
                szCap = jOrch.value("cap_event", 0ULL);
            } else if ("q.state" == sNodeId) {
                szCap = jOrch.value("cap_state", 0ULL);
            } else if ("q.obs" == sNodeId) {
                szCap = jOrch.value("cap_obs", 0ULL);
            } else if ("q.data" == sNodeId) {
                szCap = jOrch.value("cap_data", 0ULL);
            }
            jRet["cap"] = szCap;
            break;
        }
        if ("preview" == sNodeId) {
            jRet = jStats.value("preview", nlohmann::json::object());
            break;
        }
        if ("http.report" == sNodeId) {
            jRet["type"] = jStats.value("report", nlohmann::json::object())
                               .value("type", std::string());
            break;
        }
        if ("src.audio" == sNodeId || "asr" == sNodeId || "tts" == sNodeId) {
            if (nullptr != stCtx.m_pPerception) {
                std::lock_guard<std::mutex> stLock(stCtx.m_pPerception->m_mu);

                jRet["speaking"] = (0 != stCtx.m_pPerception->m_s64SpeakingStartMs);
                jRet["tts_active"] = stCtx.m_pPerception->m_bTtsActive;
            }
            break;
        }
        if ("llm" == sNodeId || "dialog.turn" == sNodeId) {
            if (nullptr != stCtx.m_pDialogStatus) {
                std::lock_guard<std::mutex> stLock(stCtx.m_pDialogStatus->m_mu);

                jRet["turns"] = stCtx.m_pDialogStatus->m_u64Turns;
                jRet["latency_ms"] = stCtx.m_pDialogStatus->m_s32LatencyMs;
                jRet["ok"] = stCtx.m_pDialogStatus->m_bOk;
            }
            if (nullptr != stCtx.m_pDialog) {
                jRet["busy"] = stCtx.m_pDialog->busy();
            }
            break;
        }
        if ("state.store" == sNodeId || "state.snapshot" == sNodeId) {
            if (nullptr != stCtx.m_pState) {
                PersonSnapshot stSnap = stCtx.m_pState->snapshot(nowMs(), 0);

                jRet["valid_fields"] = stSnap.m_mapFields.size();
                jRet["missing_fields"] = stSnap.m_vecMissing.size();
            }
            break;
        }
        break;
    } while (0);

    return jRet;
}

/**
 * @fn makeGraphNodeHealth
 * @brief 依据指标判定节点健康度
 * @param[in] sNodeId 节点 id
 * @param[in] jMetrics 指标
 * @return ok | warn | error
 * @details 只判断「有明确异常证据」的情况；没有证据一律 ok，
 *          避免用「看起来不动」这类猜测制造假告警。
 */
std::string makeGraphNodeHealth(const std::string& sNodeId, const nlohmann::json& jMetrics) {
    std::string sRet = "ok";

    do {
        if (jMetrics.contains("errors") && 0 < jMetrics.value("errors", 0ULL)) {
            sRet = "error";
            break;
        }
        if ("src.camera" == sNodeId && "error" == jMetrics.value("state", std::string())) {
            sRet = "error";
            break;
        }
        if (jMetrics.contains("rejected") && 0 < jMetrics.value("rejected", 0ULL)) {
            sRet = "warn";
            break;
        }
        if ("orch.pump" == sNodeId) {
            if ("stalled" == jMetrics.value("state", std::string())) {
                sRet = "error";
                break;
            }
            if (0 < jMetrics.value("dropped", 0ULL)) {
                sRet = "warn";
                break;
            }
        }
        // 队列逼近容量上限时提前告警，而不是等丢消息
        if (jMetrics.contains("cap") && 0 < jMetrics.value("cap", 0ULL)) {
            size_t szCap = jMetrics.value("cap", static_cast<size_t>(0));
            size_t szQueued = jMetrics.value("queued", static_cast<size_t>(0));

            if (szQueued * 4 >= szCap * 3) {
                sRet = "warn";
            }
        }
        break;
    } while (0);

    return sRet;
}

/**
 * @fn handleGraph
 * @brief GET /api/graph：架构图（节点指标 + 边），只返回数字不回传 payload
 * @param[in] stCtx 控制面上下文
 * @return JSON 文本
 */
std::string handleGraph(ControlContext& stCtx) {
    nlohmann::json jRoot;
    nlohmann::json jLayers = nlohmann::json::array();
    nlohmann::json jLanes = nlohmann::json::array();
    nlohmann::json jNodes = nlohmann::json::array();
    nlohmann::json jEdges = nlohmann::json::array();
    nlohmann::json jStats;
    nlohmann::json jOrch;
    TopoGraph stGraph;
    std::vector<StageNodeSnapshot> vecStages;
    ThreadPoolStats stPool;
    OrchestratorStats stOrchStats;
    size_t szIdx = 0;
    bool bPreviewEnabled = false;

    jStats = (nullptr != stCtx.m_pStats)
                 ? nlohmann::json::parse(stCtx.m_pStats->toJson(), nullptr, false)
                 : nlohmann::json::object();
    if (true == jStats.is_discarded()) {
        jStats = nlohmann::json::object();
    }
    if (nullptr != stCtx.m_pOrch) {
        stOrchStats = stCtx.m_pOrch->getStats();
    }
    if (nullptr != stCtx.m_pPool) {
        stPool = stCtx.m_pPool->getStats();
    }
    if (nullptr != stCtx.m_pRuntime) {
        vecStages = stCtx.m_pRuntime->getNodeSnapshots();
    }
    jOrch["state"] = stOrchStats.m_sState;
    jOrch["heartbeat_ms"] = stOrchStats.m_s32HeartbeatMs;
    jOrch["dropped"] = stOrchStats.m_u64Dropped;
    jOrch["dispatched"] = stOrchStats.m_u64Dispatched;
    jOrch["no_handler"] = stOrchStats.m_u64NoHandler;
    jOrch["queued"] = {{"q.cmd", stOrchStats.m_szQueuedCommand},
                       {"q.event", stOrchStats.m_szQueuedEvent},
                       {"q.state", stOrchStats.m_szQueuedState},
                       {"q.obs", stOrchStats.m_szQueuedObservation},
                       {"q.data", stOrchStats.m_szQueuedData}};
    jOrch["cap_cmd"] = stOrchStats.m_szCapCommand;
    jOrch["cap_event"] = stOrchStats.m_szCapEvent;
    jOrch["cap_state"] = stOrchStats.m_szCapState;
    jOrch["cap_obs"] = stOrchStats.m_szCapObservation;
    jOrch["cap_data"] = stOrchStats.m_szCapData;

    // 交互层/预览层是否参与装配，决定图里有没有对应节点
    if (nullptr != stCtx.m_pCfg) {
        bPreviewEnabled = stCtx.m_pCfg->m_stPreview.m_bEnabled;
        buildTopology(*stCtx.m_pCfg, (nullptr != stCtx.m_pDialog), bPreviewEnabled, stGraph);
    }
    for (szIdx = 0; szIdx < stGraph.m_vecLayers.size(); ++szIdx) {
        jLayers.push_back({{"id", stGraph.m_vecLayers[szIdx].first},
                           {"title", stGraph.m_vecLayers[szIdx].second}});
    }
    for (szIdx = 0; szIdx < stGraph.m_vecLanes.size(); ++szIdx) {
        jLanes.push_back(stGraph.m_vecLanes[szIdx]);
    }
    for (szIdx = 0; szIdx < stGraph.m_vecNodes.size(); ++szIdx) {
        const TopoNode& stNode = stGraph.m_vecNodes[szIdx];
        nlohmann::json jNode;
        nlohmann::json jMetrics =
            makeGraphNodeMetrics(stCtx, stNode.m_sId, jStats, vecStages, jOrch, stPool);

        jNode["id"] = stNode.m_sId;
        jNode["label"] = stNode.m_sLabel;
        jNode["layer"] = stNode.m_sLayer;
        jNode["lane"] = stNode.m_sLane;
        jNode["kind"] = stNode.m_sKind;
        jNode["tunable"] = stNode.m_sTunable;
        jNode["metrics"] = jMetrics;
        jNode["health"] = makeGraphNodeHealth(stNode.m_sId, jMetrics);
        jNodes.push_back(std::move(jNode));
    }
    for (szIdx = 0; szIdx < stGraph.m_vecEdges.size(); ++szIdx) {
        const TopoEdge& stEdge = stGraph.m_vecEdges[szIdx];

        jEdges.push_back({{"from", stEdge.m_sFrom},
                          {"to", stEdge.m_sTo},
                          {"topic", stEdge.m_sTopic},
                          {"queue", stEdge.m_sQueue}});
    }
    jRoot["layers"] = std::move(jLayers);
    jRoot["lanes"] = std::move(jLanes);
    jRoot["nodes"] = std::move(jNodes);
    jRoot["edges"] = std::move(jEdges);
    jRoot["now_ms"] = nowMs();
    // 总览：架构图顶部显示的一行关键数字，避免逐个点开节点找
    jRoot["summary"] = {
        {"fps_capture", jStats.value("fps", nlohmann::json::object()).value("capture", 0.0)},
        {"fps_submit", jStats.value("fps", nlohmann::json::object()).value("submit", 0.0)},
        {"e2e_ms", jStats.value("latency_ms", nlohmann::json::object()).value("e2e", 0.0)},
        {"inflight", jStats.value("inflight", 0)},
        {"queue_depth", jStats.value("queue", nlohmann::json::object()).value("depth", 0)},
        {"dropped_frames", jStats.value("frames", nlohmann::json::object()).value("dropped", 0ULL)},
        {"orch_state", stOrchStats.m_sState},
        {"uptime_s", jStats.value("uptime_s", static_cast<int64_t>(0))},
        {"warn_nodes", 0},
        {"error_nodes", 0}};
    for (szIdx = 0; szIdx < jRoot["nodes"].size(); ++szIdx) {
        std::string sHealth = jRoot["nodes"][szIdx].value("health", std::string("ok"));

        if ("warn" == sHealth) {
            jRoot["summary"]["warn_nodes"] = jRoot["summary"]["warn_nodes"].get<int32_t>() + 1;
        } else if ("error" == sHealth) {
            jRoot["summary"]["error_nodes"] = jRoot["summary"]["error_nodes"].get<int32_t>() + 1;
        }
    }
    return jRoot.dump();
}

/**
 * @fn handleGraphNode
 * @brief GET /api/graph/node?id=xxx：单个节点的输入/输出快照
 * @param[in] stCtx 控制面上下文
 * @param[in] sNodeId 节点 id
 * @return JSON 文本
 */
std::string handleGraphNode(ControlContext& stCtx, const std::string& sNodeId) {
    nlohmann::json jRoot;
    nlohmann::json jIn = nlohmann::json::object();
    nlohmann::json jOut = nlohmann::json::object();
    nlohmann::json jStats;
    nlohmann::json jOrch;
    nlohmann::json jOrchAll;
    PersonSnapshot stSnap;
    ContextBuildConfig stCbCfg;
    std::vector<StageNodeSnapshot> vecStages;
    ThreadPoolStats stPool;
    OrchestratorStats stOrchStats;
    static const char* const kPersonFields[] = {
        "person.present",   "person.face_visible", "person.distance_band", "face.gaze",
        "face.head_pose",   "emotion.label",       "emotion.conf",         "speech.last_text",
        "speech.language",  "speech.last_end_ms",  "speech.speaking",      "interaction.dialog_state"};

    do {
        if (nullptr != stCtx.m_pState) {
            stSnap = stCtx.m_pState->snapshot(nowMs(), 0);
        }
        if (nullptr != stCtx.m_pStats) {
            jStats = nlohmann::json::parse(stCtx.m_pStats->toJson(), nullptr, false);
            if (true == jStats.is_discarded()) {
                jStats = nlohmann::json::object();
            }
        }
        if (nullptr != stCtx.m_pOrch) {
            stOrchStats = stCtx.m_pOrch->getStats();
        }
        if (nullptr != stCtx.m_pPool) {
            stPool = stCtx.m_pPool->getStats();
        }
        if (nullptr != stCtx.m_pRuntime) {
            vecStages = stCtx.m_pRuntime->getNodeSnapshots();
        }
        if (nullptr != stCtx.m_pInteractionCfg) {
            stCbCfg.m_s32BudgetTokens = stCtx.m_pInteractionCfg->m_stDialog.m_s32StateBudgetTokens;
        }
        jOrchAll["state"] = stOrchStats.m_sState;
        jOrchAll["heartbeat_ms"] = stOrchStats.m_s32HeartbeatMs;
        jOrchAll["dropped"] = stOrchStats.m_u64Dropped;
        jOrchAll["dispatched"] = stOrchStats.m_u64Dispatched;
        jOrchAll["no_handler"] = stOrchStats.m_u64NoHandler;
        jOrchAll["queued"] = {{"q.cmd", stOrchStats.m_szQueuedCommand},
                              {"q.event", stOrchStats.m_szQueuedEvent},
                              {"q.state", stOrchStats.m_szQueuedState},
                              {"q.obs", stOrchStats.m_szQueuedObservation},
                              {"q.data", stOrchStats.m_szQueuedData}};
        jOrchAll["cap_cmd"] = stOrchStats.m_szCapCommand;
        jOrchAll["cap_event"] = stOrchStats.m_szCapEvent;
        jOrchAll["cap_state"] = stOrchStats.m_szCapState;
        jOrchAll["cap_obs"] = stOrchStats.m_szCapObservation;
        jOrchAll["cap_data"] = stOrchStats.m_szCapData;

        jRoot["id"] = sNodeId;

        // ---- 结果封装层：输入是各算法写入的状态字段，输出是渲染后的人物状态表 ----
        if ("state.snapshot" == sNodeId || "state.store" == sNodeId) {
            nlohmann::json jFields = nlohmann::json::object();
            size_t szIdx = 0;

            for (szIdx = 0; szIdx < sizeof(kPersonFields) / sizeof(kPersonFields[0]); ++szIdx) {
                const StateValue* pVal = findStateValue(stSnap, kPersonFields[szIdx]);

                if (nullptr != pVal && true == pVal->m_bValid) {
                    jFields[kPersonFields[szIdx]] = stateValueToJson(*pVal);
                }
            }
            jIn = jFields;
            if ("state.snapshot" == sNodeId) {
                jOut["state_block"] = renderPersonStateBlock(stSnap, nowMs(), stCbCfg);
                jOut["valid_fields"] = stSnap.m_mapFields.size();
                jOut["missing"] = stSnap.m_vecMissing;
            } else {
                jOut["valid_fields"] = stSnap.m_mapFields.size();
                jOut["missing_count"] = stSnap.m_vecMissing.size();
            }
            break;
        }
        // ---- 门控：输入是观测，输出是三态决策与分项 ----
        if ("gate" == sNodeId) {
            if (nullptr != stCtx.m_pPerception) {
                std::lock_guard<std::mutex> stLock(stCtx.m_pPerception->m_mu);

                jIn["face_visible"] = stCtx.m_pPerception->m_bFaceVisible;
                jIn["gaze"] = stCtx.m_pPerception->m_sGaze;
                jIn["emotion"] = stCtx.m_pPerception->m_sEmotion;
                jIn["speaking"] = (0 != stCtx.m_pPerception->m_s64SpeakingStartMs);
                jIn["self_tts"] = stCtx.m_pPerception->m_bTtsActive;
                jOut["decision"] = stCtx.m_pPerception->m_sGateDecision;
                jOut["score"] = stCtx.m_pPerception->m_f32GateScore;
                jOut["parts"] = {{"vad", stCtx.m_pPerception->m_f32GateVad},
                                 {"name", stCtx.m_pPerception->m_f32GateName},
                                 {"face", stCtx.m_pPerception->m_f32GateFace},
                                 {"emotion_jump", stCtx.m_pPerception->m_f32GateEmotionJump},
                                 {"conversation", stCtx.m_pPerception->m_f32GateConversation},
                                 {"self_tts", stCtx.m_pPerception->m_f32GateSelfTts}};
            }
            break;
        }
        // ---- LLM：输入是状态块 + 用户话，输出是意图与回复 ----
        if ("llm" == sNodeId || "dialog.turn" == sNodeId) {
            if (nullptr != stCtx.m_pDialogStatus) {
                std::lock_guard<std::mutex> stLock(stCtx.m_pDialogStatus->m_mu);

                jOut["act"] = stCtx.m_pDialogStatus->m_sAct;
                jOut["reply"] = stCtx.m_pDialogStatus->m_sReply;
                jOut["error"] = stCtx.m_pDialogStatus->m_sError;
                jOut["latency_ms"] = stCtx.m_pDialogStatus->m_s32LatencyMs;
                jOut["turns"] = stCtx.m_pDialogStatus->m_u64Turns;
            }
            jIn["state_block"] = renderPersonStateBlock(stSnap, nowMs(), stCbCfg);
            if (nullptr != stCtx.m_pState) {
                const StateValue* pText = findStateValue(stSnap, "speech.last_text");

                if (nullptr != pText && true == pText->m_bValid) {
                    jIn["user_text"] = pText->m_sText;
                }
            }
            if (nullptr != stCtx.m_pDialog) {
                jOut["current_speech"] = stCtx.m_pDialog->currentSpeech();
                jOut["busy"] = stCtx.m_pDialog->busy();
            }
            break;
        }
        // ---- 语音识别：输入音频，输出识别文本 ----
        if ("asr" == sNodeId) {
            const StateValue* pText = findStateValue(stSnap, "speech.last_text");
            const StateValue* pLang = findStateValue(stSnap, "speech.language");
            const StateValue* pEnd = findStateValue(stSnap, "speech.last_end_ms");
            int32_t s32Rate = 16000;

            if (nullptr != stCtx.m_pInteractionCfg) {
                s32Rate = stCtx.m_pInteractionCfg->m_stAudio.m_s32SampleRate;
            }
            jIn["sample_rate"] = s32Rate;
            jIn["vad_model"] = (nullptr != stCtx.m_pInteractionCfg)
                                   ? stCtx.m_pInteractionCfg->m_stVad.m_sModel
                                   : std::string();
            if (nullptr != pText && true == pText->m_bValid) {
                jOut["text"] = pText->m_sText;
            }
            if (nullptr != pLang && true == pLang->m_bValid) {
                jOut["lang"] = pLang->m_sText;
            }
            if (nullptr != pEnd && true == pEnd->m_bValid) {
                jOut["last_end_ms"] = pEnd->m_s64Int;
            }
            break;
        }
        // ---- 音频采集 ----
        if ("src.audio" == sNodeId) {
            if (nullptr != stCtx.m_pInteractionCfg) {
                jIn["sample_rate"] = stCtx.m_pInteractionCfg->m_stAudio.m_s32SampleRate;
                jIn["channels"] = stCtx.m_pInteractionCfg->m_stAudio.m_s32Channels;
                jIn["device_index"] = stCtx.m_pInteractionCfg->m_stAudio.m_s32DeviceIndex;
            }
            if (nullptr != stCtx.m_pPerception) {
                std::lock_guard<std::mutex> stLock(stCtx.m_pPerception->m_mu);

                jOut["speaking"] = (0 != stCtx.m_pPerception->m_s64SpeakingStartMs);
                jOut["speaking_start_ms"] = stCtx.m_pPerception->m_s64SpeakingStartMs;
            }
            break;
        }
        // ---- 语音合成 ----
        if ("tts" == sNodeId) {
            if (nullptr != stCtx.m_pDialog) {
                jIn["text"] = stCtx.m_pDialog->currentSpeech();
            }
            if (nullptr != stCtx.m_pPerception) {
                std::lock_guard<std::mutex> stLock(stCtx.m_pPerception->m_mu);

                jOut["speaking"] = stCtx.m_pPerception->m_bTtsActive;
                jOut["last_end_ms"] = stCtx.m_pPerception->m_s64TtsEndMs;
            }
            break;
        }
        // ---- 相机采集 ----
        if ("src.camera" == sNodeId) {
            jIn = jStats.value("source", nlohmann::json::object());
            jOut["fps"] = jStats.value("fps", nlohmann::json::object());
            jOut["frames"] = jStats.value("frames", nlohmann::json::object());
            break;
        }
        // ---- 线程池 / 帧图 / 中枢 ----
        if ("sched.pool" == sNodeId) {
            jOut["submitted"] = stPool.m_u64Submitted;
            jOut["executed"] = stPool.m_u64Executed;
            jOut["rejected"] = stPool.m_u64Rejected;
            jOut["queued"] = stPool.m_szQueued;
            break;
        }
        if ("sched.dag" == sNodeId) {
            jOut["inflight"] = (nullptr != stCtx.m_pRuntime) ? stCtx.m_pRuntime->getInflight() : 0;
            jOut["completed"] =
                (nullptr != stCtx.m_pRuntime) ? stCtx.m_pRuntime->getCompletedFrames() : 0;
            jOut["nodes"] = nlohmann::json::array();
            for (size_t szIdx = 0; szIdx < vecStages.size(); ++szIdx) {
                jOut["nodes"].push_back({{"id", vecStages[szIdx].m_sId},
                                         {"runs", vecStages[szIdx].m_u64Runs},
                                         {"ms_avg", vecStages[szIdx].m_s64AvgMs}});
            }
            break;
        }
        if ("orch.pump" == sNodeId || 0 == sNodeId.compare(0, 2, "q.")) {
            jIn["posted"] = stOrchStats.m_u64Dispatched;
            jOut["state"] = stOrchStats.m_sState;
            jOut["heartbeat_ms"] = stOrchStats.m_s32HeartbeatMs;
            jOut["dispatched"] = stOrchStats.m_u64Dispatched;
            jOut["dropped"] = stOrchStats.m_u64Dropped;
            jOut["no_handler"] = stOrchStats.m_u64NoHandler;
            jOut["queued"] = {{"q.cmd", stOrchStats.m_szQueuedCommand},
                              {"q.event", stOrchStats.m_szQueuedEvent},
                              {"q.state", stOrchStats.m_szQueuedState},
                              {"q.obs", stOrchStats.m_szQueuedObservation},
                              {"q.data", stOrchStats.m_szQueuedData}};
            break;
        }
        // ---- 帧图阶段 ----
        if (0 == sNodeId.compare(0, 6, "stage:")) {
            std::string sStageId = sNodeId.substr(6);
            StageNodeSnapshot stStage = findStageSnapshot(vecStages, sStageId);

            jIn["frame"] = jStats.value("source", nlohmann::json::object());
            jOut["runs"] = stStage.m_u64Runs;
            jOut["errors"] = stStage.m_u64Errors;
            jOut["ms_last"] = stStage.m_s64LastMs;
            jOut["ms_avg"] = stStage.m_s64AvgMs;
            if ("yolo_detect" == stStage.m_sType) {
                jOut["detections"] = jStats.value("det", nlohmann::json::object());
                jOut["latency_ms"] = jStats.value("latency_ms", nlohmann::json::object());
            } else if ("face_emotion" == stStage.m_sType) {
                if (nullptr != stCtx.m_pPerception) {
                    std::lock_guard<std::mutex> stLock(stCtx.m_pPerception->m_mu);

                    jOut["face_visible"] = stCtx.m_pPerception->m_bFaceVisible;
                    jOut["gaze"] = stCtx.m_pPerception->m_sGaze;
                    jOut["emotion"] = stCtx.m_pPerception->m_sEmotion;
                }
            } else if ("preview" == stStage.m_sType) {
                jOut["preview"] = jStats.value("preview", nlohmann::json::object());
            }
            break;
        }
        if ("preview" == sNodeId) {
            jOut = jStats.value("preview", nlohmann::json::object());
            break;
        }
        if ("http.report" == sNodeId) {
            jOut["type"] = jStats.value("report", nlohmann::json::object())
                               .value("type", std::string());
            break;
        }
        break;
    } while (0);

    jRoot["in"] = std::move(jIn);
    jRoot["out"] = std::move(jOut);
    jRoot["now_ms"] = nowMs();
    // 节点指标一并返回：抽屉里的「节点指标」区块也要跟着刷新，否则会停在打开时的旧值
    jRoot["metrics"] = makeGraphNodeMetrics(stCtx, sNodeId, jStats, vecStages, jOrchAll, stPool);
    return jRoot.dump(2);
}

/**
 * @fn handleDialogState
 * @brief GET /api/dialog/state：对话状态与人物状态只读视图
 * @param[in] stCtx 控制面上下文
 * @return JSON 文本
 */
std::string handleDialogState(ControlContext& stCtx) {
    nlohmann::json jRoot;
    nlohmann::json jFields;
    PersonSnapshot stSnap;
    size_t szIdx = 0;

    jRoot["enabled"] = (nullptr != stCtx.m_pDialog);
    jRoot["busy"] = (nullptr != stCtx.m_pDialog) ? stCtx.m_pDialog->busy() : false;
    if (nullptr != stCtx.m_pInteractionCfg) {
        jRoot["llm"] = {{"base_url", stCtx.m_pInteractionCfg->m_stLlm.m_sBaseUrl},
                        {"model", stCtx.m_pInteractionCfg->m_stLlm.m_sModel},
                        {"audio_enabled", stCtx.m_pInteractionCfg->m_stAudio.m_bEnabled},
                        {"tts_engine", stCtx.m_pInteractionCfg->m_stTts.m_sEngine}};
    }
    if (nullptr != stCtx.m_pDialogStatus) {
        std::lock_guard<std::mutex> stLock(stCtx.m_pDialogStatus->m_mu);

        jRoot["last_turn"] = {{"ok", stCtx.m_pDialogStatus->m_bOk},
                              {"act", stCtx.m_pDialogStatus->m_sAct},
                              {"reply", stCtx.m_pDialogStatus->m_sReply},
                              {"error", stCtx.m_pDialogStatus->m_sError},
                              {"latency_ms", stCtx.m_pDialogStatus->m_s32LatencyMs},
                              {"ts_ms", stCtx.m_pDialogStatus->m_s64TsMs},
                              {"turns", stCtx.m_pDialogStatus->m_u64Turns}};
    }
    if (nullptr != stCtx.m_pPerception) {
        // 门控诊断：分项展示，便于回答「为什么理 / 不理你」
        std::lock_guard<std::mutex> stLock(stCtx.m_pPerception->m_mu);

        jRoot["attention"] = {
            {"decision", stCtx.m_pPerception->m_sGateDecision},
            {"score", stCtx.m_pPerception->m_f32GateScore},
            {"parts",
             {{"vad", stCtx.m_pPerception->m_f32GateVad},
              {"name", stCtx.m_pPerception->m_f32GateName},
              {"face", stCtx.m_pPerception->m_f32GateFace},
              {"emotion_jump", stCtx.m_pPerception->m_f32GateEmotionJump},
              {"conversation", stCtx.m_pPerception->m_f32GateConversation},
              {"self_tts", stCtx.m_pPerception->m_f32GateSelfTts}}},
            {"perception",
             {{"face_visible", stCtx.m_pPerception->m_bFaceVisible},
              {"gaze", stCtx.m_pPerception->m_sGaze},
              {"emotion", stCtx.m_pPerception->m_sEmotion},
              {"utt_seq", stCtx.m_pPerception->m_u64UttSeq}}}};
    }
    if (nullptr != stCtx.m_pState) {
        stSnap = stCtx.m_pState->snapshot(nowMs(), 0);
        for (const auto& stPair : stSnap.m_mapFields) {
            if (true == stPair.second.m_bValid) {
                jFields[stPair.first] = stateValueToJson(stPair.second);
            }
        }
        jRoot["state"]["fields"] = jFields;
        jRoot["state"]["missing"] = stSnap.m_vecMissing;
    }
    return jRoot.dump(2);
}

/**
 * @fn handleDialogPrompt
 * @brief GET /api/dialog/prompt：查看当前会发给 LLM 的完整提示词
 * @param[in] stCtx 控制面上下文
 * @param[in] sUserText 假设的用户输入（空则用占位文本）
 * @return JSON 文本
 * @details 返回三样东西：preview（按当前配置与历史装配）／last_request（事实记录）
 *          ／effective（人设与契约的实际来源），用于排查「为什么模型这么答」
 */
std::string handleDialogPrompt(ControlContext& stCtx, const std::string& sUserText) {
    nlohmann::json jRoot;
    nlohmann::json jPreview = nlohmann::json::array();
    nlohmann::json jLast = nlohmann::json::array();
    PersonSnapshot stSnap;
    std::vector<ChatMessage> vecPreview;
    std::vector<ChatMessage> vecLast;
    std::string sText = sUserText;

    do {
        if (nullptr == stCtx.m_pDialog) {
            jRoot["error"] = "interaction disabled";
            break;
        }
        if (nullptr != stCtx.m_pState) {
            stSnap = stCtx.m_pState->snapshot(nowMs(), 0);
        }
        if (true == sText.empty()) {
            sText = "（预览占位：本次未提供用户输入）";
        }
        vecPreview = stCtx.m_pDialog->previewPrompt(stSnap, nowMs(), sText);
        vecLast = stCtx.m_pDialog->lastRequest();
        for (const ChatMessage& stMsg : vecPreview) {
            jPreview.push_back({{"role", stMsg.m_sRole}, {"chars", stMsg.m_sContent.size()},
                                {"content", stMsg.m_sContent}});
        }
        for (const ChatMessage& stMsg : vecLast) {
            jLast.push_back({{"role", stMsg.m_sRole}, {"chars", stMsg.m_sContent.size()},
                             {"content", stMsg.m_sContent}});
        }
        jRoot["user_text"] = sText;
        jRoot["preview"] = std::move(jPreview);
        jRoot["last_request"] = std::move(jLast);
        jRoot["history_turns"] =
            static_cast<int32_t>(stCtx.m_pDialog->history().size() / 2);
        if (false == vecPreview.empty()) {
            // system 正文单独拎出来：排查提示词时最常看的就是它
            jRoot["system_prompt"] = vecPreview.front().m_sContent;
        }
        if (nullptr != stCtx.m_pInteractionCfg) {
            const DialogConfig& stDlg = stCtx.m_pInteractionCfg->m_stDialog;

            const auto sourceOf = [&stDlg](const char* pField, const std::string& sValue) {
                if (sValue.empty()) {
                    return "builtin";
                }
                const auto& vecFields = stDlg.m_vecPromptFileFields;
                return std::find(vecFields.begin(), vecFields.end(), pField) != vecFields.end() ?
                    "prompt_file" : "inline";
            };
            jRoot["effective"] = {
                {"prompt_file", stDlg.m_sLoadedPromptFile},
                {"persona_source", sourceOf("persona", stDlg.m_sPersona)},
                {"persona_append_source", stDlg.m_sPersonaAppend.empty() ? "none" :
                    sourceOf("persona_append", stDlg.m_sPersonaAppend)},
                {"conversation_source", sourceOf("conversation", stDlg.m_sConversation)},
                {"contract_source", sourceOf("intent_contract", stDlg.m_sIntentContract)},
                {"memory_contract_source", sourceOf("memory_contract", stDlg.m_sMemoryContract)},
                {"tools_source", sourceOf("tools_hint", stDlg.m_sToolsHint)},
                {"persona_chars", static_cast<int32_t>(stDlg.m_sPersona.size())},
                {"persona_append_chars", static_cast<int32_t>(stDlg.m_sPersonaAppend.size())}};
            if (std::string("inline") == sourceOf("intent_contract", stDlg.m_sIntentContract)) {
                jRoot["warnings"] = nlohmann::json::array(
                    {"当前配置覆盖了输出协议，请保留 C++ 解析依赖的字段。"});
            }
        }
        jRoot["ok"] = true;
    } while (0);

    return jRoot.dump(2);
}

/**
 * @fn handleVoiceAction
 * @brief POST /api/voice/select|delete：音色库操作
 * @param[in] stCtx 控制面上下文
 * @param[in] sBody 请求体 {"name":"张三"}；name 为空表示回退默认音色（仅 select）
 * @param[in] fnAction 具体操作
 * @return JSON 文本
 */
std::string handleVoiceAction(ControlContext& stCtx, const std::string& sBody,
                              const std::function<bool(const std::string&, std::string&)>& fnAction) {
    nlohmann::json jIn = nlohmann::json::parse(sBody, nullptr, false);
    nlohmann::json jOut;
    std::string sErr;

    do {
        if (false == static_cast<bool>(fnAction)) {
            jOut["ok"] = false;
            jOut["error"] = "voice library unavailable";
            break;
        }
        if (true == jIn.is_discarded() || false == jIn.is_object()) {
            jOut["ok"] = false;
            jOut["error"] = "invalid json body, expected {\"name\":\"...\"}";
            break;
        }
        jOut["name"] = jIn.value("name", std::string());
        jOut["ok"] = fnAction(jIn.value("name", std::string()), sErr);
        if (false == jOut["ok"].get<bool>()) {
            jOut["error"] = sErr.empty() ? "operation failed" : sErr;
        } else if (true == static_cast<bool>(stCtx.m_fnVoiceList)) {
            jOut["library"] = nlohmann::json::parse(stCtx.m_fnVoiceList(), nullptr, false);
        }
    } while (0);

    return jOut.dump(2);
}

/**
 * @fn handleDialogInput
 * @brief POST /api/dialog/input：把文本当作一次用户输入投递到中枢
 * @param[in] stCtx 控制面上下文
 * @param[in] sBody 请求体 {"text":"..."}
 * @return JSON 文本
 */
std::string handleDialogInput(ControlContext& stCtx, const std::string& sBody) {
    nlohmann::json jIn = nlohmann::json::parse(sBody, nullptr, false);
    nlohmann::json jOut;
    OrchestratorMessage stMsg;
    std::string sText;

    do {
        if (true == jIn.is_discarded() || false == jIn.is_object()) {
            jOut["accepted"] = false;
            jOut["error"] = "invalid json body, expected {\"text\":\"...\"}";
            break;
        }
        sText = jIn.value("text", std::string());
        if (true == sText.empty()) {
            jOut["accepted"] = false;
            jOut["error"] = "text must not be empty";
            break;
        }
        if (nullptr == stCtx.m_pOrch) {
            jOut["accepted"] = false;
            jOut["error"] = "interaction disabled";
            break;
        }
        stMsg.m_enKind = EMsgKind::NAWA_MSG_EVENT;
        stMsg.m_sTopic = "asr.final";
        // explicit=true：打字输入是明确意图，门控应直接放行
        stMsg.m_sPayload =
            nlohmann::json({{"text", sText}, {"conf", 1.0}, {"explicit", true}}).dump();
        stMsg.m_s64TsMs = nowMs();
        jOut["accepted"] = stCtx.m_pOrch->post(stMsg);
    } while (0);

    return jOut.dump(2);
}

/**
 * @fn registerControlRoutes
 * @brief 注册调试台页面与 /api/* 路由
 * @param[in] stServer HTTP 服务器
 * @param[in] stCtx 控制面上下文
 * @return 无
 */
namespace {
/// 只接受本机直接请求，校验 Host 防止浏览器 DNS 重绑定。
bool allowMemoryAccess(const httplib::Request& stReq) {
    auto sHost = stReq.get_header_value("Host");
    const auto sOrigin = stReq.get_header_value("Origin");
    const auto sSuffix = ":" + std::to_string(stReq.local_port);
    bool bLocal = stReq.remote_addr == "127.0.0.1" || stReq.remote_addr == "::1" ||
        stReq.remote_addr == "::ffff:127.0.0.1";
    bool bTrusted = sHost == "localhost" || sHost == "127.0.0.1" || sHost == "[::1]" ||
        sHost == "localhost" + sSuffix || sHost == "127.0.0.1" + sSuffix || sHost == "[::1]" + sSuffix;
    return bLocal && bTrusted && (sOrigin.empty() || sOrigin == "http://" + sHost);
}
bool blockRemoteMemoryData(const ControlContext& stCtx, const httplib::Request& stReq,
                           httplib::Response& stRes) {
    const bool bWorkspace = stCtx.m_pInteractionCfg && stCtx.m_pInteractionCfg->m_stWorkspace.m_bEnabled;
    const bool bMemory = stCtx.m_pDialog && stCtx.m_pDialog->hasLocalMemory();
    const bool bBlock = (bMemory || bWorkspace) && !allowMemoryAccess(stReq);
    if (bBlock) {
        stRes.status = 403;
        stRes.set_content("{\"error\":\"此数据只能从本机访问\"}", getContentType());
    }
    return bBlock;
}
}  // namespace

void registerControlRoutes(httplib::Server& stServer, ControlContext& stCtx) {
    const auto fnMemory = [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
        stRes.set_header("Cache-Control", "no-store");
        if (!allowMemoryAccess(stReq)) {
            stRes.status = 403;
            stRes.set_content("{\"ok\":false,\"error\":\"长期记忆只能通过本机回环地址访问\"}", getContentType());
        } else if (nullptr == stCtx.m_pDialog) {
            stRes.status = 503;
            stRes.set_content("{\"ok\":false,\"error\":\"对话未启用\"}", getContentType());
        } else if (stReq.method == "POST" && (stReq.body.size() > 4096 ||
                   0 != stReq.get_header_value("Content-Type").find("application/json"))) {
            stRes.status = 400;
            stRes.set_content("{\"ok\":false,\"error\":\"请求必须是 JSON\"}", getContentType());
        } else {
            stRes.set_content(stCtx.m_pDialog->manageMemory(stReq.method == "GET" ? "{}" : stReq.body),
                              getContentType());
        }
    };
    const auto fnRunWorkspaceTask = [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
        const bool bReplay = stReq.path == "/api/workspace/replay";
        nlohmann::json jRet = {{"ok",false},{"error","workspace_unavailable"}};
        stRes.set_header("Cache-Control", "no-store");
        const auto sId = stReq.get_param_value("id");
        if (!allowMemoryAccess(stReq)) {
            stRes.status = 403;
            jRet["error"] = "local_only";
        } else if (stCtx.m_pDialog && stCtx.m_pInteractionCfg && stCtx.m_pInteractionCfg->m_stWorkspace.m_bEnabled &&
                   sId.size() == 32 && sId.find_first_not_of("0123456789abcdef") == std::string::npos) {
            const auto jRecord = loadWorkspaceTasks(stCtx.m_pInteractionCfg->m_stWorkspace, sId);
            if (stCtx.m_pDialog->busy()) {
                stRes.status = 409;
                jRet["error"] = "dialog_busy";
            } else if (jRecord.value("ok", false) && !jRecord["tasks"].empty() &&
                       (jRecord["tasks"][0]["state"] == "reported") == bReplay) {
                const auto s64Now = nowMs();
                PersonSnapshot stSnap;
                if (stCtx.m_pState) {
                    stSnap = stCtx.m_pState->snapshot(s64Now, 0);
                }
                const std::string sInstruction = bReplay ?
                    " 的原始目标和回执。用工作区当前资料重新完成同一目标，选择新文件名交付。" :
                    " 的检查点并续做。先核对已生成的产物和可能未结案的操作，然后只执行剩余步骤。";
                const bool bAccepted = stCtx.m_pDialog->submit(stSnap, s64Now,
                    "请使用 workspace.tasks 读取任务 " + sId + sInstruction);
                jRet = bAccepted ? nlohmann::json{{"ok",true}} :
                    nlohmann::json{{"ok",false},{"error","queue_full"}};
            } else {
                stRes.status = 409;
                jRet["error"] = "task_unavailable";
            }
        }
        stRes.set_content(jRet.dump(), getContentType());
    };
    stServer.Post("/api/workspace/resume", fnRunWorkspaceTask);
    stServer.Post("/api/workspace/replay", fnRunWorkspaceTask);
    stServer.Post("/api/workspace/cancel", [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
        if (!allowMemoryAccess(stReq)) {
            stRes.status = 403;
        } else if (stCtx.m_pDialog && stCtx.m_pDialog->cancelWorkspaceTask(stReq.get_param_value("id"))) {
            stRes.set_content("{\"ok\":true}", getContentType());
            return;
        } else {
            stRes.status = 409;
        }
        stRes.set_content("{\"ok\":false,\"error\":\"task_not_active_or_access_denied\"}", getContentType());
    });
    const auto fnSchedule = [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
        stRes.set_header("Cache-Control", "no-store");
        if (!allowMemoryAccess(stReq)) {
            stRes.status = 403;
            stRes.set_content("{\"ok\":false,\"error\":\"local_only\"}",getContentType());
            return;
        }
        const auto jResult = stCtx.m_pInteractionCfg ?
            executeScheduleTool(stCtx.m_pInteractionCfg->m_stWorkspace,
                stReq.method == "GET" ? "schedule.list" : "schedule.cancel",
                stReq.method == "GET" ? nlohmann::json::object() :
                    nlohmann::json{{"id",stReq.get_param_value("id")}}) :
            nlohmann::json{{"ok",false},{"error","schedule_disabled"}};
        stRes.set_content(jResult.dump(),getContentType());
    };
    stServer.Get("/api/workspace/schedules", fnSchedule);
    stServer.Post("/api/workspace/schedules/cancel", fnSchedule);
    stServer.Get("/api/workspace/tasks", [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
        stRes.set_header("Cache-Control", "no-store");
        if (!allowMemoryAccess(stReq)) {
            stRes.status = 403;
            stRes.set_content("{\"ok\":false,\"error\":\"local_only\"}", getContentType());
        } else if (!stCtx.m_pInteractionCfg || !stCtx.m_pInteractionCfg->m_stWorkspace.m_bEnabled) {
            stRes.set_content("{\"ok\":false,\"error\":\"workspace_disabled\"}", getContentType());
        } else {
            const auto sId = stReq.get_param_value("id");
            const auto& cfg = stCtx.m_pInteractionCfg->m_stWorkspace;
            auto data = loadWorkspaceTasks(cfg, sId);
            if (sId.empty() && stReq.has_param("live") && data.value("ok",false)) {
                const std::string active = stCtx.m_pDialog ? stCtx.m_pDialog->activeWorkspaceTask() : "";
                data["active_id"] = active;
                data["max_steps"] = std::clamp(cfg.m_s32MaxSteps,1,60);
                if (!active.empty() || !data["tasks"].empty()) {
                    const auto detail = loadWorkspaceTasks(cfg,active.empty() ?
                        data["tasks"][0]["id"].get<std::string>() : active);
                    if (detail.value("ok",false) && !detail["tasks"].empty()) {
                        auto task = detail["tasks"][0];
                        if (task["pending"].is_object()) { task["pending"].erase("args"); }
                        data["current"] = std::move(task);
                    }
                }
            }
            stRes.set_content(data.dump(
                -1, ' ', false, nlohmann::json::error_handler_t::replace), getContentType());
        }
    });
    stServer.Get("/api/memory", fnMemory);
    stServer.Post("/api/memory", fnMemory);
    stServer.Get("/", [](const httplib::Request&, httplib::Response& stRes) {
        stRes.set_content(getConsoleHtml(), "text/html; charset=utf-8");
    });
    stServer.Post("/api/runtime/compare", [&stCtx](const httplib::Request& req, httplib::Response& res) {
        if(!allowMemoryAccess(req)) { res.status=403; return; }
        static std::mutex comparing;
        std::unique_lock<std::mutex> guard(comparing,std::try_to_lock);
        if(!guard) { res.status=409; return; }
        auto& r=wakeRuntime();
        std::string wav;
        {
            std::lock_guard<std::mutex> lock(r.sampleMutex);
            wav=r.sampleWav;
        }
        if(wav.empty() || !stCtx.m_pInteractionCfg) { res.status=404; return; }
        Json rows=Json::array();
        for(const auto& u:compareSpeechSample(stCtx.m_pInteractionCfg->m_stAsr,wav)) {
            rows.push_back({{"model",u.backend},{"text",u.m_sText},{"ms",u.m_s32LatencyMs}});
        }
        res.set_content(rows.dump(),"application/json");
    });
    stServer.Get("/api/runtime/sample.wav", [](const httplib::Request& req, httplib::Response& res) {
        if(!allowMemoryAccess(req)) { res.status=403; return; }
        auto& r=wakeRuntime();
        std::lock_guard<std::mutex> lock(r.sampleMutex);
        if(r.sampleWav.empty()) { res.status=404; return; }
        res.set_header("Cache-Control","no-store");
        res.set_content(r.sampleWav,"audio/wav");
    });
    stServer.Get("/api/runtime/models", [&stCtx](const httplib::Request& req, httplib::Response& res) {
        if (!allowMemoryAccess(req)) {res.status=403; return;}
        auto& r=wakeRuntime();
        const auto remaining=std::max<int64_t>(0,r.until.load()-r.now());
        const char* phase=r.speaking?"播报":r.listening?"检测到语音":
            stCtx.m_pDialog && !stCtx.m_pDialog->activeWorkspaceTask().empty()?"执行":
            stCtx.m_pDialog && stCtx.m_pDialog->busy()?"对话":remaining?"连续交互":"待机";
        Json out={{"phase",phase},{"strict",r.enabled},{"kws_ready",r.ready.load()},
            {"remaining_ms",remaining},{"adaptive",r.adaptive},{"hits",r.hits.load()},
            {"echo_blocks",r.echoes.load()},{"speaker_rejected",r.denied.load()},
            {"audio_ready",r.audioReady.load()}};
        {
            std::lock_guard<std::mutex> lock(r.sampleMutex);
            if(!r.lastSpeech.empty()) out["speech"]=Json::parse(r.lastSpeech);
            out["has_sample"]=!r.sampleWav.empty();
        }
        res.set_header("Cache-Control","no-store");
        const auto append=[&](const char* key,const ModelMeter& m) {
            out["calls"][key]=m.load();
            out["details"][key]={{"active",m.active>0},{"reason",m.reason.load()},{"last_us",m.micros.load()}};
        };
        append("VAD",r.vad); append("KWS",r.kws); append("ASR",r.asr);
        append("声纹",r.speaker); append("人脸",r.face); append("表情",r.emotion);
        append("YOLO",r.det); append("LLM",r.llm); append("TTS",r.tts);
        res.set_header("Cache-Control","no-store");
        res.set_content(out.dump(),getContentType());
    });
    stServer.Get("/api/runtime/audio", [](const httplib::Request& req, httplib::Response& res) {
        if (!allowMemoryAccess(req)) {res.status=403; return;}
        res.set_header("Cache-Control","no-store");
        res.set_content(audioRuntimeSnapshotJson(),getContentType());
    });
    stServer.Get("/api/stats", [&stCtx](const httplib::Request&, httplib::Response& stRes) {
        stRes.set_content(handleStats(stCtx), getContentType());
    });
    stServer.Get("/api/config", [&stCtx](const httplib::Request&, httplib::Response& stRes) {
        stRes.set_content(handleGetConfig(stCtx), getContentType());
    });
    stServer.Post("/api/config",
                  [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
                      stRes.set_content(handlePostConfig(stCtx, stReq.body), getContentType());
                  });
    stServer.Get("/api/devices", [](const httplib::Request&, httplib::Response& stRes) {
        stRes.set_content(handleDevices(), getContentType());
    });
    stServer.Get("/api/source", [&stCtx](const httplib::Request&, httplib::Response& stRes) {
        stRes.set_content(handleGetSource(stCtx), getContentType());
    });
    stServer.Post("/api/source",
                  [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
                      stRes.set_content(handlePostSource(stCtx, stReq.body), getContentType());
                  });
    stServer.Get("/api/logs", [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
        if (!blockRemoteMemoryData(stCtx, stReq, stRes)) {
            stRes.set_content(handleLogs(stReq), getContentType());
        }
    });
    stServer.Get("/api/logfiles", [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
        if (!blockRemoteMemoryData(stCtx, stReq, stRes)) {
            stRes.set_content(handleLogFiles(), getContentType());
        }
    });
    stServer.Get("/api/logfile",
                 [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
                     if (blockRemoteMemoryData(stCtx, stReq, stRes)) {
                         return;
                     }
                     std::string sBody;
                     std::string sName;
                     bool bDownload = false;
                     int32_t s32Code = handleLogFileRead(stReq, sBody, sName, bDownload);

                     stRes.status = s32Code;
                     if (200 != s32Code) {
                         stRes.set_content(sBody, getContentType());
                     } else if (true == bDownload) {
                         stRes.set_header("Content-Disposition",
                                          "attachment; filename=\"" + sName + "\"");
                         stRes.set_content(sBody, "application/octet-stream");
                     } else {
                         stRes.set_content(sBody, "text/plain; charset=utf-8");
                     }
                 });
    stServer.Delete("/api/logfile",
                    [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
                        if (!blockRemoteMemoryData(stCtx, stReq, stRes)) {
                            stRes.set_content(handleLogFileDelete(stReq), getContentType());
                        }
                    });
    stServer.Get("/api/dialog/state", [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
        if (stCtx.m_pDialog && stCtx.m_pDialog->hasLocalMemory() && !allowMemoryAccess(stReq)) {
            stRes.status = 403;
            stRes.set_content("{\"error\":\"启用长期记忆时，对话状态只能从本机查看\"}", getContentType());
            return;
        }
        stRes.set_content(handleDialogState(stCtx), getContentType());
    });
    stServer.Get("/api/dialog/traces", [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
        if (blockRemoteMemoryData(stCtx, stReq, stRes)) {
            return;
        }
        stRes.set_header("Cache-Control", "no-store");
        stRes.set_content(nullptr == stCtx.m_pDialog ? "{\"error\":\"interaction disabled\"}"
                                                     : stCtx.m_pDialog->traces(), getContentType());
    });
    stServer.Post("/api/dialog/simulate", [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
        nlohmann::json jBody;
        std::vector<ChatMessage> vecMessages;
        ChatMessage stMsg;
        std::string sReply = "{\"error\":\"invalid messages\"}";

        stRes.status = 400;
        stRes.set_header("Cache-Control", "no-store");
        do {
            if (nullptr == stCtx.m_pDialog) {
                sReply = "{\"error\":\"interaction disabled\"}";
                break;
            }
            if (0 != stReq.get_header_value("Content-Type").find("application/json") ||
                131072 < stReq.body.size()) {
                break;
            }
            jBody = nlohmann::json::parse(stReq.body, nullptr, false);
            if (false == jBody.is_array() || 2 > jBody.size() || 66 < jBody.size() || 0 != jBody.size() % 2) {
                break;
            }
            for (const auto& jMsg : jBody) {
                stMsg.m_sRole = vecMessages.empty() ? "system" : (vecMessages.size() % 2 ? "user" : "assistant");
                if (false == jMsg.is_object() || false == jMsg.contains("role") || jMsg["role"] != stMsg.m_sRole ||
                    false == jMsg.contains("content") || false == jMsg["content"].is_string()) {
                    break;
                }
                stMsg.m_sContent = jMsg["content"].get<std::string>();
                if (true == stMsg.m_sContent.empty()) {
                    break;
                }
                vecMessages.push_back(stMsg);
            }
            if (jBody.size() == vecMessages.size()) {
                sReply = stCtx.m_pDialog->simulate(vecMessages);
                stRes.status = 200;
            }
        } while (0);
        stRes.set_content(sReply, getContentType());
    });
    stServer.Get("/api/dialog/prompt",
                 [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
                     if (stCtx.m_pDialog && stCtx.m_pDialog->hasLocalMemory() && !allowMemoryAccess(stReq)) {
                         stRes.status = 403;
                         stRes.set_content("{\"error\":\"启用长期记忆时，提示词只能从本机查看\"}", getContentType());
                         return;
                     }
                     stRes.set_header("Cache-Control", "no-store");
                     std::string sText = stReq.has_param("text")
                                             ? stReq.get_param_value("text")
                                             : std::string();

                     try {
                         stRes.set_content(handleDialogPrompt(stCtx, sText), getContentType());
                     } catch (const std::exception& stEx) {
                         stRes.status = 500;
                         stRes.set_content(nlohmann::json({{"error", stEx.what()}}).dump(),
                                           getContentType());
                     }
                 });
    stServer.Get("/api/graph", [&stCtx](const httplib::Request&, httplib::Response& stRes) {
        try {
            stRes.set_content(handleGraph(stCtx), getContentType());
        } catch (const std::exception& stEx) {
            stRes.status = 500;
            stRes.set_content(nlohmann::json({{"error", stEx.what()}}).dump(), getContentType());
        }
    });
    stServer.Get("/api/graph/node",
                 [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
                     if (stCtx.m_pDialog && stCtx.m_pDialog->hasLocalMemory() && !allowMemoryAccess(stReq)) {
                         stRes.status = 403;
                         stRes.set_content("{\"error\":\"启用长期记忆时，节点详情只能从本机查看\"}", getContentType());
                         return;
                     }
                     std::string sId = stReq.has_param("id") ? stReq.get_param_value("id")
                                                             : std::string();

                     if (true == sId.empty()) {
                         stRes.status = 400;
                         stRes.set_content("{\"error\":\"missing id\"}", getContentType());
                     } else {
                         try {
                             stRes.set_content(handleGraphNode(stCtx, sId), getContentType());
                         } catch (const std::exception& stEx) {
                             stRes.status = 500;
                             stRes.set_content(nlohmann::json({{"error", stEx.what()}}).dump(),
                                               getContentType());
                         }
                     }
                 });
    stServer.Post("/api/dialog/input",
                  [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
                      if (!blockRemoteMemoryData(stCtx, stReq, stRes)) {
                          stRes.set_content(handleDialogInput(stCtx, stReq.body), getContentType());
                      }
                  });
    stServer.Get("/api/voice/list",
                 [&stCtx](const httplib::Request&, httplib::Response& stRes) {
                     nlohmann::json jOut;

                     if (false == static_cast<bool>(stCtx.m_fnVoiceList)) {
                         jOut["ok"] = false;
                         jOut["error"] = "voice library unavailable";
                     } else {
                         stRes.set_content(stCtx.m_fnVoiceList(), getContentType());
                         return;
                     }
                     stRes.set_content(jOut.dump(), getContentType());
                 });
    stServer.Post("/api/voice/select",
                  [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
                      stRes.set_content(handleVoiceAction(stCtx, stReq.body, stCtx.m_fnVoiceSelect),
                                        getContentType());
                  });
    stServer.Post("/api/voice/delete",
                  [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
                      stRes.set_content(handleVoiceAction(stCtx, stReq.body, stCtx.m_fnVoiceRemove),
                                        getContentType());
                  });
    NAWA_LOGI("control: debug console routes registered (http://127.0.0.1:<port>/)");
    return;
}

}  // namespace nawa
