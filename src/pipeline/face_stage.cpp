/**
 * @file face_stage.cpp
 * @brief 人脸/情绪阶段：分析当前帧并把观测结果以消息形式投递到编排中枢
 * @date 2026-12-13
 * @details 阶段本身不写状态，符合「中枢是唯一写者」；投递为深拷贝的小 JSON，不进数据面
 */
// [AI-BEGIN]
#include "nawa/audio/wake_runtime.h"
#include <memory>
#include <mutex>
#include <string>

#include "nawa/common/log.h"
#include "nawa/pipeline/orchestrator.h"
#include "nawa/pipeline/stage.h"
#include "nawa/vision/face_analyzer.h"

namespace nawa {
namespace {

/// 连续多少帧没检测到人脸才判定人已离开（约 0.5s @ every_n=3）
constexpr int32_t kMissFramesToAbsent = 5;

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

/**
 * @class FaceEmotionStage
 * @brief 人脸检测 + 情绪分类 + 头姿/视线
 */
class FaceEmotionStage final : public IStage {
public:
    /**
     * @fn FaceEmotionStage
     * @brief 构造
     * @param[in] stSpec 阶段配置
     * @param[in] pOrch 中枢（可为空，表示只算不发）
     * @return 无
     */
    FaceEmotionStage(const StageConfig& stSpec, IOrchestrator* pOrch)
        : m_sId(stSpec.m_sId), m_s32EveryN(0 < stSpec.m_s32EveryNFrames ? stSpec.m_s32EveryNFrames : 1),
          m_pOrch(pOrch) {}

    /**
     * @fn init
     * @brief 加载模型
     * @param[in] stCfg 人脸配置
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool init(const FaceConfig& stCfg, std::string& sErr) {
        bool bRet = false;

        do {
            m_stCfg = stCfg;
            // 交互层 face.every_n_frames 优先于 stage 的 every_n_frames；
            // 未显式配置（<=0）时沿用构造期从 stage 取到的值
            if (0 < stCfg.m_s32EveryNFrames) {
                m_s32EveryN = stCfg.m_s32EveryNFrames;
            }
            m_upAnalyzer = createFaceAnalyzer();
            if (nullptr == m_upAnalyzer.get()) {
                sErr = "face analyzer unavailable (built without NAWA_WITH_ORT?)";
                break;
            }
            if (false == m_upAnalyzer->init(stCfg, sErr)) {
                break;
            }
            bRet = true;
        } while (0);

        return bRet;
    }

    /**
     * @fn getId
     * @brief 阶段标识
     * @return 标识
     */
    const std::string& getId() const override { return m_sId; }

    /**
     * @fn run
     * @brief 分析当前帧并投递状态更新
     * @param[inout] stCtx 流水线上下文
     * @return 无
     */
    void run(PipelineContext& stCtx) override {
        std::lock_guard<std::mutex> stStageLock(m_muStage);
        FaceObservation stObs;
        std::string sErr;
        int64_t s64Ts = 0;
        std::string sPoseJson;

        do {
            if (nullptr == m_upAnalyzer.get() || nullptr == stCtx.m_spImage.get()) {
                break;
            }
            if (1 < m_s32EveryN &&
                0 != (stCtx.m_u64FrameId % static_cast<uint64_t>(m_s32EveryN))) {
                break;
            }
            auto& runtime=wakeRuntime();
            if (runtime.adaptive && !runtime.needFace && !runtime.awake()) {
                auto next=runtime.nextFace.load();
                if (nowMs()<next || !runtime.nextFace.compare_exchange_strong(next,nowMs()+1000)) break;
            }
            ModelCall face(runtime.face,runtime.needFace?"观察请求":runtime.adaptive && !runtime.awake()?"待机采样":"常规采样");
            if (false == m_upAnalyzer->analyze(stCtx.m_spImage->getView(), stObs, sErr)) {
                if (false == sErr.empty()) {
                    stCtx.setError("stage '" + m_sId + "': " + sErr);
                }
                break;
            }
            s64Ts = nowMs();
            if (runtime.needFace) {
                std::lock_guard<std::mutex> guard(runtime.visual);
                runtime.visible=stObs.m_bFaceVisible;
                runtime.expression=stObs.m_sEmotion;
                runtime.gaze=stObs.m_sGaze;
                ++runtime.faceSeq;
                runtime.needFace=false;
                runtime.updated.notify_all();
            }
            updateHold(stObs);
            if (nullptr == m_pOrch) {
                break;
            }
            // 无论检测结果如何都要发一条观测：门控需要知道"当前有没有脸"
            postObservation(stObs, s64Ts);
            // 检测抖动抑制：连续多帧没脸才认为人离开，避免 present 字段高频翻转
            if (true == stObs.m_bFaceVisible) {
                m_s32MissCount = 0;
            } else if (m_s32MissCount < kMissFramesToAbsent) {
                ++m_s32MissCount;
                break;
            }
            postBool("person.present", stObs.m_bFaceVisible, s64Ts);
            postBool("person.face_visible", stObs.m_bFaceVisible, s64Ts);
            if (true == stObs.m_bFaceVisible) {
                postString("person.distance_band", distanceBand(stCtx, stObs), s64Ts);
                if (!stObs.m_sEmotion.empty()) postString("emotion.label", stObs.m_sEmotion, stObs.m_f32EmotionConf, s64Ts);
                postNumber("emotion.conf", static_cast<double>(stObs.m_f32EmotionConf), s64Ts);
                postNumber("emotion.held_ms", static_cast<double>(m_s64HeldMs), s64Ts);
                postString("face.gaze", stObs.m_sGaze, s64Ts);
                sPoseJson = "{\"yaw\":" + std::to_string(static_cast<int32_t>(stObs.m_f32Yaw)) +
                            ",\"pitch\":" + std::to_string(static_cast<int32_t>(stObs.m_f32Pitch)) +
                            ",\"roll\":0}";
                postString("face.head_pose", sPoseJson, s64Ts);
            }
        } while (0);
        return;
    }

private:
    /**
     * @fn postObservation
     * @brief 投递一条感知观测（供门控使用，不含文本）
     * @param[in] stObs 本帧观测
     * @param[in] s64Ts 时间戳
     * @return 无
     */
    void postObservation(const FaceObservation& stObs, int64_t s64Ts) {
        OrchestratorMessage stMsg;
        char achBuf[256] = {0};

        std::snprintf(achBuf, sizeof(achBuf), "{\"face\":%s,\"gaze\":\"%s\",\"emotion\":\"%s\"}",
                      (true == stObs.m_bFaceVisible) ? "true" : "false",
                      stObs.m_sGaze.c_str(), stObs.m_sEmotion.c_str());
        stMsg.m_enKind = EMsgKind::NAWA_MSG_OBSERVATION;
        stMsg.m_sTopic = "perception";
        stMsg.m_sPayload = achBuf;
        stMsg.m_s64TsMs = s64Ts;
        m_pOrch->post(stMsg);
        return;
    }

    /**
     * @fn updateHold
     * @brief 维护情绪持续时长
     * @param[in] stObs 本帧观测
     * @return 无
     */
    void updateHold(const FaceObservation& stObs) {
        int64_t s64Ts = nowMs();

        if (false == stObs.m_bFaceVisible) {
            m_sLastEmotion.clear();
            m_s64HeldMs = 0;
            return;
        }
        if (stObs.m_sEmotion != m_sLastEmotion) {
            m_sLastEmotion = stObs.m_sEmotion;
            m_s64EmotionStartMs = s64Ts;
            m_s64HeldMs = 0;
        } else {
            m_s64HeldMs = s64Ts - m_s64EmotionStartMs;
        }
        return;
    }

    /**
     * @fn distanceBand
     * @brief 由人脸宽度占比估算距离档位
     * @param[in] stCtx 上下文
     * @param[in] stObs 观测
     * @return near | mid | far
     */
    std::string distanceBand(const PipelineContext& stCtx, const FaceObservation& stObs) const {
        float f32FaceW = stObs.m_f32X2 - stObs.m_f32X1;
        float f32Width = static_cast<float>(stCtx.m_spImage->m_s32Width);
        float f32Ratio = (f32Width > 0.0F) ? (f32FaceW / f32Width) : 0.0F;

        if (0.25F < f32Ratio) {
            return "near";
        }
        if (0.10F < f32Ratio) {
            return "mid";
        }
        return "far";
    }

    /**
     * @fn postBool
     * @brief 投递布尔字段
     * @param[in] sField 字段名
     * @param[in] bValue 值
     * @param[in] s64Ts 时间戳
     * @return 无
     */
    void postBool(const std::string& sField, bool bValue, int64_t s64Ts) {
        OrchestratorMessage stMsg;

        stMsg.m_enKind = EMsgKind::NAWA_MSG_STATE_UPDATE;
        stMsg.m_sTopic = sField;
        stMsg.m_sPayload = bValue ? "{\"bool\":true,\"source\":\"vision\"}"
                                  : "{\"bool\":false,\"source\":\"vision\"}";
        stMsg.m_s64TsMs = s64Ts;
        m_pOrch->post(stMsg);
        return;
    }

    /**
     * @fn postString
     * @brief 投递字符串字段
     * @param[in] sField 字段名
     * @param[in] sValue 值
     * @param[in] s64Ts 时间戳
     * @return 无
     */
    void postString(const std::string& sField, const std::string& sValue, int64_t s64Ts) {
        postString(sField, sValue, 0.9F, s64Ts);
        return;
    }

    /**
     * @fn postString
     * @brief 投递字符串字段（带置信度）
     * @param[in] sField 字段名
     * @param[in] sValue 值
     * @param[in] f32Conf 置信度
     * @param[in] s64Ts 时间戳
     * @return 无
     */
    void postString(const std::string& sField, const std::string& sValue, float f32Conf,
                    int64_t s64Ts) {
        OrchestratorMessage stMsg;
        std::string sEscaped;
        char achBuf[128] = {0};

        if (true == sValue.empty()) {
            return;
        }
        for (char chCur : sValue) {
            if ('"' == chCur || '\\' == chCur) {
                sEscaped += '\\';
            }
            sEscaped += chCur;
        }
        std::snprintf(achBuf, sizeof(achBuf), "{\"text\":\"%s\",\"conf\":%.2f,\"source\":\"vision\"}",
                      sEscaped.c_str(), static_cast<double>(f32Conf));
        stMsg.m_enKind = EMsgKind::NAWA_MSG_STATE_UPDATE;
        stMsg.m_sTopic = sField;
        stMsg.m_sPayload = achBuf;
        stMsg.m_s64TsMs = s64Ts;
        m_pOrch->post(stMsg);
        return;
    }

    /**
     * @fn postNumber
     * @brief 投递数值字段
     * @param[in] sField 字段名
     * @param[in] d64Value 值
     * @param[in] s64Ts 时间戳
     * @return 无
     */
    void postNumber(const std::string& sField, double d64Value, int64_t s64Ts) {
        OrchestratorMessage stMsg;
        char achBuf[96] = {0};

        std::snprintf(achBuf, sizeof(achBuf), "{\"number\":%.3f,\"conf\":0.90,\"source\":\"vision\"}",
                      static_cast<double>(d64Value));
        stMsg.m_enKind = EMsgKind::NAWA_MSG_STATE_UPDATE;
        stMsg.m_sTopic = sField;
        stMsg.m_sPayload = achBuf;
        stMsg.m_s64TsMs = s64Ts;
        m_pOrch->post(stMsg);
        return;
    }

    std::string m_sId;
    int32_t m_s32EveryN = 1;
    IOrchestrator* m_pOrch = nullptr;
    FaceConfig m_stCfg;
    std::unique_ptr<IFaceAnalyzer> m_upAnalyzer;
    std::string m_sLastEmotion;
    int64_t m_s64EmotionStartMs = 0;
    int64_t m_s64HeldMs = 0;
    int32_t m_s32MissCount = 0;
    std::mutex m_muStage;
};

}  // namespace

/**
 * @fn createFaceEmotionStage
 * @brief 创建人脸/情绪阶段
 * @param[in] stSpec 阶段配置
 * @param[in] stSvc 阶段服务集合
 * @param[out] sErr 错误信息
 * @return 阶段实例
 */
std::unique_ptr<IStage> createFaceEmotionStage(const StageConfig& stSpec, StageServices& stSvc,
                                               std::string& sErr) {
    std::unique_ptr<FaceEmotionStage> upStage;
    const FaceConfig* pFaceCfg = nullptr;

    upStage = std::make_unique<FaceEmotionStage>(stSpec, stSvc.m_pOrch);
    pFaceCfg = (nullptr != stSvc.m_pCfg) ? &stSvc.m_pCfg->m_stInteraction.m_stFace : nullptr;
    if (nullptr != pFaceCfg) {
        if (false == upStage->init(*pFaceCfg, sErr)) {
            upStage.reset();
        }
    }
    return upStage;
}

}  // namespace nawa
// [AI-END]
