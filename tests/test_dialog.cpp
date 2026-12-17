/**
 * @file test_dialog.cpp
 * @brief 用本地模型替身验证对话记忆、执行边界和调试接口
 * @date 2026-12-17
 */
#include <atomic>
#include <chrono>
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
int main() {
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
    stCfg.m_stTts.m_sEngine = "none";
    stCfg.m_stVoiceClone.m_bEnabled = true;
    upEngine = nawa::createDialogEngine(stCfg);
    upEngine->setToolHandler([&](const std::string&, const std::string&) {
        ++s32Calls;
        return "没有叫小陈的音色。";
    });
    upEngine->setTurnHandler([&](const nawa::DialogTurnResult&) { ++s32Done; });
    stCtx.m_pDialog = upEngine.get();
    stServer.Post("/chat/completions", [&](const httplib::Request& stReq, httplib::Response& stRes) {
        Json jMessages = Json::parse(stReq.body)["messages"];

        ++s32ModelCalls;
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
        if ("插话测试" == jMessages.back()["content"]) {
            upEngine->submit(stSnap, 105, "娜娃，取消！");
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
        fakeModel(stReq, stRes);
    });
    nawa::registerControlRoutes(stServer, stCtx);
    do {
        if (0 >= s32Port || !testGuards() || !upEngine->start(sErr)) {
            break;
        }
        stThread = std::thread([&]() { stServer.listen_after_bind(); });
        stServer.wait_until_ready();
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
        if (5 != s32Done || 1 != s32Calls || "noop" != jTurns[1]["act"] ||
            "superseded_by_stop" != jTurns[1]["warnings"].back()) {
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
        if (8 != jTurns.size() || s32Before != s32ModelCalls ||
            "face_detection" != jTurns[0]["source"] || !jTurns[0]["messages"].empty() ||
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
        jResult = Json::parse(stClient.Post("/api/dialog/simulate", jMessages.dump(), "application/json")->body);
        if (jResult["parsed"] || "blank_llm_output" != jResult["warnings"][0] ||
            "stop" != jResult["finish_reason"] || !jResult["plan"].empty() || 1 != s32Calls) {
            break;
        }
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
    if (0 != s32Ret) {
        std::fprintf(stderr, "dialog test failed: %s %s\n", sErr.c_str(), jTurns.dump().c_str());
    }
    return s32Ret;
}
