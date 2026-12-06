/**
 * @file preprocess.cpp
 * @brief letterbox 缩放与归一化实现
 * @date 2026-12-06
 */
// [AI-BEGIN]
#include "nawa/preprocess/preprocess.h"

#include <algorithm>
#include <cmath>

namespace nawa {
namespace {

/**
 * @fn clamp01
 * @brief 将数值限制在 [0,1]
 * @param[in] f32Value 输入值
 * @return 限制后的值
 */
float clamp01(float f32Value) {
    float f32Ret = 0.f;

    f32Ret = 0.f > f32Value ? 0.f : (1.f < f32Value ? 1.f : f32Value);
    return f32Ret;
}

}  // namespace

/**
 * @fn readChannel
 * @brief 读取指定通道在 (x, y) 处的像素值
 * @param[in] stSrc 源图像视图
 * @param[in] s32Channel 通道下标
 * @param[in] s32X 横坐标
 * @param[in] s32Y 纵坐标
 * @param[in] s32Channels 每像素通道数
 * @return 像素值（0~255）
 */
inline float readChannel(const ImageView& stSrc, int32_t s32Channel, int32_t s32X, int32_t s32Y,
                         int32_t s32Channels) {
    const uint8_t* pRow = nullptr;
    float f32Ret = 0.f;

    pRow = stSrc.m_pData + static_cast<size_t>(s32Y) * stSrc.m_s32Stride;
    f32Ret = static_cast<float>(pRow[static_cast<size_t>(s32X) * s32Channels + s32Channel]);
    return f32Ret;
}

/**
 * @fn letterbox
 * @brief 等比缩放并填充到模型输入尺寸，同时输出 RGB 平面归一化数据
 * @param[in] stSrc 源图像视图
 * @param[out] stOut 预处理输出
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool Preprocessor::letterbox(const ImageView& stSrc, PreprocessOutput& stOut,
                             std::string& sErr) const {
    bool bRet = false;
    int32_t s32InW = 0;
    int32_t s32InH = 0;
    int32_t s32NewW = 0;
    int32_t s32NewH = 0;
    int32_t s32PadX = 0;
    int32_t s32PadY = 0;
    int32_t s32Channels = 0;
    int32_t s32IdxR = 0;
    int32_t s32IdxG = 1;
    int32_t s32IdxB = 2;
    int32_t s32Dy = 0;
    int32_t s32Dx = 0;
    int32_t s32C = 0;
    int32_t s32Y0 = 0;
    int32_t s32Y1 = 0;
    int32_t s32X0 = 0;
    int32_t s32X1 = 0;
    int32_t s32CSrc = 0;
    float f32Ratio = 0.f;
    float f32InvRatio = 0.f;
    float f32Padding = 0.f;
    float f32Fy = 0.f;
    float f32Fx = 0.f;
    float f32Wy = 0.f;
    float f32Wx = 0.f;
    float f32Top = 0.f;
    float f32Bot = 0.f;
    float afValues[3] = {0.f, 0.f, 0.f};
    size_t szPlane = 0;
    size_t szPix = 0;

    do {
        if (stSrc.isEmpty()) {
            sErr = "letterbox: empty source image";
            break;
        }

        s32InW = m_stCfg.m_s32InputWidth;
        s32InH = m_stCfg.m_s32InputHeight;
        if (0 >= s32InW || 0 >= s32InH) {
            sErr = "letterbox: invalid input size";
            break;
        }

        // 计算等比缩放与居中填充
        f32Ratio = std::min(static_cast<float>(s32InW) / stSrc.m_s32Width,
                            static_cast<float>(s32InH) / stSrc.m_s32Height);
        s32NewW = static_cast<int32_t>(std::lround(stSrc.m_s32Width * f32Ratio));
        s32NewH = static_cast<int32_t>(std::lround(stSrc.m_s32Height * f32Ratio));
        s32NewW = 1 > s32NewW ? 1 : s32NewW;
        s32NewH = 1 > s32NewH ? 1 : s32NewH;
        s32PadX = (s32InW - s32NewW) / 2;
        s32PadY = (s32InH - s32NewH) / 2;

        stOut.m_s32Width = s32InW;
        stOut.m_s32Height = s32InH;
        stOut.m_f32Scale = f32Ratio;
        stOut.m_s32PadX = s32PadX;
        stOut.m_s32PadY = s32PadY;
        stOut.m_s32SrcWidth = stSrc.m_s32Width;
        stOut.m_s32SrcHeight = stSrc.m_s32Height;

        f32Padding = static_cast<float>(m_stCfg.m_s32PadValue) / 255.f;
        stOut.m_vecData.assign(static_cast<size_t>(3) * s32InW * s32InH, f32Padding);

        s32Channels = stSrc.getChannels();
        if (0 >= s32Channels) {
            sErr = "letterbox: unsupported pixel format";
            break;
        }

        if (PixelFormat::NAWA_PIXEL_FORMAT_RGB8 == stSrc.m_enFormat) {
            s32IdxR = 0;
            s32IdxG = 1;
            s32IdxB = 2;
        } else if (PixelFormat::NAWA_PIXEL_FORMAT_GRAY8 == stSrc.m_enFormat ||
                   PixelFormat::NAWA_PIXEL_FORMAT_NV12 == stSrc.m_enFormat) {
            s32IdxR = 0;
            s32IdxG = 0;
            s32IdxB = 0;
        } else {
            s32IdxR = 2;
            s32IdxG = 1;
            s32IdxB = 0;
        }

        // 双线性插值 + 通道重排 + 归一化
        f32InvRatio = 1.f / f32Ratio;
        for (s32Dy = 0; s32Dy < s32NewH; ++s32Dy) {
            f32Fy = (s32Dy + 0.5f) * f32InvRatio - 0.5f;
            f32Fy = 0.f > f32Fy ? 0.f : f32Fy;
            s32Y0 = static_cast<int32_t>(f32Fy);
            s32Y0 = (stSrc.m_s32Height - 1) < s32Y0 ? (stSrc.m_s32Height - 1) : s32Y0;
            s32Y1 = std::min(s32Y0 + 1, stSrc.m_s32Height - 1);
            f32Wy = f32Fy - s32Y0;

            szPlane = static_cast<size_t>(s32Dy + s32PadY) * s32InW + s32PadX;
            for (s32Dx = 0; s32Dx < s32NewW; ++s32Dx) {
                f32Fx = (s32Dx + 0.5f) * f32InvRatio - 0.5f;
                f32Fx = 0.f > f32Fx ? 0.f : f32Fx;
                s32X0 = static_cast<int32_t>(f32Fx);
                s32X0 = (stSrc.m_s32Width - 1) < s32X0 ? (stSrc.m_s32Width - 1) : s32X0;
                s32X1 = std::min(s32X0 + 1, stSrc.m_s32Width - 1);
                f32Wx = f32Fx - s32X0;

                for (s32C = 0; s32C < 3; ++s32C) {
                    s32CSrc = (0 == s32C) ? s32IdxR : ((1 == s32C) ? s32IdxG : s32IdxB);
                    f32Top = readChannel(stSrc, s32CSrc, s32X0, s32Y0, s32Channels) * (1.f - f32Wx) +
                             readChannel(stSrc, s32CSrc, s32X1, s32Y0, s32Channels) * f32Wx;
                    f32Bot = readChannel(stSrc, s32CSrc, s32X0, s32Y1, s32Channels) * (1.f - f32Wx) +
                             readChannel(stSrc, s32CSrc, s32X1, s32Y1, s32Channels) * f32Wx;
                    afValues[s32C] = (f32Top * (1.f - f32Wy) + f32Bot * f32Wy) / 255.f;
                }

                szPix = szPlane + static_cast<size_t>(s32Dx);
                stOut.m_vecData[szPix] = clamp01(afValues[0]);
                stOut.m_vecData[static_cast<size_t>(s32InH) * s32InW + szPix] = clamp01(afValues[1]);
                stOut.m_vecData[static_cast<size_t>(2) * s32InH * s32InW + szPix] = clamp01(afValues[2]);
            }
        }
        bRet = true;
    } while (0);

    return bRet;
}

}  // namespace nawa
// [AI-END]
