// [AI-BEGIN]
#pragma once

namespace nawa {

enum class LogLevel {
    NAWA_LOG_LEVEL_DEBUG = 0,
    NAWA_LOG_LEVEL_INFO = 1,
    NAWA_LOG_LEVEL_WARN = 2,
    NAWA_LOG_LEVEL_ERROR = 3
};

/**
 * @fn setLogLevel
 * @brief 设置全局日志级别
 * @param[in] enLevel 日志级别
 * @return 无
 */
void setLogLevel(LogLevel enLevel);

/**
 * @fn getLogLevel
 * @brief 获取当前全局日志级别
 * @return 日志级别
 */
LogLevel getLogLevel();

/**
 * @fn logMessage
 * @brief 按级别输出一条格式化日志
 * @param[in] enLevel 日志级别
 * @param[in] pFmt printf 风格格式串
 * @return 无
 */
void logMessage(LogLevel enLevel, const char* pFmt, ...);

}  // namespace nawa

#define NAWA_LOGI(...) ::nawa::logMessage(::nawa::LogLevel::NAWA_LOG_LEVEL_INFO, __VA_ARGS__)
#define NAWA_LOGW(...) ::nawa::logMessage(::nawa::LogLevel::NAWA_LOG_LEVEL_WARN, __VA_ARGS__)
#define NAWA_LOGE(...) ::nawa::logMessage(::nawa::LogLevel::NAWA_LOG_LEVEL_ERROR, __VA_ARGS__)
#define NAWA_LOGD(...) ::nawa::logMessage(::nawa::LogLevel::NAWA_LOG_LEVEL_DEBUG, __VA_ARGS__)
// [AI-END]
