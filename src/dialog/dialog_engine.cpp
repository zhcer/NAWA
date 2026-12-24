/**
 * @file dialog_engine.cpp
 * @brief 对话回合执行器实现
 * @date 2026-12-13
 * @details 单线程串行：历史在对话线程内独占，无需加锁；LLM 与 TTS 均在此线程阻塞
 */
// [AI-BEGIN]
#include "nawa/audio/wake_runtime.h"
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

#include "nlohmann/json.hpp"

#include "nawa/common/log.h"
#include "nawa/common/thread_name.h"
#include "nawa/dialog/context_builder.h"
#include "nawa/dialog/illm_client.h"
#include "nawa/dialog/intent_validator.h"
#include "nawa/dialog/itts.h"
#include "nawa/dialog/prompt_builder.h"
#include "nawa/learning.h"
#include "nawa/memory/memory_store.h"

namespace nawa {
namespace {

/**
 * @struct TurnJob
 * @brief 待执行的回合
 */
struct TurnJob {
    bool m_bPresenceEvent=false;
    bool m_bKeyword=false;
    std::string voiceEvent;
    PersonSnapshot m_stSnap;
    int64_t m_s64NowMs = 0;
    std::string m_sUserText;
    uint64_t m_u64ActionEpoch = 0;
};

/**
 * @struct SpokenText
 * @brief 一句已经/正在播报的文本及其时间
 */
struct SpokenText {
    std::string m_sText;
    int64_t m_s64StartMs = 0;
    int64_t m_s64EndMs = 0;
};

/**
 * @fn steadyMs
 * @brief 单调时钟毫秒
 * @return 毫秒
 */
int64_t steadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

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
            {
                std::lock_guard<std::mutex> stHandlerLock(m_muHandler);
                m_stValidatorCfg.m_vecAllowedTools.clear();
                if (true == m_stCfg.m_stVoiceClone.m_bEnabled && true == static_cast<bool>(m_fnTool)) {
                    m_stValidatorCfg.m_vecAllowedTools = {"clone_voice", "list_voices", "use_voice", "reset_voice"};
                }
            }
            if(wakeRuntime().adaptive) {
                m_stValidatorCfg.m_vecAllowedTools.push_back("perception.face");
                m_stValidatorCfg.m_vecAllowedTools.push_back("perception.objects");
            }
            m_stValidatorCfg.m_s32MaxPlanSteps = m_stCfg.m_stDialog.m_s32MaxPlanSteps;
            m_stValidatorCfg.m_f32MinConfidence = m_stCfg.m_stDialog.m_f32MinConfidence;
            m_stValidatorCfg.m_szReplyMaxChars =
                static_cast<size_t>(std::max(16, m_stCfg.m_stDialog.m_s32ReplyMaxChars));
            m_stTurnCfg.m_s32BudgetTokens = m_stCfg.m_stDialog.m_s32StateBudgetTokens;
            if (m_stCfg.m_stMemory.m_bEnabled && !m_stLongMemory.open(m_stCfg.m_stMemory)) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_WARN, "[memory] cannot open local database");
            }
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
                const std::string& sUserText, bool bKeyword, const std::string& voiceEvent) override {
        bool bRet = false;
        TurnJob stJob;
        stJob.m_bKeyword=bKeyword;
        stJob.voiceEvent=voiceEvent;

        do {
            {
                std::lock_guard<std::mutex> stLock(m_muJob);
                // 忙碌时排队而不是丢弃：用户插话（barge-in）被打断的回合刚结束，
                // 这句话必须被处理，否则表现为「插话被吞」。队列有上限保护。
                stJob.m_u64ActionEpoch = m_u64ActionEpoch.load();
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
     * @fn setToolHandler
     * @brief 注册工具调用回调
     * @param[in] fnHandler 回调
     * @return 无
     */
    void setToolHandler(ToolHandler fnHandler) override {
        std::lock_guard<std::mutex> stLock(m_muHandler);

        m_fnTool = std::move(fnHandler);
        return;
    }

    /**
     * @fn updateTtsConfig
     * @brief 热替换语音合成配置
     * @param[in] stTts 新配置
     * @return 无
     */
    void updateTtsConfig(const TtsConfig& stTts) override {
        std::lock_guard<std::mutex> stLock(m_muTts);

        m_stCfg.m_stTts = stTts;
        m_bTtsDirty = true;
        return;
    }

    /**
     * @fn announce
     * @brief 用当前音色同步播报一句话
     * @param[in] sText 文本
     * @return 无
     */
    void announce(const std::string& sText) override { speakText(sText); }

    /**
     * @fn reset
     * @brief 清空历史
     * @return 无
     */
    void reset() override {
        std::lock_guard<std::mutex> stLock(m_muHist);

        m_vecHistory.clear();
        m_vecLastRequest.clear();
        m_deqTrace.clear();
        m_jMemory.clear();
        ++m_u64Epoch;
        ++m_u64ActionEpoch;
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
     * @fn recentSpeech
     * @brief 取最近播报过的若干句文本
     * @param[in] s64WithinMs 时间窗（毫秒）
     * @return 文本列表（时间正序）
     */
    std::vector<std::string> recentSpeech(int64_t s64WithinMs) const override {
        std::vector<std::string> vecRet;
        std::lock_guard<std::mutex> stLock(m_muTts);

        const int64_t s64Now = steadyMs();
        for (const SpokenText& stItem : m_vecSpoken) {
            if (s64Now - stItem.m_s64EndMs <= s64WithinMs ||
                s64Now - stItem.m_s64StartMs <= s64WithinMs) {
                vecRet.push_back(stItem.m_sText);
            }
        }
        return vecRet;
    }

    /** @brief 复制最近回合，序列化在锁外完成。
     * @return JSON 数组
     */
    bool hasLocalMemory() const override {
        return m_stCfg.m_stMemory.m_bEnabled;
    }

    std::string manageMemory(const std::string& sRequest) override {
        const auto jRequest = nlohmann::json::parse(sRequest, nullptr, false);
        nlohmann::json jResult = {{"ok", false}, {"error", "记忆请求格式无效"}};
        if (jRequest.is_object()) {
            try {
                jResult = m_stLongMemory.manage(jRequest);
            } catch (const nlohmann::json::exception&) {
                // 管理端参数格式错误，保留默认错误提示。
            }
        }
        if (true == jResult.value("ok", false) && jRequest.value("op", "list") != "list" &&
            jRequest.value("op", "list") != "backup") {
            reset();
        }
        return jResult.dump();
    }

    std::string traces() const override {
        std::deque<nlohmann::json> deqCopy;

        {
            std::lock_guard<std::mutex> stLock(m_muHist);
            deqCopy = m_deqTrace;
        }
        return nlohmann::json(deqCopy).dump();
    }

    /** @brief 隔离测试只调用 chat 和校验器。
     * @param[in] vecMessages 固定请求
     * @return 原始响应和校验结果
     */
    std::string simulate(const std::vector<ChatMessage>& vecMessages) const override {
        auto upClient = createOpenAiChatClient(m_stCfg.m_stLlm);
        ChatRequest stReq;
        ChatResponse stResp;
        IntentResult stResult;
        nlohmann::json jResult;

        stReq.m_vecMessages = vecMessages;
        normalizeAssistantHistory(stReq.m_vecMessages);
        if (nullptr != upClient && false == vecMessages.empty()) {
            stResp = upClient->chat(stReq);
            if (true == stResp.m_bOk) {
                stResult = decide(stResp);
            }
        } else {
            stResp.m_sError = "LLM unavailable";
        }
        jResult = describe(stResp, stResult);
        jResult["llm_ms"] = stResp.m_s32LatencyMs;
        return jResult.dump();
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
            if (false == m_jMemory.empty()) {
                stPrompt.m_sMemory = m_jMemory.dump();
            }
        }
        stPrompt.m_sConversation = m_stCfg.m_stDialog.m_sConversation;
        stPrompt.m_sMemoryContract = m_stCfg.m_stDialog.m_sMemoryContract;
        stPrompt.m_sPersona = m_stCfg.m_stDialog.m_sPersona;
        stPrompt.m_sPersonaAppend = m_stCfg.m_stDialog.m_sPersonaAppend;
        stPrompt.m_sContract = m_stCfg.m_stDialog.m_sIntentContract;
        stPrompt.m_sToolsHint = toolsHint();
        stPrompt.m_sStateBlock = renderPersonStateBlock(stSnap, s64NowMs, m_stTurnCfg);
        stPrompt.m_vecHistory = std::move(vecHistory);
        const auto jRecall = m_stLongMemory.promptContext();
        if (!jRecall.empty()) {
            stPrompt.m_sLongTermMemory = jRecall.dump();
        }
        stPrompt.m_bMemoryOperations = m_stLongMemory.available();
        stPrompt.m_sUserText = sUserText;
        std::vector<ChatMessage> vecMessages = buildChatMessages(stPrompt);
        const std::string sLearningContext = nawa::learning::context();
        if (false == sLearningContext.empty() && false == vecMessages.empty()) {
            vecMessages.front().m_sContent +=
                "\n最近语音候选（仅用于核对用户当前明确纠正或明确教学）：" + sLearningContext;
        }
        return vecMessages;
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
        // 预热：把 TTS 建模与首次推理挪到启动阶段，否则第一句回复要等 1.5~3.5 秒
        if (false == m_bStop.load()) {
            initTts(bHasInit);
        }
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
            if (!bHasJob && wakeRuntime().proactive) {
                auto& runtime=wakeRuntime();
                const auto event=runtime.returnEvent.exchange(0);
                if (event>0 && runtime.now()-event<5000 && !runtime.awake() && !runtime.listening) {
                    stJob=TurnJob();
                    stJob.m_s64NowMs=runtime.now();
                    stJob.m_bPresenceEvent=true;
                    stJob.m_u64ActionEpoch=m_u64ActionEpoch.load();
                    stJob.m_sUserText=R"({"event":"presence_returned"})";
                    bHasJob=true;
                }
            }
            if (!bHasJob) {
                continue;
            }
            m_bBusy = true;
            if (false == bHasInit || true == m_bTtsDirty.load()) {
                initTts(bHasInit);
            }
            const bool voiceSession=wakeRuntime().awake() && !stJob.m_bPresenceEvent;
            runTurn(stJob);
            if (voiceSession) wakeRuntime().renew();
            m_bBusy = false;
        }
        m_bBusy = false;
        return;
    }

    /**
     * @fn initTts
     * @brief 按当前配置重建 TTS 实例（切换引擎/音色后调用）
     * @param[out] bHasInit 是否初始化成功
     * @return 无
     * @details 初始化必须在对话线程做，故由 workerLoop 调用
     */
    void initTts(bool& bHasInit) {
        TtsConfig stTts;
        std::unique_ptr<ITts> upNew;
        std::string sErr;
        std::chrono::steady_clock::time_point tpBegin = std::chrono::steady_clock::now();
        int64_t s64InitMs = 0;
        int64_t s64WarmMs = 0;

        {
            std::lock_guard<std::mutex> stLock(m_muTts);

            stTts = m_stCfg.m_stTts;
            m_bTtsDirty = false;
        }
        upNew = createTts(stTts);
        bHasInit = false;
        if (nullptr == upNew.get()) {
            logMessage(LogLevel::NAWA_LOG_LEVEL_INFO, "[dialog] tts disabled (engine=%s)",
                       stTts.m_sEngine.c_str());
        } else if (false == upNew->init(stTts, sErr)) {
            logMessage(LogLevel::NAWA_LOG_LEVEL_WARN, "[dialog] tts init failed: %s",
                       sErr.c_str());
        } else {
            std::lock_guard<std::mutex> stLock(m_muTts);

            m_upTts = std::move(upNew);
            bHasInit = true;
            s64InitMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - tpBegin)
                            .count();
            logMessage(LogLevel::NAWA_LOG_LEVEL_INFO,
                       "[dialog] tts ready (engine=%s family=%s sid=%d threads=%d, load=%lldms)",
                       stTts.m_sEngine.c_str(), stTts.m_sFamily.c_str(), stTts.m_s32Sid,
                       stTts.m_s32NumThreads, static_cast<long long>(s64InitMs));
        }
        // 预热推理：不预热的话第一句会比后续慢一截（ORT kernel 首次初始化）
        if (true == bHasInit && nullptr != m_upTts.get()) {
            std::chrono::steady_clock::time_point tpWarm = std::chrono::steady_clock::now();

            m_upTts->warmup();
            s64WarmMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - tpWarm)
                            .count();
            logMessage(LogLevel::NAWA_LOG_LEVEL_INFO, "[dialog] tts warmup done (%lldms)",
                       static_cast<long long>(s64WarmMs));
        }
        return;
    }

    /**
     * @fn speakText
     * @brief 播报一段文本，并把播报状态通知门控
     * @param[in] sText 文本
     * @return 无
     */
    void speakText(const std::string& sText) {
        if (nullptr == m_upTts.get() || true == sText.empty()) {
            return;
        }
        {
            std::lock_guard<std::mutex> stLock(m_muTts);
            SpokenText stSpoken;

            m_sLastSpeech = sText;
            stSpoken.m_sText = sText;
            stSpoken.m_s64StartMs = steadyMs();
            stSpoken.m_s64EndMs = stSpoken.m_s64StartMs;
            m_vecSpoken.push_back(stSpoken);
            // 只留最近几句：够盖住「上一句的回声在下一句开播后才回来」即可
            if (m_vecSpoken.size() > 8) {
                m_vecSpoken.erase(m_vecSpoken.begin());
            }
        }
        // 播报前通知：门控据此把 self_tts 置为否决，避免自己的声音触发新回合
        notifyTtsState(true);
        m_upTts->speak(sText);
        notifyTtsState(false);
        {
            std::lock_guard<std::mutex> stLock(m_muTts);

            if (false == m_vecSpoken.empty()) {
                m_vecSpoken.back().m_s64EndMs = steadyMs();
            }
        }
        return;
    }

    /**
     * @brief 正式回合与模拟请求共享格式校验。
     * @param[in] stResp 模型响应
     * @return 最终意图
     */
    IntentResult decide(const ChatResponse& stResp) const {
        IntentResult stRet = validateIntent(stResp.m_sContent, m_stValidatorCfg);
        const std::string& sRaw = stResp.m_sContent;
        size_t szFirst = sRaw.find_first_not_of(" \r\n\t");
        size_t szLast = sRaw.find_last_not_of(" \r\n\t");
        std::string sText;
        nlohmann::json jText;

        if (std::string::npos == szFirst) {
            stRet.m_vecWarnings.assign(1, "blank_llm_output");
        }

        if (false == stRet.m_bOk) {
            if ("stop" == stResp.m_sFinishReason && std::string::npos != szFirst) {
                sText = sRaw.substr(szFirst, szLast - szFirst + 1);
                if ('"' == sText.front()) {
                    jText = nlohmann::json::parse(sText, nullptr, false);
                    sText = jText.is_string() ? jText.get<std::string>() : "";
                }
                if (std::string::npos != sText.find_first_not_of(" \r\n\t") &&
                    sText.size() <= m_stValidatorCfg.m_szReplyMaxChars &&
                    std::string::npos == sText.find_first_of("{}[]`\"") &&
                    "null" != sText && "true" != sText && "false" != sText) {
                    stRet.m_stIntent.m_sReply = sText;
                    stRet.m_vecWarnings.push_back("plain_text_reply");
                } else {
                    sText.clear();
                }
            }
            if (true == sText.empty()) {
                stRet.m_stIntent.m_sReply = "我收到你的话了，刚才没能生成有效的回复。";
            }
        }
        return stRet;
    }

    /** @brief 摘要保留原文和最终决策以便逐项比对。
     * @param[in] stResp 模型响应
     * @param[in] stResult 校验结果
     * @return 结构化记录
     */
    nlohmann::json describe(const ChatResponse& stResp, const IntentResult& stResult) const {
        const Intent& stIntent = stResult.m_stIntent;
        nlohmann::json jPlan = nlohmann::json::array();

        for (const auto& stStep : stIntent.m_vecPlan) {
            if (EPlanOp::NAWA_OP_TOOL == stStep.m_enOp) {
                jPlan.push_back({{"op","tool"},{"name",stStep.m_sName},
                                 {"args",nlohmann::json::parse(stStep.m_sArgsJson)}});
            } else {
                jPlan.push_back({{"op","speak"},{"text",stStep.m_sText}});
            }
        }
        return {{"raw",stResp.m_sContent},{"finish_reason",stResp.m_sFinishReason},{"error",stResp.m_sError},{"parsed",stResult.m_bOk},
                {"act",intentActName(stIntent.m_enAct)},{"reply",stIntent.m_sReply},
                {"confidence",stIntent.m_f32Confidence},{"warnings",stResult.m_vecWarnings},
                {"slots",nlohmann::json::parse(stIntent.m_sSlotsJson)},{"plan",jPlan},
                {"question",stIntent.m_stClarify.m_sQuestion},{"missing",stIntent.m_stClarify.m_vecMissing}};
    }

    /** @brief 只运行校验器批准的步骤。回执按原文保留，不推断成功。
     * @param[in] stIntent 最终意图
     * @return 调用记录或空值
     */
    nlohmann::json runTools(const Intent& stIntent) {
        ToolHandler fnTool;
        nlohmann::json jResult;
        std::string sNotice;

        {
            std::lock_guard<std::mutex> stLock(m_muHandler);
            fnTool = m_fnTool;
        }
        if (EIntentAct::NAWA_ACT_REQUEST_ACTION == stIntent.m_enAct) {
            for (const auto& stStep : stIntent.m_vecPlan) {
                if (EPlanOp::NAWA_OP_TOOL == stStep.m_enOp) {
                    sNotice = fnTool ? fnTool(stStep.m_sName, stStep.m_sArgsJson) : "工具不可用。";
                    jResult = {{"name",stStep.m_sName},{"args",nlohmann::json::parse(stStep.m_sArgsJson)},
                               {"notice",sNotice.empty() ? "未收到执行结果" : sNotice}};
                    break;
                }
            }
        }
        return jResult;
    }

    /**
     * @fn toolsHint
     * @brief 取 system 提示里的「可用工具」段
     * @return 文本；空表示无工具能力
     */
    std::string toolsHint() const {
        std::string sRet = m_stCfg.m_stDialog.m_sToolsHint;

        if (true == m_stValidatorCfg.m_vecAllowedTools.empty()) {
            sRet.clear();
        } else if (sRet.empty() && m_stCfg.m_stVoiceClone.m_bEnabled) {
            std::lock_guard<std::mutex> stLock(m_muHandler);
            if (m_fnTool) {
                sRet = voiceToolsHintText(m_stCfg.m_stVoiceClone.m_sPromptText);
            }
        }
        if(wakeRuntime().adaptive) {
            sRet+="\n需要新画面时可请求 perception.face（人脸可见性、视线、表情）或 perception.objects（物体类别和数量）。"
                  "act=request_action，slots.action 与 plan 中唯一 tool 的 name 一致，args={}。每项每轮一次，依据 observation 回答，不猜测未观察到的内容。";
        }
        return sRet;
    }

    /**
     * @brief 协议错误时重试一次，交由模型重新选择单步动作。
     */
    IntentResult decideDialog(const ChatRequest& stRequest, ChatResponse& stResponse) {
        IntentResult stResult = decide(stResponse);
        const auto& vecWarnings = stResult.m_vecWarnings;
        const bool bRepair = std::any_of(vecWarnings.begin(),vecWarnings.end(),[](const std::string& w) {
            return w.rfind("act_invalid:",0)==0 || w=="reply_empty_forced_noop";
        }) || std::find(vecWarnings.begin(),vecWarnings.end(),"parse_failed") != vecWarnings.end() ||
            std::find(vecWarnings.begin(),vecWarnings.end(),"conflicting_plan") != vecWarnings.end() ||
            std::find(vecWarnings.begin(),vecWarnings.end(),"blank_llm_output") != vecWarnings.end();
        if (bRepair && !m_bStop) {
            auto stRepair = stRequest;
            stRepair.m_sResponseFormat="json_object";
            if(stResponse.m_sFinishReason!="length" && !stResponse.m_sContent.empty()) {
                stRepair.m_vecMessages.push_back({"assistant",stResponse.m_sContent});
                stRepair.m_vecMessages.push_back({"user",R"({"error":"invalid_protocol","instruction":"上一条没有执行。只输出一个合法 JSON 对象，禁止 Markdown，注意转义和括号。"})"});
            }
            if (stResponse.m_sFinishReason == "length") {
                stRepair.m_s32MaxTokens = std::max(stRequest.m_s32MaxTokens, 2048);
            }
            stRepair.m_vecMessages.front().m_sContent +=
                "\n格式校验失败。请重答原任务。如果仍需动作，JSON 的 act 为 request_action，"
                "plan 必须只有一个 tool，slots.action 和该 tool 的 name 完全一致。"
                "其它步骤等收到工具结果再决定。";
            ChatResponse stRetry = m_upLlm->chat(stRepair);
            if (stRetry.m_bOk) {
                stResponse = std::move(stRetry);
                stResult = decide(stResponse);
            }
        }
        return stResult;
    }

    /// 只返回本次调度后完成的观察。
    nlohmann::json observe(const std::string& name,const nlohmann::json& args) {
        if (!args.empty()) return {{"ok",false},{"error","invalid_arguments"}};
        auto& r=wakeRuntime();
        const bool objects=name=="perception.objects";
        std::unique_lock<std::mutex> guard(r.visual);
        auto& demand=objects?r.needObjects:r.needFace;
        const auto& seq=objects?r.objectSeq:r.faceSeq;
        const auto previous=seq;
        demand=true;
        if (!r.updated.wait_for(guard,std::chrono::milliseconds(2200),[&]{return previous!=seq;})) {
            demand=false;
            return {{"ok",false},{"error","no_fresh_frame"}};
        }
        if (objects) return {{"ok",true},{"counts",r.objects}};
        return {{"ok",true},{"visible",r.visible},{"gaze",r.gaze},{"expression",r.expression}};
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
        ChatRequest stReq;
        ChatResponse stResp;
        IntentResult stIntentRes;
        TurnHandler fnHandler;
        nlohmann::json jTool;
        nlohmann::json jTrace;
        std::string sSpoken;
        nlohmann::json jMemoryResult;
        uint64_t u64Epoch = 0;
        int64_t s64SpeakMs = 0;
        int64_t s64ToolMs = 0;
        auto tpTool = tpBegin;

        stRes.m_s64TsMs = stJob.m_s64NowMs;
        stRes.m_sStateBlock = renderPersonStateBlock(stJob.m_stSnap, stJob.m_s64NowMs, m_stTurnCfg);
        {
            std::lock_guard<std::mutex> stLock(m_muHist);
            u64Epoch = m_u64Epoch;
        }
        const auto voice=nlohmann::json::parse(stJob.voiceEvent,nullptr,false);
        const bool audio=voice.is_object();
        const bool wakeOnly=audio && voice.value("event","")=="wake_word_detected";
        stReq.m_vecMessages = previewPrompt(stJob.m_stSnap, stJob.m_s64NowMs,
                                           audio ? stJob.voiceEvent : stJob.m_sUserText);
        if(audio) {
            stReq.m_vecMessages.front().m_sContent += "\n"+m_stCfg.m_stAsr.m_sVoicePrompt+
                "\n发音参考词（仅作消歧参考）"+nlohmann::json(m_stCfg.m_stAsr.m_vecVocabulary).dump();
        }
        if(stJob.m_bPresenceEvent) {
            stReq.m_vecMessages.front().m_sContent +=
                "\n这是设备的在场事件，身份未知。自行判断是否适合简短问候。只允许 answer 或 noop，plan 为空，不修改记忆。";
        }
        {
            std::lock_guard<std::mutex> stLock(m_muHist);
            if (u64Epoch == m_u64Epoch) {
                m_vecLastRequest = stReq.m_vecMessages;
            }
        }
        stResp = m_upLlm->chat(stReq);
        if (false == stResp.m_bOk) {
            stRes.m_sError = stResp.m_sError;
            logMessage(LogLevel::NAWA_LOG_LEVEL_ERROR, "[dialog] llm failed: %s",
                       stRes.m_sError.c_str());
        } else {
            stIntentRes = decideDialog(stReq, stResp);
            bool face=false, objects=false;
            while(!wakeOnly && !stJob.m_bPresenceEvent && wakeRuntime().adaptive &&
                  stIntentRes.m_bOk && stIntentRes.m_stIntent.m_enAct==EIntentAct::NAWA_ACT_REQUEST_ACTION) {
                const auto& plan=stIntentRes.m_stIntent.m_vecPlan;
                auto it=std::find_if(plan.begin(),plan.end(),[](const PlanStep& p){
                    return p.m_enOp==EPlanOp::NAWA_OP_TOOL;
                });
                if(it==plan.end() || (it->m_sName!="perception.face" && it->m_sName!="perception.objects")) break;
                bool& used=it->m_sName=="perception.face"?face:objects;
                if(used || m_bStop || stJob.m_u64ActionEpoch!=m_u64ActionEpoch.load()) {
                    stIntentRes.m_stIntent.m_vecPlan.clear();
                    stIntentRes.m_stIntent.m_enAct=EIntentAct::NAWA_ACT_NOOP;
                    stIntentRes.m_vecWarnings.push_back("observation_stopped");
                    break;
                }
                used=true;
                const auto start=std::chrono::steady_clock::now();
                const auto result=observe(it->m_sName,nlohmann::json::parse(it->m_sArgsJson));
                s64ToolMs+=std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now()-start).count();
                stReq.m_vecMessages.push_back({"assistant",stResp.m_sContent});
                stReq.m_vecMessages.push_back({"user",nlohmann::json{{"tool",it->m_sName},{"observation",result}}.dump()});
                stResp=m_upLlm->chat(stReq);
                if(!stResp.m_bOk) {
                    stRes.m_sError=stResp.m_sError;
                    stIntentRes=IntentResult();
                    break;
                }
                stIntentRes=decideDialog(stReq,stResp);
            }
            if (stJob.m_bPresenceEvent || wakeOnly) {
                if (!stIntentRes.m_bOk || stIntentRes.m_stIntent.m_enAct!=EIntentAct::NAWA_ACT_ANSWER ||
                    !stIntentRes.m_stIntent.m_vecPlan.empty() || (stJob.m_bPresenceEvent && wakeRuntime().listening)) {
                    stIntentRes.m_stIntent=Intent();
                    stIntentRes.m_stIntent.m_enAct=EIntentAct::NAWA_ACT_NOOP;
                }
            }
            if (!stIntentRes.m_bOk) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_WARN, "[dialog] invalid LLM output: bytes=%zu finish_reason=%s",
                           stResp.m_sContent.size(), stResp.m_sFinishReason.c_str());
            }
            if (stJob.m_u64ActionEpoch != m_u64ActionEpoch.load()) {
                stIntentRes.m_stIntent = Intent();
                stIntentRes.m_stIntent.m_enAct = EIntentAct::NAWA_ACT_NOOP;
                stIntentRes.m_vecWarnings.push_back("superseded_by_stop");
            }
            if (!wakeOnly && !stJob.m_bPresenceEvent && stIntentRes.m_bOk &&
                EIntentAct::NAWA_ACT_ANSWER == stIntentRes.m_stIntent.m_enAct &&
                stIntentRes.m_stIntent.m_vecPlan.empty() &&
                stJob.m_u64ActionEpoch == m_u64ActionEpoch.load()) {
                const auto jOutput = nlohmann::json::parse(stripJsonFence(stResp.m_sContent), nullptr, false);
                if (jOutput.contains("memory_op") && !jOutput["memory_op"].is_null()) {
                    try {
                        const auto& jOp = jOutput["memory_op"];
                        if (!jOp.is_object() || jOutput.value("act", "") != "answer" ||
                            !jOutput.contains("plan") || !jOutput["plan"].is_array() || !jOutput["plan"].empty()) {
                            jMemoryResult = {{"ok", false}, {"error", "invalid_memory_operation"}};
                            stIntentRes.m_stIntent.m_sReply.clear();
                        } else {
                            jMemoryResult = m_stLongMemory.applyOperation(jOp);
                            if (!jMemoryResult.value("ok", false) && jOp.value("explicit", false)) {
                                stIntentRes.m_stIntent.m_sReply = jOp.value("failure_reply", "");
                            }
                        }
                    } catch (const nlohmann::json::exception&) {
                        jMemoryResult = {{"ok", false}, {"error", "invalid_memory_operation"}};
                        stIntentRes.m_stIntent.m_sReply.clear();
                    }
                }
            }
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
            logMessage(LogLevel::NAWA_LOG_LEVEL_INFO, "[dialog] act=%s conf=%.2f reply=%s",
                       intentActName(stRes.m_stIntent.m_enAct),
                       static_cast<double>(stRes.m_stIntent.m_f32Confidence),
                       stRes.m_sReply.c_str());
            if (EIntentAct::NAWA_ACT_NOOP != stRes.m_stIntent.m_enAct) {
                std::chrono::steady_clock::time_point tpSpeakBegin =
                    std::chrono::steady_clock::now();
                sSpoken = stRes.m_sReply;

                speakText(stRes.m_sReply);
                // plan 里的 speak 步骤接在 reply 之后：如音色克隆要先念出参考句让用户跟读
                for (const PlanStep& stStep : stRes.m_stIntent.m_vecPlan) {
                    if (EPlanOp::NAWA_OP_SPEAK == stStep.m_enOp &&
                        false == stStep.m_sText.empty() && stStep.m_sText != stRes.m_sReply) {
                        speakText(stStep.m_sText);
                        sSpoken += " " + stStep.m_sText;
                    }
                }
                s64SpeakMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - tpSpeakBegin)
                                 .count();
                // 工具步骤排最后：用户先听到「请朗读这句话」，再开始录音
                tpTool = std::chrono::steady_clock::now();
                if (stJob.m_u64ActionEpoch == m_u64ActionEpoch.load()) {
                    jTool = runTools(stRes.m_stIntent);
                } else {
                    stIntentRes.m_vecWarnings.push_back("cancelled_before_tool");
                }
                s64ToolMs += std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - tpTool).count();
                if (false == jTool.is_null()) {
                    tpTool = std::chrono::steady_clock::now();
                    speakText(jTool["notice"].get<std::string>());
                    s64SpeakMs += std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - tpTool).count();
                }
                // 每回合一行延迟分解：llm=思考，speak=合成+播报（含首句等待）
                logMessage(LogLevel::NAWA_LOG_LEVEL_INFO,
                           "[dialog] timing: llm=%dms speak=%lldms reply_chars=%zu",
                           stRes.m_s32LatencyMs, static_cast<long long>(s64SpeakMs),
                           stRes.m_sReply.size());
            }
        }
        const auto& vecLearnWarnings = stIntentRes.m_vecWarnings;
        const bool bCancelled =
            stJob.m_u64ActionEpoch != m_u64ActionEpoch.load() ||
            std::find(vecLearnWarnings.begin(), vecLearnWarnings.end(),
                      "superseded_by_stop") != vecLearnWarnings.end() ||
            std::find(vecLearnWarnings.begin(), vecLearnWarnings.end(),
                      "cancelled_before_tool") != vecLearnWarnings.end();
        if (true == stResp.m_bOk && true == stIntentRes.m_bOk &&
            "stop" == stResp.m_sFinishReason && false == wakeOnly &&
            false == stJob.m_bPresenceEvent && false == m_bStop.load() &&
            false == bCancelled) {
            nawa::learning::feedback(stResp.m_sContent);
        }
        jTrace = describe(stResp, stIntentRes);
        jTrace["wake_keyword"] = stJob.m_bKeyword;
        jTrace["user"] = wakeOnly ? stJob.voiceEvent : stJob.m_sUserText;
        if(audio) jTrace["voice_event"]=voice;
        jTrace["ts_ms"] = stJob.m_s64NowMs;
        jTrace["llm_ms"] = stResp.m_bOk ? stRes.m_s32LatencyMs : stResp.m_s32LatencyMs;
        jTrace["memory_result"] = jMemoryResult;
        jTrace["source"] = "llm";
        jTrace["state_block"] = stRes.m_sStateBlock;
        jTrace["tts_ms"] = s64SpeakMs;
        jTrace["tool_ms"] = s64ToolMs;
        jTrace["tool"] = jTool;
        jTrace["messages"] = nlohmann::json::array();
        for (const auto& stMsg : stReq.m_vecMessages) {
            jTrace["messages"].push_back({{"role",stMsg.m_sRole},{"content",stMsg.m_sContent}});
        }
        finishTurn(u64Epoch, jTrace, sSpoken, stResp.m_bOk);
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
     * @brief 同步发布记忆与回合记录，reset 后不回填旧回合。
     * @param[in] u64Epoch 会话代次
     * @param[in,out] jTrace 已完成的回合
     * @param[in] sSpoken 播报正文
     * @param[in] bOk 模型请求成功
     * @return 无
     */
    void finishTurn(uint64_t u64Epoch, nlohmann::json& jTrace, const std::string& sSpoken, bool bOk) {
        std::lock_guard<std::mutex> stLock(m_muHist);
        size_t szLimit = static_cast<size_t>(std::max(0, m_stCfg.m_stLlm.m_s32HistoryTurns)) * 2;
        ChatMessage stMsg;
        nlohmann::json jPending;

        do {
            if (u64Epoch != m_u64Epoch) {
                break;
            }
            jTrace["id"] = ++m_u64Turn;
            m_deqTrace.push_front(jTrace);
            if (20 < m_deqTrace.size()) {
                m_deqTrace.pop_back();
            }
            m_jMemory.erase("pending");
            if (false == bOk || 0 == szLimit || (false == jTrace["parsed"] &&
                (jTrace["warnings"].empty() || "plain_text_reply" != jTrace["warnings"].back())) ||
                "noop" == jTrace["act"]) {
                break;
            }
            if ("clarify" == jTrace["act"] || "confirm" == jTrace["act"]) {
                jPending = {{"question",sSpoken},{"missing",jTrace["missing"]}};
                if (jTrace["slots"]["pending_action"].is_string()) {
                    jPending["action"] = jTrace["slots"]["pending_action"];
                }
                m_jMemory["pending"] = jPending;
            }
            if (false == jTrace["tool"].is_null()) {
                m_jMemory["last_tool"] = jTrace["tool"];
            }
            stMsg.m_sRole = "user";
            stMsg.m_sContent = jTrace["user"].get<std::string>();
            if(jTrace.contains("voice_event") && jTrace["voice_event"].contains("alternate"))
                stMsg.m_sContent=R"({"event":"voice_request","uncertain":true})";
            m_vecHistory.push_back(stMsg);
            stMsg.m_sRole = "assistant";
            stMsg.m_sContent = sSpoken;
            m_vecHistory.push_back(stMsg);
            while (m_vecHistory.size() > szLimit) {
                m_vecHistory.erase(m_vecHistory.begin());
            }
        } while (0);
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
    MemoryStore m_stLongMemory;
    nlohmann::json m_jMemory = nlohmann::json::object();
    std::deque<nlohmann::json> m_deqTrace;
    uint64_t m_u64Epoch = 0;
    uint64_t m_u64Turn = 0;
    std::vector<ChatMessage> m_vecHistory;
    std::vector<ChatMessage> m_vecLastRequest;  ///< 最近一次真正发给 LLM 的消息（调试用）
    TurnHandler m_fnHandler;
    TtsStateHandler m_fnTtsState;
    ToolHandler m_fnTool;
    mutable std::mutex m_muTts;
    std::string m_sLastSpeech;
    std::vector<SpokenText> m_vecSpoken;  ///< 最近播报历史，判别自回声用；受 m_muTts 保护
    std::unique_ptr<std::thread> m_upWorker;
    std::atomic<uint64_t> m_u64ActionEpoch{0};
    std::atomic<bool> m_bStop{false};
    std::atomic<bool> m_bRunning{false};
    std::atomic<bool> m_bBusy{false};
    std::atomic<bool> m_bTtsDirty{false};  ///< updateTtsConfig 置位，workerLoop 重建 TTS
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
