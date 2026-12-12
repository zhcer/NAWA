/**
 * @file stage.h
 * @brief 阶段接口与阶段服务集合 StageServices
 * @date 2026-12-06
 */
// [AI-BEGIN]
#pragma once

#include <memory>
#include <string>
#include <unordered_map>

#include "nawa/common/context.h"
#include "nawa/config/config.h"
#include "nawa/model/infer_backend.h"
#include "nawa/preview/preview_hub.h"
#include "nawa/report/reporter.h"

namespace nawa {

class RuntimeStats;
class RuntimeTunables;
class IOrchestrator;

// 由编排层注入到各阶段的服务集合（组合而非继承）。
struct StageServices {
    const AppConfig* m_pCfg = nullptr;
    std::unordered_map<std::string, std::unique_ptr<IInferBackend>>* m_pBackends = nullptr;
    IReporter* m_pReporter = nullptr;
    std::shared_ptr<PreviewHub> m_spPreviewHub;
    RuntimeStats* m_pStats = nullptr;
    RuntimeTunables* m_pTunables = nullptr;
    IOrchestrator* m_pOrch = nullptr;
};

class IStage {
public:
    /**
     * @fn ~IStage
     * @brief 析构函数
     * @return 无
     */
    virtual ~IStage() = default;

    /**
     * @fn getId
     * @brief 获取阶段标识
     * @return 阶段标识
     */
    virtual const std::string& getId() const = 0;

    /**
     * @fn run
     * @brief 执行该阶段逻辑，结果写入上下文对应槽位
     * @param[inout] stCtx 流水线上下文
     * @return 无
     */
    virtual void run(PipelineContext& stCtx) = 0;
};

/**
 * @fn createStage
 * @brief 按阶段类型创建阶段实例
 * @param[in] stSpec 阶段配置
 * @param[in] stSvc 阶段服务集合
 * @param[out] sErr 错误信息
 * @return 阶段实例，失败返回 nullptr
 */
std::unique_ptr<IStage> createStage(const StageConfig& stSpec, StageServices& stSvc,
                                    std::string& sErr);

/**
 * @fn createFaceEmotionStage
 * @brief 创建人脸/情绪阶段（实现在 face_stage.cpp）
 * @param[in] stSpec 阶段配置
 * @param[in] stSvc 阶段服务集合
 * @param[out] sErr 错误信息
 * @return 阶段实例
 */
std::unique_ptr<IStage> createFaceEmotionStage(const StageConfig& stSpec, StageServices& stSvc,
                                               std::string& sErr);

}  // namespace nawa
// [AI-END]
