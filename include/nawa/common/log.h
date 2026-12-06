/**
 * @file log.h
 * @brief 统一日志出口：控制台 + 可选文件落盘 + 内存环形缓冲（供网页实时刷新）
 * @date 2026-11-28
 * @history 2026-12-06 增加文件落盘与环形缓冲，供调试台日志面板读取
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nawa {

enum class LogLevel {
    NAWA_LOG_LEVEL_DEBUG = 0,
    NAWA_LOG_LEVEL_INFO = 1,
    NAWA_LOG_LEVEL_WARN = 2,
    NAWA_LOG_LEVEL_ERROR = 3
};

// 一条已格式化的日志（环形缓冲中的元素）
struct LogEntry {
    uint64_t m_u64Seq = 0;
    int64_t m_s64TsMs = 0;
    LogLevel m_enLevel = LogLevel::NAWA_LOG_LEVEL_INFO;
    std::string m_sText;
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
 * @fn getLogLevelName
 * @brief 获取日志级别名称（大写）
 * @param[in] enLevel 日志级别
 * @return 级别名称
 */
const char* getLogLevelName(LogLevel enLevel);

/**
 * @fn logMessage
 * @brief 按级别输出一条格式化日志
 * @param[in] enLevel 日志级别
 * @param[in] pFmt printf 风格格式串
 * @return 无
 */
void logMessage(LogLevel enLevel, const char* pFmt, ...);

/**
 * @fn enableLogFile
 * @brief 开启文件落盘，文件名为 "<dir>/<prefix>_YYYYMMDD_HHMMSS.log"
 * @param[in] sDir 目录（不存在时自动创建）
 * @param[in] sPrefix 文件名前缀
 * @param[out] sOutPath 实际创建的文件路径
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool enableLogFile(const std::string& sDir, const std::string& sPrefix, std::string& sOutPath,
                   std::string& sErr);

/**
 * @fn closeLogFile
 * @brief 关闭文件落盘
 * @return 无
 */
void closeLogFile();

/**
 * @fn getLogFilePath
 * @brief 获取当前日志文件路径
 * @return 路径（未开启时为空）
 */
std::string getLogFilePath();

/**
 * @fn getLogDir
 * @brief 获取日志目录
 * @return 目录（未开启时为空）
 */
std::string getLogDir();

/**
 * @fn getLogEntries
 * @brief 读取序号大于 u64SinceSeq 的日志，按时间升序
 * @param[in] u64SinceSeq 已读到的最大序号
 * @param[in] szMax 最多返回条数
 * @param[out] vecOut 输出条目
 * @param[out] u64LastSeq 缓冲区中最新序号
 * @return 无
 */
void getLogEntries(uint64_t u64SinceSeq, size_t szMax, std::vector<LogEntry>& vecOut,
                   uint64_t& u64LastSeq);

/**
 * @fn getLogSeq
 * @brief 获取已写入日志的最大序号
 * @return 序号
 */
uint64_t getLogSeq();

}  // namespace nawa

#define NAWA_LOGI(...) ::nawa::logMessage(::nawa::LogLevel::NAWA_LOG_LEVEL_INFO, __VA_ARGS__)
#define NAWA_LOGW(...) ::nawa::logMessage(::nawa::LogLevel::NAWA_LOG_LEVEL_WARN, __VA_ARGS__)
#define NAWA_LOGE(...) ::nawa::logMessage(::nawa::LogLevel::NAWA_LOG_LEVEL_ERROR, __VA_ARGS__)
#define NAWA_LOGD(...) ::nawa::logMessage(::nawa::LogLevel::NAWA_LOG_LEVEL_DEBUG, __VA_ARGS__)
// [AI-END]
