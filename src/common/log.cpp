// [AI-BEGIN]
#include "nawa/common/log.h"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <mutex>

namespace nawa {
namespace {

std::mutex g_muLog;
LogLevel g_enLevel = LogLevel::NAWA_LOG_LEVEL_INFO;

/**
 * @fn levelName
 * @brief 获取日志级别名称
 * @param[in] enLevel 日志级别
 * @return 级别名称
 */
const char* levelName(LogLevel enLevel) {
    const char* pName = "?";

    switch (enLevel) {
        case LogLevel::NAWA_LOG_LEVEL_DEBUG:
            pName = "DEBUG";
            break;
        case LogLevel::NAWA_LOG_LEVEL_INFO:
            pName = "INFO";
            break;
        case LogLevel::NAWA_LOG_LEVEL_WARN:
            pName = "WARN";
            break;
        case LogLevel::NAWA_LOG_LEVEL_ERROR:
            pName = "ERROR";
            break;
        default:
            pName = "?";
            break;
    }
    return pName;
}

}  // namespace

/**
 * @fn setLogLevel
 * @brief 设置全局日志级别
 * @param[in] enLevel 日志级别
 * @return 无
 */
void setLogLevel(LogLevel enLevel) {
    g_enLevel = enLevel;
    return;
}

/**
 * @fn getLogLevel
 * @brief 获取当前全局日志级别
 * @return 日志级别
 */
LogLevel getLogLevel() { return g_enLevel; }

/**
 * @fn logMessage
 * @brief 按级别输出一条格式化日志
 * @param[in] enLevel 日志级别
 * @param[in] pFmt printf 风格格式串
 * @return 无
 */
void logMessage(LogLevel enLevel, const char* pFmt, ...) {
    char achBody[2048] = {0};
    char achTime[32] = {0};
    va_list stArgs;
    std::chrono::system_clock::time_point tpNow;
    std::chrono::milliseconds msPart;
    std::time_t tSeconds = 0;
    struct tm stTm = {0};

    do {
        if (static_cast<int>(enLevel) < static_cast<int>(g_enLevel)) {
            break;
        }

        tpNow = std::chrono::system_clock::now();
        msPart = std::chrono::duration_cast<std::chrono::milliseconds>(tpNow.time_since_epoch()) % 1000;
        tSeconds = std::chrono::system_clock::to_time_t(tpNow);
        localtime_s(&stTm, &tSeconds);
        std::snprintf(achTime, sizeof(achTime), "%02d:%02d:%02d.%03d", stTm.tm_hour, stTm.tm_min,
                      stTm.tm_sec, static_cast<int>(msPart.count()));

        va_start(stArgs, pFmt);
        vsnprintf(achBody, sizeof(achBody), pFmt, stArgs);
        va_end(stArgs);

        {
            std::lock_guard<std::mutex> stLock(g_muLog);
            std::printf("%s [%s] %s\n", achTime, levelName(enLevel), achBody);
            std::fflush(stdout);
        }
    } while (0);
    return;
}

}  // namespace nawa
// [AI-END]
