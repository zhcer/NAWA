/**
 * @file text_draw.h
 * @brief 内置 5x7 点阵字体的文字绘制：直接写 BGR24 缓冲，无 GDI / FreeType 依赖
 * @date 2026-12-06
 * @details 仅覆盖 ASCII 0x20~0x5F；小写自动转大写，其余字符按 '?' 渲染，
 *          因此中文类别名在叠加框上会显示为 '?'，需要多语言时再替换为位图字体
 */
#pragma once

#include <cstdint>

namespace nawa {

/**
 * @fn drawTextBgr
 * @brief 在 BGR24 图像上绘制一行文字（带黑色描边，保证在任意背景上可读）
 * @param[inout] pData BGR24 数据指针
 * @param[in] s32Width 图像宽
 * @param[in] s32Height 图像高
 * @param[in] s32Stride 行字节数
 * @param[in] s32X 起始 x（左上角）
 * @param[in] s32Y 起始 y（左上角）
 * @param[in] pText 以 0 结尾的文本
 * @param[in] pColor BGR 文字颜色
 * @param[in] s32Scale 放大倍数（1 = 5x7 像素，建议 2~3）
 * @return 实际绘制的宽度（像素），便于排版
 */
int32_t drawTextBgr(uint8_t* pData, int32_t s32Width, int32_t s32Height, int32_t s32Stride,
                    int32_t s32X, int32_t s32Y, const char* pText, const uint8_t* pColor,
                    int32_t s32Scale);

/**
 * @fn measureTextWidth
 * @brief 计算文本绘制后的像素宽度
 * @param[in] pText 以 0 结尾的文本
 * @param[in] s32Scale 放大倍数
 * @return 宽度（像素）
 */
int32_t measureTextWidth(const char* pText, int32_t s32Scale);

}  // namespace nawa
