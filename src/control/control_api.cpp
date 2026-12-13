/**
 * @file control_api.cpp
 * @brief 调试台 HTTP 接口实现：请求解析、校验与响应序列化
 * @date 2026-12-06
 * @details 所有写操作只落到 RuntimeTunables 与 CommandQueue，不改动 AppConfig 本体
 */
#include "nawa/control/control_api.h"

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
#include "nawa/dialog/dialog_engine.h"
#include "nawa/io/video_devices.h"
#include "nawa/pipeline/orchestrator.h"
#include "nawa/preview/mjpeg_sink.h"
#include "nawa/preview/preview_hub.h"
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
void registerControlRoutes(httplib::Server& stServer, ControlContext& stCtx) {
    stServer.Get("/", [](const httplib::Request&, httplib::Response& stRes) {
        stRes.set_content(getConsoleHtml(), "text/html; charset=utf-8");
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
        stRes.set_content(handleLogs(stReq), getContentType());
    });
    stServer.Get("/api/logfiles", [](const httplib::Request&, httplib::Response& stRes) {
        stRes.set_content(handleLogFiles(), getContentType());
    });
    stServer.Get("/api/logfile",
                 [](const httplib::Request& stReq, httplib::Response& stRes) {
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
                    [](const httplib::Request& stReq, httplib::Response& stRes) {
                        stRes.set_content(handleLogFileDelete(stReq), getContentType());
                    });
    stServer.Get("/api/dialog/state", [&stCtx](const httplib::Request&, httplib::Response& stRes) {
        stRes.set_content(handleDialogState(stCtx), getContentType());
    });
    stServer.Post("/api/dialog/input",
                  [&stCtx](const httplib::Request& stReq, httplib::Response& stRes) {
                      stRes.set_content(handleDialogInput(stCtx, stReq.body), getContentType());
                  });
    NAWA_LOGI("control: debug console routes registered (http://127.0.0.1:<port>/)");
    return;
}

}  // namespace nawa
