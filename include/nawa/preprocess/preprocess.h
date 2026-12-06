/**
 * @file preprocess.h
 * @brief letterbox 预处理声明：任意尺寸 -> 模型输入张量
 * @date 2026-12-06
 */
// [AI-BEGIN]
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "nawa/common/types.h"
#include "nawa/config/config.h"

namespace nawa {

// 等比缩放（letterbox）+ 归一化后的平面 float 张量，附带还原到原图的变换参数。
struct PreprocessOutput {
    std::vector<float> m_vecData;  // NCHW = 1 x 3 x H x W
    int32_t m_s32Width = 0;
    int32_t m_s32Height = 0;
    float m_f32Scale = 1.f;
    int32_t m_s32PadX = 0;
    int32_t m_s32PadY = 0;
    int32_t m_s32SrcWidth = 0;
    int32_t m_s32SrcHeight = 0;
};

// CPU 实现，不依赖 OpenCV（便于嵌入式裁剪）。
class Preprocessor {
public:
    /**
     * @fn Preprocessor
     * @brief 构造预处理器
     * @param[in] stCfg 预处理配置
     * @return 无
     */
    explicit Preprocessor(const PreprocessConfig& stCfg) : m_stCfg(stCfg) {}

    /**
     * @fn letterbox
     * @brief 等比缩放并填充到模型输入尺寸，同时输出 RGB 平面归一化数据
     * @param[in] stSrc 源图像视图
     * @param[out] stOut 预处理输出
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool letterbox(const ImageView& stSrc, PreprocessOutput& stOut, std::string& sErr) const;

private:
    PreprocessConfig m_stCfg;
};

}  // namespace nawa
// [AI-END]
