/**
 * @file illm_client.h
 * @brief OpenAI 标准 chat/completions 客户端抽象
 * @date 2026-12-13
 * @details 只做一次同步请求；重试、历史与降级由调用方（DialogEngine）负责。
 *          禁止在编排层泵线程中调用（会阻塞消息派发）。
 */
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "nawa/config/config.h"

namespace nawa {

/**
 * @struct ChatMessage
 * @brief 一条对话消息
 */
struct ChatMessage {
    std::string m_sRole;     ///< system | user | assistant
    std::string m_sContent;  ///< 文本内容
    std::string m_sImageUrl{}; ///< 可选局部截图
};

/**
 * @struct ChatRequest
 * @brief 一次请求的输入
 */
struct ChatRequest {
    std::vector<ChatMessage> m_vecMessages;
    std::string m_sModel;
    float m_f32Temperature = 0.6F;
    int32_t m_s32MaxTokens = 512;
    std::string m_sResponseFormat;  ///< json_object | text | 空
    int32_t m_s32ConnectTimeoutMs = 3000;
    int32_t m_s32TotalTimeoutMs = 60000;
};

/**
 * @struct ChatResponse
 * @brief 一次请求的输出
 */
struct ChatResponse {
    bool m_bOk = false;
    int32_t m_s32StatusCode = 0;
    std::string m_sContent;  ///< choices[0].message.content
    std::string m_sFinishReason;  ///< choices[0].finish_reason，服务端可省略
    std::string m_sError;
    int32_t m_s32LatencyMs = 0;
};

/**
 * @class IChatClient
 * @brief 对话补全客户端
 */
class IChatClient {
public:
    /**
     * @fn ~IChatClient
     * @brief 析构函数
     * @return 无
     */
    virtual ~IChatClient() = default;

    /**
     * @fn chat
     * @brief 同步发起一次补全
     * @param[in] stReq 请求
     * @return 响应
     */
    virtual ChatResponse chat(const ChatRequest& stReq) = 0;
};

/**
 * @fn createOpenAiChatClient
 * @brief 创建 OpenAI 兼容客户端（WinHTTP 实现，支持 https）
 * @param[in] stCfg 配置层 LLM 配置
 * @return 客户端实例
 */
std::unique_ptr<IChatClient> createOpenAiChatClient(const LlmConfig& stCfg);

}  // namespace nawa
// [AI-END]
