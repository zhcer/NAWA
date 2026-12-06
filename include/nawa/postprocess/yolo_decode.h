/**
 * @file yolo_decode.h
 * @brief YOLO 输出解码与 NMS 声明
 * @date 2026-12-06
 * @details 同时支持 v8/v11 anchor-free 与 end2end NMS-free 布局
 */
// [AI-BEGIN]
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "nawa/common/result.h"
#include "nawa/model/infer_backend.h"

namespace nawa {

struct DecodeParams {
    float m_f32Conf = 0.25f;
    float m_f32Iou = 0.45f;
    int32_t m_s32MaxDet = 300;
    int32_t m_s32NumClasses = 80;
    bool m_bNormalizedBoxes = false;  // end2end 布局输出 0..1 归一化坐标
    const std::vector<std::string>* m_pLabels = nullptr;
};

/**
 * @fn decodeYolo
 * @brief 解析 YOLO 输出：支持 v8/v11 anchor-free（1x(4+nc)xN / 1xNx(4+nc)）
 *        与 end2end NMS-free（1xNx6）两种布局，并换算回原图坐标
 * @param[in] stOutput 模型输出张量
 * @param[in] stParams 解码参数
 * @param[in] f32Scale letterbox 缩放比
 * @param[in] s32PadX 水平填充
 * @param[in] s32PadY 垂直填充
 * @param[in] s32SrcW 原图宽
 * @param[in] s32SrcH 原图高
 * @param[out] vecOut 输出检测结果
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool decodeYolo(const Tensor& stOutput, const DecodeParams& stParams, float f32Scale,
                int32_t s32PadX, int32_t s32PadY, int32_t s32SrcW, int32_t s32SrcH,
                std::vector<Detection>& vecOut, std::string& sErr);

/**
 * @fn nmsInPlace
 * @brief 按类别执行非极大值抑制（就地修改）
 * @param[inout] vecDets 检测结果
 * @param[in] f32IouThresh IoU 阈值
 * @return 无
 */
void nmsInPlace(std::vector<Detection>& vecDets, float f32IouThresh);

/**
 * @fn cocoLabels
 * @brief 获取内置 COCO 80 类标签
 * @return 标签表
 */
const std::vector<std::string>& cocoLabels();

}  // namespace nawa
// [AI-END]
