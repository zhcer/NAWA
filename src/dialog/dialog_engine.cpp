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

#include "nlohmann/json.hpp"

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
    uint64_t m_u64ActionEpoch = 0;
};

/** @brief 去掉语音转写标点和句首唤醒词，供固定短句匹配。
 * @param[in] sUser 识别文本
 * @return 规范化短句
 */
std::string normalizeShortUtterance(const std::string& sUser) {
    std::string sText = sUser;
    const char* const arrMarks[] = {" ", "。", "！", "，", "？", "!", ".", ",", "?"};

    for (const char* pMark : arrMarks) {
        for (size_t szPos = sText.find(pMark); std::string::npos != szPos; szPos = sText.find(pMark)) {
            sText.erase(szPos, std::char_traits<char>::length(pMark));
        }
    }
    if (0 == sText.find("娜娃")) {
        sText.erase(0, std::char_traits<char>::length("娜娃"));
    }
    return sText;
}

/** @brief 匹配独立停止指令。
 * @param[in] sUser 识别文本
 * @return 0 普通，1 取消，2 静默
 */
int32_t stopKind(const std::string& sUser) {
    std::string sText = normalizeShortUtterance(sUser);
    int32_t s32Kind = 0;

    if ("别说话" == sText || "别说话了" == sText || "安静" == sText ||
        "先别说话" == sText || "不用回答" == sText || "保持安静" == sText) {
        s32Kind = 2;
    } else if ("算了" == sText || "取消" == sText || "不用了" == sText ||
               "先不换了" == sText || "算了算了" == sText || "不换了" == sText ||
               "别换了" == sText || "算了先不换了" == sText || "取消操作" == sText) {
        s32Kind = 1;
    }
    return s32Kind;
}

/** @brief 只对完整的可见性问句使用本轮人脸检测快照。
 * @param[in] stJob 回合输入
 * @return 本地应答，空值表示交给模型
 */
std::string visibilityReply(const TurnJob& stJob) {
    std::string sText = normalizeShortUtterance(stJob.m_sUserText);
    std::string sReply;
    size_t szNow = sText.find("现在");
    const StateValue* pFace = nullptr;

    if (std::string::npos != szNow) {
        sText.erase(szNow, std::char_traits<char>::length("现在"));
    }
    if (0 == sText.find("你")) {
        sText.erase(0, std::char_traits<char>::length("你"));
    }

    if ("能看见我吗" == sText || "能看到我吗" == sText || "看得见我吗" == sText ||
        "看得到我吗" == sText || "看得见我么" == sText || "能不能看见我" == sText ||
        "能不能看到我" == sText || "看见我了吗" == sText || "看到我了吗" == sText ||
        "看不见我吗" == sText || "看不到我吗" == sText || "现看不见我吗" == sText) {
        pFace = findStateValue(stJob.m_stSnap, "person.face_visible");
        if (nullptr == pFace || false == pFace->m_bValid) {
            sReply = "我这边暂时没有可用的人脸检测结果，还不能确认你在不在镜头里。";
        } else if (true == pFace->m_bBool) {
            sReply = "看得见，我检测到你的脸了。";
        } else {
            sReply = "我这会儿还没检测到人脸。";
        }
    }
    return sReply;
}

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
                if (0 != stopKind(sUserText)) {
                    ++m_u64ActionEpoch;
                    m_deqJobs.clear();
                }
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
                stResult = decide(stResp, vecMessages.back().m_sContent);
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
        stPrompt.m_sPersona = m_stCfg.m_stDialog.m_sPersona;
        stPrompt.m_sPersonaAppend = m_stCfg.m_stDialog.m_sPersonaAppend;
        stPrompt.m_sContract = m_stCfg.m_stDialog.m_sIntentContract;
        stPrompt.m_sToolsHint = toolsHint();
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
            if (false == bHasJob) {
                continue;
            }
            m_bBusy = true;
            if (false == bHasInit || true == m_bTtsDirty.load()) {
                initTts(bHasInit);
            }
            runTurn(stJob);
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
     * @brief 正式回合与模拟请求共享校验。明确取消时，即使模型误判也不执行。
     * @param[in] stResp 模型响应
     * @param[in] sUser 当前发言
     * @return 最终意图
     */
    IntentResult decide(const ChatResponse& stResp, const std::string& sUser) const {
        IntentResult stRet = validateIntent(stResp.m_sContent, m_stValidatorCfg);
        int32_t s32Kind = stopKind(sUser);
        bool bQuiet = 2 == s32Kind;
        const std::string& sRaw = stResp.m_sContent;
        size_t szFirst = sRaw.find_first_not_of(" \r\n\t");
        size_t szLast = sRaw.find_last_not_of(" \r\n\t");
        std::string sText;
        nlohmann::json jText;

        if (std::string::npos == szFirst) {
            stRet.m_vecWarnings.assign(1, "blank_llm_output");
        }

        if (0 != s32Kind) {
            stRet.m_stIntent = Intent();
            stRet.m_stIntent.m_enAct = bQuiet ? EIntentAct::NAWA_ACT_NOOP : EIntentAct::NAWA_ACT_ANSWER;
            stRet.m_stIntent.m_sReply = bQuiet ? "" : "好，先不弄了。";
            stRet.m_vecWarnings.push_back("explicit_stop");
        } else if (false == stRet.m_bOk) {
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
        } else if (true == sRet.empty()) {
            sRet = voiceToolsHintText(m_stCfg.m_stVoiceClone.m_sPromptText);
        }
        return sRet;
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
        std::string sLocalReply = visibilityReply(stJob);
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
        if (true == sLocalReply.empty()) {
            stReq.m_vecMessages = previewPrompt(stJob.m_stSnap, stJob.m_s64NowMs, stJob.m_sUserText);
            {
                std::lock_guard<std::mutex> stLock(m_muHist);
                if (u64Epoch == m_u64Epoch) {
                    m_vecLastRequest = stReq.m_vecMessages;
                }
            }
            stResp = m_upLlm->chat(stReq);
        } else {
            stResp.m_bOk = true;
        }
        if (false == stResp.m_bOk) {
            stRes.m_sError = stResp.m_sError;
            logMessage(LogLevel::NAWA_LOG_LEVEL_ERROR, "[dialog] llm failed: %s",
                       stRes.m_sError.c_str());
        } else {
            if (true == sLocalReply.empty()) {
                stIntentRes = decide(stResp, stJob.m_sUserText);
                if (false == stIntentRes.m_bOk) {
                    logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,
                               "[dialog] invalid LLM output: issue=%s bytes=%zu finish_reason=%s",
                               stIntentRes.m_vecWarnings.front().c_str(), stResp.m_sContent.size(),
                               stResp.m_sFinishReason.c_str());
                }
            } else {
                stIntentRes.m_bOk = true;
                stIntentRes.m_stIntent.m_f32Confidence = 1.0F;
                stIntentRes.m_stIntent.m_sReply = sLocalReply;
            }
            if (stJob.m_u64ActionEpoch != m_u64ActionEpoch.load()) {
                stIntentRes.m_stIntent = Intent();
                stIntentRes.m_stIntent.m_enAct = EIntentAct::NAWA_ACT_NOOP;
                stIntentRes.m_vecWarnings.push_back("superseded_by_stop");
            }
            stRes.m_bOk = true;
            stRes.m_stIntent = stIntentRes.m_stIntent;
            stRes.m_sReply = stIntentRes.m_stIntent.m_sReply;
            if (false == stIntentRes.m_vecWarnings.empty()) {
                logMessage(LogLevel::NAWA_LOG_LEVEL_INFO, "[dialog] intent warnings: %s",
                           stIntentRes.m_vecWarnings[0].c_str());
            }
            stRes.m_s32LatencyMs = sLocalReply.empty() ? static_cast<int32_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - tpBegin)
                    .count()) : 0;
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
                s64ToolMs = std::chrono::duration_cast<std::chrono::milliseconds>(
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
        jTrace = describe(stResp, stIntentRes);
        jTrace["user"] = stJob.m_sUserText;
        jTrace["ts_ms"] = stJob.m_s64NowMs;
        jTrace["llm_ms"] = stResp.m_bOk ? stRes.m_s32LatencyMs : stResp.m_s32LatencyMs;
        jTrace["source"] = sLocalReply.empty() ? "llm" : "face_detection";
        jTrace["state_block"] = stRes.m_sStateBlock;
        if (false == sLocalReply.empty()) {
            jTrace["llm_ms"] = 0;
        }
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
