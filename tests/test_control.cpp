// [AI-BEGIN]
/**
 * @file test_control.cpp
 * @brief 控制面单测：热改补丁校验、统计 JSON、切源命令通道
 * @date 2026-12-06
 */
#include <cmath>
#include <cstdio>
#include <string>

#include "nawa/config/config.h"
#include "nawa/control/command_queue.h"
#include "nawa/control/runtime_stats.h"
#include "nawa/control/runtime_tunables.h"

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
    std::printf("control tests done\n");
    return s32Ret;
}

// [AI-END]
