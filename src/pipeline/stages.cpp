/**
 * @file stages.cpp
 * @brief 内置阶段实现：YOLO 检测、预览发布、结果上报
 * @date 2026-12-06
 * @details 同一阶段实例会被多帧并发调用，阶段内需串行化状态
 */
// [AI-BEGIN]
#include "nawa/audio/wake_runtime.h"
#include "nawa/pipeline/stage.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "nawa/common/log.h"
#include "nawa/control/runtime_stats.h"
#include "nawa/control/runtime_tunables.h"
#include "nawa/postprocess/tracker.h"
#include "nawa/postprocess/yolo_decode.h"
#include "nawa/preprocess/preprocess.h"
#include "nawa/preview/preview_hub.h"

namespace nawa {
namespace {

/**
 * @fn getElapsedMs
 * @brief 计算自起始时间点以来的毫秒数
 * @param[in] tpStart 起始时间点
 * @return 耗时毫秒
 */
double getElapsedMs(TimePoint tpStart) {
    double d64Ret = 0.0;

    d64Ret = std::chrono::duration<double, std::milli>(now() - tpStart).count();
    return d64Ret;
}

/**
 * @fn writeDumpFile
 * @brief 写入带 4x int64 文件头的浮点数组（用于数值一致性校验）
 * @param[in] sPath 目标路径
 * @param[in] vecShape 形状（最多 4 维，不足补 0）
 * @param[in] pData 数据指针
 * @param[in] szCount 元素数
 * @return 无
 */
void writeDumpFile(const std::string& sPath, const std::vector<int64_t>& vecShape,
                   const float* pData, size_t szCount) {
    std::vector<int64_t> vecHeader;
    std::FILE* pFile = nullptr;
    size_t szIdx = 0;

    vecHeader.resize(4, 0);
    for (szIdx = 0; szIdx < vecShape.size() && szIdx < 4; ++szIdx) {
        vecHeader[szIdx] = vecShape[szIdx];
    }
    pFile = std::fopen(sPath.c_str(), "wb");
    if (nullptr != pFile) {
        std::fwrite(vecHeader.data(), sizeof(int64_t), vecHeader.size(), pFile);
        std::fwrite(pData, sizeof(float), szCount, pFile);
        std::fclose(pFile);
    }
    return;
}

class YoloDetectStage : public IStage {
public:
    /**
     * @fn YoloDetectStage
     * @brief 构造检测阶段
     * @param[in] stSpec 阶段配置
     * @param[in] stModel 模型配置
     * @param[in] pBackend 推理后端
     * @param[in] stPreCfg 预处理配置
     * @param[in] pTune 热改参数（可为空，表示不热改）
     * @param[in] pStats 运行时统计（可为空）
     * @return 无
     */
    YoloDetectStage(const StageConfig& stSpec, const ModelConfig& stModel, IInferBackend* pBackend,
                    const PreprocessConfig& stPreCfg, StageTune* pTune, RuntimeStats* pStats)
        : m_sId(stSpec.m_sId),
          m_s32EveryN(0 < stSpec.m_s32EveryNFrames ? stSpec.m_s32EveryNFrames : 1),
          m_pBackend(pBackend),
          m_pTune(pTune),
          m_pStats(pStats),
          m_stPre(stPreCfg) {
        std::ifstream ifsFile;
        std::string sLine;

        m_stParams.m_f32Conf = stSpec.m_f32Conf;
        m_stParams.m_f32Iou = stSpec.m_f32Iou;
        m_stParams.m_s32MaxDet = stSpec.m_s32MaxDet;

        // 可选标签文件：一行一个类别名
        if (false == stModel.m_sLabelFile.empty()) {
            ifsFile.open(stModel.m_sLabelFile);
            if (false == ifsFile.is_open()) {
                // 静默回退会让人误以为是数据集/模型问题，这里必须显式告警
                NAWA_LOGW("stage '%s': label file not found (%s), falling back to built-in COCO 80 names "
                          "-> 显示的类别名将与模型训练集不一致",
                          m_sId.c_str(), stModel.m_sLabelFile.c_str());
            }
        }
        if (true == ifsFile.is_open()) {
            while (std::getline(ifsFile, sLine)) {
                if (false == sLine.empty() && '\r' == sLine.back()) {
                    sLine.pop_back();
                }
                if (false == sLine.empty()) {
                    m_vecNames.push_back(sLine);
                }
            }
            ifsFile.close();
            if (false == m_vecNames.empty()) {
                m_stParams.m_pLabels = &m_vecNames;
                NAWA_LOGI("stage '%s': loaded %zu label(s) from %s (first='%s')", m_sId.c_str(),
                          m_vecNames.size(), stModel.m_sLabelFile.c_str(),
                          m_vecNames.front().c_str());
            } else {
                NAWA_LOGW("stage '%s': label file is empty (%s), falling back to COCO names",
                          m_sId.c_str(), stModel.m_sLabelFile.c_str());
            }
        }
        return;
    }

    /**
     * @fn getId
     * @brief 获取阶段标识
     * @return 阶段标识
     */
    const std::string& getId() const override { return m_sId; }

    /**
     * @fn run
     * @brief 执行预处理、推理与后处理
     * @param[inout] stCtx 流水线上下文
     * @return 无
     */
    void run(PipelineContext& stCtx) override {
        std::string sErr;
        TimePoint tpPre;
        TimePoint tpInfer;
        TimePoint tpPost;
        int64_t s64PreNs = 0;
        int64_t s64InferNs = 0;
        int64_t s64PostNs = 0;
        double d64PreMs = 0.0;
        double d64InferMs = 0.0;
        double d64PostMs = 0.0;
        int32_t s32EveryN = 0;
        PreprocessOutput stPreOut;
        DecodeParams stParams;
        std::vector<Tensor> vecOutputs;
        std::vector<Detection> vecDets;
        std::map<std::string, int32_t> mapPerClass;
        // 同一阶段实例会被多帧并发调用（多个 worker），而推理后端本身是串行的；
        // 这里串行化整个阶段，避免 m_vecLast 等状态竞争。
        std::lock_guard<std::mutex> stStageLock(m_muStage);

        do {
            if (nullptr == stCtx.m_spImage.get()) {
                stCtx.setError("stage '" + m_sId + "': no image in context");
                break;
            }

            auto& runtime=wakeRuntime();
            if (runtime.adaptive && !runtime.needObjects.load()) {
                m_vecLast.clear();
                break;
            }
            // 热改参数每帧现读，nullptr 时退回构造期取值
            s32EveryN = (nullptr != m_pTune) ? m_pTune->m_s32EveryN.load() : m_s32EveryN;
            if (1 > s32EveryN) {
                s32EveryN = 1;
            }
            stParams = m_stParams;
            if (nullptr != m_pTune) {
                stParams.m_f32Conf = m_pTune->m_f32Conf.load();
                stParams.m_f32Iou = m_pTune->m_f32Iou.load();
                stParams.m_s32MaxDet = m_pTune->m_s32MaxDet.load();
            }

            // 降频运行：复用上一帧结果，保证下游结果稳定
            if (1 < s32EveryN &&
                0 != (stCtx.m_u64FrameId % static_cast<uint64_t>(s32EveryN))) {
                std::lock_guard<std::mutex> stLock(stCtx.m_mu);
                stCtx.m_vecDetections = m_vecLast;
                break;
            }

            ModelCall det(runtime.det,runtime.needObjects?"观察请求":"常规采样");
            tpPre = now();
            s64PreNs = toNs(tpPre);
            if (false == m_stPre.letterbox(stCtx.m_spImage->getView(), stPreOut, sErr)) {
                stCtx.setError("stage '" + m_sId + "': " + sErr);
                break;
            }
            d64PreMs = getElapsedMs(tpPre);

            tpInfer = now();
            s64InferNs = toNs(tpInfer);
            if (false == m_pBackend->infer(stPreOut.m_vecData.data(),
                                           {1, 3, stPreOut.m_s32Height, stPreOut.m_s32Width},
                                           vecOutputs, sErr)) {
                stCtx.setError("stage '" + m_sId + "': " + sErr);
                break;
            }
            d64InferMs = getElapsedMs(tpInfer);

            tpPost = now();
            s64PostNs = toNs(tpPost);
            if (true == vecOutputs.empty() ||
                false == decodeYolo(vecOutputs[0], stParams, stPreOut.m_f32Scale,
                                    stPreOut.m_s32PadX, stPreOut.m_s32PadY,
                                    stPreOut.m_s32SrcWidth, stPreOut.m_s32SrcHeight, vecDets,
                                    sErr)) {
                stCtx.setError("stage '" + m_sId + "': " + sErr);
                break;
            }
            d64PostMs = getElapsedMs(tpPost);

            // 多目标关联：给每个目标稳定 ID 与独立计时，供叠加框与报文使用
            m_tracker.update(vecDets, static_cast<double>(toNs(stCtx.m_tpCapture)) / 1e9);

            if (nullptr != m_pStats || runtime.needObjects) {
                for (const auto& stDet : vecDets) {
                    mapPerClass[(true == stDet.m_sLabel.empty())
                                    ? ("class_" + std::to_string(stDet.m_s32ClassId))
                                    : stDet.m_sLabel] += 1;
                }
                if (runtime.needObjects) {
                    std::lock_guard<std::mutex> guard(runtime.visual);
                    runtime.objects=mapPerClass;
                    ++runtime.objectSeq;
                    runtime.needObjects=false;
                    runtime.updated.notify_all();
                }
            }
            if (m_pStats) {
                m_pStats->setDetectTiming(d64PreMs, d64InferMs, d64PostMs);
                m_pStats->setDetections(vecDets.size(), mapPerClass);
            }

            {
                std::lock_guard<std::mutex> stLock(stCtx.m_mu);
                stCtx.m_vecDetections = vecDets;
                m_vecLast = std::move(vecDets);
            }

            // 数值一致性调试：首帧落盘原始图像、预处理张量与模型输出
            if (false == m_bDumped && nullptr != std::getenv("NAWA_DUMP_DIR")) {
                std::string sDir = std::getenv("NAWA_DUMP_DIR");
                ImageView stRaw = stCtx.m_spImage->getView();
                std::vector<int64_t> vecRawHeader = {stRaw.m_s32Width, stRaw.m_s32Height,
                                                     stRaw.m_s32Stride, 0};

                writeDumpFile(sDir + "/raw_bgra.bin", vecRawHeader,
                              reinterpret_cast<const float*>(stRaw.m_pData), 0);
                // raw 数据按字节追加在 4x int64 头之后
                {
                    std::FILE* pRaw = std::fopen((sDir + "/raw_bgra.bin").c_str(), "ab");
                    if (nullptr != pRaw) {
                        std::fwrite(stRaw.m_pData, 1,
                                    static_cast<size_t>(stRaw.m_s32Stride) * stRaw.m_s32Height, pRaw);
                        std::fclose(pRaw);
                    }
                }
                writeDumpFile(sDir + "/pre_nchw.bin", {1, 3, stPreOut.m_s32Height, stPreOut.m_s32Width},
                              stPreOut.m_vecData.data(), stPreOut.m_vecData.size());
                writeDumpFile(sDir + "/out.bin", vecOutputs[0].m_vecShape,
                              vecOutputs[0].m_vecData.data(), vecOutputs[0].m_vecData.size());
                m_bDumped = true;
            }

            stCtx.addTrace(m_sId + ".pre", d64PreMs, s64PreNs);
            stCtx.addTrace(m_sId + ".infer", d64InferMs, s64InferNs);
            stCtx.addTrace(m_sId + ".post", d64PostMs, s64PostNs);
        } while (0);
        return;
    }

private:
    std::string m_sId;
    int32_t m_s32EveryN;
    IInferBackend* m_pBackend;
    StageTune* m_pTune;
    RuntimeStats* m_pStats;
    SimpleTracker m_tracker;
    Preprocessor m_stPre;
    DecodeParams m_stParams;
    std::vector<std::string> m_vecNames;
    std::vector<Detection> m_vecLast;
    bool m_bDumped = false;
    std::mutex m_muStage;
};

// 预览阶段：把「原始帧 + 本帧检测结果」推给预览中枢（无订阅者时零开销）。
class PreviewStage : public IStage {
public:
    /**
     * @fn PreviewStage
     * @brief 构造预览阶段
     * @param[in] sId 阶段标识
     * @param[in] spHub 预览中枢
     * @return 无
     */
    PreviewStage(const std::string& sId, std::shared_ptr<PreviewHub> spHub)
        : m_sId(sId), m_spHub(std::move(spHub)) {
        return;
    }

    /**
     * @fn getId
     * @brief 获取阶段标识
     * @return 阶段标识
     */
    const std::string& getId() const override { return m_sId; }

    /**
     * @fn run
     * @brief 发布预览帧
     * @param[inout] stCtx 流水线上下文
     * @return 无
     */
    void run(PipelineContext& stCtx) override {
        std::vector<Detection> vecDets;

        do {
            if (nullptr == m_spHub.get() || nullptr == stCtx.m_spImage.get()) {
                break;
            }
            if (false == m_spHub->hasSubscribers()) {
                break;  // 无人观看：不缩放、不叠加
            }
            {
                std::lock_guard<std::mutex> stLock(stCtx.m_mu);
                vecDets = stCtx.m_vecDetections;
            }
            NAWA_LOGD("preview: publish dets=%zu w=%d h=%d", vecDets.size(),
                      stCtx.m_spImage->m_s32Width, stCtx.m_spImage->m_s32Height);
            m_spHub->publish(stCtx.m_spImage->getView(), vecDets);
        } while (0);
        return;
    }

private:
    std::string m_sId;
    std::shared_ptr<PreviewHub> m_spHub;
};

class ReportStage : public IStage {
public:
    /**
     * @brief 构造上报阶段
     * @param[in] sId 阶段标识
     * @param[in] pReporter 上报器
     * @return 无
     */
    ReportStage(const std::string& sId, IReporter* pReporter)
        : m_sId(sId), m_pReporter(pReporter) {
        return;
    }

    /**
     * @fn getId
     * @brief 获取阶段标识
     * @return 阶段标识
     */
    const std::string& getId() const override { return m_sId; }

    /**
     * @fn run
     * @brief 组装结果报文并通过上报层发送
     * @param[inout] stCtx 流水线上下文
     * @return 无
     */
    void run(PipelineContext& stCtx) override {
        ResultEnvelope stEnv;
        int64_t s64StartNs = 0;
        int64_t s64EndNs = 0;
        int64_t s64TraceEnd = 0;

        do {
            if (nullptr == m_pReporter) {
                stCtx.setError("stage '" + m_sId + "': no reporter configured");
                break;
            }

            stEnv.m_sStreamId = stCtx.m_sStreamId;
            stEnv.m_u64FrameId = stCtx.m_u64FrameId;
            stEnv.m_s64TsNs = toNs(stCtx.m_tpCapture);
            if (nullptr != stCtx.m_spImage.get()) {
                stEnv.m_s32ImageWidth = stCtx.m_spImage->m_s32Width;
                stEnv.m_s32ImageHeight = stCtx.m_spImage->m_s32Height;
            }
            stEnv.m_sStatus = getStatusName(stCtx.m_enStatus);
            stEnv.m_sError = stCtx.m_sError;

            {
                std::lock_guard<std::mutex> stLock(stCtx.m_mu);
                stEnv.m_vecDetections = stCtx.m_vecDetections;
                stEnv.m_vecTracks = stCtx.m_vecTracks;
                stEnv.m_vecClassifications = stCtx.m_vecClassifications;
                stEnv.m_vecAudioEvents = stCtx.m_vecAudioEvents;
                for (const auto& stTrace : stCtx.m_vecTrace) {
                    stEnv.m_mapLatencyMs[stTrace.m_sStage] = stTrace.m_d64Ms;
                    if (0 == s64StartNs || stTrace.m_s64StartNs < s64StartNs) {
                        s64StartNs = stTrace.m_s64StartNs;
                    }
                    s64TraceEnd = stTrace.m_s64StartNs + static_cast<int64_t>(stTrace.m_d64Ms * 1e6);
                    if (s64TraceEnd > s64EndNs) {
                        s64EndNs = s64TraceEnd;
                    }
                }
            }
            if (0 < s64StartNs && s64StartNs < s64EndNs) {
                stEnv.m_mapLatencyMs["total"] = static_cast<double>(s64EndNs - s64StartNs) / 1e6;
            }

            m_pReporter->report(stEnv);
        } while (0);
        return;
    }

private:
    std::string m_sId;
    IReporter* m_pReporter;
};

}  // namespace

/**
 * @fn createStage
 * @brief 按阶段类型创建阶段实例
 * @param[in] stSpec 阶段配置
 * @param[in] stSvc 阶段服务集合
 * @param[out] sErr 错误信息
 * @return 阶段实例，失败返回 nullptr
 */
std::unique_ptr<IStage> createStage(const StageConfig& stSpec, StageServices& stSvc,
                                    std::string& sErr) {
    std::unique_ptr<IStage> upRet;
    const ModelConfig* pModel = nullptr;
    IInferBackend* pBackend = nullptr;

    do {
        if ("yolo_detect" == stSpec.m_sType) {
            if (nullptr == stSvc.m_pCfg) {
                sErr = "no config in services";
                break;
            }
            if (true == stSpec.m_sModel.empty()) {
                sErr = "yolo_detect requires 'model'";
                break;
            }
            pModel = stSvc.m_pCfg->findModel(stSpec.m_sModel);
            if (nullptr == pModel) {
                sErr = "model '" + stSpec.m_sModel + "' not declared in models[]";
                break;
            }
            if (nullptr != stSvc.m_pBackends) {
                auto itFound = stSvc.m_pBackends->find(stSpec.m_sModel);
                if (stSvc.m_pBackends->end() != itFound) {
                    pBackend = itFound->second.get();
                }
            }
            if (nullptr == pBackend) {
                sErr = "model '" + stSpec.m_sModel + "' backend was not initialized";
                break;
            }
            upRet = std::make_unique<YoloDetectStage>(stSpec, *pModel, pBackend,
                                                     stSvc.m_pCfg->m_stPreprocess,
                                                     (nullptr != stSvc.m_pTunables)
                                                         ? stSvc.m_pTunables->findStage(stSpec.m_sId)
                                                         : nullptr,
                                                     stSvc.m_pStats);
        } else if ("face_emotion" == stSpec.m_sType) {
            if (nullptr == stSvc.m_pCfg) {
                sErr = "no config in services";
                break;
            }
            upRet = createFaceEmotionStage(stSpec, stSvc, sErr);
        } else if ("report" == stSpec.m_sType) {
            upRet = std::make_unique<ReportStage>(stSpec.m_sId, stSvc.m_pReporter);
            } else if ("preview" == stSpec.m_sType) {
                if (nullptr == stSvc.m_spPreviewHub.get()) {
                    sErr = "preview stage requires preview.enabled=true";
                    break;
                }
                upRet = std::make_unique<PreviewStage>(stSpec.m_sId, stSvc.m_spPreviewHub);
        } else {
            sErr = "unknown stage type '" + stSpec.m_sType + "'";
            break;
        }
    } while (0);

    return upRet;
}

}  // namespace nawa
// [AI-END]
