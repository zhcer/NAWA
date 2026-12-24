/**
 * @file identity.h
 * @brief 持久身份模块：命名、别名、气质、作用域与 KWS 文本生成
 * @date 2026-12-24
 * @details 身份文件固定为 <memoryPath>.identity.json，采用同目录临时文件原子替换。
 *          初始状态为空名；名字与别名只接受完整的 LLM identity_event。
 *          模块不内置任何姓名、唤醒词或对话台词。
 */
#pragma once

#include <cstdint>
#include <string>

namespace nawa::identity {

/**
 * @fn open
 * @brief 打开或创建身份文件（默认从身份文件目录/当前目录发现 lexicon.txt 与 tokens.txt）
 * @param[in] memoryPath 记忆库路径，身份文件为 memoryPath + ".identity.json"
 * @return true 加载或创建成功；文件损坏或不可读写时返回 false
 */
bool open(const std::string& memoryPath);

/**
 * @fn open
 * @brief 打开或创建身份文件，并显式指定 KWS 资源文件
 * @param[in] memoryPath 记忆库路径
 * @param[in] lexiconPath 本地 lexicon.txt 路径（空表示自动发现）
 * @param[in] tokensPath 本地 tokens.txt 路径（空表示自动发现）
 * @return true 加载或创建成功
 */
bool open(const std::string& memoryPath,
          const std::string& lexiconPath,
          const std::string& tokensPath);

/**
 * @fn close
 * @brief 释放当前内存状态并解除绑定
 */
void close();

/**
 * @fn context
 * @brief 返回可注入 LLM 的身份上下文 JSON；身份未激活或文件损坏时返回空串
 * @return JSON 文本或空串
 */
std::string context();

/**
 * @fn apply
 * @brief 应用 LLM 返回的完整 identity_event
 * @param[in] jsonResponse LLM 响应 JSON（必须含 identity_event.name/aliases/confidence）
 * @return true 事件合法且已生效（或与当前状态一致）；校验失败/写入失败返回 false
 * @details 置信度低于 0.9、字段缺失或类型不合法时整体忽略；改名会生成新的 scope。
 */
bool apply(const std::string& jsonResponse);

/**
 * @fn keywords
 * @brief 使用已配置或自动发现的 lexicon.txt / tokens.txt 生成 KWS 文本
 * @return 每行 "token... @词条"；无法生成时返回空串
 */
std::string keywords();

/**
 * @fn keywords
 * @brief 使用指定 lexicon.txt 与 tokens.txt 生成 KWS 文本
 * @param[in] lexiconPath 词典路径
 * @param[in] tokensPath 词表路径
 * @return KWS 文本或空串
 */
std::string keywords(const std::string& lexiconPath, const std::string& tokensPath);

/**
 * @fn setResources
 * @brief 设置默认 KWS 资源路径（空串恢复自动发现）
 */
void setResources(const std::string& lexiconPath, const std::string& tokensPath);

/**
 * @fn scope
 * @brief 当前身份作用域；未打开或文件损坏时返回空串
 */
std::string scope();

/**
 * @fn revision
 * @brief 身份状态修订号；每次有效变更递增并持久化
 */
std::uint64_t revision();

/**
 * @fn active
 * @brief 身份是否已激活（存在合法且非空的名字）
 */
bool active();

}  // namespace nawa::identity
