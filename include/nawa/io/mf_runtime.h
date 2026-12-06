/**
 * @file mf_runtime.h
 * @brief Media Foundation 进程级引用计数初始化
 * @date 2026-12-06
 * @details 不主动调用 MFShutdown：个别驱动会阻塞，且与进程退出路径组合时会挂死
 */
#pragma once

#include <string>

namespace nawa {

/**
 * @fn mfAcquire
 * @brief 增加 Media Foundation 引用（首次调用时 MFStartup）
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool mfAcquire(std::string& sErr);

/**
 * @fn mfRelease
 * @brief 减少 Media Foundation 引用
 * @return 无
 */
void mfRelease();

}  // namespace nawa
