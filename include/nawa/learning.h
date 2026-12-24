/**
 * @file learning.h
 * @brief 本地学习候选缓存与显式反馈落盘接口
 * @date 2026-12-23
 * @details 仅在进程环境 NAWA_LEARNING_ROOT 为绝对路径时启用；所有接口均不向主链路抛错。
 */
#ifndef NAWA_LEARNING_H
#define NAWA_LEARNING_H

#include <string>

namespace nawa::learning {

/**
 * @brief 缓存一段 16k float PCM 候选（每段仅保留前 2 秒）
 * @param[in] pcm 采样指针
 * @param[in] n 采样数
 * @param[in] hit 是否成功命中唤醒
 */
void observe(const float* pcm, int n, bool hit);

/**
 * @brief 返回最近最多 4 个候选的 JSON 数组文本（id, hit, age_ms）
 * @return JSON 数组文本；无候选或未启用时返回空串
 */
std::string context();

/**
 * @brief 解析模型完整 JSON 中的可选 learning_event 并保存对应候选
 * @param[in] jsonResponse 模型响应文本
 */
void feedback(const std::string& jsonResponse);

/**
 * @brief 清空内存中的候选缓存与反馈状态
 */
void clear();

}  // namespace nawa::learning

#endif  // NAWA_LEARNING_H
