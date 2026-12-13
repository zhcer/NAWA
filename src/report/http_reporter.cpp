/**
 * @file http_reporter.cpp
 * @brief 异步批量 HTTP 上报：队列、重试退避与兜底文件
 * @date 2026-12-06
 * @details 退出期 flush 只尝试一次，避免服务端不可达时拖慢退出
 */
// [AI-BEGIN]
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "nawa/common/log.h"
#include "nawa/common/thread_name.h"
#include "nawa/config/config.h"
#include "nawa/report/http_client.h"
#include "nawa/report/reporter.h"
#include "nawa/result/envelope.h"

namespace nawa {
namespace {

/**
 * @fn buildHeaders
 * @brief 构造 HTTP 请求头
 * @param[in] stCfg HTTP 上报配置
 * @param[in] u64Seq 报文序号
 * @return 请求头列表
 */
std::vector<std::pair<std::string, std::string>> buildHeaders(const HttpReportConfig& stCfg,
                                                             uint64_t u64Seq) {
    std::vector<std::pair<std::string, std::string>> vecHeaders;

    vecHeaders.emplace_back("Content-Type", "application/json");
    vecHeaders.emplace_back("X-Nawa-Schema", "nawa.result/1");
    vecHeaders.emplace_back("X-Nawa-Seq", std::to_string(u64Seq));
    if (false == stCfg.m_sAuthBearer.empty()) {
        vecHeaders.emplace_back("Authorization", "Bearer " + stCfg.m_sAuthBearer);
    }
    return vecHeaders;
}

/**
 * @fn buildBody
 * @brief 构造批量上报报文
 * @param[in] vecBatch 报文列表
 * @return JSON 请求体
 */
std::string buildBody(const std::vector<ResultEnvelope>& vecBatch) {
    std::string sBody;

    if (1 == vecBatch.size()) {
        return envelopeToJson(vecBatch[0]);
    }
    sBody = "{\"schema\":\"nawa.batch/1\",\"items\":[";
    for (size_t szIdx = 0; szIdx < vecBatch.size(); ++szIdx) {
        if (0 != szIdx) {
            sBody += ',';
        }
        sBody += envelopeToJson(vecBatch[szIdx]);
    }
    sBody += "]}";
    return sBody;
}

class HttpReporter : public IReporter {
public:
    /**
     * @fn HttpReporter
     * @brief 构造 HTTP 上报器并启动工作线程
     * @param[in] stCfg HTTP 上报配置
     * @param[in] upClient HTTP 客户端
     * @return 无
     */
    HttpReporter(const HttpReportConfig& stCfg, std::unique_ptr<IHttpClient> upClient)
        : m_stCfg(stCfg), m_upClient(std::move(upClient)) {
        if (1 > m_stCfg.m_s32BatchMax) {
            m_stCfg.m_s32BatchMax = 1;
        }
        if (1 > m_stCfg.m_s32QueueCapacity) {
            m_stCfg.m_s32QueueCapacity = 64;
        }
        if (1 > m_stCfg.m_s32FlushIntervalMs) {
            m_stCfg.m_s32FlushIntervalMs = 100;
        }
        m_thWorker = std::thread([this] { loop(); });
        return;
    }

    /**
     * @fn ~HttpReporter
     * @brief 析构函数，停止工作线程
     * @return 无
     */
    ~HttpReporter() override {
        {
            std::lock_guard<std::mutex> stLock(m_mu);
            m_bStop = true;
        }
        m_cvQueue.notify_all();
        m_cvSpace.notify_all();
        if (true == m_thWorker.joinable()) {
            m_thWorker.join();
        }
        return;
    }

    /**
     * @fn report
     * @brief 入队一条结果报文
     * @param[in] stEnv 结果报文
     * @return 无
     */
    void report(const ResultEnvelope& stEnv) override {
        std::unique_lock<std::mutex> stLock(m_mu);

        do {
            if (static_cast<int32_t>(m_dqQueue.size()) >= m_stCfg.m_s32QueueCapacity) {
                if ("block" == m_stCfg.m_sDropPolicy) {
                    m_cvSpace.wait(stLock, [this] {
                        return m_bStop || (static_cast<int32_t>(m_dqQueue.size()) <
                                           m_stCfg.m_s32QueueCapacity);
                    });
                } else {
                    m_dqQueue.pop_front();
                    m_u64Dropped.fetch_add(1);
                }
            }
            if (true == m_bStop) {
                break;
            }
            m_dqQueue.push_back(stEnv);
            m_u64Enqueued.fetch_add(1);
            m_cvQueue.notify_one();
        } while (0);
        return;
    }

    /**
     * @fn flush
     * @brief 等待队列清空且当前批次发送完成
     * @return 无
     */
    void flush() override {
        std::unique_lock<std::mutex> stLock(m_mu);

        m_bFlushing.store(true);
        m_cvQueue.notify_all();
        m_cvIdle.wait_for(stLock, std::chrono::seconds(2),
                          [this] { return m_dqQueue.empty() && (false == m_bSending); });
        stLock.unlock();
        m_bFlushing.store(false);
        return;
    }

    /**
     * @fn getName
     * @brief 获取上报器名称
     * @return 名称
     */
    std::string getName() const override { return "http"; }

private:
    /**
     * @fn loop
     * @brief 工作线程主循环：聚合批次并发送
     * @return 无
     */
    void loop() {
        std::unique_lock<std::mutex> stLock(m_mu);
        std::vector<ResultEnvelope> vecBatch;

        setCurrentThreadName("nawa-report");
        while (false == m_bStop) {
            if (true == m_dqQueue.empty()) {
                m_cvQueue.wait(stLock, [this] { return m_bStop || (false == m_dqQueue.empty()); });
            }
            if (true == m_bStop && true == m_dqQueue.empty()) {
                break;
            }

            // 批次未满时短暂等待，兼顾吞吐与时延
            if (static_cast<int32_t>(m_dqQueue.size()) < m_stCfg.m_s32BatchMax) {
                m_cvQueue.wait_for(stLock, std::chrono::milliseconds(m_stCfg.m_s32FlushIntervalMs),
                                   [this] {
                                       return m_bStop || (static_cast<int32_t>(m_dqQueue.size()) >=
                                                          m_stCfg.m_s32BatchMax);
                                   });
            }

            vecBatch.clear();
            while (false == m_dqQueue.empty() &&
                   static_cast<int32_t>(vecBatch.size()) < m_stCfg.m_s32BatchMax) {
                vecBatch.push_back(std::move(m_dqQueue.front()));
                m_dqQueue.pop_front();
            }
            m_cvSpace.notify_all();
            m_bSending = true;
            stLock.unlock();

            sendBatch(vecBatch);

            stLock.lock();
            m_bSending = false;
            m_cvIdle.notify_all();
        }
        return;
    }

    /**
     * @fn sendBatch
     * @brief 发送一个批次（含指数退避重试）
     * @param[in] vecBatch 报文批次
     * @return 无
     */
    void sendBatch(const std::vector<ResultEnvelope>& vecBatch) {
        std::string sBody;
        std::vector<std::pair<std::string, std::string>> vecHeaders;
        HttpResult stResult;
        uint64_t u64Seq = 0;
        uint64_t u64Failed = 0;
        int32_t s32Attempts = 0;
        int32_t s32Attempt = 0;
        int32_t s32BackoffMs = 0;

        do {
            if (true == vecBatch.empty()) {
                break;
            }
            sBody = buildBody(vecBatch);
            u64Seq = m_u64Seq.fetch_add(1) + 1;
            vecHeaders = buildHeaders(m_stCfg, u64Seq);
            s32Attempts = (0 < m_stCfg.m_s32MaxRetries) ? (m_stCfg.m_s32MaxRetries + 1) : 1;
            // 退出前的收尾 flush 不再重试：服务端已不可达时重试只会拖慢进程退出
            if (true == m_bFlushing.load()) {
                s32Attempts = 1;
            }

            for (s32Attempt = 0; s32Attempt < s32Attempts; ++s32Attempt) {
                stResult = m_upClient->post(m_stCfg.m_sUrl, sBody, vecHeaders,
                                            m_stCfg.m_s32ConnectTimeoutMs,
                                            m_stCfg.m_s32TotalTimeoutMs);
                if (true == stResult.m_bOk) {
                    break;
                }
                // 4xx 属于调用方问题，重试无意义
                if (400 <= stResult.m_s32StatusCode && 500 > stResult.m_s32StatusCode) {
                    break;
                }
                if ((s32Attempt + 1) < s32Attempts) {
                    s32BackoffMs = (0 < m_stCfg.m_s32RetryBackoffMs) ? m_stCfg.m_s32RetryBackoffMs : 200;
                    std::this_thread::sleep_for(
                        std::chrono::milliseconds(s32BackoffMs * (1 << s32Attempt)));
                }
            }

            if (true == stResult.m_bOk) {
                m_u64Sent.fetch_add(1);
                break;
            }

            m_u64Failed.fetch_add(1);
            u64Failed = m_u64Failed.load();
            // 服务端未启动时会持续失败，这里只在首次与每 100 次记录，避免刷屏
            if (1 == u64Failed || 0 == (u64Failed % 100)) {
                NAWA_LOGW("http report failed (%s, status=%d, items=%zu, total_failed=%llu)",
                          stResult.m_sError.c_str(), stResult.m_s32StatusCode, vecBatch.size(),
                          static_cast<unsigned long long>(u64Failed));
            }
            appendFallback(vecBatch);
        } while (0);
        return;
    }

    /**
     * @fn appendFallback
     * @brief 失败兜底：追加写入本地 JSONL 文件
     * @param[in] vecBatch 报文批次
     * @return 无
     */
    void appendFallback(const std::vector<ResultEnvelope>& vecBatch) {
        std::FILE* pFile = nullptr;
        std::string sLine;

        do {
            if (true == m_stCfg.m_sFallbackFile.empty()) {
                break;
            }
            pFile = std::fopen(m_stCfg.m_sFallbackFile.c_str(), "ab");
            if (nullptr == pFile) {
                break;
            }
            for (const auto& stEnv : vecBatch) {
                sLine = envelopeToJson(stEnv) + "\n";
                std::fwrite(sLine.data(), 1, sLine.size(), pFile);
            }
        } while (0);

        if (nullptr != pFile) {
            std::fclose(pFile);
        }
        return;
    }

    HttpReportConfig m_stCfg;
    std::unique_ptr<IHttpClient> m_upClient;
    std::mutex m_mu;
    std::condition_variable m_cvQueue;
    std::condition_variable m_cvSpace;
    std::condition_variable m_cvIdle;
    std::deque<ResultEnvelope> m_dqQueue;
    bool m_bStop = false;
    bool m_bSending = false;
    std::atomic<bool> m_bFlushing{false};
    std::thread m_thWorker;
    std::atomic<uint64_t> m_u64Seq{0};
    std::atomic<uint64_t> m_u64Enqueued{0};
    std::atomic<uint64_t> m_u64Sent{0};
    std::atomic<uint64_t> m_u64Failed{0};
    std::atomic<uint64_t> m_u64Dropped{0};
};

}  // namespace

/**
 * @fn createHttpReporter
 * @brief 创建 HTTP 上报器
 * @param[in] stCfg HTTP 上报配置
 * @return 上报器实例
 */
std::unique_ptr<IReporter> createHttpReporter(const HttpReportConfig& stCfg) {
    std::unique_ptr<IReporter> upRet;

    upRet = std::make_unique<HttpReporter>(stCfg, createWinHttpClient(std::string()));
    return upRet;
}

}  // namespace nawa
// [AI-END]
