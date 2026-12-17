/**
 * @file prompt_builder.h
 * @brief 把人物状态、人设、历史与用户输入装配成 LLM 消息序列
 * @date 2026-12-13
 * @details 输出契约固定在 system 消息尾部；状态块由 context_builder 提供，本模块不读状态
 */
#pragma once

#include <string>
#include <vector>

#include "nawa/dialog/illm_client.h"

namespace nawa {

/**
 * @struct PromptInput
 * @brief 一次装配的输入
 */
struct PromptInput {
    std::string m_sConversation;
    std::string m_sMemoryContract;
    std::string m_sPersona;                 ///< 人设；空则用内置
    std::string m_sPersonaAppend;           ///< 追加在人设之后，用于小范围微调
    std::string m_sStateBlock;              ///< 【人物状态 v1】文本
    std::vector<ChatMessage> m_vecHistory;  ///< 历史（不含本轮）
    std::string m_sUserText;                ///< 本轮用户输入
    std::string m_sToolsHint;               ///< 可用工具清单，空表示无动作能力
    bool m_bMemoryOperations = false;
    std::string m_sLongTermMemory;          ///< 与本轮相关且允许发送的长期记忆
    std::string m_sMemory;                  ///< 待答问题和真实工具回执
    std::string m_sContract;                ///< 输出契约；空则用内置
};

/**
 * @fn buildSystemPrompt
 * @brief 拼出 system 消息正文
 * @param[in] stIn 装配输入
 * @return system 正文
 */
std::string buildSystemPrompt(const PromptInput& stIn);

/**
 * @fn buildChatMessages
 * @brief 拼出完整消息序列：system → history → user
 * @param[in] stIn 装配输入
 * @return 消息序列
 */
std::vector<ChatMessage> buildChatMessages(const PromptInput& stIn);

/**
 * @brief 将 assistant 历史封装为可发送给 JSON 模式的问答对象。
 * @param[in,out] vecMessages 请求消息序列
 */
void normalizeAssistantHistory(std::vector<ChatMessage>& vecMessages);

/**
 * @fn defaultPersonaText
 * @brief 内置人设
 * @return 文本
 */
const char* defaultPersonaText();

/**
 * @fn intentContractText
 * @brief 输出契约（JSON schema 的自然语言描述）
 * @return 文本
 */
const char* intentContractText();

/**
 * @fn defaultClonePromptText
 * @brief 音色克隆时让用户朗读的默认参考句
 * @return 文本
 */
const char* defaultClonePromptText();

/**
 * @fn voiceToolsHintText
 * @brief 音色克隆工具的说明（塞进 system 的「可用工具」段）
 * @param[in] sPromptText 参考句；空则用内置
 * @return 文本
 */
std::string voiceToolsHintText(const std::string& sPromptText);

}  // namespace nawa
// [AI-END]
