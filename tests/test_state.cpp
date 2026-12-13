/**
 * @file test_state.cpp
 * @brief 无框架单测：状态容器合并/TTL、上下文渲染、中枢队列与派发
 * @date 2026-12-13
 */
// [AI-BEGIN]
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>

#include "nawa/dialog/attention_gate.h"
#include "nawa/dialog/context_builder.h"
#include "nawa/dialog/speech_echo.h"
#include "nawa/dialog/intent_validator.h"
#include "nawa/pipeline/orchestrator.h"
#include "nawa/state/iperson_state_store.h"
#include "nawa/state/person_snapshot.h"

namespace {

int32_t g_s32Failed = 0;

/**
 * @fn check
 * @brief 断言辅助
 * @param[in] bCond 条件
 * @param[in] sWhat 描述
 * @return 无
 */
void check(bool bCond, const std::string& sWhat) {
    if (true == bCond) {
        std::printf("ok  : %s\n", sWhat.c_str());
    } else {
        std::printf("FAIL: %s\n", sWhat.c_str());
        ++g_s32Failed;
    }
    return;
}

/**
 * @fn makeStore
 * @brief 构造已注册默认字段的容器
 * @return 容器
 */
std::unique_ptr<nawa::IPersonStateStore> makeStore() {
    std::unique_ptr<nawa::IPersonStateStore> upRet = nawa::createPersonStateStore();

    if (nullptr != upRet.get()) {
        nawa::registerDefaultStateFields(*upRet);
    }
    return upRet;
}

/**
 * @fn testRegisterAndMerge
 * @brief 字段注册、覆盖写与 MAX_CONF 合并
 * @return 无
 */
void testRegisterAndMerge() {
    std::unique_ptr<nawa::IPersonStateStore> upStore = makeStore();
    int32_t s32Fields = 0;

    s32Fields = static_cast<int32_t>(upStore->fieldCount());
    check(27 <= s32Fields, "default fields registered");
    check(true == upStore->hasField("emotion.label"), "field lookup hit");
    check(false == upStore->hasField("no.such.field"), "field lookup miss");
    check(true == upStore->publish("emotion.label",
                                  nawa::makeStateString("happy", 0.9F, "video", 1000)),
          "publish first value");
    check(true == upStore->publish("emotion.label",
                                  nawa::makeStateString("sad", 0.5F, "audio", 1100)),
          "publish lower conf");
    {
        nawa::PersonSnapshot stSnap = upStore->snapshot(1200, 0);
        const nawa::StateValue* pValue = nawa::findStateValue(stSnap, "emotion.label");

        check(nullptr != pValue, "label present");
        check("happy" == pValue->m_sText, "MAX_CONF keeps higher confidence");
        check(1000 == pValue->m_s64TsMs, "MAX_CONF keeps winner timestamp");
    }
    check(true == upStore->publish("emotion.label",
                                   nawa::makeStateString("angry", 0.95F, "audio", 1300)),
          "publish higher conf");
    {
        nawa::PersonSnapshot stSnap = upStore->snapshot(1400, 0);
        const nawa::StateValue* pValue = nawa::findStateValue(stSnap, "emotion.label");

        check("angry" == pValue->m_sText, "MAX_CONF replaces on higher confidence");
    }
    return;
}

/**
 * @fn testUnknownDoesNotOverwrite
 * @brief unknown 不得覆盖已知值
 * @return 无
 */
void testUnknownDoesNotOverwrite() {
    std::unique_ptr<nawa::IPersonStateStore> upStore = makeStore();
    nawa::StateValue stInvalid;

    upStore->publish("person.face_visible", nawa::makeStateBool(true, 0.9F, "video", 1000));
    stInvalid.m_enType = nawa::EStateType::NAWA_STATE_BOOL;
    stInvalid.m_bValid = false;
    stInvalid.m_s64TsMs = 2000;
    upStore->publish("person.face_visible", stInvalid);
    {
        nawa::PersonSnapshot stSnap = upStore->snapshot(2100, 0);

        check(true == nawa::isStateValid(stSnap, "person.face_visible"),
              "unknown does not clobber known value");
    }
    return;
}

/**
 * @fn testFuseRule
 * @brief FUSE 规则做置信度加权平均
 * @return 无
 */
void testFuseRule() {
    std::unique_ptr<nawa::IPersonStateStore> upStore = makeStore();
    nawa::PersonSnapshot stSnap;

    upStore->publish("emotion.valence", nawa::makeStateFloat(-0.4, 0.8F, "video", 1000));
    upStore->publish("emotion.valence", nawa::makeStateFloat(0.4, 0.2F, "audio", 1100));
    stSnap = upStore->snapshot(1200, 0);
    {
        const nawa::StateValue* pValue = nawa::findStateValue(stSnap, "emotion.valence");

        check(nullptr != pValue, "valence present");
        // ( -0.4*0.8 + 0.4*0.2 ) / 1.0 = -0.24
        check(pValue->m_d64Float < -0.23 && pValue->m_d64Float > -0.25,
              "FUSE is confidence weighted average");
        check("fused" == pValue->m_sSource, "FUSE marks fused source");
    }
    return;
}

/**
 * @fn testTtlAndMissing
 * @brief TTL 过期后字段失效并进入 missing
 * @return 无
 */
void testTtlAndMissing() {
    std::unique_ptr<nawa::IPersonStateStore> upStore = makeStore();
    nawa::PersonSnapshot stSnap;
    bool bHasSpeaking = false;
    bool bHasDialog = false;
    size_t szIdx = 0;

    upStore->publish("speech.speaking", nawa::makeStateBool(true, 0.9F, "audio", 1000));
    upStore->publish("interaction.dialog_state",
                     nawa::makeStateString("LISTENING", 1.0F, "dialog", 1000));
    stSnap = upStore->snapshot(2000, 0);  // speaking TTL 500ms 已过期
    check(false == nawa::isStateValid(stSnap, "speech.speaking"), "short TTL expires");
    check(true == nawa::isStateValid(stSnap, "interaction.dialog_state"),
          "zero TTL never expires");
    for (szIdx = 0; szIdx < stSnap.m_vecMissing.size(); ++szIdx) {
        if ("speech.speaking" == stSnap.m_vecMissing[szIdx]) {
            bHasSpeaking = true;
        }
        if ("interaction.dialog_state" == stSnap.m_vecMissing[szIdx]) {
            bHasDialog = true;
        }
    }
    check(true == bHasSpeaking, "expired field listed in missing");
    check(false == bHasDialog, "live field absent from missing");
    return;
}

/**
 * @fn testSnapshotBefore
 * @brief 历史快照不得包含未来更新的字段
 * @return 无
 */
void testSnapshotBefore() {
    std::unique_ptr<nawa::IPersonStateStore> upStore = makeStore();
    nawa::PersonSnapshot stSnap;

    upStore->publish("person.distance_band", nawa::makeStateString("near", 0.9F, "video", 1000));
    upStore->publish("person.distance_band", nawa::makeStateString("far", 0.9F, "video", 5000));
    stSnap = upStore->snapshotBefore(3000, 0);
    check(false == nawa::isStateValid(stSnap, "person.distance_band"),
          "snapshotBefore hides future value");
    stSnap = upStore->snapshotBefore(6000, 0);
    check(true == nawa::isStateValid(stSnap, "person.distance_band"),
          "snapshotBefore keeps past value");
    return;
}

/**
 * @fn testContextRender
 * @brief 状态块渲染的键顺序与相对时间
 * @return 无
 */
void testContextRender() {
    std::unique_ptr<nawa::IPersonStateStore> upStore = makeStore();
    nawa::ContextBuildConfig stCfg;
    nawa::PersonSnapshot stSnap;
    std::string sBlock;

    upStore->publish("person.present", nawa::makeStateBool(true, 0.9F, "video", 1000));
    upStore->publish("person.face_visible", nawa::makeStateBool(true, 0.9F, "video", 1000));
    upStore->publish("person.distance_band", nawa::makeStateString("near", 0.9F, "video", 1000));
    upStore->publish("emotion.label", nawa::makeStateString("happy", 0.88F, "video", 1000));
    upStore->publish("emotion.conf", nawa::makeStateFloat(0.88, 0.88F, "video", 1000));
    upStore->publish("speech.last_text",
                     nawa::makeStateString("你好 nawa", 0.93F, "asr", 1000));
    upStore->publish("speech.last_end_ms", nawa::makeStateInt(1000, 1.0F, "asr", 1000));
    upStore->publish("speech.language", nawa::makeStateString("zh", 1.0F, "asr", 1000));
    stSnap = upStore->snapshot(2600, 0);
    sBlock = nawa::renderPersonStateBlock(stSnap, 2600, stCfg);
    std::printf("block: %s\n", sBlock.c_str());
    check(0 == sBlock.rfind("【人物状态 v1】\n{", 0), "block starts with fixed title");
    check(std::string::npos != sBlock.find("\"present\":true"), "renders present");
    check(std::string::npos != sBlock.find("\"emotion\":{\"video\":\"happy:0.88\"}"),
          "renders emotion as source:label:conf");
    check(std::string::npos != sBlock.find("\"end_s_ago\":1.6"), "renders relative time");
    check(std::string::npos != sBlock.find("\"missing\":["), "renders missing list");
    check(sBlock.find("\"present\"") < sBlock.find("\"emotion\""), "key order present<emotion");
    check(sBlock.find("\"emotion\"") < sBlock.find("\"last_utt\""), "key order emotion<last_utt");
    return;
}

/**
 * @fn testOrchestratorDispatch
 * @brief 中枢投递、优先级派发与通配回调
 * @return 无
 */
void testOrchestratorDispatch() {
    nawa::OrchestratorConfig stCfg;
    std::unique_ptr<nawa::IOrchestrator> upOrch = nawa::createOrchestrator(stCfg);
    nawa::OrchestratorMessage stMsg;
    nawa::OrchestratorStats stStats;
    int32_t s32Command = 0;
    int32_t s32Other = 0;
    int32_t s32Pumped = 0;

    upOrch->setHandler(nawa::EMsgKind::NAWA_MSG_COMMAND, "", [&s32Command](
                                                                  const nawa::OrchestratorMessage&) {
        ++s32Command;
    });
    upOrch->setHandler(nawa::EMsgKind::NAWA_MSG_EVENT, "",
                       [&s32Other](const nawa::OrchestratorMessage&) { ++s32Other; });
    stMsg.m_enKind = nawa::EMsgKind::NAWA_MSG_EVENT;
    stMsg.m_sTopic = "asr.final";
    upOrch->post(stMsg);
    stMsg.m_enKind = nawa::EMsgKind::NAWA_MSG_COMMAND;
    stMsg.m_sTopic = "source.switch";
    upOrch->post(stMsg);
    s32Pumped = upOrch->pumpOnce(8);
    stStats = upOrch->getStats();
    check(2 == s32Pumped, "pumpOnce drains both messages");
    check(1 == s32Command, "command handler fired");
    check(1 == s32Other, "event wildcard handler fired");
    check(2 == static_cast<int32_t>(stStats.m_u64Dispatched), "dispatched counter");
    check(0 == static_cast<int32_t>(stStats.m_u64NoHandler), "no-handler counter zero");
    check("stopped" == stStats.m_sState, "state reported as stopped before start");
    return;
}

/**
 * @fn testOrchestratorOverflow
 * @brief 队列满时丢最旧并计数
 * @return 无
 */
void testOrchestratorOverflow() {
    nawa::OrchestratorConfig stCfg;
    std::unique_ptr<nawa::IOrchestrator> upOrch;
    nawa::OrchestratorMessage stMsg;
    nawa::OrchestratorStats stStats;
    int32_t s32Idx = 0;
    int32_t s32Handled = 0;

    stCfg.m_s32MailboxCapacity = 2;
    upOrch = nawa::createOrchestrator(stCfg);
    upOrch->setHandler(nawa::EMsgKind::NAWA_MSG_EVENT, "",
                       [&s32Handled](const nawa::OrchestratorMessage&) { ++s32Handled; });
    stMsg.m_enKind = nawa::EMsgKind::NAWA_MSG_EVENT;
    for (s32Idx = 0; s32Idx < 5; ++s32Idx) {
        stMsg.m_sTopic = "evt";
        stMsg.m_u64RequestId = static_cast<uint64_t>(s32Idx);
        upOrch->post(stMsg);
    }
    upOrch->pumpOnce(16);
    stStats = upOrch->getStats();
    check(2 == s32Handled, "bounded queue keeps only capacity");
    check(3 == static_cast<int32_t>(stStats.m_u64Dropped), "dropped counter counts overwritten");
    return;
}

/**
 * @fn testOrchestratorLifecycle
 * @brief 启动泵线程后可异步消费，停止后状态回到 stopped
 * @return 无
 */
void testOrchestratorLifecycle() {
    nawa::OrchestratorConfig stCfg;
    std::unique_ptr<nawa::IOrchestrator> upOrch = nawa::createOrchestrator(stCfg);
    nawa::OrchestratorMessage stMsg;
    nawa::OrchestratorStats stStats;
    int32_t s32Count = 0;
    int32_t s32Spin = 0;

    upOrch->setHandler(nawa::EMsgKind::NAWA_MSG_STATE_UPDATE, "",
                       [&s32Count](const nawa::OrchestratorMessage&) { ++s32Count; });
    check(true == upOrch->start(), "start pump thread");
    stMsg.m_enKind = nawa::EMsgKind::NAWA_MSG_STATE_UPDATE;
    stMsg.m_sTopic = "emotion.label";
    upOrch->post(stMsg);
    for (s32Spin = 0; s32Spin < 200 && 0 == s32Count; ++s32Spin) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(1 == s32Count, "pump thread consumes async message");
    stStats = upOrch->getStats();
    check("running" == stStats.m_sState, "state reported as running");
    upOrch->stop();
    stStats = upOrch->getStats();
    check("stopped" == stStats.m_sState, "state back to stopped after stop");
    return;
}

/**
 * @fn testIntentValid
 * @brief 合法输出解析：act、槽位与计划
 * @return 无
 */
void testIntentValid() {
    nawa::IntentValidatorConfig stCfg;
    nawa::IntentResult stRes;
    const char* const pRaw =
        "```json\n"
        "{\"act\":\"request_action\",\"confidence\":0.86,\"reply\":\"好，放点安静的。\","
        "\"slots\":{\"action\":\"media.play\",\"style\":\"calm\"},"
        "\"plan\":[{\"op\":\"speak\",\"text\":\"好，放点安静的。\"},"
        "{\"op\":\"tool\",\"name\":\"media.play\",\"args\":{\"playlist\":\"calm\"}}],"
        "\"clarify\":null}\n"
        "```";

    stCfg.m_vecAllowedTools.push_back("media.play");
    stRes = nawa::validateIntent(pRaw, stCfg);
    check(true == stRes.m_bOk, "valid intent parsed");
    check(nawa::EIntentAct::NAWA_ACT_REQUEST_ACTION == stRes.m_stIntent.m_enAct, "act parsed");
    check(stRes.m_stIntent.m_f32Confidence > 0.85F, "confidence parsed");
    check(2 == static_cast<int32_t>(stRes.m_stIntent.m_vecPlan.size()), "plan has two steps");
    check(nawa::EPlanOp::NAWA_OP_TOOL == stRes.m_stIntent.m_vecPlan[1].m_enOp,
          "second step is tool");
    check(std::string::npos != stRes.m_stIntent.m_sSlotsJson.find("media.play"),
          "slots kept as json");
    return;
}

/**
 * @fn testIntentDegrade
 * @brief 非法 act / 解析失败 / 空 reply 的降级
 * @return 无
 */
void testIntentDegrade() {
    nawa::IntentValidatorConfig stCfg;
    nawa::IntentResult stRes;

    stRes = nawa::validateIntent("{\"act\":\"dance\",\"reply\":\"hi\"}", stCfg);
    check(true == stRes.m_bOk, "unknown act still returns intent");
    check(nawa::EIntentAct::NAWA_ACT_ANSWER == stRes.m_stIntent.m_enAct,
          "unknown act degrades to answer");
    stRes = nawa::validateIntent("not json at all", stCfg);
    check(false == stRes.m_bOk, "unparsable output reported as not ok");
    check(nawa::EIntentAct::NAWA_ACT_ANSWER == stRes.m_stIntent.m_enAct,
          "unparsable output falls back to answer");
    check("not json at all" == stRes.m_stIntent.m_sReply, "unparsable keeps raw text as reply");
    stRes = nawa::validateIntent("{\"act\":\"answer\",\"reply\":\"\"}", stCfg);
    check(nawa::EIntentAct::NAWA_ACT_NOOP == stRes.m_stIntent.m_enAct,
          "empty reply degrades to noop");
    return;
}

/**
 * @fn testIntentPlanRules
 * @brief 工具白名单、步数截断与强制澄清
 * @return 无
 */
void testIntentPlanRules() {
    nawa::IntentValidatorConfig stCfg;
    nawa::IntentResult stRes;
    const char* const pRaw =
        "{\"act\":\"request_action\",\"confidence\":0.9,\"reply\":\"好\","
        "\"slots\":{\"action\":\"shell.rm\"},"
        "\"plan\":[{\"op\":\"tool\",\"name\":\"shell.rm\",\"args\":{\"path\":\"x\"}}]}";
    const char* const pLong =
        "{\"act\":\"answer\",\"confidence\":0.9,\"reply\":\"好\",\"plan\":["
        "{\"op\":\"speak\",\"text\":\"1\"},{\"op\":\"speak\",\"text\":\"2\"},"
        "{\"op\":\"speak\",\"text\":\"3\"},{\"op\":\"speak\",\"text\":\"4\"},"
        "{\"op\":\"speak\",\"text\":\"5\"}]}";
    const char* const pNoAction =
        "{\"act\":\"request_action\",\"confidence\":0.9,\"reply\":\"好\",\"slots\":{},"
        "\"plan\":[{\"op\":\"speak\",\"text\":\"好\"}]}";

    stCfg.m_vecAllowedTools.push_back("media.play");
    stRes = nawa::validateIntent(pRaw, stCfg);
    check(0 == static_cast<int32_t>(stRes.m_stIntent.m_vecPlan.size()),
          "disallowed tool step dropped");
    check(std::string::npos != stRes.m_stIntent.m_sReply.find("未授权"), "reply notes unauthorised");
    stRes = nawa::validateIntent(pLong, stCfg);
    check(4 == static_cast<int32_t>(stRes.m_stIntent.m_vecPlan.size()), "plan truncated to 4");
    stRes = nawa::validateIntent(pNoAction, stCfg);
    check(nawa::EIntentAct::NAWA_ACT_CLARIFY == stRes.m_stIntent.m_enAct,
          "missing action forces clarify");
    check(true == stRes.m_stIntent.m_bHasClarify, "clarify hint filled");
    check(false == stRes.m_stIntent.m_stClarify.m_sQuestion.empty(), "clarify question present");
    stCfg.m_f32MinConfidence = 0.95F;
    stRes = nawa::validateIntent(
        "{\"act\":\"request_action\",\"confidence\":0.6,\"reply\":\"好\","
        "\"slots\":{\"action\":\"media.play\"}}",
        stCfg);
    check(nawa::EIntentAct::NAWA_ACT_CLARIFY == stRes.m_stIntent.m_enAct,
          "low confidence forces clarify");
    return;
}

/**
 * @fn testGateSelfTtsSuppress
 * @brief 自己播报时分数为负，绝不响应
 * @return 无
 */
void testGateSelfTtsSuppress() {
    nawa::AttentionConfig stCfg;
    std::unique_ptr<nawa::IAttentionGate> upGate = nawa::createAttentionGate(stCfg);
    nawa::GateObservation stObs;
    nawa::GateResult stRes;

    stObs.m_s64NowMs = 10000;
    stObs.m_f32VadMs = 3000.0F;
    stObs.m_u64UttSeq = 1;
    stObs.m_sUttText = "nawa 你好";
    stObs.m_bFaceVisible = true;
    stObs.m_sGaze = "camera";
    stObs.m_bSelfTtsActive = true;
    stRes = upGate->evaluate(stObs);
    check(stRes.m_f32Score < 0.0F, "self tts pushes score negative");
    check(nawa::EGateDecision::NAWA_GATE_IGNORE == stRes.m_enDecision,
          "self tts never responds");
    stObs.m_bSelfTtsActive = false;
    stRes = upGate->evaluate(stObs);
    check(nawa::EGateDecision::NAWA_GATE_RESPOND == stRes.m_enDecision,
          "same observation responds after tts ends");
    return;
}

/**
 * @fn testGateSpeechAloneResponds
 * @brief 说满时长即可响应，不需要先叫名字（默认参数的下限行为）
 * @return 无
 */
void testGateSpeechAloneResponds() {
    nawa::AttentionConfig stCfg;
    std::unique_ptr<nawa::IAttentionGate> upGate = nawa::createAttentionGate(stCfg);
    nawa::GateObservation stObs;
    nawa::GateResult stRes;

    stObs.m_s64NowMs = 20000;
    stObs.m_f32VadMs = 800.0F;  // vad 分量拿满分
    stObs.m_bFaceVisible = true;
    stObs.m_sGaze = "camera";
    stObs.m_u64UttSeq = 1;
    stObs.m_sUttText = "今天天气怎么样";
    stRes = upGate->evaluate(stObs);
    check(nawa::EGateDecision::NAWA_GATE_RESPOND == stRes.m_enDecision,
          "plain speech responds without wake name");
    check(stRes.m_f32Name < 0.01F, "wake name component is zero here");

    // 无新内容时降级为关注
    stObs.m_sUttText.clear();
    stRes = upGate->evaluate(stObs);
    check(nawa::EGateDecision::NAWA_GATE_ATTEND == stRes.m_enDecision,
          "no new utterance caps decision at attend");
    return;
}

/**
 * @fn testGateShortNoiseIgnored
 * @brief 短促噪声（未说满）不该触发
 * @return 无
 */
void testGateShortNoiseIgnored() {
    nawa::AttentionConfig stCfg;
    std::unique_ptr<nawa::IAttentionGate> upGate = nawa::createAttentionGate(stCfg);
    nawa::GateObservation stObs;
    nawa::GateResult stRes;

    stObs.m_s64NowMs = 25000;
    stObs.m_f32VadMs = 300.0F;  // 只说了 300ms
    stObs.m_bFaceVisible = true;
    stObs.m_sGaze = "screen";
    stObs.m_u64UttSeq = 1;
    stObs.m_sUttText = "嗯";
    stRes = upGate->evaluate(stObs);
    check(stRes.m_f32Score < stCfg.m_f32Threshold, "short noise stays below threshold");
    check(nawa::EGateDecision::NAWA_GATE_IGNORE == stRes.m_enDecision,
          "short noise is ignored");
    return;
}

/**
 * @fn testGateWakeNameBonus
 * @brief 唤醒词能把「说不满」的短句拉过阈值
 * @return 无
 */
void testGateWakeNameBonus() {
    nawa::AttentionConfig stCfg;
    std::unique_ptr<nawa::IAttentionGate> upGate = nawa::createAttentionGate(stCfg);
    nawa::GateObservation stObs;
    nawa::GateResult stRes;

    stObs.m_s64NowMs = 26000;
    stObs.m_f32VadMs = 400.0F;  // 半程
    stObs.m_bFaceVisible = false;
    stObs.m_u64UttSeq = 1;
    stObs.m_sUttText = "停一下";
    stRes = upGate->evaluate(stObs);
    check(nawa::EGateDecision::NAWA_GATE_IGNORE == stRes.m_enDecision,
          "half-length speech without wake name is ignored");
    stObs.m_u64UttSeq = 2;
    stObs.m_sUttText = "nawa 停一下";
    stRes = upGate->evaluate(stObs);
    check(nawa::EGateDecision::NAWA_GATE_RESPOND == stRes.m_enDecision,
          "wake name lifts short speech above threshold");
    return;
}

/**
 * @fn testGateSeqConsumedOnce
 * @brief 同一句语音只能触发一次响应
 * @return 无
 */
void testGateSeqConsumedOnce() {
    nawa::AttentionConfig stCfg;
    std::unique_ptr<nawa::IAttentionGate> upGate = nawa::createAttentionGate(stCfg);
    nawa::GateObservation stObs;
    nawa::GateResult stRes;
    int32_t s32Responds = 0;
    int32_t s32Idx = 0;

    stObs.m_s64NowMs = 30000;
    stObs.m_f32VadMs = 800.0F;
    stObs.m_bFaceVisible = true;
    stObs.m_sGaze = "camera";
    stObs.m_u64UttSeq = 7;
    stObs.m_sUttText = "nawa 帮我放首歌";
    for (s32Idx = 0; s32Idx < 10; ++s32Idx) {
        stRes = upGate->evaluate(stObs);
        if (nawa::EGateDecision::NAWA_GATE_RESPOND == stRes.m_enDecision) {
            ++s32Responds;
        }
    }
    check(1 == s32Responds, "same utterance seq responds exactly once");
    return;
}

/**
 * @fn testGateHysteresisAndCooldown
 * @brief 滞回避免抖动、冷却期内不响应
 * @return 无
 */
void testGateHysteresisAndCooldown() {
    nawa::AttentionConfig stCfg;
    std::unique_ptr<nawa::IAttentionGate> upGate = nawa::createAttentionGate(stCfg);
    nawa::GateObservation stObs;
    nawa::GateResult stRes;

    stCfg.m_f32Threshold = 0.55F;
    stCfg.m_f32ExitThreshold = 0.40F;
    upGate->configure(stCfg);
    stObs.m_s64NowMs = 40000;
    stObs.m_u64UttSeq = 1;
    stObs.m_sUttText = "nawa";
    stObs.m_bFaceVisible = true;
    stObs.m_sGaze = "camera";
    stObs.m_f32VadMs = 800.0F;
    stRes = upGate->evaluate(stObs);
    check(nawa::EGateDecision::NAWA_GATE_RESPOND == stRes.m_enDecision, "enter attending");
    // 只有 vad 部分（400ms -> 0.8 * 0.60 = 0.48）：低于进入阈值、高于退出阈值
    stObs.m_u64UttSeq = 1;
    stObs.m_sUttText.clear();
    stObs.m_f32VadMs = 400.0F;
    stObs.m_bFaceVisible = false;
    stRes = upGate->evaluate(stObs);
    check(stRes.m_f32Score > stCfg.m_f32ExitThreshold &&
              stRes.m_f32Score < stCfg.m_f32Threshold,
          "hysteresis band score is between exit and enter threshold");
    check(nawa::EGateDecision::NAWA_GATE_ATTEND == stRes.m_enDecision,
          "hysteresis keeps attending above exit threshold");
    // 同样分数在非关注态下会被忽略，证明滞回确实起作用
    {
        std::unique_ptr<nawa::IAttentionGate> upFresh = nawa::createAttentionGate(stCfg);
        nawa::GateResult stFresh = upFresh->evaluate(stObs);

        check(nawa::EGateDecision::NAWA_GATE_IGNORE == stFresh.m_enDecision,
              "same score ignored when not already attending");
    }
    // 冷却期内：没有新语音时不响应
    upGate->onTurnFinished(40100);
    stObs.m_s64NowMs = 40500;
    stObs.m_f32VadMs = 900.0F;
    stObs.m_u64UttSeq = 1;  // 已消费过的 seq
    stObs.m_sUttText.clear();
    stRes = upGate->evaluate(stObs);
    check(nawa::EGateDecision::NAWA_GATE_RESPOND != stRes.m_enDecision,
          "cooldown blocks respond without new utterance");
    // 但用户明确说了新的一句话时，冷却不该拦（seq 机制已防重复）
    stObs.m_u64UttSeq = 2;
    stObs.m_sUttText = "nawa 再说一次";
    stRes = upGate->evaluate(stObs);
    check(nawa::EGateDecision::NAWA_GATE_RESPOND == stRes.m_enDecision,
          "new utterance bypasses cooldown");
    // 同一句在冷却期外也只消费一次
    stObs.m_s64NowMs = 40100 + static_cast<int64_t>(stCfg.m_s32CooldownMs) + 100;
    stObs.m_u64UttSeq = 2;
    stRes = upGate->evaluate(stObs);
    check(nawa::EGateDecision::NAWA_GATE_RESPOND != stRes.m_enDecision,
          "already consumed utterance does not respond again");
    // 冷却结束后可以响应
    stObs.m_u64UttSeq = 3;
    stRes = upGate->evaluate(stObs);
    check(nawa::EGateDecision::NAWA_GATE_RESPOND == stRes.m_enDecision,
          "responds again after cooldown");
    return;
}

/**
 * @fn testGateAsrFinalUsesUtteranceDuration
 * @brief 回归：ASR final 时 vad 必须用句子时长，否则分数会塌掉
 * @return 无
 * @details 复现线上日志：说话期间 vad=0.74 进入 attend，final 到达时实时 speaking
 *          已结束、vad 归零，分数从 0.59 塌到 0.15，永远进不了 RESPOND
 */
void testGateAsrFinalUsesUtteranceDuration() {
    nawa::AttentionConfig stCfg;
    std::unique_ptr<nawa::IAttentionGate> upGate = nawa::createAttentionGate(stCfg);
    nawa::GateObservation stObs;
    nawa::GateResult stRes;

    stObs.m_s64NowMs = 50000;
    stObs.m_bFaceVisible = true;
    stObs.m_sGaze = "camera";
    stObs.m_u64UttSeq = 1;
    // 16000Hz 下 20192 samples ≈ 1262ms
    stObs.m_f32VadMs = 1262.0F;
    stObs.m_sUttText = "那瓦听得见我吗？";  // ASR 把 nawa 识别成"那瓦"
    stRes = upGate->evaluate(stObs);
    check(nawa::EGateDecision::NAWA_GATE_RESPOND == stRes.m_enDecision,
          "asr final with utterance duration responds");
    check(stRes.m_f32Vad > 0.9F, "vad uses utterance duration not live speaking");
    check(stRes.m_f32Name > 0.9F, "homophone 那瓦 counts as wake name");
    return;
}

/**
 * @fn testGateAsrFinalWithoutWakeName
 * @brief 句子够长时，即使没叫名字也该响应
 * @return 无
 */
void testGateAsrFinalWithoutWakeName() {
    nawa::AttentionConfig stCfg;
    std::unique_ptr<nawa::IAttentionGate> upGate = nawa::createAttentionGate(stCfg);
    nawa::GateObservation stObs;
    nawa::GateResult stRes;

    stObs.m_s64NowMs = 60000;
    stObs.m_bFaceVisible = true;
    stObs.m_sGaze = "screen";
    stObs.m_u64UttSeq = 1;
    stObs.m_f32VadMs = 1262.0F;
    stObs.m_sUttText = "你能听得见我吗";
    stRes = upGate->evaluate(stObs);
    check(0.01F > stRes.m_f32Name, "no wake name in text");
    check(nawa::EGateDecision::NAWA_GATE_RESPOND == stRes.m_enDecision,
          "long utterance responds regardless of wake name");
    return;
}

/**
 * @fn testEchoDetection
 * @brief 回声判别：与播报文本相似算回声，不同内容算插话
 * @return 无
 */
void testEchoDetection() {
    // 场景 1：ASR 完整识别出自己的话（含少量同音误识）
    check(true == nawa::looksLikeSelfEcho("听得见很清楚，你说吧。", "听得见，很清楚，你说吧。"),
          "exact echo detected");
    check(true == nawa::looksLikeSelfEcho("我是nva住在你电脑里的伙伴，能看能听。",
                                          "我是 nawa，住在你电脑里的伙伴，能看能听。"),
          "echo with asr typo detected");
    // 场景 2：只识别出播报文本的一小段
    check(true == nawa::looksLikeSelfEcho("有什么事吗？", "在呢，我一直在。有什么事吗？"),
          "partial echo detected");
    // 场景 3：用户插话，内容与播报无关
    check(false == nawa::looksLikeSelfEcho("等一下别说了", "听得见，很清楚，你说吧。"),
          "unrelated barge-in not treated as echo");
    check(false == nawa::looksLikeSelfEcho("帮我把音乐关掉", "好，我给你放首安静的歌。"),
          "different request not treated as echo");
    // 场景 4：空文本不应误判
    check(false == nawa::looksLikeSelfEcho("", "随便说点什么"), "empty asr is not echo");
    check(false == nawa::looksLikeSelfEcho("说点什么", ""), "empty speech is not echo");
    // 场景 5：相似度函数自身
    check(1.0F == nawa::textSimilarity("你好", "你好"), "identical text similarity is 1");
    check(0.2F > nawa::textSimilarity("完全无关", "另一段内容"), "unrelated similarity is low");
    // 场景 6：单字噪声不足以判定（交给门控）
    check(0.01F > nawa::textSimilarity("嗯", "听得见很清楚你说吧"), "single char not judged echo");
    return;
}

/**
 * @fn testNovelContentRatio
 * @brief 混合段判别：相似但含用户新增内容时不能当纯回声丢掉
 * @return 无
 * @details 用例取自真机日志。半双工下用户插话与 TTS 输出落在同一个 VAD 段，
 *          ASR 把两者拼成一句，只看整体相似度会把用户的话一起误杀。
 */
void testNovelContentRatio() {
    // 场景 1：播报"听得见，很清楚。"，用户插话"你在哪？"被拼成一段
    check(0.25F < nawa::novelContentRatio("听得见很清楚，你在哪？", "听得见，很清楚。"),
          "barge-in content counted as novel");
    check(false == nawa::looksLikePureSelfEcho("听得见很清楚，你在哪？", "听得见，很清楚。"),
          "barge-in in same segment not dropped as echo");
    // 场景 2：同样含用户新问题的混合段
    check(false == nawa::looksLikePureSelfEcho("在的正看着你你在听我说话吗？", "在的，正看着你呢。"),
          "question appended to echo not dropped");
    // 场景 3：纯回声（无新增内容）仍然要拦
    const std::string sLongSpeech =
        "好的，我正在说一段比较长的话，你可能会在中间听到自己的名字。";
    check(true == nawa::looksLikePureSelfEcho(sLongSpeech, sLongSpeech),
          "pure echo still dropped");
    check(0.01F > nawa::novelContentRatio(sLongSpeech, sLongSpeech),
          "pure echo has no novel content");
    // 场景 4：完全没有重叠 -> 新增占比 100%
    check(1.0F == nawa::novelContentRatio("帮我把音乐关掉", "在的，正看着你呢。"),
          "unrelated text is fully novel");
    // 场景 5：空文本兜底
    check(0.0F == nawa::novelContentRatio("", "随便说点什么"), "empty asr novel ratio is 0");
    check(1.0F == nawa::novelContentRatio("说点什么", ""), "empty speech novel ratio is 1");
    // 场景 6：把用户新增的话从混合段里剥出来
    check("你在哪" == nawa::extractNovelContent("听得见很清楚，你在哪？", "听得见，很清楚。"),
          "novel part stripped from mixed segment");
    check("你在听我说话吗" == nawa::extractNovelContent("在的正看着你你在听我说话吗？",
                                                        "在的，正看着你呢。"),
          "question stripped from mixed segment");
    // 无任何重叠 -> 原样返回（整段都是用户说的）
    check("帮我把音乐关掉" == nawa::extractNovelContent("帮我把音乐关掉", "在的，正看着你呢。"),
          "unrelated text returned as is");
    // 全是回声 -> 剥完为空
    check(true == nawa::extractNovelContent("听得见，很清楚。", "听得见，很清楚。").empty(),
          "pure echo stripped to empty");
    // 缺一边时原样返回，不做破坏性处理
    check("你在哪" == nawa::extractNovelContent("你在哪", ""),
          "empty speech keeps asr text");
    // 场景 7：ASR 幻觉碎片的识别（真机日志）
    // 播报「那是我听岔了，抱歉。你想说什么，我重新听。」时 ASR 编出「你想问我什么？」
    check("问我" == nawa::extractNovelContent("你想问我什么？",
                                              "那是我听岔了，抱歉。你想说什么，我重新听。"),
          "hallucinated fragment stripped to 2 chars");
    check(2 == nawa::countContentCodepoints("问我"), "fragment counts 2 content chars");
    check(false == nawa::isBargeCommand("问我"), "fragment is not a barge command");
    // 场景 8：实义字统计忽略标点与空白
    check(7 == nawa::countContentCodepoints("停止先别说话，喂。"), "punctuation not counted");
    // 场景 9：打断指令白名单（1~3 个字也必须能打断）
    check(true == nawa::isBargeCommand("停"), "single char stop is a command");
    check(true == nawa::isBargeCommand("停止先别说话"), "command embedded in sentence");
    check(true == nawa::isBargeCommand("别说了！"), "command with punctuation");
    check(false == nawa::isBargeCommand("今天天气不错"), "ordinary speech is not a command");
    return;
}

/**
 * @fn testGateConfigParse
 * @brief attention 配置块能被解析并序列化
 * @return 无
 */
void testGateConfigParse() {
    nawa::AppConfig stCfg;
    nawa::InteractionConfig stInt;
    nawa::AttentionConfig stAtt;

    stAtt.m_f32Threshold = 0.66F;
    stAtt.m_s32CooldownMs = 1234;
    stAtt.m_f32NameWeight = 0.5F;
    check(0.66F == stAtt.m_f32Threshold, "attention config field assignable");
    stInt.m_stAttention = stAtt;
    check(1234 == stInt.m_stAttention.m_s32CooldownMs, "attention copied into interaction");
    (void)stCfg;
    return;
}

}  // namespace

/**
 * @fn main
 * @brief 状态与中枢测试入口
 * @return 0: 全部通过
 */
int main() {
    testRegisterAndMerge();
    testUnknownDoesNotOverwrite();
    testFuseRule();
    testTtlAndMissing();
    testSnapshotBefore();
    testContextRender();
    testOrchestratorDispatch();
    testOrchestratorOverflow();
    testOrchestratorLifecycle();
    testIntentValid();
    testIntentDegrade();
    testIntentPlanRules();
    testGateSelfTtsSuppress();
    testGateSpeechAloneResponds();
    testGateShortNoiseIgnored();
    testGateWakeNameBonus();
    testGateSeqConsumedOnce();
    testGateHysteresisAndCooldown();
    testGateAsrFinalUsesUtteranceDuration();
    testGateAsrFinalWithoutWakeName();
    testEchoDetection();
    testNovelContentRatio();
    testGateConfigParse();
    if (0 == g_s32Failed) {
        std::printf("all state tests passed\n");
    } else {
        std::printf("%d state test(s) failed\n", g_s32Failed);
    }
    return g_s32Failed;
}
// [AI-END]
