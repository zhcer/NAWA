/**
 * @file winhttp_client.cpp
 * @brief WinHTTP 同步 POST 实现
 * @date 2026-12-06
 */
// [AI-BEGIN]
#include "nawa/report/http_client.h"

#include <windows.h>
#include <winhttp.h>

#include <string>

#include "nawa/common/log.h"

namespace nawa {
namespace {

/// 响应体读取上限，防止异常大包打爆内存
constexpr size_t kMaxBodyBytes = 2U * 1024U * 1024U;

/**
 * @fn widen
 * @brief UTF-8 转宽字符串
 * @param[in] sText 输入字符串
 * @return 宽字符串
 */
std::wstring widen(const std::string& sText) {
    std::wstring wsRet;
    int32_t s32Len = 0;

    if (true == sText.empty()) {
        return wsRet;
    }
    s32Len = MultiByteToWideChar(CP_UTF8, 0, sText.c_str(), static_cast<int>(sText.size()),
                                 nullptr, 0);
    wsRet.resize(static_cast<size_t>(s32Len));
    MultiByteToWideChar(CP_UTF8, 0, sText.c_str(), static_cast<int>(sText.size()),
                        wsRet.data(), s32Len);
    return wsRet;
}

class WinHttpClient : public IHttpClient {
public:
    /**
     * @fn WinHttpClient
     * @brief 构造
     * @param[in] sProxy 代理地址；空表示直连
     * @return 无
     */
    explicit WinHttpClient(const std::string& sProxy) { m_wsProxy = widen(sProxy); }

    /**
     * @fn post
     * @brief 发送 POST 请求并等待响应
     * @param[in] sUrl 目标地址
     * @param[in] sBody 请求体
     * @param[in] vecHeaders 请求头列表
     * @param[in] s32ConnectTimeoutMs 连接超时毫秒
     * @param[in] s32TotalTimeoutMs 总超时毫秒
     * @return 请求结果
     */
    HttpResult post(const std::string& sUrl, const std::string& sBody,
                    const std::vector<std::pair<std::string, std::string>>& vecHeaders,
                    int32_t s32ConnectTimeoutMs, int32_t s32TotalTimeoutMs) override {
        HttpResult stResult;
        std::wstring wsUrl;
        std::wstring wsPath;
        std::wstring wsHeaderLine;
        URL_COMPONENTS stUrlComp = {0};
        wchar_t awchHost[256] = {0};
        wchar_t awchPath[2048] = {0};
        wchar_t awchExtra[1024] = {0};
        int32_t s32ConnectMs = 0;
        int32_t s32TotalMs = 0;
        DWORD u32Flags = 0;
        DWORD u32Code = 0;
        DWORD u32Len = 0;
        DWORD u32Avail = 0;
        DWORD u32Read = 0;
        std::string sSink;
        HINTERNET hSession = nullptr;
        HINTERNET hConn = nullptr;
        HINTERNET hReq = nullptr;

        do {
            wsUrl = widen(sUrl);
            stUrlComp.dwStructSize = sizeof(stUrlComp);
            stUrlComp.lpszHostName = awchHost;
            stUrlComp.dwHostNameLength = 256;
            stUrlComp.lpszUrlPath = awchPath;
            stUrlComp.dwUrlPathLength = 2048;
            stUrlComp.lpszExtraInfo = awchExtra;
            stUrlComp.dwExtraInfoLength = 1024;
            if (FALSE == WinHttpCrackUrl(wsUrl.c_str(), static_cast<DWORD>(wsUrl.size()), 0,
                                         &stUrlComp)) {
                stResult.m_sError = "invalid url";
                break;
            }
            wsPath = awchPath;
            if (0 < stUrlComp.dwExtraInfoLength) {
                wsPath += awchExtra;
            }

            s32ConnectMs = (0 < s32ConnectTimeoutMs) ? s32ConnectTimeoutMs : 500;
            s32TotalMs = (0 < s32TotalTimeoutMs) ? s32TotalTimeoutMs : 2000;

            hSession = WinHttpOpen(L"nawa/0.1",
                                   m_wsProxy.empty() ? WINHTTP_ACCESS_TYPE_DEFAULT_PROXY
                                                     : WINHTTP_ACCESS_TYPE_NAMED_PROXY,
                                   m_wsProxy.empty() ? WINHTTP_NO_PROXY_NAME : m_wsProxy.c_str(),
                                   WINHTTP_NO_PROXY_BYPASS, 0);
            if (nullptr == hSession) {
                stResult.m_sError = "WinHttpOpen failed";
                break;
            }
            WinHttpSetTimeouts(hSession, s32ConnectMs, s32ConnectMs, s32TotalMs, s32TotalMs);

            hConn = WinHttpConnect(hSession, awchHost, stUrlComp.nPort, 0);
            if (nullptr == hConn) {
                stResult.m_sError = "connect failed: " + std::to_string(GetLastError());
                break;
            }

            u32Flags = (INTERNET_SCHEME_HTTPS == stUrlComp.nScheme) ? WINHTTP_FLAG_SECURE : 0;
            hReq = WinHttpOpenRequest(hConn, L"POST", wsPath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES, u32Flags);
            if (nullptr == hReq) {
                stResult.m_sError = "open request failed: " + std::to_string(GetLastError());
                break;
            }
            for (const auto& stHeader : vecHeaders) {
                wsHeaderLine = widen(stHeader.first + ": " + stHeader.second);
                WinHttpAddRequestHeaders(hReq, wsHeaderLine.c_str(), static_cast<DWORD>(-1),
                                         WINHTTP_ADDREQ_FLAG_ADD);
            }

            if (FALSE == WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                            const_cast<char*>(sBody.data()),
                                            static_cast<DWORD>(sBody.size()),
                                            static_cast<DWORD>(sBody.size()), 0)) {
                stResult.m_sError = "send failed: " + std::to_string(GetLastError());
                break;
            }
            if (FALSE == WinHttpReceiveResponse(hReq, nullptr)) {
                stResult.m_sError = "receive failed: " + std::to_string(GetLastError());
                break;
            }

            u32Code = 0;
            u32Len = sizeof(u32Code);
            if (FALSE != WinHttpQueryHeaders(hReq,
                                            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                            WINHTTP_HEADER_NAME_BY_INDEX, &u32Code, &u32Len,
                                            WINHTTP_NO_HEADER_INDEX)) {
                stResult.m_s32StatusCode = static_cast<int32_t>(u32Code);
                stResult.m_bOk = (200 <= u32Code) && (300 > u32Code);
                if (false == stResult.m_bOk) {
                    stResult.m_sError = "http status " + std::to_string(u32Code);
                }
            }

            // 读空响应体，保证连接可正常关闭
            u32Avail = 0;
            while (FALSE != WinHttpQueryDataAvailable(hReq, &u32Avail) && 0 < u32Avail) {
                sSink.assign(u32Avail, '\0');
                if (FALSE == WinHttpReadData(hReq, sSink.data(), u32Avail, &u32Read) ||
                    0 == u32Read) {
                    break;
                }
                if (stResult.m_sBody.size() < kMaxBodyBytes) {
                    stResult.m_sBody.append(sSink.data(), u32Read);
                }
            }
        } while (0);

        if (nullptr != hReq) {
            WinHttpCloseHandle(hReq);
        }
        if (nullptr != hConn) {
            WinHttpCloseHandle(hConn);
        }
        if (nullptr != hSession) {
            WinHttpCloseHandle(hSession);
        }
        return stResult;
    }

private:
    std::wstring m_wsProxy;
};

}  // namespace

/**
 * @fn createWinHttpClient
 * @brief 创建 Windows WinHTTP 客户端
 * @param[in] sProxy 代理地址；空表示直连
 * @return 客户端实例
 */
std::unique_ptr<IHttpClient> createWinHttpClient(const std::string& sProxy) {
    std::unique_ptr<IHttpClient> upRet;

    upRet = std::make_unique<WinHttpClient>(sProxy);
    return upRet;
}

}  // namespace nawa
// [AI-END]
