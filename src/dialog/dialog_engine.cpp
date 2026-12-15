/**
 * @file dialog_engine.cpp
 * @brief 对话回合执行器实现
 * @date 2026-12-13
 * @details 单线程串行：历史在对话线程内独占，无需加锁；LLM 与 TTS 均在此线程阻塞
 */
// [AI-BEGIN]
#include "nawa/dialog/dialog_engine.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "nawa/common/log.h"
#include "nawa/common/thread_name.h"
#include "nawa/dialog/context_builder.h"
#include "nawa/dialog/illm_client.h"
#include "nawa/dialog/intent_validator.h"
#include "nawa/dialog/itts.h"
#include "nawa/dialog/prompt_builder.h"

namespace nawa {
namespace {

/**
 * @struct TurnJob
 * @brief 待执行的回合
 */
struct TurnJob {
    PersonSnapshot m_stSnap;
    int64_t m_s64NowMs = 0;
    std::string m_sUserText;
};

/**
 * @class DialogEngineImpl
 * @brief 对话执行器实现
 */
class DialogEngineImpl final : public IDialogEngine {
public:
    /**
     * @fn DialogEngineImpl
     * @brief 构造
     * @param[in] stCfg 交互层配置
     * @return 无
     */
    explicit DialogEngineImpl(const InteractionConfig& stCfg) : m_stCfg(stCfg) {}

    /**
     * @fn ~DialogEngineImpl
     * @brief 析构时保证线程已退出
     * @return 无
     */
    ~DialogEngineImpl() override { stop(); }

    /**
     * @fn start
     * @brief 初始化模型与线程
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool start(std::string& sErr) override {
        bool bRet = false;

        do {
            std::lock_guard<std::mutex> stLock(m_muLife);
            if (true == m_bRunning) {
                bRet = true;
                break;
            }
            m_upLlm = createOpenAiChatClient(m_stCfg.m_stLlm);
            if (nullptr == m_upLlm.get()) {
                sErr = "create llm client failed";
                break;
            }
            m_stValidatorCfg.m_s32MaxPlanSteps = m_stCfg.m_stDialog.m_s32MaxPlanSteps;
            m_stValidatorCfg.m_f32MinConfidence = m_stCfg.m_stDialog.m_f32MinConfidence;
            m_stValidatorCfg.m_szReplyMaxChars =
                static_cast<size_t>(std::max(16, m_stCfg.m_stDialog.m_s32ReplyMaxChars));
            m_stTurnCfg.m_s32BudgetTokens = m_stCfg.m_stDialog.m_s32StateBudgetTokens;
            m_bStop = false;
            m_bRunning = true;
            m_upWorker = std::make_unique<std::thread>(&DialogEngineImpl::workerLoop, this);
            bRet = true;
        } while (0);

        return bRet;
    }

    /**
     * @fn stop
     * @brief 停止对话线程
     * @return 无
     */
    void stop() override {
        std::unique_ptr<std::thread> upWorker;

        {
            std::lock_guard<std::mutex> stLock(m_muLife);
            if (true == m_bRunning) {
                m_bStop = true;
                upWorker = std::move(m_upWorker);
                m_bRunning = false;
            }
        }
        if (nullptr != upWorker.get()) {
            m_cvJob.notify_all();
            if (true == upWorker->joinable()) {
                upWorker->join();
            }
        }
        return;
    }

    /**
     * @fn submit
     * @brief 提交回合
     * @param[in] stSnap 状态快照
     * @param[in] s64NowMs 提交时刻
     * @param[in] sUserText 用户输入
     * @return true 已受理
     */
    bool submit(const PersonSnapshot& stSnap, int64_t s64NowMs,
                const std::string& sUserText) override {
        bool bRet = false;
        TurnJob stJob;

        do {
            {
                std::lock_guard<std::mutex> stLock(m_muJob);
                // 忙碌时排队而不是丢弃：用户插话（barge-in）被打断的回合刚结束，
                // 这句话必须被处理，否则表现为「插话被吞」。队列有上限保护。
                if (m_deqJobs.size() >= kMaxPendingJobs) {
                    bRet = false;
                    break;
                }
                stJob.m_stSnap = stSnap;
                stJob.m_s64NowMs = s64NowMs;
                stJob.m_sUserText = sUserText;
                m_deqJobs.push_back(std::move(stJob));
                bRet = true;
            }
            m_cvJob.notify_one();
        } while (0);

        if (false == bRet) {
            logMessage(LogLevel::NAWA_LOG_LEVEL_WARN, "[dialog] submit rejected (queue full)");
        }
        return bRet;
    }

    /**
     * @fn setTurnHandler
     * @brief 注册回合完成回调
     * @param[in] fnHandler 回调
     * @return 无
     */
    void setTurnHandler(TurnHandler fnHandler) override {
        std::lock_guard<std::mutex> stLock(m_muHandler);

        m_fnHandler = std::move(fnHandler);
        return;
    }

    /**
     * @fn setTtsStateHandler
     * @brief 注册播报状态回调
     * @param[in] fnHandler 回调
     * @return 无
     */
    void setTtsStateHandler(TtsStateHandler fnHandler) override {
        std::lock_guard<std::mutex> stLock(m_muHandler);

        m_fnTtsState = std::move(fnHandler);
        return;
    }

    /**
     * @fn reset
     * @brief 清空历史
     * @return 无
     */
    void reset() override {
        std::lock_guard<std::mutex> stLock(m_muHist);

        m_vecHistory.clear();
        m_vecLastRequest.clear();
        return;
    }

    /**
     * @fn busy
     * @brief 是否忙碌
     * @return true 忙碌
     */
    bool busy() const override { return m_bBusy.load(); }

    /**
     * @fn interrupt
     * @brief 打断当前播报
     * @return true 确实打断了
     */
    bool interrupt() override {
        bool bRet = false;
        std::lock_guard<std::mutex> stLock(m_muTts);

        if (nullptr != m_upTts.get() && true == m_upTts->isSpeaking()) {
            m_upTts->stop();
            bRet = true;
        }
        return bRet;
    }

    /**
     * @fn currentSpeech
     * @brief 取当前/最近一次播报文本
     * @return 文本
     */
    std::string currentSpeech() const override {
        std::lock_guard<std::mutex> stLock(m_muTts);

        return m_sLastSpeech;
    }

    /**
     * @fn previewPrompt
     * @brief 按当前配置与历史装配一份「若此刻提交这条输入」会发出的消息序列
     * @param[in] stSnap 状态快照
     * @param[in] s64NowMs 当前时刻
     * @param[in] sUserText 假设的用户输入
     * @return 消息序列
     */
    std::vector<ChatMessage> previewPrompt(const PersonSnapshot& stSnap, int64_t s64NowMs,
                                          const std::string& sUserText) const override {
        PromptInput stPrompt;
        std::vector<ChatMessage> vecHistory;

        {
            std::lock_guard<std::mutex> stLock(m_muHist);
            vecHistory = m_vecHistory;
        }
        stPrompt.m_sPersona = m_stCfg.m_stDialog.m_sPersona;
        stPrompt.m_sPersonaAppend = m_stCfg.m_stDialog.m_sPersonaAppend;
        stPrompt.m_sContract = m_stCfg.m_stDialog.m_sIntentContract;
        stPrompt.m_sStateBlock = renderPersonStateBlock(stSnap, s64NowMs, m_stTurnCfg);
        stPrompt.m_vecHistory = std::move(vecHistory);
        stPrompt.m_sUserText = sUserText;
        return buildChatMessages(stPrompt);
    }

    /**
     * @fn lastRequest
     * @brief 取最近一次真正发给 LLM 的消息序列
     * @return 消息序列
     */
    std::vector<ChatMessage> lastRequest() const override {
        std::lock_guard<std::mutex> stLock(m_muHist);

        return m_vecLastRequest;
    }

    /**
     * @fn history
     * @brief 取当前保留的对话历史
     * @return 历史消息
     */
    std::vector<ChatMessage> history() const override {
        std::lock_guard<std::mutex> stLock(m_muHist);

        return m_vecHistory;
    }

private:
    /**
     * @fn workerLoop
     * @brief 对话线程主循环
     * @return 无
     */
    void workerLoop() {
        TurnJob stJob;
        std::string sErr;
        bool bHasInit = false;
        bool bHasJob = false;

        setCurrentThreadName("nawa-dialog");
        while (false == m_bStop.load()) {
            bHasJob = false;
            {
                std::unique_lock<std::mutex> stLock(m_muJob);
                m_cvJob.wait_for(stLock, std::chrono::milliseconds(50));
                if (false == m_deqJobs.empty() && false == m_bStop.load()) {
                    stJob = std::move(m_deqJobs.front());
                    m_deqJobs.pop_front();
                    bHasJob = true;
                }
            }
            if (false == bHasJob) {
                continue;
            }
            m_bBusy = true;
            if (false == bHasInit) {
                m_upTts = createTts(m_stCfg.m_stTts);
                if (nullptr != m_upTts.get()) {
                    if (true == m_upTts->init(m_stCfg.m_stTts, sErr)) {
                        bHasInit = true;
                    } else {
                        logMessage(LogLevel::NAWA_LOG_LEVEL_WARN, "[dialog] tts init failed: %s",
                                   sErr.c_str());
                        m_upTts.reset();
                    }
                }
            }
            runTurn(stJob);
            m_bBusy = false;
        }
        m_bBusy = false;
        return;
    }

    /**
     * @fn runTurn
     * @brief 执行一个回合
     * @param[in] stJob 回合输入
     * @return 无
     */
    void runTurn(const TurnJob& stJob) {
        DialogTurnResult stRes;
        std::chrono::steady_clock::time_point tpBegin = std::chrono::steady_clock::now();
        PromptInput stPrompt;
        ChatRequest stReq;
        ChatResponse stResp;
        IntentResult stIntentRes;
        TurnHandler fnHandler;
        std::vector<ChatMessage> vecHistory;

        stRes.m_s64TsMs = stJob.m_s64NowMs;
        stRes.m_sStateBlock = renderPersonStateBlock(stJob.m_stSnap, stJob.m_s64NowMs, m_stTurnCfg);
        {
            std::lock_guard<std::mutex> stLock(m_muHist);
            vecHistory = m_vecHistory;
        }
        stPrompt.m_sPersona = m_stCfg.m_stDialog.m_sPersona;
        stPrompt.m_sPersonaAppend = m_stCfg.m_stDialog.m_sPersonaAppend;
        stPrompt.m_sContract = m_stCfg.m_stDialog.m_sIntentContract;
        stPrompt.m_sStateBlock = stRes.m_sStateBlock;
        stPrompt.m_vecHistory = std::move(vecHistory);
        stPrompt.m_sUserText = stJob.m_sUserText;

        stReq.m_vecMessages = buildChatMessages(stPrompt);
        {
            // 记录真正发出去的那一份，供 /api/dialog/prompt 对照「预览 vs 实际」
            std::lock_guard<std::mutex> stLock(m_muHist);

            m_vecLastRequest = stReq.m_vecMessages;
        }
        stResp = m_upLlm->chat(stReq);
        if (false == stResp.m_bOk) {
            stRes.m_sError = stResp.m_sError;
            logMessage(LogLevel::NAWA_LOG_LEVEL_ERROR, "[dialog] llm failed: %s",
                       stRes.m_sError.c_str());
        } else {
            stIntentRes = validateIntent(stResp.m_sContent, m_stValidatorCfg);
            stRes.m_bOk = true;
            stRes.m_stIntent = stIntentRes.m_stIntent;
            stRes.m_sReply = stIntentRes.m_stIntent.m_sReply;
            if (false == stIntentRes.m_vecWarnings.empty()) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_INFO, "[dialog] intent warnings: %s",
                           stIntentRes.m_vecWarnings[0].c_str());
            }
            stRes.m_s32LatencyMs = static_cast<int32_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - tpBegin)
                    .count());
            appendHistory(stJob.m_sUserText, stResp.m_sContent);
            logMessage(LogLevel::NAWA_LOG_LEVEL_INFO, "[dialog] act=%s conf=%.2f reply=%s",
                       intentActName(stRes.m_stIntent.m_enAct),
                       static_cast<double>(stRes.m_stIntent.m_f32Confidence),
                       stRes.m_sReply.c_str());
            if (nullptr != m_upTts.get() && false == stRes.m_sReply.empty() &&
                EIntentAct::NAWA_ACT_NOOP != stRes.m_stIntent.m_enAct) {
                {
                    std::lock_guard<std::mutex> stLock(m_muTts);

                    m_sLastSpeech = stRes.m_sReply;
                }
                // 播报前通知：门控据此把 self_tts 置为否决，避免自己的声音触发新回合
                notifyTtsState(true);
                m_upTts->speak(stRes.m_sReply);
                notifyTtsState(false);
            }
        }
        {
            std::lock_guard<std::mutex> stLock(m_muHandler);
            fnHandler = m_fnHandler;
        }
        if (true == static_cast<bool>(fnHandler)) {
            fnHandler(stRes);
        }
        return;
    }

    /**
     * @fn notifyTtsState
     * @brief 通知播报状态变化
     * @param[in] bActive true=开始播报
     * @return 无
     */
    void notifyTtsState(bool bActive) {
        TtsStateHandler fnHandler;

        {
            std::lock_guard<std::mutex> stLock(m_muHandler);
            fnHandler = m_fnTtsState;
        }
        if (true == static_cast<bool>(fnHandler)) {
            fnHandler(bActive);
        }
        return;
    }

    /**
     * @fn appendHistory
     * @brief 追加一轮历史并按配置裁剪
     * @param[in] sUser 用户输入
     * @param[in] sAssistant 模型原始输出
     * @return 无
     */
    void appendHistory(const std::string& sUser, const std::string& sAssistant) {
        size_t szMaxMsgs = 0;
        ChatMessage stMsg;

        {
            std::lock_guard<std::mutex> stLock(m_muHist);
            stMsg.m_sRole = "user";
            stMsg.m_sContent = sUser;
            m_vecHistory.push_back(stMsg);
            stMsg.m_sRole = "assistant";
            stMsg.m_sContent = sAssistant;
            m_vecHistory.push_back(stMsg);
            szMaxMsgs = static_cast<size_t>(std::max(0, m_stCfg.m_stLlm.m_s32HistoryTurns)) * 2;
            while (m_vecHistory.size() > szMaxMsgs && false == m_vecHistory.empty()) {
                m_vecHistory.erase(m_vecHistory.begin());
            }
        }
        return;
    }

    /// 排队上限：超过说明用户连点，直接拒绝
    static constexpr size_t kMaxPendingJobs = 2;

    InteractionConfig m_stCfg;
    ContextBuildConfig m_stTurnCfg;
    IntentValidatorConfig m_stValidatorCfg;
    std::unique_ptr<IChatClient> m_upLlm;
    std::unique_ptr<ITts> m_upTts;
    mutable std::mutex m_muLife;
    mutable std::mutex m_muJob;
    mutable std::mutex m_muHist;
    mutable std::mutex m_muHandler;
    std::condition_variable m_cvJob;
    std::deque<TurnJob> m_deqJobs;
    std::vector<ChatMessage> m_vecHistory;
    std::vector<ChatMessage> m_vecLastRequest;  ///< 最近一次真正发给 LLM 的消息（调试用）
    TurnHandler m_fnHandler;
    TtsStateHandler m_fnTtsState;
    mutable std::mutex m_muTts;
    std::string m_sLastSpeech;
    std::unique_ptr<std::thread> m_upWorker;
    std::atomic<bool> m_bStop{false};
    std::atomic<bool> m_bRunning{false};
    std::atomic<bool> m_bBusy{false};
};

}  // namespace

/**
 * @fn createDialogEngine
 * @brief 创建对话执行器
 * @param[in] stCfg 交互层配置
 * @return 实例
 */
std::unique_ptr<IDialogEngine> createDialogEngine(const InteractionConfig& stCfg) {
    std::unique_ptr<IDialogEngine> upRet;

    upRet = std::make_unique<DialogEngineImpl>(stCfg);
    return upRet;
}

}  // namespace nawa
// [AI-END]
