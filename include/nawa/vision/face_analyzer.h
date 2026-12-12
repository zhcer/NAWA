/**
 * @file face_analyzer.h
 * @brief 人脸检测 + 头姿/视线 + 情绪分类
 * @date 2026-12-13
 * @details YuNet 出人脸框与 5 关键点，ferplus 出 8 类情绪；头姿用关键点几何近似
 */
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "nawa/common/types.h"
#include "nawa/config/config.h"

namespace nawa {

/**
 * @struct FaceObservation
 * @brief 一帧的人脸观测结果
 */
struct FaceObservation {
    bool m_bFaceVisible = false;
    float m_f32Score = 0.0F;
    float m_f32X1 = 0.0F;  ///< 源图坐标
    float m_f32Y1 = 0.0F;
    float m_f32X2 = 0.0F;
    float m_f32Y2 = 0.0F;
    std::array<float, 10> m_afLandmarks{};  ///< 右眼/左眼/鼻尖/右嘴角/左嘴角
    float m_f32Yaw = 0.0F;                  ///< 度，正为向右转
    float m_f32Pitch = 0.0F;                ///< 度，正为抬头
    std::string m_sGaze;                    ///< camera | screen | away
    std::string m_sDistanceBand;            ///< near | mid | far
    std::string m_sEmotion;                 ///< neutral/happiness/...
    float m_f32EmotionConf = 0.0F;
};

/**
 * @class IFaceAnalyzer
 * @brief 人脸分析器
 */
class IFaceAnalyzer {
public:
    /**
     * @fn ~IFaceAnalyzer
     * @brief 析构函数
     * @return 无
     */
    virtual ~IFaceAnalyzer() = default;

    /**
     * @fn init
     * @brief 加载人脸与情绪模型
     * @param[in] stCfg 人脸配置
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    virtual bool init(const FaceConfig& stCfg, std::string& sErr) = 0;

    /**
     * @fn analyze
     * @brief 分析一帧（BGRA8）
     * @param[in] stView 图像视图
     * @param[out] stOut 观测结果
     * @param[out] sErr 错误信息
     * @return true 执行成功（不代表检测到人脸）
     */
    virtual bool analyze(const ImageView& stView, FaceObservation& stOut, std::string& sErr) = 0;
};

/**
 * @fn createFaceAnalyzer
 * @brief 创建人脸分析器
 * @return 实例；未启用 NAWA_WITH_ORT 时返回 nullptr
 */
std::unique_ptr<IFaceAnalyzer> createFaceAnalyzer();

}  // namespace nawa
// [AI-END]
