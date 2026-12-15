// [AI-BEGIN]
/**
 * @file test_control.cpp
 * @brief 控制面单测：热改补丁校验、统计 JSON、切源命令通道
 * @date 2026-12-06
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "nawa/config/config.h"
#include "nawa/control/command_queue.h"
#include "nawa/control/runtime_stats.h"
#include "nawa/control/runtime_tunables.h"
#include "nawa/dialog/voice_profile.h"

namespace {

/**
 * @fn makeConfig
 * @brief 构造一个含单个检测阶段的最小配置
 * @return 配置对象
 */
nawa::AppConfig makeConfig() {
    nawa::AppConfig stCfg;
    nawa::StageConfig stStage;

    stStage.m_sId = "detect";
    stStage.m_sType = "yolo_detect";
    stStage.m_sModel = "best";
    stStage.m_f32Conf = 0.3f;
    stStage.m_f32Iou = 0.5f;
    stStage.m_s32MaxDet = 100;
    stStage.m_s32EveryNFrames = 1;
    stCfg.m_stPipeline.m_vecStages.push_back(stStage);
    stCfg.m_stPreview.m_bOverlay = true;
    stCfg.m_stPreview.m_s32JpegQuality = 70;
    stCfg.m_stPreview.m_s32Fps = 20;
    stCfg.m_stLogging.m_sLevel = "info";
    return stCfg;
}

/**
 * @fn testHotPatch
 * @brief 合法补丁应写入原子量并回显生效值
 * @return 无
 */
void testHotPatch() {
    nawa::RuntimeTunables stTune(makeConfig());
    nawa::PatchResult stResult;
    nawa::StageTune* pTune = stTune.findStage("detect");
    bool bOk = false;
    bool bPass = false;

    bOk = stTune.applyPatch(
        R"({"pipeline":{"stages":[{"id":"detect","conf":0.42,"iou":0.6,"max_det":42}]},)"
        R"("preview":{"overlay":false,"jpeg_quality":55,"fps":12},"logging":{"level":"debug"}})",
        stResult);
    bPass = (true == bOk) && (nullptr != pTune) && (7 == stResult.m_vecApplied.size()) &&
            (std::abs(pTune->m_f32Conf.load() - 0.42f) < 1e-5f) && (42 == pTune->m_s32MaxDet.load()) &&
            (false == stTune.getOverlay()) && (55 == stTune.getJpegQuality()) &&
            (12 == stTune.getPreviewFps()) && ("debug" == stTune.getLogLevel());
    std::printf("%s: hot patch applied=%zu\n", (true == bPass) ? "ok  " : "FAIL",
                stResult.m_vecApplied.size());
    return;
}

/**
 * @fn testRejectOutOfRange
 * @brief 越界字段应整包拒绝且不改动原值
 * @return 无
 */
void testRejectOutOfRange() {
    nawa::RuntimeTunables stTune(makeConfig());
    nawa::PatchResult stResult;
    nawa::StageTune* pTune = stTune.findStage("detect");
    bool bOk = false;
    bool bPass = false;

    bOk = stTune.applyPatch(
        R"({"pipeline":{"stages":[{"id":"detect","conf":0.5,"iou":7.0}]}})", stResult);
    bPass = (false == bOk) && (false == stResult.m_vecRejected.empty()) &&
            (0 == stResult.m_vecApplied.size()) &&
            (std::abs(pTune->m_f32Conf.load() - 0.3f) < 1e-5f);
    std::printf("%s: reject out-of-range (%s)\n", (true == bPass) ? "ok  " : "FAIL",
                (true == stResult.m_vecRejected.empty()) ? "-" : stResult.m_vecRejected[0].c_str());
    return;
}

/**
 * @fn testRestartOnlyKeys
 * @brief 预览的非热改字段应归类为 requires_restart
 * @return 无
 */
void testRestartOnlyKeys() {
    nawa::RuntimeTunables stTune(makeConfig());
    nawa::PatchResult stResult;
    bool bPass = false;

    stTune.applyPatch(R"({"preview":{"http_port":9090,"overlay":true}})", stResult);
    bPass = (1 == stResult.m_vecNeedRestart.size()) &&
            ("preview.http_port" == stResult.m_vecNeedRestart[0]) &&
            (1 == stResult.m_vecApplied.size());
    std::printf("%s: restart-only key (%zu)\n", (true == bPass) ? "ok  " : "FAIL",
                stResult.m_vecNeedRestart.size());
    return;
}

/**
 * @fn testStatsJson
 * @brief 统计序列化应包含关键字段
 * @return 无
 */
void testStatsJson() {
    nawa::RuntimeStats stStats;
    std::string sJson;
    bool bPass = false;

    stStats.onFrameCaptured();
    stStats.onFrameSubmitted();
    stStats.setDetectTiming(3.0, 6.0, 1.0);
    stStats.setBacklog(2, 1, 2, 4);
    stStats.setUptime(7);
    sJson = stStats.toJson();
    bPass = (std::string::npos != sJson.find("\"captured\":1")) &&
            (std::string::npos != sJson.find("\"infer\":6.0")) &&
            (std::string::npos != sJson.find("\"uptime_s\":7")) &&
            (std::string::npos != sJson.find("\"depth\":1"));
    std::printf("%s: stats json\n", (true == bPass) ? "ok  " : "FAIL");
    return;
}

/**
 * @fn testCommandQueue
 * @brief 命令入队与结果回执
 * @return 无
 */
void testCommandQueue() {
    nawa::CommandQueue stQueue;
    nawa::SourceConfig stCfg;
    nawa::SourceCommand stCmd;
    uint64_t u64Seq = 0;
    bool bPass = false;

    stCfg.m_s32Index = 2;
    stQueue.pushSource(stCfg, u64Seq);
    bPass = (true == stQueue.takeSource(stCmd)) && (2 == stCmd.m_stCfg.m_s32Index);
    stQueue.reportResult(u64Seq, true, "");
    bPass = bPass && (std::string::npos != stQueue.stateJson().find("\"state\":\"ok\""));
    bPass = bPass && (false == stQueue.takeSource(stCmd));
    std::printf("%s: command queue\n", (true == bPass) ? "ok  " : "FAIL");
    return;
}

/**
 * @fn testVoiceProfile
 * @brief 音色档案：叠加到 TTS 配置时必须切族并清掉旧模型路径；读写往返一致
 * @return 无
 */
void testVoiceProfile() {
    nawa::TtsConfig stTts;
    nawa::VoiceProfile stProfile;
    nawa::VoiceProfile stLoaded;
    std::filesystem::path pathDir;
    std::string sProfilePath;
    std::string sRefPath;
    std::string sErr;
    bool bPass = false;
    std::ofstream ofsRef;

    stTts.m_sEngine = "sherpa";
    stTts.m_sFamily = "kokoro";
    stTts.m_sModelDir = "models/tts/kokoro";
    stTts.m_sModel = "model.int8.onnx";
    stTts.m_sVoices = "voices.bin";
    stTts.m_s32Sid = 20;

    stProfile.m_bValid = true;
    stProfile.m_sReferenceAudio = "out/voice/ref.wav";
    stProfile.m_sReferenceText = "你好，我是 nawa";
    stProfile.m_sModelDir = "models/tts/zipvoice";
    nawa::applyCloneVoiceConfig(stTts, stProfile);

    bPass = ("zipvoice" == stTts.m_sFamily) && (stProfile.m_sModelDir == stTts.m_sModelDir) &&
            (stProfile.m_sReferenceAudio == stTts.m_sReferenceAudio) &&
            (stProfile.m_sReferenceText == stTts.m_sReferenceText) && true == stTts.m_sModel.empty() &&
            true == stTts.m_sVoices.empty() && (0 == stTts.m_s32Sid);
    std::printf("%s: clone profile switches family and clears stale model paths\n",
                (true == bPass) ? "ok  " : "FAIL");

    // 档案读写往返：参考音不存在时视为无效档案
    pathDir = std::filesystem::temp_directory_path() / "nawa_voice_profile_test";
    std::error_code ecErr;

    std::filesystem::create_directories(pathDir, ecErr);
    sProfilePath = nawa::voiceProfilePath(pathDir.u8string());
    bPass = nawa::saveVoiceProfile(sProfilePath, stProfile, sErr);
    stLoaded = nawa::loadVoiceProfile(sProfilePath);
    bPass = bPass && (false == stLoaded.m_bValid) && (stProfile.m_sReferenceText == stLoaded.m_sReferenceText);
    std::printf("%s: profile without reference audio is rejected on load\n",
                (true == bPass) ? "ok  " : "FAIL");

    sRefPath = (pathDir / "ref.wav").u8string();
    stProfile.m_sReferenceAudio = sRefPath;
    ofsRef.open(sRefPath, std::ios::binary | std::ios::trunc);
    ofsRef << "x";
    ofsRef.close();
    bPass = nawa::saveVoiceProfile(sProfilePath, stProfile, sErr);
    stLoaded = nawa::loadVoiceProfile(sProfilePath);
    bPass = bPass && (true == stLoaded.m_bValid) && (sRefPath == stLoaded.m_sReferenceAudio) &&
            (stProfile.m_sModelDir == stLoaded.m_sModelDir);
    std::printf("%s: profile round-trips through json\n", (true == bPass) ? "ok  " : "FAIL");

    std::filesystem::remove_all(pathDir, ecErr);
    return;
}

/**
 * @fn testVoiceLibrary
 * @brief 音色库：旧单档案迁移、多个音色互不覆盖、生效指针切换
 * @return 无
 */
void testVoiceLibrary() {
    std::filesystem::path pathLib = std::filesystem::temp_directory_path() / "nawa_voice_lib_test";
    nawa::VoiceProfile stProfile;
    std::vector<nawa::VoiceEntry> vecEntry;
    std::string sErr;
    std::string sName;
    std::string sDir;
    bool bPass = false;
    std::error_code ecErr;
    std::ofstream ofsRef;

    std::filesystem::remove_all(pathLib, ecErr);
    std::filesystem::create_directories(pathLib, ecErr);

    // 旧版单档案（<库目录>/voice_profile.json）→ 迁移进库，且成为当前生效
    stProfile.m_bValid = true;
    stProfile.m_sReferenceAudio = (pathLib / "voice_reference.wav").u8string();
    stProfile.m_sReferenceText = "你好，我是小红包";
    stProfile.m_sModelDir = "models/tts/zipvoice";
    ofsRef.open(stProfile.m_sReferenceAudio, std::ios::binary | std::ios::trunc);
    ofsRef << "x";
    ofsRef.close();
    nawa::saveVoiceProfile(nawa::voiceProfilePath(pathLib.u8string()), stProfile, sErr);

    sName = nawa::migrateLegacyVoiceProfile(pathLib.u8string(), "XiaoHongBao");
    vecEntry = nawa::listVoiceLibrary(pathLib.u8string());
    bPass = (sName == "XiaoHongBao") && (1 == vecEntry.size()) && (true == vecEntry[0].m_bActive) &&
            (stProfile.m_sReferenceText == vecEntry[0].m_sReferenceText) &&
            (false == std::filesystem::exists(pathLib / "voice_profile.json", ecErr));
    std::printf("%s: legacy profile migrates into library and becomes active\n",
                (true == bPass) ? "ok  " : "FAIL");

    // 再存一个音色：两份都在，切换后只有一份 active
    sDir = nawa::voiceDirOf(pathLib.u8string(), "张三");
    stProfile.m_sReferenceAudio = (std::filesystem::u8path(sDir) / "voice_reference.wav").u8string();
    stProfile.m_sReferenceText = "你好，我是张三";
    stProfile.m_s64CreatedMs = 1;
    std::filesystem::create_directories(std::filesystem::u8path(sDir), ecErr);
    // 中文路径必须走 u8path：ofstream 收 std::string 时会按 ANSI 解析
    ofsRef.open(std::filesystem::u8path(stProfile.m_sReferenceAudio),
                std::ios::binary | std::ios::trunc);
    ofsRef << "x";
    ofsRef.close();
    nawa::saveVoiceProfile(nawa::voiceProfilePath(sDir), stProfile, sErr);
    bPass = nawa::saveActiveVoiceName(pathLib.u8string(), "张三");
    vecEntry = nawa::listVoiceLibrary(pathLib.u8string());
    bPass = bPass && (2 == vecEntry.size()) && ("张三" == nawa::loadActiveVoiceName(pathLib.u8string()));
    for (const nawa::VoiceEntry& stItem : vecEntry) {
        bPass = bPass && (stItem.m_bActive == ("张三" == stItem.m_sName));
    }
    std::printf("%s: two voices coexist and only the selected one is active\n",
                (true == bPass) ? "ok  " : "FAIL");

    // 删掉生效的音色：列表少一份且生效指针被清掉
    bPass = nawa::removeVoiceFromLibrary(pathLib.u8string(), "张三");
    vecEntry = nawa::listVoiceLibrary(pathLib.u8string());
    bPass = bPass && (1 == vecEntry.size()) && (true == nawa::loadActiveVoiceName(pathLib.u8string()).empty());
    std::printf("%s: removing the active voice clears the pointer\n",
                (true == bPass) ? "ok  " : "FAIL");

    // 名字规整：路径分隔符/点号不能带进目录名
    bPass = ("张三" == nawa::sanitizeVoiceName(" 张三 ")) && (true == nawa::sanitizeVoiceName("..").empty()) &&
            (std::string::npos == nawa::sanitizeVoiceName("../a/b").find('/'));
    std::printf("%s: voice names are sanitized for directory use\n",
                (true == bPass) ? "ok  " : "FAIL");

    std::filesystem::remove_all(pathLib, ecErr);
    return;
}

}  // namespace

/**
 * @fn main
 * @brief 测试入口
 * @return 0: 全部通过, 1: 存在失败
 */
int main() {
    int32_t s32Ret = 0;

    testHotPatch();
    testRejectOutOfRange();
    testRestartOnlyKeys();
    testStatsJson();
    testCommandQueue();
    testVoiceProfile();
    testVoiceLibrary();
    std::printf("control tests done\n");
    return s32Ret;
}

// [AI-END]
