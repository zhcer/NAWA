/**
 * @file face_analyzer.cpp
 * @brief YuNet 人脸检测 + ferplus 情绪 + 关键点几何头姿
 * @date 2026-12-13
 * @details YuNet 输入拉伸到 NxN（不改宽高比），输出按 stride 分组解码；情绪只取最大人脸
 */
// [AI-BEGIN]
#include "nawa/audio/wake_runtime.h"
#include "nawa/vision/face_analyzer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

#include "nawa/common/log.h"
#include "nawa/model/infer_backend.h"

namespace nawa {
namespace {

/// 情绪分类模型的输入分辨率
constexpr int32_t kEmotionSize = 64;

/// ferplus 的 8 类标签，顺序与 ONNX Model Zoo 一致
const char* const kEmotionLabels[] = {"neutral", "happiness", "surprise", "sadness",
                                      "anger",   "disgust",   "fear",     "contempt"};

/// 情绪类别数
constexpr int32_t kEmotionCount = 8;

/// YuNet 支持的三个输出 stride
const int32_t kStrides[] = {8, 16, 32};

/// stride 数量
constexpr size_t kStrideCount = sizeof(kStrides) / sizeof(kStrides[0]);

/**
 * @struct RawFace
 * @brief 输入坐标系下的候选框
 */
struct RawFace {
    float m_f32Score = 0.0F;
    float m_f32X1 = 0.0F;
    float m_f32Y1 = 0.0F;
    float m_f32X2 = 0.0F;
    float m_f32Y2 = 0.0F;
    std::array<float, 10> m_afKps{};
};

/**
 * @fn bgraToNchwRgb
 * @brief BGRA8 拉伸缩放到 NCHW float RGB（YuNet 用 swapRB=true，输入保持 0~255）
 * @param[in] stView 源图
 * @param[in] s32DstW 目标宽
 * @param[in] s32DstH 目标高
 * @param[out] vecOut 输出张量
 * @return 无
 */
void bgraToNchwRgb(const ImageView& stView, int32_t s32DstW, int32_t s32DstH,
                   std::vector<float>& vecOut) {
    size_t szPlane = static_cast<size_t>(s32DstW) * static_cast<size_t>(s32DstH);
    int32_t s32Y = 0;
    int32_t s32X = 0;

    vecOut.assign(szPlane * 3, 0.0F);
    if (nullptr == stView.m_pData || 0 >= stView.m_s32Width || 0 >= stView.m_s32Height) {
        return;
    }
    for (s32Y = 0; s32Y < s32DstH; ++s32Y) {
        int32_t s32SrcY = std::min(stView.m_s32Height - 1,
                                   s32Y * stView.m_s32Height / std::max(1, s32DstH));
        const uint8_t* pRow = stView.m_pData + static_cast<size_t>(s32SrcY) * stView.m_s32Stride;

        for (s32X = 0; s32X < s32DstW; ++s32X) {
            int32_t s32SrcX = std::min(stView.m_s32Width - 1,
                                       s32X * stView.m_s32Width / std::max(1, s32DstW));
            const uint8_t* pPix = pRow + static_cast<size_t>(s32SrcX) * 4;
            size_t szIdx = static_cast<size_t>(s32Y) * s32DstW + s32X;

            vecOut[szIdx] = static_cast<float>(pPix[2]);               // R
            vecOut[szPlane + szIdx] = static_cast<float>(pPix[1]);     // G
            vecOut[szPlane * 2 + szIdx] = static_cast<float>(pPix[0]); // B
        }
    }
    return;
}

/**
 * @fn bgraCropToGray
 * @brief 从源图裁出人脸框并缩放到 64x64 灰度（0~255）
 * @param[in] stView 源图
 * @param[in] stFace 人脸框（源图坐标）
 * @param[out] vecOut 输出张量（1x1x64x64）
 * @return 无
 */
void bgraCropToGray(const ImageView& stView, const FaceObservation& stFace,
                    std::vector<float>& vecOut) {
    float f32W = stFace.m_f32X2 - stFace.m_f32X1;
    float f32H = stFace.m_f32Y2 - stFace.m_f32Y1;
    float f32PadX = f32W * 0.15F;
    float f32PadY = f32H * 0.15F;
    int32_t s32X1 = 0;
    int32_t s32Y1 = 0;
    int32_t s32X2 = 0;
    int32_t s32Y2 = 0;
    int32_t s32X = 0;
    int32_t s32Y = 0;

    vecOut.assign(static_cast<size_t>(kEmotionSize) * kEmotionSize, 0.0F);
    if (nullptr == stView.m_pData) {
        return;
    }
    s32X1 = std::max(0, static_cast<int32_t>(stFace.m_f32X1 - f32PadX));
    s32Y1 = std::max(0, static_cast<int32_t>(stFace.m_f32Y1 - f32PadY));
    s32X2 = std::min(stView.m_s32Width - 1, static_cast<int32_t>(stFace.m_f32X2 + f32PadX));
    s32Y2 = std::min(stView.m_s32Height - 1, static_cast<int32_t>(stFace.m_f32Y2 + f32PadY));
    if (s32X2 <= s32X1 || s32Y2 <= s32Y1) {
        return;
    }
    for (s32Y = 0; s32Y < kEmotionSize; ++s32Y) {
        int32_t s32SrcY = s32Y1 + (s32Y2 - s32Y1) * s32Y / kEmotionSize;
        const uint8_t* pRow = stView.m_pData + static_cast<size_t>(s32SrcY) * stView.m_s32Stride;

        for (s32X = 0; s32X < kEmotionSize; ++s32X) {
            int32_t s32SrcX = s32X1 + (s32X2 - s32X1) * s32X / kEmotionSize;
            const uint8_t* pPix = pRow + static_cast<size_t>(s32SrcX) * 4;
            float f32Gray = 0.114F * static_cast<float>(pPix[0]) +
                            0.587F * static_cast<float>(pPix[1]) +
                            0.299F * static_cast<float>(pPix[2]);

            vecOut[static_cast<size_t>(s32Y) * kEmotionSize + s32X] = f32Gray;
        }
    }
    return;
}

/**
 * @fn iou
 * @brief 两个框的交并比
 * @param[in] stA 框 A
 * @param[in] stB 框 B
 * @return IoU
 */
float iou(const RawFace& stA, const RawFace& stB) {
    float f32Ret = 0.0F;
    float f32X1 = std::max(stA.m_f32X1, stB.m_f32X1);
    float f32Y1 = std::max(stA.m_f32Y1, stB.m_f32Y1);
    float f32X2 = std::min(stA.m_f32X2, stB.m_f32X2);
    float f32Y2 = std::min(stA.m_f32Y2, stB.m_f32Y2);
    float f32Inter = 0.0F;
    float f32AreaA = 0.0F;
    float f32AreaB = 0.0F;
    float f32Union = 0.0F;

    do {
        if (f32X2 <= f32X1 || f32Y2 <= f32Y1) {
            break;
        }
        f32Inter = (f32X2 - f32X1) * (f32Y2 - f32Y1);
        f32AreaA = (stA.m_f32X2 - stA.m_f32X1) * (stA.m_f32Y2 - stA.m_f32Y1);
        f32AreaB = (stB.m_f32X2 - stB.m_f32X1) * (stB.m_f32Y2 - stB.m_f32Y1);
        f32Union = f32AreaA + f32AreaB - f32Inter;
        if (f32Union > 0.0F) {
            f32Ret = f32Inter / f32Union;
        }
    } while (0);

    return f32Ret;
}

/**
 * @struct StrideOuts
 * @brief 单个 stride 的四个输出张量（cls/obj/bbox/kps）
 */
struct StrideOuts {
    const Tensor* m_pCls = nullptr;
    const Tensor* m_pObj = nullptr;
    const Tensor* m_pBbox = nullptr;
    const Tensor* m_pKps = nullptr;
};

#ifdef NAWA_WITH_ORT

/**
 * @class FaceAnalyzerImpl
 * @brief 人脸分析器实现
 */
class FaceAnalyzerImpl final : public IFaceAnalyzer {
public:
    /**
     * @fn init
     * @brief 加载 YuNet 与 ferplus
     * @param[in] stCfg 配置
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool init(const FaceConfig& stCfg, std::string& sErr) override {
        bool bRet = false;
        BackendOptions stOpt;

        do {
            m_stCfg = stCfg;
            m_s32InputSize = (0 < stCfg.m_s32InputSize) ? stCfg.m_s32InputSize : 640;
            m_s32InputSize -= m_s32InputSize % 32;  // 三个 stride 都要求整除
            if (32 > m_s32InputSize) {
                m_s32InputSize = 640;
            }
            stOpt.m_sModelPath = stCfg.m_sFaceModel;
            stOpt.m_enDevice = DeviceKind::NAWA_DEVICE_CPU;
            m_upFace = createOnnxRuntimeBackend();
            if (nullptr == m_upFace.get()) {
                sErr = "onnxruntime backend unavailable";
                break;
            }
            if (false == m_upFace->init(stOpt, sErr)) {
                sErr = "init face model failed: " + sErr;
                break;
            }
            stOpt.m_sModelPath = stCfg.m_sEmotionModel;
            m_upEmotion = createOnnxRuntimeBackend();
            if (nullptr == m_upEmotion.get()) {
                sErr = "onnxruntime backend unavailable";
                break;
            }
            if (false == m_upEmotion->init(stOpt, sErr)) {
                sErr = "init emotion model failed: " + sErr;
                break;
            }
            bRet = true;
        } while (0);

        return bRet;
    }

    /**
     * @fn analyze
     * @brief 分析一帧
     * @param[in] stView 图像视图（BGRA8）
     * @param[out] stOut 观测
     * @param[out] sErr 错误信息
     * @return true 执行成功
     */
    bool analyze(const ImageView& stView, FaceObservation& stOut, std::string& sErr) override {
        bool bRet = false;
        std::vector<Tensor> vecOut;
        RawFace stBest;
        std::vector<RawFace> vecCandidates;
        std::vector<float> vecGray;
        std::vector<Tensor> vecEmotionOut;
        float f32ScaleX = 0.0F;
        float f32ScaleY = 0.0F;

        do {
            if (nullptr == stView.m_pData || 0 >= stView.m_s32Width || 0 >= stView.m_s32Height) {
                sErr = "empty image";
                break;
            }
            if (false == detectAndDecode(stView, vecCandidates, sErr)) {
                break;
            }
            stOut = FaceObservation();
            if (true == vecCandidates.empty()) {
                bRet = true;
                break;
            }
            stBest = vecCandidates.front();
            f32ScaleX = static_cast<float>(stView.m_s32Width) / static_cast<float>(m_s32InputSize);
            f32ScaleY = static_cast<float>(stView.m_s32Height) / static_cast<float>(m_s32InputSize);
            stOut.m_bFaceVisible = true;
            stOut.m_f32Score = stBest.m_f32Score;
            stOut.m_f32X1 = stBest.m_f32X1 * f32ScaleX;
            stOut.m_f32Y1 = stBest.m_f32Y1 * f32ScaleY;
            stOut.m_f32X2 = stBest.m_f32X2 * f32ScaleX;
            stOut.m_f32Y2 = stBest.m_f32Y2 * f32ScaleY;
            for (size_t szIdx = 0; szIdx < 10; ++szIdx) {
                stOut.m_afLandmarks[szIdx] =
                    stBest.m_afKps[szIdx] * ((0 == (szIdx % 2)) ? f32ScaleX : f32ScaleY);
            }
            estimatePose(stOut);
            auto& runtime=wakeRuntime();
            if (runtime.adaptive && !runtime.needFace && !runtime.awake()) {
                stOut.m_sEmotion.clear();
                bRet=true;
                break;
            }
            ModelCall emotion(runtime.emotion,"检测到人脸");
            bgraCropToGray(stView, stOut, vecGray);
            if (false == vecGray.empty() &&
                true == m_upEmotion->infer(vecGray.data(), {1, 1, kEmotionSize, kEmotionSize},
                                           vecEmotionOut, sErr) &&
                false == vecEmotionOut.empty() &&
                static_cast<int32_t>(vecEmotionOut[0].m_vecData.size()) >= kEmotionCount) {
                stOut.m_sEmotion =
                    pickEmotion(vecEmotionOut[0].m_vecData.data(), stOut.m_f32EmotionConf);
            } else {
                if (false == m_bEmotionWarned) {
                    logMessage(LogLevel::NAWA_LOG_LEVEL_WARN, "[vision] emotion infer failed: %s",
                               sErr.c_str());
                    m_bEmotionWarned = true;
                }
                sErr.clear();
            }
            if (nullptr != std::getenv("NAWA_FACE_DEBUG")) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_INFO, "[vision] emotion=%s conf=%.2f gaze=%s",
                           stOut.m_sEmotion.c_str(),
                           static_cast<double>(stOut.m_f32EmotionConf), stOut.m_sGaze.c_str());
            }
            bRet = true;
        } while (0);

        return bRet;
    }

private:
    /**
     * @fn detectAndDecode
     * @brief 推理 YuNet 并解码出候选框（按分数降序，含 NMS）
     * @param[in] stView 图像视图
     * @param[out] vecOut 候选框
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool detectAndDecode(const ImageView& stView, std::vector<RawFace>& vecOut, std::string& sErr) {
        bool bRet = false;
        std::vector<float> vecInput;
        std::vector<Tensor> vecTensors;
        std::array<StrideOuts, kStrideCount> arrOuts;

        do {
            bgraToNchwRgb(stView, m_s32InputSize, m_s32InputSize, vecInput);
            if (false == m_upFace->infer(vecInput.data(),
                                         {1, 3, m_s32InputSize, m_s32InputSize}, vecTensors,
                                         sErr)) {
                sErr = "face infer failed: " + sErr;
                break;
            }
            // 按行数（=特征图格点数）归组到 stride，再按末维区分 cls/obj/bbox/kps。
            // 注意 cls 与 obj 末维都是 1，必须按出现顺序区分，不能只按维度建 map。
            for (const Tensor& stTen : vecTensors) {
                int32_t s32Rows = 0;
                int32_t s32Stride = 0;
                int32_t s32Kind = 0;
                StrideOuts& stSlot = arrOuts[0];

                if (2 > stTen.m_vecShape.size()) {
                    continue;
                }
                s32Rows = static_cast<int32_t>(stTen.m_vecShape[stTen.m_vecShape.size() - 2]);
                s32Kind = static_cast<int32_t>(stTen.m_vecShape.back());
                s32Stride = strideOf(s32Rows);
                if (0 == s32Stride) {
                    continue;
                }
                if (1 == s32Kind) {
                    StrideOuts& stTarget = arrOuts[strideIndex(s32Stride)];

                    if (nullptr == stTarget.m_pCls) {
                        stTarget.m_pCls = &stTen;
                    } else {
                        stTarget.m_pObj = &stTen;
                    }
                } else if (4 == s32Kind) {
                    arrOuts[strideIndex(s32Stride)].m_pBbox = &stTen;
                } else if (10 == s32Kind) {
                    arrOuts[strideIndex(s32Stride)].m_pKps = &stTen;
                }
                (void)stSlot;
            }
            for (size_t szIdx = 0; szIdx < kStrideCount; ++szIdx) {
                collectStride(arrOuts[szIdx], kStrides[szIdx], vecOut);
            }
            std::sort(vecOut.begin(), vecOut.end(), [](const RawFace& stA, const RawFace& stB) {
                return stA.m_f32Score > stB.m_f32Score;
            });
            applyNms(vecOut);
            if (nullptr != std::getenv("NAWA_FACE_DEBUG")) {
                float f32Max = vecOut.empty() ? 0.0F : vecOut.front().m_f32Score;

                logMessage(LogLevel::NAWA_LOG_LEVEL_INFO,
                           "[vision] faces=%zu top=%.3f box=(%.0f,%.0f)-(%.0f,%.0f)", vecOut.size(),
                           static_cast<double>(f32Max),
                           static_cast<double>(vecOut.empty() ? 0.0F : vecOut.front().m_f32X1),
                           static_cast<double>(vecOut.empty() ? 0.0F : vecOut.front().m_f32Y1),
                           static_cast<double>(vecOut.empty() ? 0.0F : vecOut.front().m_f32X2),
                           static_cast<double>(vecOut.empty() ? 0.0F : vecOut.front().m_f32Y2));
            }
            bRet = true;
        } while (0);

        return bRet;
    }

    /**
     * @fn strideOf
     * @brief 由格点数反推 stride
     * @param[in] s32Rows 格点数
     * @return stride；无法识别返回 0
     */
    int32_t strideOf(int32_t s32Rows) const {
        int32_t s32Ret = 0;
        size_t szIdx = 0;

        for (szIdx = 0; szIdx < kStrideCount; ++szIdx) {
            int32_t s32Stride = kStrides[szIdx];
            int32_t s32Cells = (m_s32InputSize / s32Stride) * (m_s32InputSize / s32Stride);

            if (s32Cells == s32Rows) {
                s32Ret = s32Stride;
                break;
            }
        }
        return s32Ret;
    }

    /**
     * @fn strideIndex
     * @brief stride 转下标
     * @param[in] s32Stride stride
     * @return 下标（0~2）
     */
    size_t strideIndex(int32_t s32Stride) const {
        size_t szRet = 0;
        size_t szIdx = 0;

        for (szIdx = 0; szIdx < kStrideCount; ++szIdx) {
            if (kStrides[szIdx] == s32Stride) {
                szRet = szIdx;
                break;
            }
        }
        return szRet;
    }

    /**
     * @fn collectStride
     * @brief 解码单个 stride 的所有格子
     * @param[in] mapTensors 该 stride 的输出（末维 → 张量）
     * @param[in] s32Stride stride
     * @param[inout] vecOut 候选框集合
     * @return 无
     */
    void collectStride(const StrideOuts& stOuts, int32_t s32Stride,
                       std::vector<RawFace>& vecOut) {
        const Tensor* pCls = stOuts.m_pCls;
        const Tensor* pObj = stOuts.m_pObj;
        const Tensor* pBbox = stOuts.m_pBbox;
        const Tensor* pKps = stOuts.m_pKps;
        int32_t s32Cols = m_s32InputSize / s32Stride;
        int32_t s32Rows = s32Cols;
        int32_t s32R = 0;
        int32_t s32C = 0;

        if (nullptr == pCls || nullptr == pBbox || nullptr == pKps) {
            return;
        }
        for (s32R = 0; s32R < s32Rows; ++s32R) {
            for (s32C = 0; s32Cols > s32C; ++s32C) {
                int32_t s32Index = s32R * s32Cols + s32C;
                float f32Cls = pCls->m_vecData[static_cast<size_t>(s32Index)];
                float f32Obj =
                    (nullptr != pObj) ? pObj->m_vecData[static_cast<size_t>(s32Index)] : 1.0F;
                float f32Score = std::sqrt(std::max(0.0F, f32Cls) * std::max(0.0F, f32Obj));
                float f32Cx = 0.0F;
                float f32Cy = 0.0F;
                float f32W = 0.0F;
                float f32H = 0.0F;
                RawFace stFace;
                size_t szKps = 0;

                if (f32Score < m_stCfg.m_f32FaceConf) {
                    continue;
                }
                f32Cx = (static_cast<float>(s32C) +
                         pBbox->m_vecData[static_cast<size_t>(s32Index) * 4]) *
                        static_cast<float>(s32Stride);
                f32Cy = (static_cast<float>(s32R) +
                         pBbox->m_vecData[static_cast<size_t>(s32Index) * 4 + 1]) *
                        static_cast<float>(s32Stride);
                f32W = std::exp(pBbox->m_vecData[static_cast<size_t>(s32Index) * 4 + 2]) *
                       static_cast<float>(s32Stride);
                f32H = std::exp(pBbox->m_vecData[static_cast<size_t>(s32Index) * 4 + 3]) *
                       static_cast<float>(s32Stride);
                stFace.m_f32Score = f32Score;
                stFace.m_f32X1 = f32Cx - f32W * 0.5F;
                stFace.m_f32Y1 = f32Cy - f32H * 0.5F;
                stFace.m_f32X2 = f32Cx + f32W * 0.5F;
                stFace.m_f32Y2 = f32Cy + f32H * 0.5F;
                for (szKps = 0; szKps < 10; szKps += 2) {
                    stFace.m_afKps[szKps] =
                        (static_cast<float>(s32C) +
                         pKps->m_vecData[static_cast<size_t>(s32Index) * 10 + szKps]) *
                        static_cast<float>(s32Stride);
                    stFace.m_afKps[szKps + 1] =
                        (static_cast<float>(s32R) +
                         pKps->m_vecData[static_cast<size_t>(s32Index) * 10 + szKps + 1]) *
                        static_cast<float>(s32Stride);
                }
                vecOut.push_back(stFace);
            }
        }
        return;
    }

    /**
     * @fn applyNms
     * @brief 按分数做单类 NMS
     * @param[inout] vecFaces 已按分数降序的候选框
     * @return 无
     */
    void applyNms(std::vector<RawFace>& vecFaces) const {
        std::vector<RawFace> vecKeep;
        size_t szIdx = 0;
        size_t szInner = 0;

        for (szIdx = 0; szIdx < vecFaces.size(); ++szIdx) {
            bool bSuppressed = false;

            for (szInner = 0; szInner < vecKeep.size(); ++szInner) {
                if (iou(vecFaces[szIdx], vecKeep[szInner]) > m_stCfg.m_f32NmsThreshold) {
                    bSuppressed = true;
                    break;
                }
            }
            if (false == bSuppressed) {
                vecKeep.push_back(vecFaces[szIdx]);
                if (static_cast<int32_t>(vecKeep.size()) >= m_stCfg.m_s32TopK) {
                    break;
                }
            }
        }
        vecFaces.swap(vecKeep);
        return;
    }

    /**
     * @fn estimatePose
     * @brief 用 5 关键点几何近似头姿与视线
     * @param[inout] stFace 观测（源图坐标）
     * @return 无
     */
    void estimatePose(FaceObservation& stFace) const {
        float f32EyeRx = stFace.m_afLandmarks[0];
        float f32EyeRy = stFace.m_afLandmarks[1];
        float f32EyeLx = stFace.m_afLandmarks[2];
        float f32EyeLy = stFace.m_afLandmarks[3];
        float f32NoseX = stFace.m_afLandmarks[4];
        float f32NoseY = stFace.m_afLandmarks[5];
        float f32MouthRx = stFace.m_afLandmarks[6];
        float f32MouthRy = stFace.m_afLandmarks[7];
        float f32MouthLx = stFace.m_afLandmarks[8];
        float f32MouthLy = stFace.m_afLandmarks[9];
        float f32EyeMidX = (f32EyeRx + f32EyeLx) * 0.5F;
        float f32EyeMidY = (f32EyeRy + f32EyeLy) * 0.5F;
        float f32MouthMidX = (f32MouthRx + f32MouthLx) * 0.5F;
        float f32MouthMidY = (f32MouthRy + f32MouthLy) * 0.5F;
        float f32EyeDist = std::sqrt((f32EyeLx - f32EyeRx) * (f32EyeLx - f32EyeRx) +
                                     (f32EyeLy - f32EyeRy) * (f32EyeLy - f32EyeRy));
        float f32FaceH = std::sqrt((f32MouthMidX - f32EyeMidX) * (f32MouthMidX - f32EyeMidX) +
                                   (f32MouthMidY - f32EyeMidY) * (f32MouthMidY - f32EyeMidY));

        if (1.0F > f32EyeDist || 1.0F > f32FaceH) {
            stFace.m_f32Yaw = 0.0F;
            stFace.m_f32Pitch = 0.0F;
            stFace.m_sGaze = "unknown";
            return;
        }
        // 经验系数：鼻尖相对双眼中点横向偏移量/眼距 ≈ sin(yaw)
        stFace.m_f32Yaw =
            std::max(-89.0F, std::min(89.0F, (f32NoseX - f32EyeMidX) / f32EyeDist * 70.0F));
        stFace.m_f32Pitch =
            std::max(-89.0F, std::min(89.0F,
                                      ((f32NoseY - f32EyeMidY) / f32FaceH - 0.45F) * 100.0F));
        if (std::fabs(stFace.m_f32Yaw) < 10.0F && std::fabs(stFace.m_f32Pitch) < 12.0F) {
            stFace.m_sGaze = "camera";
        } else if (std::fabs(stFace.m_f32Yaw) < 25.0F) {
            stFace.m_sGaze = "screen";
        } else {
            stFace.m_sGaze = "away";
        }
        return;
    }

    /**
     * @fn pickEmotion
     * @brief 取最大 logit 作为情绪标签并做 softmax 求置信度
     * @param[in] pLogits 8 类 logits
     * @param[out] f32Conf 置信度
     * @return 标签
     */
    std::string pickEmotion(const float* pLogits, float& f32Conf) const {
        std::string sRet = kEmotionLabels[0];
        int32_t s32Best = 0;
        int32_t s32Idx = 0;
        float f32Max = pLogits[0];
        double d64Sum = 0.0;

        for (s32Idx = 1; s32Idx < kEmotionCount; ++s32Idx) {
            if (pLogits[s32Idx] > f32Max) {
                f32Max = pLogits[s32Idx];
                s32Best = s32Idx;
            }
        }
        for (s32Idx = 0; s32Idx < kEmotionCount; ++s32Idx) {
            d64Sum += std::exp(static_cast<double>(pLogits[s32Idx] - f32Max));
        }
        f32Conf = (d64Sum > 0.0) ? static_cast<float>(1.0 / d64Sum) : 0.0F;
        sRet = kEmotionLabels[s32Best];
        return sRet;
    }

    FaceConfig m_stCfg;
    int32_t m_s32InputSize = 640;
    bool m_bEmotionWarned = false;
    std::unique_ptr<IInferBackend> m_upFace;
    std::unique_ptr<IInferBackend> m_upEmotion;
};

#endif  // NAWA_WITH_ORT

}  // namespace

/**
 * @fn createFaceAnalyzer
 * @brief 创建人脸分析器
 * @return 实例
 */
std::unique_ptr<IFaceAnalyzer> createFaceAnalyzer() {
    std::unique_ptr<IFaceAnalyzer> upRet;

#ifdef NAWA_WITH_ORT
    upRet = std::make_unique<FaceAnalyzerImpl>();
#else
    logMessage(LogLevel::NAWA_LOG_LEVEL_WARN, "[vision] not built with NAWA_WITH_ORT");
#endif
    return upRet;
}

}  // namespace nawa
// [AI-END]
