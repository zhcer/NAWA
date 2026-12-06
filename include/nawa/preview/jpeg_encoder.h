/**
 * @file jpeg_encoder.h
 * @brief WIC 编码：BGR24 位图 -> JPEG 字节流
 * @date 2026-12-06
 */
// [AI-BEGIN]
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nawa {

/**
 * @fn encodeJpegBgr
 * @brief 用 WIC 将 BGR24 图像编码为 JPEG
 * @param[in] pData BGR 数据
 * @param[in] s32Width 宽
 * @param[in] s32Height 高
 * @param[in] s32Stride 行字节数
 * @param[in] s32Quality 质量 0~100
 * @param[out] vecOut 输出的 JPEG 字节流
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool encodeJpegBgr(const uint8_t* pData, int32_t s32Width, int32_t s32Height, int32_t s32Stride,
                   int32_t s32Quality, std::vector<uint8_t>& vecOut, std::string& sErr);

}  // namespace nawa
// [AI-END]
