/**
 * @file dialog_engine.h
 * @brief 一次对话回合的执行器：状态渲染 → 提示词 → LLM → 意图校验 → 播报
 * @date 2026-12-13
 * @details 内部单线程串行执行回合，submit 非阻塞，可在编排层泵线程安全调用
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "nawa/config/config.h"
#include "nawa/dialog/illm_client.h"
#include "nawa/dialog/intent.h"
#include "nawa/state/person_snapshot.h"

namespace nawa {

/**
 * @struct DialogTurnResult
 * @brief 一个回合的结果
 */
struct DialogTurnResult {
    bool m_bOk = false;
    Intent m_stIntent;
    std::string m_sReply;      ///< 用于播报与展示的文本
    std::string m_sError;
    std::string m_sStateBlock;  ///< 本回合使用的状态块（调试用）
    int32_t m_s32LatencyMs = 0;
    int64_t m_s64TsMs = 0;
};

/// 回合完成回调（在对话线程触发）
using TurnHandler = std::function<void(const DialogTurnResult&)>;

/// 播报状态回调：进入/离开 TTS 播报（在对话线程触发）
using TtsStateHandler = std::function<void(bool bActive)>;

/// 工具调用回调：在对话线程同步执行，返回要补充播报的话（空表示不说）
using ToolHandler = std::function<std::string(const std::string& sName, const std::string& sArgsJson)>;

/**
 * @class IDialogEngine
 * @brief 对话回合执行器
 */
class IDialogEngine {
public:
    /**
     * @fn ~IDialogEngine
     * @brief 析构函数
     * @return 无
     */
    virtual ~IDialogEngine() = default;

    /**
     * @fn start
     * @brief 启动对话线程
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    virtual bool start(std::string& sErr) = 0;

    /**
     * @fn stop
     * @brief 停止对话线程（不等待进行中的网络请求完成则直接丢弃）
     * @return 无
     */
    virtual void stop() = 0;

    /**
     * @fn submit
     * @brief 提交一个回合（非阻塞；忙碌时返回 false）
     * @param[in] stSnap 提交时刻的状态快照
     * @param[in] s64NowMs 提交时刻
     * @param[in] sUserText 用户输入文本
     * @return true 已受理
     */
    virtual bool submit(const PersonSnapshot& stSnap, int64_t s64NowMs,
                        const std::string& sUserText, bool bKeyword=false,
                        const std::string& voiceEvent={}) = 0;

    /**
     * @fn setTurnHandler
     * @brief 注册回合完成回调
     * @param[in] fnHandler 回调
     * @return 无
     */
    virtual void setTurnHandler(TurnHandler fnHandler) = 0;

    /**
     * @fn setTtsStateHandler
     * @brief 注册播报状态回调
     * @param[in] fnHandler 回调；true=开始播报，false=播报结束
     * @return 无
     * @details 门控用它实现 self_tts 否决：播报期间绝不能把自己的话当用户输入
     */
    virtual void setTtsStateHandler(TtsStateHandler fnHandler) = 0;

    /**
     * @fn setToolHandler
     * @brief 注册工具调用回调
     * @param[in] fnHandler 回调；参数为工具名与参数 JSON
     * @return 无
     * @details 意图里出现 tool 步骤（或 act=request_action 且 slots.action 命中）时，
     *          在对话线程同步调用；回调可阻塞（如录音），返回的文本会紧接着播报
     */
    virtual void setToolHandler(ToolHandler fnHandler) = 0;

    /**
     * @fn updateTtsConfig
     * @brief 热替换语音合成配置
     * @param[in] stTts 新配置（如克隆音色后的 zipvoice 参考音）
     * @return 无
     * @details 下一回合开始前重建 TTS 实例；可从任意线程调用
     */
    virtual void updateTtsConfig(const TtsConfig& stTts) = 0;

    /**
     * @fn announce
     * @brief 用当前音色播报一句话并等它说完
     * @param[in] sText 文本
     * @return 无
     * @details 给工具回调用的同步播报入口：录音前先把参考句念给用户听，
     *          否则用户会抢在录音前把句子读完。只在对话线程内调用
     */
    virtual void announce(const std::string& sText) = 0;

    /**
     * @fn reset
     * @brief 清空历史对话
     * @return 无
     */
    virtual void reset() = 0;

    /**
     * @fn busy
     * @brief 是否有回合正在执行
     * @return true 忙碌
     */
    virtual bool busy() const = 0;

    /**
     * @fn interrupt
     * @brief 打断当前播报（用户插话）
     * @return true 确实打断了正在进行的播报
     * @details 只停 TTS，不影响正在进行的回合；可从任意线程调用
     */
    virtual bool interrupt() = 0;

    /**
     * @fn currentSpeech
     * @brief 取当前/最近一次播报文本
     * @return 文本；空表示还没播报过
     * @details 用于区分「自回声」与「用户插话」：识别文本与之相似即回声
     */
    virtual std::string currentSpeech() const = 0;

    /**
     * @fn recentSpeech
     * @brief 取最近播报过的若干句文本
     * @param[in] s64WithinMs 只保留这段时间内播报过的句子
     * @return 文本列表（时间正序）
     * @details 一句播报的 ASR 回声常常在下一句已经开播时才返回，
     *          只拿「当前正在播的这句」比对会把上一句的回声误判成用户插话
     */
    virtual std::vector<std::string> recentSpeech(int64_t s64WithinMs) const = 0;

    /**
     * @fn previewPrompt
     * @brief 按当前配置与历史装配一份「若此刻提交这条输入」会发出的消息序列
     * @param[in] stSnap 状态快照
     * @param[in] s64NowMs 当前时刻
     * @param[in] sUserText 假设的用户输入
     * @return 消息序列（system → history → user）
     * @details 只用于调试观测，不改变历史、不发请求；供 /api/dialog/prompt 使用
     */
    virtual std::vector<ChatMessage> previewPrompt(const PersonSnapshot& stSnap, int64_t s64NowMs,
                                                  const std::string& sUserText) const = 0;

    /**
     * @fn lastRequest
     * @brief 取最近一次真正发给 LLM 的消息序列
     * @return 消息序列；空表示还没发过
     * @details 与 previewPrompt 的区别：这是事实记录，含当时真实使用的历史与状态块
     */
    virtual std::vector<ChatMessage> lastRequest() const = 0;

    /**
     * @fn history
     * @brief 取当前保留的对话历史
     * @return 历史消息
     */
    virtual std::vector<ChatMessage> history() const = 0;

    /// 最近完成的回合，按时间倒序，JSON 数组。
    virtual std::string traces() const = 0;

    virtual bool hasLocalMemory() const = 0;
    virtual std::string activeWorkspaceTask() { return {}; }
    virtual bool cancelWorkspaceTask(const std::string& sId) = 0;
    virtual std::string manageMemory(const std::string& sRequest) = 0;

    /// 独立请求模型并校验结果，不触发执行、播报或记忆写入。
    virtual std::string simulate(const std::vector<ChatMessage>& vecMessages) const = 0;
};

/**
 * @fn createDialogEngine
 * @brief 创建对话执行器
 * @param[in] stCfg 交互层配置
 * @return 实例
 */
std::unique_ptr<IDialogEngine> createDialogEngine(const InteractionConfig& stCfg);

}  // namespace nawa
// [AI-END]
