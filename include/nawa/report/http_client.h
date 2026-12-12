/**
 * @file http_client.h
 * @brief HTTP 客户端抽象与结果类型（WinHTTP 实现）
 * @date 2026-12-06
 */
// [AI-BEGIN]
#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nawa {

struct HttpResult {
    bool m_bOk = false;
    int32_t m_s32StatusCode = 0;
    std::string m_sError;
    std::string m_sBody;  // 响应体（上限 2MB，超出截断）
};

// 传输抽象：嵌入式构建可替换 WinHTTP 为其他协议栈。
class IHttpClient {
public:
    /**
     * @fn ~IHttpClient
     * @brief 析构函数
     * @return 无
     */
    virtual ~IHttpClient() = default;

    /**
     * @fn post
     * @brief 发送 POST 请求
     * @param[in] sUrl 目标地址
     * @param[in] sBody 请求体
     * @param[in] vecHeaders 请求头列表
     * @param[in] s32ConnectTimeoutMs 连接超时毫秒
     * @param[in] s32TotalTimeoutMs 总超时毫秒
     * @return 请求结果
     */
    virtual HttpResult post(
        const std::string& sUrl, const std::string& sBody,
        const std::vector<std::pair<std::string, std::string>>& vecHeaders,
        int32_t s32ConnectTimeoutMs, int32_t s32TotalTimeoutMs) = 0;
};

/**
 * @fn createWinHttpClient
 * @brief 创建 Windows WinHTTP 客户端（无第三方依赖）
 * @param[in] sProxy 代理地址（如 http://127.0.0.1:7897）；空表示直连
 * @return 客户端实例
 */
std::unique_ptr<IHttpClient> createWinHttpClient(const std::string& sProxy = std::string());

}  // namespace nawa
// [AI-END]
