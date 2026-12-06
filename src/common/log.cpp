/**
 * @file log.cpp
 * @brief 日志实现：格式化、控制台输出、文件落盘与内存环形缓冲
 * @date 2026-11-28
 * @history 2026-12-06 增加文件落盘与环形缓冲
 */
#include "nawa/common/log.h"

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <deque>
#include <filesystem>
#include <mutex>

namespace nawa {
namespace {

constexpr size_t kBufferCapacity = 4000;

std::mutex g_muLog;
LogLevel g_enLevel = LogLevel::NAWA_LOG_LEVEL_INFO;
std::deque<LogEntry> g_dequeLogs;
uint64_t g_u64Seq = 0;
std::FILE* g_pLogFile = nullptr;
std::string g_sLogPath;
std::string g_sLogDir;

/**
 * @fn formatTimestamp
 * @brief 生成 "HH:MM:SS.mmm" 时间戳
 * @param[in] tpNow 时间点
 * @param[out] achOut 输出缓冲
 * @param[in] szLen 缓冲长度
 * @return 无
 */
void formatTimestamp(std::chrono::system_clock::time_point tpNow, char* achOut, size_t szLen) {
    std::chrono::milliseconds msPart;
    std::time_t tSeconds = 0;
    struct tm stTm = {0};

    msPart = std::chrono::duration_cast<std::chrono::milliseconds>(tpNow.time_since_epoch()) % 1000;
    tSeconds = std::chrono::system_clock::to_time_t(tpNow);
    localtime_s(&stTm, &tSeconds);
    std::snprintf(achOut, szLen, "%02d:%02d:%02d.%03d", stTm.tm_hour, stTm.tm_min, stTm.tm_sec,
                  static_cast<int>(msPart.count()));
    return;
}

/**
 * @fn formatFileStamp
 * @brief 生成 "YYYYMMDD_HHMMSS" 文件时间戳
 * @return 时间串
 */
std::string formatFileStamp() {
    std::time_t tSeconds = 0;
    struct tm stTm = {0};
    char achOut[32] = {0};
    std::string sRet;

    tSeconds = std::time(nullptr);
    localtime_s(&stTm, &tSeconds);
    std::snprintf(achOut, sizeof(achOut), "%04d%02d%02d_%02d%02d%02d", stTm.tm_year + 1900,
                  stTm.tm_mon + 1, stTm.tm_mday, stTm.tm_hour, stTm.tm_min, stTm.tm_sec);
    sRet = achOut;
    return sRet;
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
 * @fn getLogLevelName
 * @brief 获取日志级别名称（大写）
 * @param[in] enLevel 日志级别
 * @return 级别名称
 */
const char* getLogLevelName(LogLevel enLevel) {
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
    std::string sLine;
    LogEntry stEntry;
    size_t szDrop = 0;

    do {
        if (static_cast<int>(enLevel) < static_cast<int>(g_enLevel)) {
            break;
        }

        tpNow = std::chrono::system_clock::now();
        formatTimestamp(tpNow, achTime, sizeof(achTime));

        va_start(stArgs, pFmt);
        vsnprintf(achBody, sizeof(achBody), pFmt, stArgs);
        va_end(stArgs);

        sLine = std::string(achTime) + " [" + getLogLevelName(enLevel) + "] " + achBody;
        stEntry.m_s64TsMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                tpNow.time_since_epoch())
                                .count();
        stEntry.m_enLevel = enLevel;
        stEntry.m_sText = sLine;

        {
            std::lock_guard<std::mutex> stLock(g_muLog);
            std::printf("%s\n", sLine.c_str());
            std::fflush(stdout);
            if (nullptr != g_pLogFile) {
                std::fprintf(g_pLogFile, "%s\n", sLine.c_str());
                std::fflush(g_pLogFile);
            }
            stEntry.m_u64Seq = ++g_u64Seq;
            g_dequeLogs.push_back(std::move(stEntry));
            szDrop = (g_dequeLogs.size() > kBufferCapacity) ? (g_dequeLogs.size() - kBufferCapacity) : 0;
            while (0 < szDrop) {
                g_dequeLogs.pop_front();
                --szDrop;
            }
        }
    } while (0);
    return;
}

/**
 * @fn enableLogFile
 * @brief 开启文件落盘
 * @param[in] sDir 目录（不存在时自动创建）
 * @param[in] sPrefix 文件名前缀
 * @param[out] sOutPath 实际创建的文件路径
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool enableLogFile(const std::string& sDir, const std::string& sPrefix, std::string& sOutPath,
                   std::string& sErr) {
    bool bRet = false;
    std::filesystem::path pathDir;
    std::filesystem::path pathFile;
    std::error_code stEc;

    do {
        if (true == sDir.empty()) {
            sErr = "log file dir is empty";
            break;
        }
        pathDir = std::filesystem::u8path(sDir);
        std::filesystem::create_directories(pathDir, stEc);
        pathFile = pathDir / ((true == sPrefix.empty() ? std::string("nawa") : sPrefix) + "_" +
                              formatFileStamp() + ".log");
        {
            std::lock_guard<std::mutex> stLock(g_muLog);
            if (nullptr != g_pLogFile) {
                std::fclose(g_pLogFile);
                g_pLogFile = nullptr;
            }
            g_pLogFile = std::fopen(pathFile.u8string().c_str(), "ab");
            if (nullptr == g_pLogFile) {
                sErr = "cannot open log file: " + pathFile.u8string();
                break;
            }
            g_sLogPath = pathFile.u8string();
            g_sLogDir = pathDir.u8string();
        }
        sOutPath = pathFile.u8string();
        bRet = true;
    } while (0);

    return bRet;
}

/**
 * @fn closeLogFile
 * @brief 关闭文件落盘
 * @return 无
 */
void closeLogFile() {
    std::lock_guard<std::mutex> stLock(g_muLog);

    if (nullptr != g_pLogFile) {
        std::fclose(g_pLogFile);
        g_pLogFile = nullptr;
    }
    return;
}

/**
 * @fn getLogFilePath
 * @brief 获取当前日志文件路径
 * @return 路径（未开启时为空）
 */
std::string getLogFilePath() {
    std::string sRet;

    {
        std::lock_guard<std::mutex> stLock(g_muLog);
        sRet = g_sLogPath;
    }
    return sRet;
}

/**
 * @fn getLogDir
 * @brief 获取日志目录
 * @return 目录（未开启时为空）
 */
std::string getLogDir() {
    std::string sRet;

    {
        std::lock_guard<std::mutex> stLock(g_muLog);
        sRet = g_sLogDir;
    }
    return sRet;
}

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
                   uint64_t& u64LastSeq) {
    std::lock_guard<std::mutex> stLock(g_muLog);
    size_t szStart = g_dequeLogs.size();
    bool bFound = false;

    vecOut.clear();
    u64LastSeq = g_u64Seq;
    for (size_t szIdx = 0; szIdx < g_dequeLogs.size(); ++szIdx) {
        if (g_dequeLogs[szIdx].m_u64Seq > u64SinceSeq) {
            szStart = szIdx;
            bFound = true;
            break;
        }
    }
    // 没有更新的日志时必须返回空集合，否则调用方会拿到整段缓冲并重复渲染
    if (true == bFound) {
        for (size_t szIdx = szStart; szIdx < g_dequeLogs.size(); ++szIdx) {
            if (vecOut.size() >= szMax) {
                break;
            }
            vecOut.push_back(g_dequeLogs[szIdx]);
        }
    }
    return;
}

/**
 * @fn getLogSeq
 * @brief 获取已写入日志的最大序号
 * @return 序号
 */
uint64_t getLogSeq() {
    uint64_t u64Ret = 0;

    {
        std::lock_guard<std::mutex> stLock(g_muLog);
        u64Ret = g_u64Seq;
    }
    return u64Ret;
}

}  // namespace nawa
// [AI-END]
