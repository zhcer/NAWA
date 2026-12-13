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

#include "nawa/config/config.h"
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
                        const std::string& sUserText) = 0;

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
