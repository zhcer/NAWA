/**
 * @file prompt_builder.cpp
 * @brief 提示词装配实现
 * @date 2026-12-13
 */
// [AI-BEGIN]
#include "nawa/dialog/prompt_builder.h"

namespace nawa {
namespace {

/// 内置人设：短句口语化，承认不确定，不做能力夸大
/// 名字统一写「娜娃」：LLM 若写 "nawa"，TTS 的拼音词典念不出来（会直接吞掉）
const char* const kDefaultPersona =
    "你是娜娃，常驻在用户电脑上的多模态交互伙伴。"
    "你能看到摄像头里的画面、听到用户说话，所以回答要贴合当前人物状态。"
    "说话简短、口语化，一般不超过两句话；不确定就直说不知道，不要编造。"
    "提到自己的名字时写「娜娃」，不要写英文名，语音合成才念得出来。";

/// 输出契约：字段与取值约束必须与 IntentValidator 对齐
const char* const kIntentContract =
    "你必须只输出一个 JSON 对象，禁止输出解释文字或 Markdown 代码围栏。字段约束：\n"
    "act: 取值 greet | answer | request_action | clarify | confirm | noop；\n"
    "confidence: 0 到 1 的小数，表示你对 act 判定的把握；\n"
    "reply: 要对用户说的话，act 不为 noop 时必须非空，首句不超过 30 字；\n"
    "slots: 对象，可为空对象；需要设备动作时填 action（工具名）、target、style、quantity、"
    "time、raw；\n"
    "plan: 数组，可为空数组；元素为 {\"op\":\"speak\",\"text\":\"...\"} 或 "
    "{\"op\":\"tool\",\"name\":\"工具名\",\"args\":{}}，最多 4 步；\n"
    "clarify: act 为 clarify 时填 {\"question\":\"...\",\"missing\":[\"槽位名\"]}，"
    "其他情况填 null。\n"
    "没有可用工具时，不要使用 request_action，也不要输出 tool 步骤。";

/// 音色克隆的默认参考句：要念够 1 秒以上（参考音只截前 1 秒，
/// 但低于 0.8 秒会被判太短），又不能长到让人等太久
const char* const kClonePromptText = "你好，我是娜娃，很高兴认识你。";

}  // namespace

/**
 * @fn defaultPersonaText
 * @brief 内置人设
 * @return 文本
 */
const char* defaultPersonaText() { return kDefaultPersona; }

/**
 * @fn intentContractText
 * @brief 输出契约
 * @return 文本
 */
const char* intentContractText() { return kIntentContract; }

/**
 * @fn defaultClonePromptText
 * @brief 音色克隆的默认参考句
 * @return 文本
 */
const char* defaultClonePromptText() { return kClonePromptText; }

/**
 * @fn voiceToolsHintText
 * @brief 音色克隆工具的说明
 * @param[in] sPromptText 参考句；空则用内置
 * @return 文本
 */
std::string voiceToolsHintText(const std::string& sPromptText) {
    std::string sRet;
    const std::string& sPrompt =
        sPromptText.empty() ? std::string(kClonePromptText) : sPromptText;

    sRet += "- clone_voice: 录一段用户的声音，存成音色库里的一个音色（可以存很多人的）。"
            "用户要求「录我的声音 / 克隆我的音色 / 换我的声音」时才用。\n"
            "  流程：先问用户「这段声音叫什么名字？」，拿到名字之后才调用。"
            "act=request_action，slots.action=\"clone_voice\"，plan 里放一个 tool 步骤 "
            "{\"op\":\"tool\",\"name\":\"clone_voice\",\"args\":{\"name\":\"<名字>\"}}。\n"
            "  args.name 必填：还没问到名字就先用 reply 问名字，不要调用工具。\n"
            "  参考句由系统自己播报并紧接着开始录音，不要在 reply 或 speak 步骤里念参考句"
            "「" + sPrompt + "」，也不要在录之前先让用户读。\n"
            "  reply 只说一句简短开场，例如「好的，叫什么名字？」。\n";
    sRet += "- list_voices: 列出音色库里已有的音色。用户问「有哪些音色 / 能换谁的声音」时用，"
            "args 为空 {}。\n";
    sRet += "- use_voice: 切换到音色库里已有的某个音色。用户说「用张三的声音 / 换成小李的」时用，"
            "slots.action=\"use_voice\"，tool 步骤 args 给 {\"name\":\"<名字>\"}。\n";
    sRet += "- reset_voice: 不用个人音色，回到默认声音。用户说「换回原来的声音」时用，"
            "slots.action=\"reset_voice\"，plan 里放一个 tool 步骤 "
            "{\"op\":\"tool\",\"name\":\"reset_voice\",\"args\":{}}。\n";
    sRet += "这些工具执行完会由系统自己播报结果，不要在 reply 里承诺结果。";
    return sRet;
}

/**
 * @fn buildSystemPrompt
 * @brief 拼出 system 消息正文
 * @param[in] stIn 装配输入
 * @return system 正文
 */
std::string buildSystemPrompt(const PromptInput& stIn) {
    std::string sRet;
    std::string sPersona;
    const std::string& sContract =
        stIn.m_sContract.empty() ? std::string(kIntentContract) : stIn.m_sContract;

    // 人设：配置优先于内置；persona_append 再追加一段，避免为改一句话抄整段人设
    sPersona = stIn.m_sPersona.empty() ? std::string(kDefaultPersona) : stIn.m_sPersona;
    if (false == stIn.m_sPersonaAppend.empty()) {
        sPersona += "\n";
        sPersona += stIn.m_sPersonaAppend;
    }

    sRet += sPersona;
    sRet += "\n\n";
    if (false == stIn.m_sStateBlock.empty()) {
        sRet += "以下是此刻观测到的用户状态，仅作参考，不要逐字复述：\n";
        sRet += stIn.m_sStateBlock;
        sRet += "\n字段含义：present/face 是摄像头此刻的结果——face=\"visible\" 就是看得到人；"
                "face=\"none\" 是画面正常但没检测到人脸；状态里没有 face（出现在 missing 里）"
                "说明这一帧画面没拿到（摄像头没开/被别的程序占着），被问到就直说画面没过来、"
                "请对方检查摄像头，不要说「看不见你」。\n\n";
    }
    if (false == stIn.m_sToolsHint.empty()) {
        sRet += "可用工具：\n";
        sRet += stIn.m_sToolsHint;
        sRet += "\n\n";
    }
    sRet += "输出要求：\n";
    sRet += sContract;
    return sRet;
}

/**
 * @fn buildChatMessages
 * @brief 拼出完整消息序列：system → history → user
 * @param[in] stIn 装配输入
 * @return 消息序列
 */
std::vector<ChatMessage> buildChatMessages(const PromptInput& stIn) {
    std::vector<ChatMessage> vecRet;
    ChatMessage stMsg;

    stMsg.m_sRole = "system";
    stMsg.m_sContent = buildSystemPrompt(stIn);
    vecRet.push_back(stMsg);
    for (const ChatMessage& stHist : stIn.m_vecHistory) {
        if (true == stHist.m_sContent.empty()) {
            continue;
        }
        vecRet.push_back(stHist);
    }
    stMsg.m_sRole = "user";
    stMsg.m_sContent = stIn.m_sUserText;
    vecRet.push_back(stMsg);
    return vecRet;
}

}  // namespace nawa
// [AI-END]
