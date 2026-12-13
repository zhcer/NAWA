/**
 * @file thread_name.h
 * @brief 给当前线程设置可读名字，供调试台按线程泳道展示
 * @date 2026-12-13
 * @details 名字写进 OS（Windows 走 SetThreadDescription），调试器与调试台都能读到；
 *          调试台的架构图以线程为泳道，依赖这里的命名才能与实际线程一一对应。
 */
// [AI-BEGIN]
#pragma once

#include <string>

namespace nawa {

/**
 * @fn setCurrentThreadName
 * @brief 给当前线程命名
 * @param[in] sName 名字（建议 "nawa-<泳道>" 形式，可带序号）
 * @return 无
 * @details 重复调用会覆盖；失败静默（命名只影响可观测性，不影响业务）
 */
void setCurrentThreadName(const std::string& sName);

/**
 * @fn getCurrentThreadName
 * @brief 读取当前线程名字
 * @return 名字；未命名时返回空串
 */
std::string getCurrentThreadName();

}  // namespace nawa
// [AI-END]
