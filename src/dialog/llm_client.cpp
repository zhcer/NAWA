/**
 * @file llm_client.cpp
 * @brief OpenAI 兼容 chat/completions 的 WinHTTP 实现
 * @date 2026-12-13
 * @details 请求体按 OpenAI 标准构造；只取 choices[0].message.content，不做流式解析
 */
// [AI-BEGIN]
#include "nawa/audio/wake_runtime.h"
#include "nawa/dialog/illm_client.h"

#include <chrono>
#include <utility>
#include <vector>

#include "nlohmann/json.hpp"
#include "nawa/common/log.h"
#include "nawa/report/http_client.h"

namespace nawa {
namespace {

/// 去掉末尾斜杠，便于拼接路径
std::string trimTrailingSlash(const std::string& sText) {
    std::string sRet = sText;

    while (false == sRet.empty() && '/' == sRet.back()) {
        sRet.pop_back();
    }
    return sRet;
}

/**
 * @fn buildRequestBody
 * @brief 构造 OpenAI 标准请求体
 * @param[in] stReq 请求
 * @return JSON 文本
 */
std::string buildRequestBody(const ChatRequest& stReq) {
    nlohmann::json jRoot;
    nlohmann::json jMessages = nlohmann::json::array();

    for (const ChatMessage& stMsg : stReq.m_vecMessages) {
        jMessages.push_back({{"role", stMsg.m_sRole}, {"content", stMsg.m_sContent}});
        if (!stMsg.m_sImageUrl.empty()) {
            jMessages.back()["content"] = nlohmann::json::array({
                {{"type","text"},{"text",stMsg.m_sContent}},
                {{"type","image_url"},{"image_url",{{"url",stMsg.m_sImageUrl}}}}
            });
        }
    }
    jRoot["model"] = stReq.m_sModel;
    jRoot["messages"] = std::move(jMessages);
    jRoot["temperature"] = stReq.m_f32Temperature;
    jRoot["max_tokens"] = stReq.m_s32MaxTokens;
    jRoot["stream"] = false;
    if ("json_object" == stReq.m_sResponseFormat) {
        jRoot["response_format"] = {{"type", "json_object"}};
    }
    // 兜底用 replace：strict 模式下遇到非法 UTF-8 字节会抛 type_error.316，
    // 而本函数在对话线程里被调用，异常无人捕获会直接 abort 整个进程
    return jRoot.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

/**
 * @fn parseContent
 * @brief 从响应体提取首个 choice 的正文
 * @param[in] sBody 响应体
 * @param[out] sContent 正文
 * @param[out] sFinishReason 模型结束原因
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool parseContent(const std::string& sBody, std::string& sContent, std::string& sFinishReason,
                  std::string& sErr) {
    bool bRet = false;
    nlohmann::json jRoot;

    do {
        jRoot = nlohmann::json::parse(sBody, nullptr, false);
        if (true == jRoot.is_discarded() || false == jRoot.is_object()) {
            sErr = "response is not a json object";
            break;
        }
        if (true == jRoot.contains("error")) {
            if (true == jRoot["error"].contains("message") &&
                true == jRoot["error"]["message"].is_string()) {
                sErr = "api error: " + jRoot["error"]["message"].get<std::string>();
            } else {
                sErr = "api error: " + jRoot["error"].dump();
            }
            break;
        }
        if (false == jRoot.contains("choices") || false == jRoot["choices"].is_array() ||
            true == jRoot["choices"].empty()) {
            sErr = "response has no choices";
            break;
        }
        if (false == jRoot["choices"][0].contains("message") ||
            false == jRoot["choices"][0]["message"].contains("content")) {
            sErr = "response has no message content";
            break;
        }
        const auto& jChoice = jRoot["choices"][0];
        const auto& jContent = jChoice["message"]["content"];
        if (true == jChoice.contains("finish_reason") && true == jChoice["finish_reason"].is_string()) {
            sFinishReason = jChoice["finish_reason"].get<std::string>();
        }
        if (true == jContent.is_string()) {
            sContent = jContent.get<std::string>();
        } else if (false == jContent.is_null()) {
            sErr = "message content is not text";
            break;
        }
        bRet = true;
    } while (0);

    return bRet;
}

/**
 * @class OpenAiChatClient
 * @brief OpenAI 兼容客户端实现
 */
class OpenAiChatClient final : public IChatClient {
public:
    /**
     * @fn OpenAiChatClient
     * @brief 构造
     * @param[in] stCfg 配置层 LLM 配置
     * @return 无
     */
    explicit OpenAiChatClient(const LlmConfig& stCfg) {
        m_sEndpoint = trimTrailingSlash(stCfg.m_sBaseUrl) + "/chat/completions";
        m_sApiKey = stCfg.m_sApiKey;
        m_stDefault.m_sModel = stCfg.m_sModel;
        m_stDefault.m_f32Temperature = stCfg.m_f32Temperature;
        m_stDefault.m_s32MaxTokens = stCfg.m_s32MaxTokens;
        m_stDefault.m_sResponseFormat = stCfg.m_sResponseFormat;
        m_stDefault.m_s32ConnectTimeoutMs = stCfg.m_s32ConnectTimeoutMs;
        m_stDefault.m_s32TotalTimeoutMs = stCfg.m_s32TotalTimeoutMs;
        m_upHttp = createWinHttpClient(stCfg.m_sProxy);
    }

    /**
     * @fn chat
     * @brief 发起一次同步补全
     * @param[in] stReq 请求
     * @return 响应
     */
    ChatResponse chat(const ChatRequest& stReq) override {
        ModelCall llm(wakeRuntime().llm,"对话或工具决策");
        ChatResponse stRet;
        ChatRequest stReal = stReq;
        std::vector<std::pair<std::string, std::string>> vecHeaders;
        HttpResult stHttp;
        std::chrono::steady_clock::time_point tpBegin = std::chrono::steady_clock::now();

        if (true == stReal.m_sModel.empty()) {
            stReal.m_sModel = m_stDefault.m_sModel;
        }
        if (0 >= stReal.m_s32MaxTokens) {
            stReal.m_s32MaxTokens = m_stDefault.m_s32MaxTokens;
        }
        if (true == stReal.m_sResponseFormat.empty()) {
            stReal.m_sResponseFormat = m_stDefault.m_sResponseFormat;
        }
        if (0 >= stReal.m_s32ConnectTimeoutMs) {
            stReal.m_s32ConnectTimeoutMs = m_stDefault.m_s32ConnectTimeoutMs;
        }
        if (0 >= stReal.m_s32TotalTimeoutMs) {
            stReal.m_s32TotalTimeoutMs = m_stDefault.m_s32TotalTimeoutMs;
        }

        vecHeaders.emplace_back("Content-Type", "application/json");
        vecHeaders.emplace_back("Accept", "application/json");
        if (false == m_sApiKey.empty()) {
            vecHeaders.emplace_back("Authorization", "Bearer " + m_sApiKey);
        }

        stHttp = m_upHttp->post(m_sEndpoint, buildRequestBody(stReal), vecHeaders,
                                stReal.m_s32ConnectTimeoutMs, stReal.m_s32TotalTimeoutMs);
        stRet.m_s32StatusCode = stHttp.m_s32StatusCode;
        if (false == stHttp.m_bOk) {
            stRet.m_sError = stHttp.m_sError;
            if (false == stHttp.m_sBody.empty()) {
                stRet.m_sError += " | " + stHttp.m_sBody.substr(0, 256);
            }
        } else if (false == parseContent(stHttp.m_sBody, stRet.m_sContent, stRet.m_sFinishReason, stRet.m_sError)) {
            stRet.m_sContent.clear();
        } else {
            stRet.m_bOk = true;
        }
        stRet.m_s32LatencyMs = static_cast<int32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - tpBegin)
                .count());
        if (false == stRet.m_bOk) {
            logMessage(LogLevel::NAWA_LOG_LEVEL_WARN, "[llm] chat failed: %s",
                       stRet.m_sError.c_str());
        }
        return stRet;
    }

private:
    std::string m_sEndpoint;
    std::string m_sApiKey;
    ChatRequest m_stDefault;
    std::unique_ptr<IHttpClient> m_upHttp;
};

}  // namespace

/**
 * @fn createOpenAiChatClient
 * @brief 创建 OpenAI 兼容客户端
 * @param[in] stCfg 配置层 LLM 配置
 * @return 客户端实例
 */
std::unique_ptr<IChatClient> createOpenAiChatClient(const LlmConfig& stCfg) {
    std::unique_ptr<IChatClient> upRet;

    upRet = std::make_unique<OpenAiChatClient>(stCfg);
    return upRet;
}

}  // namespace nawa
// [AI-END]
