/**
 * @file test_dialog.cpp
 * @brief 用本地模型替身验证对话记忆、执行边界和调试接口
 * @date 2026-12-17
 */
#include "nawa/audio/wake_runtime.h"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include "nawa/workspace/workspace_tools.h"
#include "nawa/workspace/workspace_journal.h"
#include <cstdlib>
#ifdef _MSC_VER
#include <crtdbg.h>
#endif
#include "nawa/memory/memory_store.h"
#include <cstdio>
#include <thread>

#include "httplib.h"
#include "nlohmann/json.hpp"
#include "nawa/control/control_api.h"
#include "nawa/dialog/dialog_engine.h"
#include "nawa/dialog/intent_validator.h"

namespace {
using Json = nlohmann::json;
const char* const kAction = R"({"act":"request_action","confidence":0.95,"slots":{"action":"use_voice"},"reply":"我试试。","plan":[{"op":"tool","name":"use_voice","args":{"name":"小陈"}}]})";

/** @brief 注入误判，确保非动作、低置信度、冲突与空参数均无可执行步骤。
 * @return 全部拦截时返回 true
 */
bool testGuards() {
    nawa::IntentValidatorConfig stCfg;
    Json jBase = Json::parse(kAction);
    Json jTest;
    nawa::IntentResult stResult;
    bool bRet = true;

    stCfg.m_vecAllowedTools = {"use_voice","clone_voice"};
    for (int32_t s32Idx = 0; s32Idx < 11; ++s32Idx) {
        jTest = jBase;
        switch (s32Idx) {
            case 0: jTest["act"] = "noop"; break;
            case 1: jTest["act"] = "answer"; break;
            case 2: jTest["act"] = "confirm"; break;
            case 3: jTest["act"] = "clarify"; break;
            case 4: jTest["act"] = "greet"; break;
            case 5: jTest["confidence"] = 0.1; break;
            case 6: jTest["plan"].push_back(jBase["plan"][0]); break;
            case 7: jTest["slots"]["action"] = "clone_voice"; break;
            case 8: jTest["plan"][0]["args"]["name"] = " "; break;
            case 9: jTest["plan"][0]["name"] = "unknown"; break;
            default: jTest["plan"].clear(); jTest["slots"]["action"] = "unknown"; break;
        }
        stResult = nawa::validateIntent(jTest.dump(), stCfg);
        bRet = bRet && stResult.m_stIntent.m_vecPlan.empty() &&
               !Json::parse(stResult.m_stIntent.m_sSlotsJson).contains("action");
    }
    return bRet;
}

/** @brief 使用回环地址提供固定模型响应。
 * @param[in] stReq 输入请求
 * @param[out] stRes 模型响应
 * @return 无
 */
void fakeModel(const httplib::Request& stReq, httplib::Response& stRes) {
    Json jMessages = Json::parse(stReq.body)["messages"];
    Json jAnswer;
    std::string sText = kAction;

    if ("换个音色" == jMessages.back()["content"]) {
        sText = R"({"act":"clarify","reply":"想用谁的声音？","slots":{"pending_action":"use_voice"},"clarify":{"question":"想用谁的声音？","missing":["name"]}})";
    }
    jAnswer["choices"][0]["message"]["content"] = sText;
    stRes.set_content(jAnswer.dump(), "application/json");
    return;
}
}  // namespace

/** @brief 完整回合及隔离模拟测试。
 * @return 0 表示成功
 */
bool testLocalMemory() {
    const auto pathTemp = std::filesystem::temp_directory_path() /
        ("nawa-memory-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    nawa::MemoryConfig stConfig;
    std::error_code ecCleanup;
    bool bPassed = false;

    stConfig.m_sPath = (pathTemp / "test.db").u8string();
    {
        nawa::MemoryStore stStore;
        if (stStore.open(stConfig)) {
            const auto jSaved = stStore.applyOperation({{"op","save"},{"category","基础信息"},
                {"key","称呼"},{"value","北辰"},{"explicit",true}});
            const auto jDefault = stStore.promptContext();
            const bool bDefaultShared = jDefault.size() == 1 && jDefault[0]["value"] == "北辰";
            const auto jShared = stStore.manage({{"op","save"},{"category","交流习惯"},
                {"key","回复风格"},{"value","简洁"},{"shared",false}});
            const auto jContext = stStore.promptContext();
            const auto jBackup = stStore.manage({{"op","backup"}});
            bPassed = jSaved["ok"] == true && bDefaultShared && jShared["ok"] == true &&
                jContext.size() == 1 && jContext[0]["value"] == "北辰" && jBackup["ok"] == true &&
                stStore.manage({{"op","clear"},{"confirm",true}})["ok"] == true &&
                stStore.manage({{"op","restore"},{"backup",jBackup["backup"]},{"confirm",true}})["ok"] == true &&
                stStore.promptContext() == jContext;
        }
    }
    std::filesystem::remove_all(pathTemp, ecCleanup);
    return bPassed;
}

int main() {
    {
        nawa::WakeRuntime runtime;
        runtime.echo=true;
        runtime.proactive=true;
        runtime.gazeWake=true;
        runtime.observePresence(false,false,1000);
        runtime.observePresence(true,true,62000);
        runtime.observePresence(true,true,63000);
        if (runtime.returnEvent!=62000 || runtime.gazeUntil!=65000) return 1;
        runtime.playbackEnd=10000;
        if (!runtime.overlap(8800) || runtime.overlap(11000)) return 1;
        runtime.speaking=true;
        std::vector<int16_t> pcm(1600);
        std::vector<float> mic(320);
        for(int i=0;i<1600;++i) pcm[i]=static_cast<int16_t>(((i/4)*7919)%20000-10000);
        for(int i=0;i<320;++i) mic[i]=pcm[800+i]/65536.f;
        runtime.render(pcm.data(),1600,16000);
        runtime.cancel(mic.data(),320);
        if (runtime.echoes!=1 || std::any_of(mic.begin(),mic.end(),[](float v){return std::abs(v)>0.001f;})) return 1;
    }
#ifdef _MSC_VER
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    httplib::Server stServer;
    nawa::ControlContext stCtx;
    nawa::InteractionConfig stCfg;
    nawa::PersonSnapshot stSnap;
    std::atomic<int> s32Calls{0};
    std::atomic<int> s32Done{0};
    std::atomic<int> s32ModelCalls{0};
    int s32Before = 0;
    int s32Port = stServer.bind_to_any_port("127.0.0.1");
    int s32Ret = 1;
    std::string sErr;
    std::unique_ptr<nawa::IDialogEngine> upEngine;
    std::thread stThread;
    Json jTurns;
    Json jMessages;
    Json jResult;
    httplib::Client stClient("127.0.0.1", s32Port);

    stCfg.m_stLlm.m_sBaseUrl = "http://127.0.0.1:" + std::to_string(s32Port);
    const auto pathHttpMemory = std::filesystem::temp_directory_path() /
        ("nawa-memory-http-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    stCfg.m_stMemory.m_sPath = (pathHttpMemory / "test.db").u8string();
    stCfg.m_stWorkspace.m_bEnabled = true;
    stCfg.m_stWorkspace.m_vecPlugins={"browser","office","git"}; // Explicit opt-in for plugin regression cases.
    stCfg.m_stWorkspace.m_s32MaxSteps = 5;
    stCfg.m_stWorkspace.m_sDirectory = (pathHttpMemory / "workspace").u8string();
    stCfg.m_stWorkspace.m_sProjectDirectory = (pathHttpMemory / "project").u8string();
    stCfg.m_stMemory.m_bAutoLearn = false;
    stCfg.m_stMemory.m_bCloudContext = true;
    stCfg.m_stTts.m_sEngine = "none";
    stCfg.m_stVoiceClone.m_bEnabled = true;
    upEngine = nawa::createDialogEngine(stCfg);
    upEngine->setToolHandler([&](const std::string&, const std::string&) {
        ++s32Calls;
        return "没有叫小陈的音色。";
    });
    upEngine->setTurnHandler([&](const nawa::DialogTurnResult&) { ++s32Done; });
    stCtx.m_pDialog = upEngine.get();
    stCtx.m_pInteractionCfg = &stCfg;
    stServer.Post("/chat/completions", [&](const httplib::Request& stReq, httplib::Response& stRes) {
        Json jMessages = Json::parse(stReq.body)["messages"];

        ++s32ModelCalls;
        const auto sInput = jMessages.back()["content"].get<std::string>();
        const auto jFeedback = Json::parse(sInput, nullptr, false);
        if(jFeedback.is_object() && jFeedback.contains("event")) {
            Json answer={{"act","answer"},{"confidence",1.0},{"reply","在呀！"},{"plan",Json::array()}};
            stRes.set_content(Json{{"choices",Json::array({{{"message",{{"content",answer.dump()}}}}})}}.dump(),"application/json");
            return;
        }
        if (jFeedback.is_object() && jFeedback.contains("last_result")) {
            Json report = {{"act","answer"},{"confidence",0.99},{"plan",Json::array()},
                {"slots",Json::object()},{"workspace_outcome","incomplete"},{"reply","目录已读取，结果未确认。"}};
            stRes.set_content(Json{{"choices",Json::array({{{"message",{{"content",report.dump()}}}}})}}.dump(),"application/json");
            return;
        }
        if (jFeedback.is_object() && jFeedback.contains("workspace_result") &&
            std::any_of(jMessages.begin(),jMessages.end(),[](const Json& m){ return m["content"]=="验证截断反馈"; })) {
            stRes.set_content(R"({"choices":[{"finish_reason":"length","message":{"content":""}}]})","application/json");
            return;
        }
        if ("验证截断反馈" == sInput || "整理两份资料并生成周报" == sInput || "验证工作区步数限制" == sInput ||
            "验证取消工作区任务" == sInput ||
            (jFeedback.is_object() && jFeedback.contains("workspace_result"))) {
            Json jIntent = {{"act","answer"},{"reply","周报已生成并核对。"},{"confidence",0.95},
                            {"workspace_outcome","completed"},
                            {"slots",Json::object()},{"plan",Json::array()}};
            std::string sTool;
            Json jArgs = Json::object();
            const bool bLimit = std::any_of(jMessages.begin(), jMessages.end(), [](const Json& jMessage) {
                return jMessage["content"] == "验证工作区步数限制";
            });
            const bool bCancel = std::any_of(jMessages.begin(), jMessages.end(), [](const Json& jMessage) {
                return jMessage["content"] == "验证取消工作区任务";
            });
            if (bCancel && jFeedback.is_object()) {
                const auto jSaved = nawa::loadWorkspaceTasks(stCfg.m_stWorkspace);
                if (!jSaved["tasks"].empty()) {
                    upEngine->cancelWorkspaceTask(jSaved["tasks"][0]["id"].get<std::string>());
                }
                sTool = "workspace.create";
                jArgs = {{"name","should-not-exist.md"},{"content","取消后不应生成"}};
            } else if (bLimit || bCancel || "验证截断反馈" == sInput) {
                sTool = "workspace.list";
            } else if ("整理两份资料并生成周报" == sInput) {
                sTool = "workspace.list";
            } else if (jFeedback["tool"] == "workspace.list") {
                sTool = "workspace.read";
                jArgs["name"] = "progress.md";
            } else if (jFeedback["tool"] == "workspace.read" && jFeedback["workspace_result"]["name"] == "progress.md") {
                sTool = "workspace.read";
                jArgs["name"] = "tests.md";
            } else if (jFeedback["tool"] == "workspace.read" && jFeedback["workspace_result"]["name"] == "tests.md") {
                sTool = "workspace.create";
                jArgs = {{"name","weekly.md"},{"content","完成导出功能，测试全部通过。"}};
            } else if (jFeedback["tool"] == "workspace.create") {
                sTool = "workspace.read";
                jArgs["name"] = "weekly.md";
            } else if (jFeedback["workspace_result"]["content"] != "完成导出功能，测试全部通过。") {
                jIntent["reply"] = "回读失败。";
            }
            if (!sTool.empty()) {
                jIntent["act"] = "request_action";
                jIntent["reply"] = "继续处理。";
                jIntent["slots"]["action"] = sTool;
                jIntent["plan"].push_back({{"op","tool"},{"name",sTool},{"args",jArgs}});
            }
            const Json jResponse = {{"choices",Json::array({{{"message",{{"content",jIntent.dump()}}}}})}};
            stRes.set_content(jResponse.dump(),"application/json");
            return;
        }
        for (const auto& jMessage : jMessages) {
            if ("assistant" == jMessage["role"]) {
                const Json jHistory = Json::parse(jMessage["content"].get<std::string>(), nullptr, false);
                if (!jHistory.is_object() || "answer" != jHistory.value("act", "") ||
                    !jHistory.contains("plan") || !jHistory["plan"].empty()) {
                    stRes.status = 422;
                    return;
                }
            }
        }
        if ("空白响应" == jMessages.back()["content"]) {
            stRes.set_content(R"({"choices":[{"finish_reason":"stop","message":{"content":"  \n\t "}}]})",
                              "application/json");
            return;
        }
        if ("普通问答" == jMessages.back()["content"]) {
            stRes.set_content(R"({"choices":[{"finish_reason":"length","message":{"content":null}}]})",
                              "application/json");
            return;
        }
        if ("取消" == jMessages.back()["content"] || "娜娃，取消！" == jMessages.back()["content"] ||
            "插话测试" == jMessages.back()["content"]) {
            if ("插话测试" == jMessages.back()["content"]) {
                upEngine->submit(stSnap, 105, "娜娃，取消！");
                stRes.set_content(R"({"choices":[{"message":{"content":"{\"act\":\"noop\",\"reply\":\"\"}"}}]})",
                                  "application/json");
            } else {
                stRes.set_content(R"({"choices":[{"message":{"content":"{\"act\":\"answer\",\"reply\":\"好，先不弄了。\"}"}}]})",
                                  "application/json");
            }
            return;
        }
        if ("你现在能不能看见我？" == jMessages.back()["content"] ||
            "娜娃，你能看见我吗？" == jMessages.back()["content"]) {
            const auto sSystem = jMessages.front()["content"].get<std::string>();
            const std::string sReply = sSystem.find("\"face\":\"visible\"") != std::string::npos ?
                "看得见，我检测到你的脸了。" : sSystem.find("\"face\":\"none\"") != std::string::npos ?
                "我这会儿还没检测到人脸。" : "我这边暂时没有可用的人脸检测结果，还不能确认你在不在镜头里。";
            stRes.set_content(Json{{"choices",Json::array({{{"message",{{"content",Json{{"act","answer"},{"reply",sReply}}.dump()}}}}})}}.dump(),"application/json");
            return;
        }
        if ("那我现在是什么心情？" == jMessages.back()["content"]) {
            stRes.set_content(R"({"choices":[{"finish_reason":"stop","message":{"content":"光看表情我还说不准。"}}]})",
                              "application/json");
            return;
        }
        if ("损坏响应" == jMessages.back()["content"]) {
            stRes.set_content(R"({"choices":[{"finish_reason":"stop","message":{"content":"{\"act\":\"request_action\""}}]})",
                              "application/json");
            return;
        }
        const std::string sLast = jMessages.back()["content"];
        Json jMemory;
        std::string sReply;
        if ("往后就管我叫北辰吧" == sLast) {
            sReply = "以后就叫你北辰啦。";
            jMemory = {{"op","save"},{"category","基础信息"},{"key","称呼"},
                       {"value","北辰"},{"explicit",true}};
        } else if ("你心里给我留的称呼是什么" == sLast) {
            const auto sSystem = jMessages.front()["content"].get<std::string>();
            sReply = sSystem.find("\"value\":\"北辰\"") != std::string::npos ? "北辰，我当然记得你呀！" : "不知道";
            jMemory = Json::object();
        } else if ("把我的称呼从记忆里删除" == sLast) {
            sReply = "好，已经忘掉这个称呼啦。";
            const auto jEntries = Json::parse(upEngine->manageMemory("{}"))["entries"];
            jMemory = {{"op","delete"},{"id",jEntries[0]["id"]},{"explicit",true}};
        }
        if (!jMemory.is_null()) {
            const Json jIntent = {{"act","answer"},{"reply",sReply},{"confidence",0.95},
                                  {"slots",Json::object()},{"plan",Json::array()},{"memory_op",jMemory.empty() ? Json() : jMemory}};
            stRes.set_content(Json{{"choices",Json::array({{{"message",{{"content",jIntent.dump()}}}}})}}.dump(),
                              "application/json");
            return;
        }
        fakeModel(stReq, stRes);
    });
    nawa::registerControlRoutes(stServer, stCtx);
    do {
        if (0 >= s32Port || !testGuards() || !testLocalMemory() || !upEngine->start(sErr)) {
            break;
        }
        stThread = std::thread([&]() { stServer.listen_after_bind(); });
        stServer.wait_until_ready();
        const auto emptyWav=stClient.Get("/api/runtime/sample.wav");
        const auto denied=stClient.Post("/api/runtime/compare",{{"Host","example.invalid"}},"","application/json");
        if(!emptyWav || emptyWav->status!=404 || !denied || denied->status!=403) break;
        {
            auto& rt=nawa::wakeRuntime();
            std::lock_guard<std::mutex> lock(rt.sampleMutex);
            rt.sampleWav="RIFF";
        }
        const auto sample=stClient.Get("/api/runtime/sample.wav");
        if(!sample || sample->body!="RIFF" || sample->get_header_value("Cache-Control")!="no-store") break;
        const auto stSpoof = stClient.Get("/api/memory", {{"Host", "example.invalid"}});
        const auto stRemoteInput = stClient.Post("/api/dialog/input", {{"Host", "example.invalid"}},
                                                 R"({"text":"忘掉称呼"})", "application/json");
        if (!stSpoof || 403 != stSpoof->status || !stRemoteInput || 403 != stRemoteInput->status) {
            break;
        }
        const auto stSave = stClient.Post("/api/memory",
            R"({"op":"save","category":"基础信息","key":"称呼","value":"测试用户","shared":true})", "application/json");
        const auto stList = stClient.Get("/api/memory");
        if (!stSave || !stList || !Json::parse(stSave->body).value("ok", false) ||
            "测试用户" != Json::parse(stList->body)["entries"][0]["value"]) {
            break;
        }
        for (const char* pText : {"换个音色","小陈","取消"}) {
            int s32Before = s32Done.load();
            upEngine->submit(stSnap, 100 + s32Before, pText);
            for (int s32Idx = 0; s32Idx < 300 && s32Before == s32Done; ++s32Idx) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        jTurns = Json::parse(stClient.Get("/api/dialog/traces")->body);
        if (3 != jTurns.size() || 1 != s32Calls || "answer" != jTurns[0]["act"] ||
            !jTurns[0]["tool"].is_null() || "没有叫小陈的音色。" != jTurns[1]["tool"]["notice"] ||
            std::string::npos == jTurns[1]["messages"][0]["content"].get<std::string>().find("\"pending\"") ||
            std::string::npos == jTurns[0]["messages"][0]["content"].get<std::string>().find("没有叫小陈") ||
            "想用谁的声音？" != Json::parse(jTurns[1]["messages"][2]["content"].get<std::string>())["reply"]) {
            break;
        }
        jMessages = jTurns[1]["messages"];
        jMessages[2]["content"] = kAction;  // 旧版 JSON 历史里的动作应被剥离
        jResult = Json::parse(stClient.Post("/api/dialog/simulate", jMessages.dump(), "application/json")->body);
        if ("request_action" != jResult["act"] || 1 != s32Calls || 6 != upEngine->history().size() ||
            jTurns != Json::parse(upEngine->traces()) ||
            400 != stClient.Post("/api/dialog/simulate", "[{},{}]", "application/json")->status) {
            break;
        }
        upEngine->submit(stSnap, 104, "插话测试");
        for (int s32Idx = 0; s32Idx < 300 && 5 > s32Done; ++s32Idx) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        jTurns = Json::parse(upEngine->traces());
        if (5 != s32Done || 1 != s32Calls || "noop" != jTurns[1]["act"]) {
            break;
        }
        s32Before = s32ModelCalls.load();
        for (int s32Idx = 0; 3 > s32Idx; ++s32Idx) {
            int s32Target = 6 + s32Idx;
            nawa::PersonSnapshot stFace;
            if (2 != s32Idx) {
                stFace.m_mapFields["person.face_visible"] =
                    nawa::makeStateBool(0 == s32Idx, 1.0F, "test", 106);
            }
            upEngine->submit(stFace, 106, 0 == s32Idx ? "你现在能不能看见我？" : "娜娃，你能看见我吗？");
            for (int s32Wait = 0; s32Wait < 300 && s32Target > s32Done; ++s32Wait) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        jTurns = Json::parse(upEngine->traces());
        if (8 != jTurns.size() || s32Before + 3 != s32ModelCalls ||
            "llm" != jTurns[0]["source"] || jTurns[0]["messages"].empty() ||
            "我这边暂时没有可用的人脸检测结果，还不能确认你在不在镜头里。" != jTurns[0]["reply"] ||
            "我这会儿还没检测到人脸。" != jTurns[1]["reply"] ||
            "看得见，我检测到你的脸了。" != jTurns[2]["reply"]) {
            break;
        }
        upEngine->submit(stSnap, 107, "普通问答");
        for (int s32Idx = 0; s32Idx < 300 && 9 > s32Done; ++s32Idx) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        jTurns = Json::parse(upEngine->traces());
        if (9 != jTurns.size() || "length" != jTurns[0]["finish_reason"] ||
            "我收到你的话了，刚才没能生成有效的回复。" != jTurns[0]["reply"] || 1 != s32Calls) {
            break;
        }
        upEngine->submit(stSnap, 108, "那我现在是什么心情？");
        upEngine->submit(stSnap, 109, "损坏响应");
        for (int s32Idx = 0; s32Idx < 300 && 11 > s32Done; ++s32Idx) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        jTurns = Json::parse(upEngine->traces());
        if (11 != jTurns.size() || 1 != s32Calls ||
            "我收到你的话了，刚才没能生成有效的回复。" != jTurns[0]["reply"] ||
            "光看表情我还说不准。" != jTurns[1]["reply"] ||
            "answer" != jTurns[1]["act"] || !jTurns[1]["plan"].empty() ||
            jTurns[1]["parsed"] || "plain_text_reply" != jTurns[1]["warnings"].back() ||
            "光看表情我还说不准。" != upEngine->history().back().m_sContent) {
            break;
        }
        jMessages = Json::array({{{"role", "system"}, {"content", "输出 JSON"}},
                                 {{"role", "user"}, {"content", "你好"}},
                                 {{"role", "assistant"}, {"content", "我在。"}},
                                 {{"role", "user"}, {"content", "空白响应"}}});
        const auto stBlank = stClient.Post("/api/dialog/simulate", jMessages.dump(), "application/json");
        if (!stBlank || 200 != stBlank->status) {
            std::fprintf(stderr, "blank simulate HTTP status: %d\n", stBlank ? stBlank->status : 0);
            break;
        }
        jResult = Json::parse(stBlank->body, nullptr, false);
        if (!jResult.is_object() || !jResult.contains("parsed") || jResult["parsed"] ||
            !jResult["warnings"].is_array() || jResult["warnings"].empty() ||
            "blank_llm_output" != jResult["warnings"][0] ||
            "stop" != jResult["finish_reason"] || !jResult["plan"].empty() || 1 != s32Calls) {
            break;
        }
        upEngine->reset();
        for (const char* pText : {"往后就管我叫北辰吧", "你心里给我留的称呼是什么", "把我的称呼从记忆里删除"}) {
            const int s32Before = s32Done.load();
            upEngine->submit(stSnap, 110 + s32Before, pText);
            for (int s32Wait = 0; s32Wait < 300 && s32Before == s32Done; ++s32Wait) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        jTurns = Json::parse(upEngine->traces());
        if (3 != jTurns.size() || "以后就叫你北辰啦。" != jTurns[2]["reply"] ||
            "北辰，我当然记得你呀！" != jTurns[1]["reply"] ||
            "好，已经忘掉这个称呼啦。" != jTurns[0]["reply"] ||
            jTurns[0]["memory_result"]["ok"] != true ||
            !Json::parse(upEngine->manageMemory("{}"))["entries"].empty()) {
            break;
        }
        upEngine->reset();
        const auto& stWorkspace = stCfg.m_stWorkspace;
        auto stScheduled = stWorkspace;
        stScheduled.m_bScheduleEnabled = true;
        const auto jCancelledPlan = nawa::executeScheduleTool(stScheduled,"schedule.create",
            {{"delay_seconds",30},{"goal","cancel this fixture"}});
        const auto jDuePlan = nawa::executeScheduleTool(stScheduled,"schedule.create",
            {{"delay_seconds",1},{"goal","scheduled fixture"}});
        if (!jCancelledPlan.value("ok",false) || !jDuePlan.value("ok",false) ||
            nawa::executeScheduleTool(stScheduled,"schedule.cancel",{{"id",jCancelledPlan["id"]}})["ok"] != true) {
            break;
        }
        Json jClaim;
        for (int i = 0; i < 80 && jClaim.is_null(); ++i) {
            jClaim = nawa::claimWorkspaceSchedule(stScheduled);
            if (jClaim.is_null()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        }
        if (!jClaim.is_object() || jClaim["id"] != jDuePlan["id"] ||
            !nawa::claimWorkspaceSchedule(stScheduled).is_null() ||
            !nawa::finishWorkspaceSchedule(stScheduled,jClaim["id"].get<std::string>(),"reported","fixture-task")) {
            break;
        }
        if (nawa::executeWorkspaceTool(stWorkspace, "workspace.create", {{"name","../escape.md"},{"content","x"}})["ok"] == true ||
            nawa::executeWorkspaceTool(stWorkspace, "workspace.create", {{"name","progress.md"},{"content","完成导出功能"}})["ok"] != true ||
            nawa::executeWorkspaceTool(stWorkspace, "workspace.create", {{"name","tests.md"},{"content","测试全部通过"}})["ok"] != true) {
            break;
        }
        const auto pathProject = std::filesystem::u8path(stWorkspace.m_sProjectDirectory);
        const auto pathRefs = pathProject / ".git" / "refs" / "heads";
        std::filesystem::create_directories(pathRefs);
        const std::string sRevision(40,'a');
        std::ofstream(pathProject / ".git" / "HEAD") << "ref: refs/heads/main\n";
        std::ofstream(pathRefs / "main") << sRevision << '\n';
        auto stGeneric = stWorkspace;
        stGeneric.m_vecPlugins.clear();
        stGeneric.m_bDesktopEnabled = true;
        const auto jIndex = nawa::workspaceIndex(stGeneric);
        const auto genericTools=nawa::workspaceTools(stGeneric);
        for(const auto key:{"app.catalog","app.launch","app.link","desktop.text","desktop.activate","desktop.shortcut","dataset.export_xlsx"})
            if(!genericTools.contains(key)) return 1;
        const Json exportArgs={{"name","generic.xlsx"},{"rows",Json::array({Json::array({"姓名","成绩"}),Json::array({"甲",99})})}};
        const auto exported=nawa::executeWorkspaceTool(stGeneric,"dataset.export_xlsx",exportArgs);
        if(!exported.value("verified",false) || exported.value("row_count",0)!=2 ||
           nawa::executeWorkspaceTool(stGeneric,"dataset.export_xlsx",exportArgs).value("ok",false)) return 1;
        const auto jDetails = nawa::executeWorkspaceTool(stGeneric,"capability.describe",
            {{"groups",Json::array({"desktop","office","browser","git"})}});
        if (!jDetails.at("tools").contains("desktop.inspect") || jIndex.contains("office") ||
            jIndex.contains("browser") || jIndex.contains("git")) { return 1; }
        for (const char* pName : {"office.inspect","workspace.document","workspace.spreadsheet",
                                  "project.head","browser.open","browser.navigate","desktop.input"}) {
            if (jDetails.at("tools").contains(pName) || nawa::workspaceTools(stGeneric).contains(pName) ||
                nawa::executeWorkspaceTool(stGeneric,pName,Json::object()).value("error","") != "tool_disabled") {
                return 1;
            }
        }
        const auto jHead = nawa::executeWorkspaceTool(stWorkspace, "project.head", Json::object());
        const auto jCsv = nawa::executeWorkspaceTool(stWorkspace, "workspace.create",
            {{"name","测试.csv"},{"content","name,count\r\n\"alpha, beta\",5\r\n\"two\nlines\",7"}});
        const auto jTable = nawa::executeWorkspaceTool(stWorkspace, "workspace.table", {{"name","测试.csv"},{"offset",0}});
        const auto jDocument = nawa::executeWorkspaceTool(stWorkspace, "workspace.document",
            {{"name","周报.rtf"},{"content","中文{test}"}});
        if (jHead.value("commit", "") != sRevision || jHead["branch"] != "main" || jCsv["ok"] != true ||
            jTable["ok"] != true || jTable["rows"][0][0] != "alpha, beta" ||
            jTable["rows"][1][0] != "two\nlines" || jDocument["ok"] != true ||
            nawa::executeWorkspaceTool(stWorkspace, "workspace.read", {{"name","周报.rtf"}})
                .value("content", "").find("\\{test\\}") == std::string::npos ||
            nawa::executeWorkspaceTool(stWorkspace, "browser.open", {{"url","file:///bad"}})["ok"] == true) {
            break;
        }
        for (const char* pText : {"整理两份资料并生成周报","验证工作区步数限制","验证取消工作区任务"}) {
            const int s32Before = s32Done.load();
            upEngine->submit(stSnap, 130 + s32Before, pText);
            for (int s32Wait = 0; s32Wait < 300 && s32Before == s32Done; ++s32Wait) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        jTurns = Json::parse(upEngine->traces());
        if (jTurns.size() != 3 || jTurns[2]["reply"] != "周报已生成并核对。" ||
            jTurns[2]["workspace_steps"].size() != 5 || jTurns[2]["workspace_steps"][4]["ok"] != true ||
            jTurns[1]["workspace_steps"].size() != 5 || jTurns[1]["warnings"].back() != "workspace_step_limit" ||
            jTurns[0]["workspace_steps"].size() != 1 || jTurns[0]["warnings"].back() != "workspace_cancelled" ||
            std::filesystem::exists(std::filesystem::u8path(stWorkspace.m_sDirectory) / "should-not-exist.md") ||
            nawa::executeWorkspaceTool(stWorkspace, "workspace.create", {{"name","weekly.md"},{"content","覆盖"}})["ok"] == true ||
            nawa::executeWorkspaceTool(stWorkspace, "workspace.read", {{"name","weekly.md"}})["content"] != "完成导出功能，测试全部通过。") {
            break;
        }
        const auto jTask = nawa::loadWorkspaceTasks(stWorkspace, jTurns[2]["workspace_task_id"].get<std::string>());
        const auto jCancelled = nawa::loadWorkspaceTasks(stWorkspace, jTurns[0]["workspace_task_id"].get<std::string>());
        if (jTask["ok"] != true || jTask["tasks"][0]["state"] != "reported" ||
            jTask["tasks"][0]["steps"].size() != 5 || jCancelled["tasks"][0]["state"] != "cancelled") {
            break;
        }
        const int beforeReport = s32Done.load();
        upEngine->submit(stSnap,200,"验证截断反馈");
        for (int i=0; i<300 && beforeReport==s32Done; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        jTurns = Json::parse(upEngine->traces());
        if (jTurns[0]["reply"] != "目录已读取，结果未确认。" ||
            jTurns[0]["workspace_steps"].size()!=1 ||
            jTurns[0]["warnings"].back()!="workspace_partial_report") { break; }
        const Json wake={{"event","wake_word_detected"},{"keyword","nawa"},{"transcript",nullptr}};
        const Json spoken={{"event","voice_request"},{"keyword","nawa"},{"transcript","甲"},{"alternate","乙"}};
        for(const auto& event:{wake,spoken}) {
            const int before=s32Done.load();
            upEngine->submit(stSnap,201,"nawa",true,event.dump());
            for(int i=0;i<300 && before==s32Done;++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            const auto sent=upEngine->lastRequest();
            if(before==s32Done || sent.empty() || sent.back().m_sContent!=event.dump()) break;
        }
        jTurns=Json::parse(upEngine->traces());
        if(jTurns.size()<2 || jTurns[1]["voice_event"]!=wake || jTurns[0]["voice_event"]!=spoken ||
           !jTurns[1]["workspace_steps"].empty() || jTurns[0]["reply"]!="在呀！") break;
        upEngine->reset();
        if (upEngine->history().empty() && "[]" == upEngine->traces()) {
            s32Ret = 0;
        }
    } while (0);
    upEngine->stop();
    stServer.stop();
    if (true == stThread.joinable()) {
        stThread.join();
    }
    upEngine.reset();
    std::error_code ecCleanup;
    std::filesystem::remove_all(pathHttpMemory, ecCleanup);
    if (0 != s32Ret) {
        std::fprintf(stderr, "dialog test failed: %s %s\n", sErr.c_str(), jTurns.dump().c_str());
    }
    return s32Ret;
}
