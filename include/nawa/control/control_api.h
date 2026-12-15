/**
 * @file control_api.h
 * @brief 调试台 HTTP 接口：统计查询、输入源切换、参数热改
 * @date 2026-12-06
 * @details 路由注册到预览层的同一 HTTP 服务器上，故无需额外端口与防火墙规则
 */
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace httplib {
class Server;
}  // namespace httplib

namespace nawa {

class CommandQueue;
class MjpegSink;
class PreviewHub;
class RuntimeStats;
class RuntimeTunables;
class IOrchestrator;
class IPersonStateStore;
class IDialogEngine;
class PipelineRuntime;
class ThreadPool;
struct AppConfig;
struct InteractionConfig;

/**
 * @struct DialogStatus
 * @brief 最近一次对话回合的快照（控制面只读展示）
 */
struct DialogStatus {
    mutable std::mutex m_mu;
    bool m_bOk = false;
    std::string m_sAct;
    std::string m_sReply;
    std::string m_sError;
    int32_t m_s32LatencyMs = 0;
    int64_t m_s64TsMs = 0;
    uint64_t m_u64Turns = 0;
};

/**
 * @struct PerceptionCache
 * @brief 最近一次感知观测与门控结果的缓存（供控制面只读展示）
 */
struct PerceptionCache {
    mutable std::mutex m_mu;
    bool m_bFaceVisible = false;
    std::string m_sGaze;
    std::string m_sEmotion;
    int64_t m_s64SpeakingStartMs = 0;
    bool m_bTtsActive = false;
    int64_t m_s64TtsEndMs = 0;  ///< 播报结束时刻，用于自回声保护窗口
    uint64_t m_u64UttSeq = 0;
    // 打断防误判：碎片过滤之外的冷却、去重与熔断
    int64_t m_s64LastBargeInMs = 0;        ///< 上次成功打断时刻
    std::string m_sLastBargeText;          ///< 上次打断提交的文本（去重用）
    int32_t m_s32BargeBurst = 0;           ///< 当前窗口内的打断次数
    int64_t m_s64BurstWindowStartMs = 0;   ///< 打断计数窗口起点
    int64_t m_s64ListenOnlyUntilMs = 0;    ///< 熔断后的静默倾听截止时刻
    // 门控诊断：解释「为什么理 / 不理你」
    float m_f32GateScore = 0.0F;
    std::string m_sGateDecision = "ignore";
    std::string m_sLastGateDecision = "ignore";  ///< 用于只在决策变化时打日志
    float m_f32GateVad = 0.0F;
    float m_f32GateName = 0.0F;
    float m_f32GateFace = 0.0F;
    float m_f32GateEmotionJump = 0.0F;
    float m_f32GateConversation = 0.0F;
    float m_f32GateSelfTts = 0.0F;
};

// 控制面依赖的运行期对象集合（均由 main 持有，保证生命周期长于 HTTP 服务器）
struct ControlContext {
    RuntimeStats* m_pStats = nullptr;
    RuntimeTunables* m_pTunables = nullptr;
    CommandQueue* m_pQueue = nullptr;
    const AppConfig* m_pCfg = nullptr;
    PreviewHub* m_pHub = nullptr;
    MjpegSink* m_pMjpeg = nullptr;
    IOrchestrator* m_pOrch = nullptr;
    IPersonStateStore* m_pState = nullptr;
    IDialogEngine* m_pDialog = nullptr;
    DialogStatus* m_pDialogStatus = nullptr;
    const InteractionConfig* m_pInteractionCfg = nullptr;
    PerceptionCache* m_pPerception = nullptr;
    PipelineRuntime* m_pRuntime = nullptr;      ///< 帧图运行时（节点指标来源）
    const ThreadPool* m_pPool = nullptr;       ///< 调度层线程池（池指标来源）
    // 音色库操作（由 main 注入，内部会同步热替换 TTS）；为空表示音色功能不可用
    std::function<std::string()> m_fnVoiceList;  ///< 返回 JSON 文本：{active, voices:[...]}
    std::function<bool(const std::string&, std::string&)> m_fnVoiceSelect;  ///< 选音色（空=回退默认）
    std::function<bool(const std::string&, std::string&)> m_fnVoiceRemove;  ///< 删音色
};

/**
 * @fn registerControlRoutes
 * @brief 注册调试台页面与 /api/* 路由
 * @param[in] stServer HTTP 服务器
 * @param[in] stCtx 控制面上下文
 * @return 无
 */
void registerControlRoutes(httplib::Server& stServer, ControlContext& stCtx);

/**
 * @fn getConsoleHtml
 * @brief 获取调试台页面 HTML
 * @return HTML 字符串（静态常量）
 */
const char* getConsoleHtml();

/**
 * @fn getGraphScript
 * @brief 获取架构图前端脚本（样式 + 页面 + 逻辑，自注入 DOM）
 * @return HTML 片段字符串
 * @details 单独成文件是为了不让 console_html.cpp 继续膨胀；
 *          运行时由 getConsoleHtml 注入到占位注释处。
 */
const char* getGraphScript();

}  // namespace nawa
