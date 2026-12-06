/**
 * @file runtime_tunables.cpp
 * @brief 可热改参数的校验与提交实现
 * @date 2026-12-06
 * @details 采用「先全量校验、再统一提交」的两段式，任一字段非法则整包拒绝
 */
#include "nawa/control/runtime_tunables.h"

#include <cmath>
#include <exception>

#include "nlohmann/json.hpp"

namespace nawa {
namespace {

using Json = nlohmann::json;

struct StagePatch {
    StageTune* m_pTune = nullptr;
    std::string m_sId;
    float m_f32Conf = 0.f;
    bool m_bConf = false;
    float m_f32Iou = 0.f;
    bool m_bIou = false;
    int32_t m_s32MaxDet = 0;
    bool m_bMaxDet = false;
    int32_t m_s32EveryN = 1;
    bool m_bEveryN = false;
};

struct PreviewPatch {
    bool m_bOverlay = false;
    bool m_bHasOverlay = false;
    int32_t m_s32JpegQuality = 70;
    bool m_bHasQuality = false;
    int32_t m_s32Fps = 30;
    bool m_bHasFps = false;
    int32_t m_s32Width = 0;
    bool m_bHasWidth = false;
    int32_t m_s32Height = 0;
    bool m_bHasHeight = false;
};

/**
 * @fn readFloat
 * @brief 读取浮点字段并做范围校验
 * @param[in] jNode JSON 节点
 * @param[in] pKey 字段名
 * @param[in] f32Min 下界（含）
 * @param[in] f32Max 上界（含）
 * @param[out] f32Out 输出值
 * @return true 合法
 */
bool readFloat(const Json& jNode, const char* pKey, float f32Min, float f32Max, float& f32Out) {
    bool bRet = false;
    double d64Value = 0.0;

    do {
        if (false == jNode.contains(pKey) || false == jNode[pKey].is_number()) {
            break;
        }
        d64Value = jNode[pKey].get<double>();
        if (0 != std::isnan(d64Value) || d64Value < f32Min || d64Value > f32Max) {
            break;
        }
        f32Out = static_cast<float>(d64Value);
        bRet = true;
    } while (0);

    return bRet;
}

/**
 * @fn readInt
 * @brief 读取整型字段并做范围校验，非整数值视为非法
 * @param[in] jNode JSON 节点
 * @param[in] pKey 字段名
 * @param[in] s32Min 下界（含）
 * @param[in] s32Max 上界（含）
 * @param[out] s32Out 输出值
 * @return true 合法
 */
bool readInt(const Json& jNode, const char* pKey, int32_t s32Min, int32_t s32Max, int32_t& s32Out) {
    bool bRet = false;
    double d64Value = 0.0;

    do {
        if (false == jNode.contains(pKey) || false == jNode[pKey].is_number()) {
            break;
        }
        d64Value = jNode[pKey].get<double>();
        if (0 != std::isnan(d64Value) || d64Value != std::floor(d64Value)) {
            break;
        }
        if (d64Value < static_cast<double>(s32Min) || d64Value > static_cast<double>(s32Max)) {
            break;
        }
        s32Out = static_cast<int32_t>(d64Value);
        bRet = true;
    } while (0);

    return bRet;
}

/**
 * @fn reject
 * @brief 记录一条拒绝原因
 * @param[out] stResult 结果集合
 * @param[in] sPath 字段路径
 * @param[in] sReason 原因
 * @return 无
 */
void reject(PatchResult& stResult, const std::string& sPath, const std::string& sReason) {
    stResult.m_vecRejected.push_back(sPath + ": " + sReason);
    return;
}

/**
 * @fn parsePipelinePatch
 * @brief 解析检测阶段的阈值补丁
 * @param[in] jPipeline pipeline 节点
 * @param[in] mapStages 阶段热改参数表
 * @param[out] vecPatch 待提交项
 * @param[out] stResult 结果集合
 * @return true 全部字段合法
 */
bool parsePipelinePatch(const Json& jPipeline,
                        std::map<std::string, std::unique_ptr<StageTune>>& mapStages,
                        std::vector<StagePatch>& vecPatch, PatchResult& stResult) {
    bool bRet = false;
    size_t szIdx = 0;

    do {
        if (false == jPipeline.contains("stages") || false == jPipeline["stages"].is_array()) {
            reject(stResult, "pipeline", "expects an array field 'stages'");
            break;
        }
        for (const auto& jStage : jPipeline["stages"]) {
            StagePatch stPatch;
            std::string sId;

            if (false == jStage.is_object() || false == jStage.contains("id") ||
                false == jStage["id"].is_string()) {
                reject(stResult, "pipeline.stages", "each item requires a string 'id'");
                break;
            }
            sId = jStage["id"].get<std::string>();
            auto itFound = mapStages.find(sId);
            if (mapStages.end() == itFound) {
                reject(stResult, "pipeline.stages." + sId, "unknown stage id");
                continue;
            }
            stPatch.m_pTune = itFound->second.get();
            stPatch.m_sId = sId;
            for (auto itField = jStage.begin(); itField != jStage.end(); ++itField) {
                const std::string sKey = itField.key();

                if ("id" == sKey) {
                    continue;
                }
                if ("conf" == sKey) {
                    if (false == readFloat(jStage, "conf", 0.f, 99.f, stPatch.m_f32Conf)) {
                        reject(stResult, "pipeline.stages." + sId + ".conf", "out of range [0,99]");
                    } else {
                        stPatch.m_bConf = true;
                    }
                } else if ("iou" == sKey) {
                    if (false == readFloat(jStage, "iou", 0.01f, 1.f, stPatch.m_f32Iou)) {
                        reject(stResult, "pipeline.stages." + sId + ".iou", "out of range (0,1]");
                    } else {
                        stPatch.m_bIou = true;
                    }
                } else if ("max_det" == sKey) {
                    if (false == readInt(jStage, "max_det", 1, 1000, stPatch.m_s32MaxDet)) {
                        reject(stResult, "pipeline.stages." + sId + ".max_det", "out of range [1,1000]");
                    } else {
                        stPatch.m_bMaxDet = true;
                    }
                } else if ("every_n_frames" == sKey) {
                    if (false == readInt(jStage, "every_n_frames", 1, 100, stPatch.m_s32EveryN)) {
                        reject(stResult, "pipeline.stages." + sId + ".every_n_frames",
                               "out of range [1,100]");
                    } else {
                        stPatch.m_bEveryN = true;
                    }
                } else {
                    reject(stResult, "pipeline.stages." + sId + "." + sKey, "not hot-tunable");
                }
            }
            if (stPatch.m_bConf || stPatch.m_bIou || stPatch.m_bMaxDet || stPatch.m_bEveryN) {
                vecPatch.push_back(stPatch);
            }
        }
        bRet = true;
    } while (0);

    return bRet;
}

/**
 * @fn parsePreviewPatch
 * @brief 解析预览层的热改补丁
 * @param[in] jPreview preview 节点
 * @param[in] bRtpEnabled RTP 是否启用（启用时缩放尺寸不可热改）
 * @param[out] stPatch 待提交项
 * @param[out] stResult 结果集合
 * @return true 全部字段合法
 */
bool parsePreviewPatch(const Json& jPreview, bool bRtpEnabled, PreviewPatch& stPatch,
                       PatchResult& stResult) {
    bool bRet = false;

    do {
        if (false == jPreview.is_object()) {
            reject(stResult, "preview", "expects an object");
            break;
        }
        for (auto itField = jPreview.begin(); itField != jPreview.end(); ++itField) {
            const std::string sKey = itField.key();

            if ("overlay" == sKey) {
                if (false == jPreview["overlay"].is_boolean()) {
                    reject(stResult, "preview.overlay", "expects a boolean");
                } else {
                    stPatch.m_bOverlay = jPreview["overlay"].get<bool>();
                    stPatch.m_bHasOverlay = true;
                }
            } else if ("jpeg_quality" == sKey) {
                if (false == readInt(jPreview, "jpeg_quality", 1, 100, stPatch.m_s32JpegQuality)) {
                    reject(stResult, "preview.jpeg_quality", "out of range [1,100]");
                } else {
                    stPatch.m_bHasQuality = true;
                }
            } else if ("fps" == sKey) {
                if (false == readInt(jPreview, "fps", 1, 120, stPatch.m_s32Fps)) {
                    reject(stResult, "preview.fps", "out of range [1,120]");
                } else {
                    stPatch.m_bHasFps = true;
                }
            } else if ("width" == sKey || "height" == sKey) {
                // RTP 打开时编码器与 SDP 已按启动尺寸固定，改尺寸会把越界帧喂给 H.264 MFT
                if (true == bRtpEnabled) {
                    stResult.m_vecNeedRestart.push_back("preview." + sKey);
                } else if ("width" == sKey) {
                    if (false == readInt(jPreview, "width", 0, 7680, stPatch.m_s32Width)) {
                        reject(stResult, "preview.width", "out of range [0,7680]");
                    } else {
                        stPatch.m_bHasWidth = true;
                    }
                } else {
                    if (false == readInt(jPreview, "height", 0, 4320, stPatch.m_s32Height)) {
                        reject(stResult, "preview.height", "out of range [0,4320]");
                    } else {
                        stPatch.m_bHasHeight = true;
                    }
                }
            } else {
                stResult.m_vecNeedRestart.push_back("preview." + sKey);
            }
        }
        bRet = true;
    } while (0);

    return bRet;
}

}  // namespace

/**
 * @fn RuntimeTunables
 * @brief 依据启动配置初始化热改参数
 * @param[in] stCfg 启动配置
 * @return 无
 */
RuntimeTunables::RuntimeTunables(const AppConfig& stCfg) {
    for (const auto& stStage : stCfg.m_stPipeline.m_vecStages) {
        if ("yolo_detect" != stStage.m_sType || true == stStage.m_sId.empty()) {
            continue;
        }
        auto upTune = std::make_unique<StageTune>();
        upTune->m_f32Conf.store(stStage.m_f32Conf);
        upTune->m_f32Iou.store(stStage.m_f32Iou);
        upTune->m_s32MaxDet.store(stStage.m_s32MaxDet);
        upTune->m_s32EveryN.store((0 < stStage.m_s32EveryNFrames) ? stStage.m_s32EveryNFrames : 1);
        m_mapStages[stStage.m_sId] = std::move(upTune);
    }
    m_bOverlay = stCfg.m_stPreview.m_bOverlay;
    m_s32JpegQuality = (0 < stCfg.m_stPreview.m_s32JpegQuality) ? stCfg.m_stPreview.m_s32JpegQuality : 70;
    m_s32PreviewFps = (0 < stCfg.m_stPreview.m_s32Fps) ? stCfg.m_stPreview.m_s32Fps : 30;
    m_s32PreviewWidth = stCfg.m_stPreview.m_s32Width;
    m_s32PreviewHeight = stCfg.m_stPreview.m_s32Height;
    m_bRtpEnabled = stCfg.m_stPreview.m_bEnabled && stCfg.m_stPreview.m_bRtpEnabled;
    m_sLogLevel = stCfg.m_stLogging.m_sLevel;
    return;
}

/**
 * @fn findStage
 * @brief 按阶段标识查找热改参数
 * @param[in] sStageId 阶段标识
 * @return 命中返回指针，否则返回 nullptr
 */
StageTune* RuntimeTunables::findStage(const std::string& sStageId) {
    StageTune* pRet = nullptr;
    auto itFound = m_mapStages.find(sStageId);

    if (m_mapStages.end() != itFound) {
        pRet = itFound->second.get();
    }
    return pRet;
}

/**
 * @fn getOverlay
 * @brief 是否叠加检测框
 * @return true 叠加
 */
bool RuntimeTunables::getOverlay() const {
    bool bRet = false;

    {
        std::lock_guard<std::mutex> stLock(m_mu);
        bRet = m_bOverlay;
    }
    return bRet;
}

/**
 * @fn getJpegQuality
 * @brief 获取 JPEG 质量
 * @return 质量值
 */
int32_t RuntimeTunables::getJpegQuality() const {
    int32_t s32Ret = 0;

    {
        std::lock_guard<std::mutex> stLock(m_mu);
        s32Ret = m_s32JpegQuality;
    }
    return s32Ret;
}

/**
 * @fn getPreviewFps
 * @brief 获取预览发布帧率上限
 * @return 帧率
 */
int32_t RuntimeTunables::getPreviewFps() const {
    int32_t s32Ret = 0;

    {
        std::lock_guard<std::mutex> stLock(m_mu);
        s32Ret = m_s32PreviewFps;
    }
    return s32Ret;
}

/**
 * @fn getPreviewWidth
 * @brief 获取预览缩放目标宽
 * @return 宽度（0 表示跟随采集）
 */
int32_t RuntimeTunables::getPreviewWidth() const {
    int32_t s32Ret = 0;

    {
        std::lock_guard<std::mutex> stLock(m_mu);
        s32Ret = m_s32PreviewWidth;
    }
    return s32Ret;
}

/**
 * @fn getPreviewHeight
 * @brief 获取预览缩放目标高
 * @return 高度（0 表示跟随采集）
 */
int32_t RuntimeTunables::getPreviewHeight() const {
    int32_t s32Ret = 0;

    {
        std::lock_guard<std::mutex> stLock(m_mu);
        s32Ret = m_s32PreviewHeight;
    }
    return s32Ret;
}

/**
 * @fn getLogLevel
 * @brief 获取日志级别名称
 * @return 级别名称
 */
std::string RuntimeTunables::getLogLevel() const {
    std::string sRet;

    {
        std::lock_guard<std::mutex> stLock(m_mu);
        sRet = m_sLogLevel;
    }
    return sRet;
}

/**
 * @fn applyToConfig
 * @brief 把当前热改值写回配置副本
 * @param[inout] stCfg 目标配置
 * @return 无
 */
void RuntimeTunables::applyToConfig(AppConfig& stCfg) const {
    std::lock_guard<std::mutex> stLock(m_mu);

    for (auto& stStage : stCfg.m_stPipeline.m_vecStages) {
        auto itFound = m_mapStages.find(stStage.m_sId);
        if (m_mapStages.end() == itFound) {
            continue;
        }
        stStage.m_f32Conf = itFound->second->m_f32Conf.load();
        stStage.m_f32Iou = itFound->second->m_f32Iou.load();
        stStage.m_s32MaxDet = itFound->second->m_s32MaxDet.load();
        stStage.m_s32EveryNFrames = itFound->second->m_s32EveryN.load();
    }
    stCfg.m_stPreview.m_bOverlay = m_bOverlay;
    stCfg.m_stPreview.m_s32JpegQuality = m_s32JpegQuality;
    stCfg.m_stPreview.m_s32Fps = m_s32PreviewFps;
    stCfg.m_stPreview.m_s32Width = m_s32PreviewWidth;
    stCfg.m_stPreview.m_s32Height = m_s32PreviewHeight;
    stCfg.m_stLogging.m_sLevel = m_sLogLevel;
    return;
}

/**
 * @fn applyPatch
 * @brief 校验并提交热改补丁（全量校验通过才提交）
 * @param[in] sPatchJson 只包含可热改字段的 JSON 补丁
 * @param[out] stResult 应用/需重启/被拒绝的明细
 * @return true 无任何字段被拒绝
 */
bool RuntimeTunables::applyPatch(const std::string& sPatchJson, PatchResult& stResult) {
    bool bRet = false;
    Json jPatch;
    std::vector<StagePatch> vecStagePatch;
    PreviewPatch stPreviewPatch;
    std::string sLogLevel;

    do {
        try {
            jPatch = Json::parse(sPatchJson);
        } catch (const std::exception& stEx) {
            reject(stResult, "patch", std::string("invalid json: ") + stEx.what());
            break;
        }
        if (false == jPatch.is_object()) {
            reject(stResult, "patch", "expects a json object");
            break;
        }

        if (true == jPatch.contains("pipeline")) {
            parsePipelinePatch(jPatch["pipeline"], m_mapStages, vecStagePatch, stResult);
        }
        if (true == jPatch.contains("preview")) {
            parsePreviewPatch(jPatch["preview"], m_bRtpEnabled, stPreviewPatch, stResult);
        }
        if (true == jPatch.contains("logging")) {
            if (true == jPatch["logging"].contains("level") &&
                true == jPatch["logging"]["level"].is_string()) {
                sLogLevel = jPatch["logging"]["level"].get<std::string>();
                if ("debug" != sLogLevel && "info" != sLogLevel && "warn" != sLogLevel &&
                    "error" != sLogLevel) {
                    reject(stResult, "logging.level", "expects debug|info|warn|error");
                }
            } else {
                reject(stResult, "logging.level", "expects a string");
            }
        }

        if (false == stResult.m_vecRejected.empty()) {
            break;
        }

        // 提交阶段：全部校验通过后一次性写入
        for (const auto& stPatch : vecStagePatch) {
            if (true == stPatch.m_bConf) {
                stPatch.m_pTune->m_f32Conf.store(stPatch.m_f32Conf);
                stResult.m_vecApplied.push_back("pipeline.stages." + stPatch.m_sId + ".conf");
            }
            if (true == stPatch.m_bIou) {
                stPatch.m_pTune->m_f32Iou.store(stPatch.m_f32Iou);
                stResult.m_vecApplied.push_back("pipeline.stages." + stPatch.m_sId + ".iou");
            }
            if (true == stPatch.m_bMaxDet) {
                stPatch.m_pTune->m_s32MaxDet.store(stPatch.m_s32MaxDet);
                stResult.m_vecApplied.push_back("pipeline.stages." + stPatch.m_sId + ".max_det");
            }
            if (true == stPatch.m_bEveryN) {
                stPatch.m_pTune->m_s32EveryN.store(stPatch.m_s32EveryN);
                stResult.m_vecApplied.push_back("pipeline.stages." + stPatch.m_sId +
                                                ".every_n_frames");
            }
        }
        {
            std::lock_guard<std::mutex> stLock(m_mu);
            if (true == stPreviewPatch.m_bHasOverlay) {
                m_bOverlay = stPreviewPatch.m_bOverlay;
                stResult.m_vecApplied.push_back("preview.overlay");
            }
            if (true == stPreviewPatch.m_bHasQuality) {
                m_s32JpegQuality = stPreviewPatch.m_s32JpegQuality;
                stResult.m_vecApplied.push_back("preview.jpeg_quality");
            }
            if (true == stPreviewPatch.m_bHasFps) {
                m_s32PreviewFps = stPreviewPatch.m_s32Fps;
                stResult.m_vecApplied.push_back("preview.fps");
            }
            if (true == stPreviewPatch.m_bHasWidth) {
                m_s32PreviewWidth = stPreviewPatch.m_s32Width;
                stResult.m_vecApplied.push_back("preview.width");
            }
            if (true == stPreviewPatch.m_bHasHeight) {
                m_s32PreviewHeight = stPreviewPatch.m_s32Height;
                stResult.m_vecApplied.push_back("preview.height");
            }
            if (false == sLogLevel.empty()) {
                m_sLogLevel = sLogLevel;
                stResult.m_vecApplied.push_back("logging.level");
            }
        }
        bRet = true;
    } while (0);

    return bRet;
}

/**
 * @fn toJson
 * @brief 输出当前热改值
 * @return JSON 字符串
 */
std::string RuntimeTunables::toJson() const {
    Json jRoot;
    Json jStages = Json::array();
    std::string sRet;

    for (const auto& stPair : m_mapStages) {
        jStages.push_back({{"id", stPair.first},
                           {"conf", stPair.second->m_f32Conf.load()},
                           {"iou", stPair.second->m_f32Iou.load()},
                           {"max_det", stPair.second->m_s32MaxDet.load()},
                           {"every_n_frames", stPair.second->m_s32EveryN.load()}});
    }
    {
        std::lock_guard<std::mutex> stLock(m_mu);
        jRoot["pipeline"] = {{"stages", std::move(jStages)}};
        jRoot["preview"] = {{"overlay", m_bOverlay},
                            {"jpeg_quality", m_s32JpegQuality},
                            {"fps", m_s32PreviewFps},
                            {"width", m_s32PreviewWidth},
                            {"height", m_s32PreviewHeight}};
        jRoot["logging"] = {{"level", m_sLogLevel}};
    }
    sRet = jRoot.dump();
    return sRet;
}

}  // namespace nawa
