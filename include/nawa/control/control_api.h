/**
 * @file control_api.h
 * @brief 调试台 HTTP 接口：统计查询、输入源切换、参数热改
 * @date 2026-12-06
 * @details 路由注册到预览层的同一 HTTP 服务器上，故无需额外端口与防火墙规则
 */
#pragma once

#include <string>

namespace httplib {
class Server;
}  // namespace httplib

namespace nawa {

class CommandQueue;
class MjpegSink;
class PreviewHub;
class RuntimeStats;
class RuntimeTunables;
struct AppConfig;

// 控制面依赖的运行期对象集合（均由 main 持有，保证生命周期长于 HTTP 服务器）
struct ControlContext {
    RuntimeStats* m_pStats = nullptr;
    RuntimeTunables* m_pTunables = nullptr;
    CommandQueue* m_pQueue = nullptr;
    const AppConfig* m_pCfg = nullptr;
    PreviewHub* m_pHub = nullptr;
    MjpegSink* m_pMjpeg = nullptr;
};

/**
 * @fn registerControlRoutes
 * @brief 注册调试台页面与 /api/* 路由
 * @param[in] stServer HTTP 服务器
 * @param[in] stCtx 控制面上下文
 * @return 无
 */
void registerControlRoutes(httplib::Server& stServer, ControlContext& stCtx);

/**
 * @fn getConsoleHtml
 * @brief 获取调试台页面 HTML
 * @return HTML 字符串（静态常量）
 */
const char* getConsoleHtml();

}  // namespace nawa
