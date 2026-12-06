/**
 * @file yolo_decode.cpp
 * @brief YOLO v8/end2end 解码与按类 NMS 实现
 * @date 2026-12-06
 */
// [AI-BEGIN]
#include "nawa/postprocess/yolo_decode.h"

#include <algorithm>
#include <cmath>

namespace nawa {
namespace {

/**
 * @fn labelTable
 * @brief 获取内置 COCO 80 类标签表
 * @return 标签表
 */
const std::vector<std::string>& labelTable() {
    static const std::vector<std::string> s_vecLabels = {
        "person",         "bicycle",      "car",           "motorcycle",    "airplane",
        "bus",            "train",        "truck",         "boat",          "traffic light",
        "fire hydrant",   "stop sign",    "parking meter", "bench",         "bird",
        "cat",            "dog",          "horse",         "sheep",         "cow",
        "elephant",       "bear",         "zebra",         "giraffe",       "backpack",
        "umbrella",       "handbag",      "tie",           "suitcase",      "frisbee",
        "skis",           "snowboard",    "sports ball",   "kite",          "baseball bat",
        "baseball glove", "skateboard",   "surfboard",     "tennis racket", "bottle",
        "wine glass",     "cup",          "fork",          "knife",         "spoon",
        "bowl",           "banana",       "apple",         "sandwich",      "orange",
        "broccoli",       "carrot",       "hot dog",       "pizza",         "donut",
        "cake",           "chair",        "couch",         "potted plant",  "bed",
        "dining table",   "toilet",       "tv",            "laptop",        "mouse",
        "remote",         "keyboard",     "cell phone",    "microwave",     "oven",
        "toaster",        "sink",         "refrigerator",  "book",          "clock",
        "vase",           "scissors",     "teddy bear",    "hair drier",    "toothbrush"};
    return s_vecLabels;
}

/**
 * @fn computeIou
 * @brief 计算两个包围盒的交并比
 * @param[in] stA 包围盒 A
 * @param[in] stB 包围盒 B
 * @return IoU 值
 */
float computeIou(const BBox& stA, const BBox& stB) {
    float f32Ret = 0.f;
    float f32X1 = 0.f;
    float f32Y1 = 0.f;
    float f32X2 = 0.f;
    float f32Y2 = 0.f;
    float f32Inter = 0.f;
    float f32Union = 0.f;

    f32X1 = std::max(stA.m_f32X1, stB.m_f32X1);
    f32Y1 = std::max(stA.m_f32Y1, stB.m_f32Y1);
    f32X2 = std::min(stA.m_f32X2, stB.m_f32X2);
    f32Y2 = std::min(stA.m_f32Y2, stB.m_f32Y2);
    f32Inter = std::max(0.f, f32X2 - f32X1) * std::max(0.f, f32Y2 - f32Y1);
    f32Union = stA.getArea() + stB.getArea() - f32Inter;
    if (0.f < f32Union) {
        f32Ret = f32Inter / f32Union;
    }
    return f32Ret;
}

/**
 * @fn clampToRange
 * @brief 将坐标限制到有效像素范围
 * @param[in] f32Value 输入坐标
 * @param[in] s32Limit 上限（像素宽或高）
 * @return 限制后的坐标
 */
float clampToRange(float f32Value, int32_t s32Limit) {
    float f32Ret = 0.f;
    float f32Max = static_cast<float>(s32Limit - 1);

    f32Ret = std::max(0.f, std::min(f32Value, f32Max));
    return f32Ret;
}

}  // namespace

/**
 * @fn cocoLabels
 * @brief 获取内置 COCO 80 类标签
 * @return 标签表
 */
const std::vector<std::string>& cocoLabels() { return labelTable(); }

/**
 * @fn decodeYolo
 * @brief 解析 YOLO 输出并换算回原图坐标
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
                std::vector<Detection>& vecOut, std::string& sErr) {
    bool bRet = false;
    int64_t s64Dim1 = 0;
    int64_t s64Dim2 = 0;
    int64_t s64Attrs = 0;
    int64_t s64Rows = 0;
    int64_t s64I = 0;
    int64_t s64A = 0;
    int32_t s32C = 0;
    int32_t s32BestClass = 0;
    float f32BestScore = 0.f;
    float f32Score = 0.f;
    float f32Cx = 0.f;
    float f32Cy = 0.f;
    float f32W = 0.f;
    float f32H = 0.f;
    float f32InW = 0.f;
    float f32InH = 0.f;
    const float* pRow = nullptr;
    const std::vector<std::string>* pLabels = nullptr;
    bool bChannelsFirst = false;
    Detection stDet;

    vecOut.clear();

    do {
        if (3 != stOutput.m_vecShape.size()) {
            sErr = "yolo: expected rank-3 output";
            break;
        }

        s64Dim1 = stOutput.m_vecShape[1];
        s64Dim2 = stOutput.m_vecShape[2];
        s64Attrs = 4 + static_cast<int64_t>(stParams.m_s32NumClasses);
        pLabels = (nullptr != stParams.m_pLabels) ? stParams.m_pLabels : &labelTable();

        // 布局一：end2end / NMS-free，[1, rows, 6] = x1,y1,x2,y2,score,class
        if (6 == s64Dim2 && 0 < s64Dim1 && s64Attrs != s64Dim1) {
            s64Rows = s64Dim1;
            if (stOutput.m_vecData.size() < static_cast<size_t>(s64Rows * 6)) {
                sErr = "yolo: inconsistent end2end buffer";
                break;
            }
            // 归一化坐标相对 letterbox 画布，借此还原画布尺寸
            f32InW = 2.f * s32PadX + f32Scale * static_cast<float>(s32SrcW);
            f32InH = 2.f * s32PadY + f32Scale * static_cast<float>(s32SrcH);

            for (s64I = 0; s64I < s64Rows; ++s64I) {
                pRow = &stOutput.m_vecData[static_cast<size_t>(s64I * 6)];
                f32Score = pRow[4];
                if (f32Score < stParams.m_f32Conf) {
                    continue;
                }

                stDet = Detection();
                stDet.m_f32Score = f32Score;
                stDet.m_s32ClassId = static_cast<int32_t>(std::lround(pRow[5]));

                f32Cx = pRow[0];
                f32Cy = pRow[1];
                f32W = pRow[2];
                f32H = pRow[3];
                if (true == stParams.m_bNormalizedBoxes) {
                    f32Cx *= f32InW;
                    f32W *= f32InW;
                    f32Cy *= f32InH;
                    f32H *= f32InH;
                }
                stDet.m_stBox.m_f32X1 = clampToRange((f32Cx - s32PadX) / f32Scale, s32SrcW);
                stDet.m_stBox.m_f32Y1 = clampToRange((f32Cy - s32PadY) / f32Scale, s32SrcH);
                stDet.m_stBox.m_f32X2 = clampToRange((f32W - s32PadX) / f32Scale, s32SrcW);
                stDet.m_stBox.m_f32Y2 = clampToRange((f32H - s32PadY) / f32Scale, s32SrcH);
                if (stDet.m_stBox.m_f32X2 <= stDet.m_stBox.m_f32X1 ||
                    stDet.m_stBox.m_f32Y2 <= stDet.m_stBox.m_f32Y1) {
                    continue;
                }
                if (0 <= stDet.m_s32ClassId &&
                    stDet.m_s32ClassId < static_cast<int32_t>(pLabels->size())) {
                    stDet.m_sLabel = (*pLabels)[static_cast<size_t>(stDet.m_s32ClassId)];
                }
                vecOut.push_back(stDet);
            }

            std::sort(vecOut.begin(), vecOut.end(),
                      [](const Detection& stA, const Detection& stB) {
                          return stA.m_f32Score > stB.m_f32Score;
                      });
            if (0 < stParams.m_s32MaxDet &&
                static_cast<int32_t>(vecOut.size()) > stParams.m_s32MaxDet) {
                vecOut.resize(static_cast<size_t>(stParams.m_s32MaxDet));
            }
            bRet = true;
            break;
        }

        // 布局二：v8/v11 anchor-free，[1, 4+nc, N] 或 [1, N, 4+nc]
        if (s64Attrs == s64Dim1) {
            bChannelsFirst = true;
            s64Rows = s64Dim2;
        } else if (s64Attrs == s64Dim2) {
            bChannelsFirst = false;
            s64Rows = s64Dim1;
        } else {
            sErr = "yolo: output shape does not match num_classes";
            break;
        }
        if (0 >= s64Rows || stOutput.m_vecData.size() < static_cast<size_t>(s64Attrs * s64Rows)) {
            sErr = "yolo: inconsistent output buffer";
            break;
        }

        for (s64I = 0; s64I < s64Rows; ++s64I) {
            s32BestClass = -1;
            f32BestScore = 0.f;
            for (s32C = 0; s32C < stParams.m_s32NumClasses; ++s32C) {
                s64A = 4 + s32C;
                f32Score = (true == bChannelsFirst)
                               ? stOutput.m_vecData[static_cast<size_t>(s64A * s64Rows + s64I)]
                               : stOutput.m_vecData[static_cast<size_t>(s64I * s64Attrs + s64A)];
                if (f32BestScore < f32Score) {
                    f32BestScore = f32Score;
                    s32BestClass = s32C;
                }
            }
            if (f32BestScore < stParams.m_f32Conf) {
                continue;
            }

            f32Cx = (true == bChannelsFirst)
                        ? stOutput.m_vecData[static_cast<size_t>(0 * s64Rows + s64I)]
                        : stOutput.m_vecData[static_cast<size_t>(s64I * s64Attrs + 0)];
            f32Cy = (true == bChannelsFirst)
                        ? stOutput.m_vecData[static_cast<size_t>(1 * s64Rows + s64I)]
                        : stOutput.m_vecData[static_cast<size_t>(s64I * s64Attrs + 1)];
            f32W = (true == bChannelsFirst)
                       ? stOutput.m_vecData[static_cast<size_t>(2 * s64Rows + s64I)]
                       : stOutput.m_vecData[static_cast<size_t>(s64I * s64Attrs + 2)];
            f32H = (true == bChannelsFirst)
                       ? stOutput.m_vecData[static_cast<size_t>(3 * s64Rows + s64I)]
                       : stOutput.m_vecData[static_cast<size_t>(s64I * s64Attrs + 3)];

            stDet = Detection();
            stDet.m_f32Score = f32BestScore;
            stDet.m_s32ClassId = s32BestClass;
            stDet.m_stBox.m_f32X1 = clampToRange((f32Cx - f32W * 0.5f - s32PadX) / f32Scale, s32SrcW);
            stDet.m_stBox.m_f32Y1 = clampToRange((f32Cy - f32H * 0.5f - s32PadY) / f32Scale, s32SrcH);
            stDet.m_stBox.m_f32X2 = clampToRange((f32Cx + f32W * 0.5f - s32PadX) / f32Scale, s32SrcW);
            stDet.m_stBox.m_f32Y2 = clampToRange((f32Cy + f32H * 0.5f - s32PadY) / f32Scale, s32SrcH);
            if (stDet.m_stBox.m_f32X2 <= stDet.m_stBox.m_f32X1 ||
                stDet.m_stBox.m_f32Y2 <= stDet.m_stBox.m_f32Y1) {
                continue;
            }
            if (0 <= s32BestClass && s32BestClass < static_cast<int32_t>(pLabels->size())) {
                stDet.m_sLabel = (*pLabels)[static_cast<size_t>(s32BestClass)];
            }
            vecOut.push_back(stDet);
        }

        std::sort(vecOut.begin(), vecOut.end(),
                  [](const Detection& stA, const Detection& stB) {
                      return stA.m_f32Score > stB.m_f32Score;
                  });
        if (0 < stParams.m_s32MaxDet &&
            static_cast<int32_t>(vecOut.size()) > stParams.m_s32MaxDet) {
            vecOut.resize(static_cast<size_t>(stParams.m_s32MaxDet));
        }
        nmsInPlace(vecOut, stParams.m_f32Iou);
        bRet = true;
    } while (0);

    return bRet;
}

/**
 * @fn nmsInPlace
 * @brief 按类别执行非极大值抑制（就地修改）
 * @param[inout] vecDets 检测结果
 * @param[in] f32IouThresh IoU 阈值
 * @return 无
 */
void nmsInPlace(std::vector<Detection>& vecDets, float f32IouThresh) {
    std::vector<Detection> vecKept;
    std::vector<char> vecRemoved;
    size_t szI = 0;
    size_t szJ = 0;

    vecKept.reserve(vecDets.size());
    vecRemoved.assign(vecDets.size(), 0);
    for (szI = 0; szI < vecDets.size(); ++szI) {
        if (0 != vecRemoved[szI]) {
            continue;
        }
        vecKept.push_back(vecDets[szI]);
        for (szJ = szI + 1; szJ < vecDets.size(); ++szJ) {
            if (0 != vecRemoved[szJ]) {
                continue;
            }
            if (vecDets[szJ].m_s32ClassId != vecDets[szI].m_s32ClassId) {
                continue;
            }
            if (f32IouThresh < computeIou(vecDets[szI].m_stBox, vecDets[szJ].m_stBox)) {
                vecRemoved[szJ] = 1;
            }
        }
    }
    vecDets.swap(vecKept);
    return;
}

}  // namespace nawa
// [AI-END]
