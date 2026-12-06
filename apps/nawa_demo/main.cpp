/**
 * @file main.cpp
 * @brief 示例程序：装配六层组件、主循环、切源命令与退出流程
 * @date 2026-12-06
 * @details 退出顺序有硬约束：先停线程池再关 Media Foundation 源
 */
// [AI-BEGIN]
#include <windows.h>

#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "nawa/common/log.h"
#include "nawa/config/config.h"
#include "nawa/control/command_queue.h"
#include "nawa/control/control_api.h"
#include "nawa/control/runtime_stats.h"
#include "nawa/control/runtime_tunables.h"
#include "nawa/io/frame_source.h"
#include "nawa/model/infer_backend.h"
#include "nawa/pipeline/runtime.h"
#include "nawa/preview/mjpeg_sink.h"
#include "nawa/preview/preview_hub.h"
#include "nawa/preview/rtp_sink.h"
#include "nawa/report/reporter.h"

namespace {

std::atomic<bool> g_bStop{false};

/**
 * @fn getExeDirPath
 * @brief 获取可执行文件所在目录
 * @return 目录路径
 */
std::filesystem::path getExeDirPath() {
    wchar_t awchPath[MAX_PATH] = {0};
    std::filesystem::path pathRet;

    ::GetModuleFileNameW(nullptr, awchPath, MAX_PATH);
    pathRet = std::filesystem::path(awchPath).parent_path();
    return pathRet;
}

/**
 * @fn resolveExisting
 * @brief 在候选根目录中解析相对路径（便于从 build\ 或任意目录启动）
 * @param[in] sInput 输入路径（UTF-8；绝对或相对）
 * @param[in] vecRoots 候选根目录，按优先级排列
 * @return 命中的路径（UTF-8）；都不存在时原样返回
 */
std::string resolveExisting(const std::string& sInput, const std::vector<std::filesystem::path>& vecRoots) {
    std::string sRet = sInput;
    std::filesystem::path pathInput;
    std::filesystem::path pathCandidate;

    do {
        if (true == sInput.empty()) {
            break;
        }
        pathInput = std::filesystem::u8path(sInput);
        if (true == std::filesystem::exists(pathInput)) {
            break;
        }
        for (const auto& pathRoot : vecRoots) {
            pathCandidate = pathRoot / pathInput;
            if (true == std::filesystem::exists(pathCandidate)) {
                sRet = pathCandidate.u8string();
                break;
            }
        }
    } while (0);

    return sRet;
}

struct Args {
    std::string m_sConfig;  // 空 = 自动加载 configs/default.json
    std::string m_sSource;
    std::string m_sBackend;
    std::string m_sReport;
    int32_t m_s32Seconds = 0;
    uint64_t m_u64Frames = 0;
};

/**
 * @fn ctrlHandler
 * @brief 控制台中断处理：置位停止标志
 * @param[in] u32Type 事件类型
 * @return TRUE 已处理
 */
BOOL WINAPI ctrlHandler(DWORD u32Type) {
    BOOL bRet = FALSE;

    if (CTRL_C_EVENT == u32Type || CTRL_BREAK_EVENT == u32Type || CTRL_CLOSE_EVENT == u32Type) {
        g_bStop.store(true);
        bRet = TRUE;
    }
    return bRet;
}

/**
 * @fn toLogLevel
 * @brief 配置字符串转日志级别
 * @param[in] sLevel 级别字符串
 * @return 日志级别
 */
nawa::LogLevel toLogLevel(const std::string& sLevel) {
    nawa::LogLevel enRet = nawa::LogLevel::NAWA_LOG_LEVEL_INFO;

    if ("debug" == sLevel) {
        enRet = nawa::LogLevel::NAWA_LOG_LEVEL_DEBUG;
    } else if ("warn" == sLevel) {
        enRet = nawa::LogLevel::NAWA_LOG_LEVEL_WARN;
    } else if ("error" == sLevel) {
        enRet = nawa::LogLevel::NAWA_LOG_LEVEL_ERROR;
    } else {
        enRet = nawa::LogLevel::NAWA_LOG_LEVEL_INFO;
    }
    return enRet;
}

/**
 * @fn parseArgs
 * @brief 解析命令行参数
 * @param[in] argc 参数个数
 * @param[in] argv 参数数组
 * @param[out] stArgs 输出参数
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool parseArgs(int argc, char** argv, Args& stArgs, std::string& sErr) {
    bool bRet = false;
    int32_t s32Idx = 0;
    std::string sArg;
    std::string sValue;

    do {
        bRet = true;
        for (s32Idx = 1; s32Idx < argc; ++s32Idx) {
            sArg = argv[s32Idx];
            if ("--config" == sArg || "--source" == sArg || "--backend" == sArg ||
                "--report" == sArg || "--seconds" == sArg || "--frames" == sArg) {
                if ((s32Idx + 1) >= argc) {
                    sErr = "missing value for " + sArg;
                    bRet = false;
                    break;
                }
                sValue = argv[++s32Idx];
                if ("--config" == sArg) {
                    stArgs.m_sConfig = sValue;
                } else if ("--source" == sArg) {
                    stArgs.m_sSource = sValue;
                } else if ("--backend" == sArg) {
                    stArgs.m_sBackend = sValue;
                } else if ("--report" == sArg) {
                    stArgs.m_sReport = sValue;
                } else if ("--seconds" == sArg) {
                    stArgs.m_s32Seconds = std::stoi(sValue);
                } else {
                    stArgs.m_u64Frames = std::stoull(sValue);
                }
                continue;
            }
            if ("--help" == sArg || "-h" == sArg) {
                std::printf(
                    "nawa_demo [--config <file>] [--source <uri|index>] [--backend cpu|gpu]\n"
                    "          [--report http|stdout] [--seconds N] [--frames N]\n"
                    "  no args: auto-load configs/default.json (GPU + HTTP report + preview + RTP)\n");
                std::exit(0);
            }
            sErr = "unknown argument: " + sArg;
            bRet = false;
            break;
        }
    } while (0);

    return bRet;
}

}  // namespace

/**
 * @fn main
 * @brief 程序入口：加载配置、构建流水线、采集并上报
 * @param[in] argc 参数个数
 * @param[in] argv 参数数组
 * @return 0: 成功, 其他: 错误码
 */
int main(int argc, char** argv) {
    int32_t s32Ret = 0;
    bool bComInit = false;
    Args stArgs;
    std::string sErr;
    nawa::AppConfig stCfg;
    std::unique_ptr<nawa::IReporter> upReporter;
    std::unordered_map<std::string, std::unique_ptr<nawa::IInferBackend>> mapBackends;
    std::unique_ptr<nawa::ThreadPool> upPool;
    std::unique_ptr<nawa::PipelineRuntime> upRuntime;
    std::unique_ptr<nawa::IFrameSource> upSource;
    std::shared_ptr<nawa::PreviewHub> spHub;
    std::unique_ptr<nawa::MjpegSink> upMjpeg;
    std::unique_ptr<nawa::RtpSink> upRtp;
    nawa::StageServices stServices;
    nawa::RuntimeStats stStats;
    std::unique_ptr<nawa::RuntimeTunables> upTunables;
    nawa::CommandQueue stQueue;
    nawa::ControlContext stCtl;
    nawa::SourceCommand stSourceCmd;
    nawa::SourceConfig stActiveSource;
    nawa::PreviewCounters stPreviewCounters;
    nawa::MjpegStats stMjpegStats;
    size_t szLimit = 0;
    nawa::TimePoint tpStart;
    nawa::TimePoint tpLastStat;
    nawa::FrameHandle spFrame;
    nawa::PipelineContextPtr spCtx;
    nawa::ThreadPoolStats stPoolStats;
    uint64_t u64Captured = 0;
    uint64_t u64Submitted = 0;
    uint64_t u64Dropped = 0;
    uint64_t u64LastSubmitted = 0;
    uint64_t u64LastCaptured = 0;
    int64_t s64ElapsedSec = 0;

    do {
        if (false == parseArgs(argc, argv, stArgs, sErr)) {
            std::fprintf(stderr, "%s\n", sErr.c_str());
            s32Ret = 2;
            break;
        }

        if (S_OK == CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {
            bComInit = true;
        }
        SetConsoleCtrlHandler(ctrlHandler, TRUE);

        // 允许从 build\ 或任意目录启动：相对路径依次在 当前目录 / exe 目录 /
        // exe 的上一级（仓库根）中查找。
        std::filesystem::path pathExeDir = getExeDirPath();
        std::vector<std::filesystem::path> vecRoots = {std::filesystem::current_path(), pathExeDir,
                                                       pathExeDir.parent_path()};
        std::string sConfigPath;
        std::vector<std::string> vecCandidates;

        // 不传 --config 时自动加载默认配置：先找 configs/default.json，再找 exe 旁的 default.json
        if (true == stArgs.m_sConfig.empty()) {
            vecCandidates = {"configs/default.json", "default.json"};
        } else {
            vecCandidates = {stArgs.m_sConfig};
        }
        for (const auto& sCandidate : vecCandidates) {
            sConfigPath = resolveExisting(sCandidate, vecRoots);
            if (true == std::filesystem::exists(std::filesystem::u8path(sConfigPath))) {
                break;
            }
            sConfigPath.clear();
        }
        if (true == sConfigPath.empty()) {
            sConfigPath = vecCandidates.front();
            std::fprintf(stderr, "config error: no config file found, tried:");
            for (const auto& sCandidate : vecCandidates) {
                std::fprintf(stderr, " %s", sCandidate.c_str());
            }
            std::fprintf(stderr, " (cwd=%s, exe=%s)\n", vecRoots[0].u8string().c_str(),
                         pathExeDir.u8string().c_str());
            s32Ret = 1;
            break;
        }
        NAWA_LOGI("config: %s", sConfigPath.c_str());

        if (false == nawa::loadConfig(sConfigPath, stCfg, sErr)) {
            std::fprintf(stderr, "config error: %s\n", sErr.c_str());
            s32Ret = 1;
            break;
        }
        if (false == sErr.empty()) {
            NAWA_LOGW("%s", sErr.c_str());
        }

        // 相对路径的输出文件（如 RTP 的 SDP）落到配置文件所在目录，便于随仓库就地查看
        if (false == stCfg.m_stPreview.m_sRtpSdpFile.empty() &&
            true == std::filesystem::u8path(stCfg.m_stPreview.m_sRtpSdpFile).is_relative()) {
            stCfg.m_stPreview.m_sRtpSdpFile =
                (std::filesystem::u8path(sConfigPath).parent_path() /
                 std::filesystem::u8path(stCfg.m_stPreview.m_sRtpSdpFile))
                    .u8string();
        }

        if (false == stArgs.m_sSource.empty()) {
            stCfg.m_stSource.m_sUri = stArgs.m_sSource;
        }
        if (false == stArgs.m_sReport.empty()) {
            stCfg.m_stReport.m_sType = stArgs.m_sReport;
        }
        for (auto& stStage : stCfg.m_stPipeline.m_vecStages) {
            if (false == stArgs.m_sBackend.empty() && "yolo_detect" == stStage.m_sType) {
                stStage.m_sDevice = stArgs.m_sBackend;
            }
        }
        nawa::setLogLevel(toLogLevel(stCfg.m_stLogging.m_sLevel));

        // 日志落盘：相对目录按配置文件所在目录展开，便于随仓库查看 logs/
        if (true == stCfg.m_stLogging.m_bFileEnabled) {
            std::string sLogDir = stCfg.m_stLogging.m_sFileDir;
            std::string sLogPath;

            if (false == sLogDir.empty() &&
                true == std::filesystem::u8path(sLogDir).is_relative()) {
                sLogDir = (std::filesystem::u8path(sConfigPath).parent_path() /
                           std::filesystem::u8path(sLogDir))
                              .u8string();
            }
            {
                // 归一化，避免日志里出现 configs\..\logs 这类冗余路径
                std::error_code stEc;

                sLogDir = std::filesystem::weakly_canonical(std::filesystem::u8path(sLogDir), stEc)
                              .u8string();
            }
            if (false == nawa::enableLogFile(sLogDir, "nawa", sLogPath, sErr)) {
                std::fprintf(stderr, "log file disabled: %s\n", sErr.c_str());
            }
        }

        {
            // 摘要进 INFO，完整 JSON 降到 DEBUG：避免日志面板被一大段配置刷掉
            const nawa::StageConfig* pDet = nullptr;

            for (const auto& stStage : stCfg.m_stPipeline.m_vecStages) {
                if ("yolo_detect" == stStage.m_sType) {
                    pDet = &stStage;
                    break;
                }
            }
            NAWA_LOGI("config: src=%s idx=%d %dx%d@%d | det=%s %s conf=%.2f iou=%.2f | report=%s | "
                      "preview=%s %d:%d rtp=%s | log=%s",
                      stCfg.m_stSource.m_sType.c_str(), stCfg.m_stSource.m_s32Index,
                      stCfg.m_stSource.m_s32Width, stCfg.m_stSource.m_s32Height,
                      stCfg.m_stSource.m_s32Fps,
                      (nullptr != pDet) ? pDet->m_sId.c_str() : "-",
                      (nullptr != pDet) ? pDet->m_sDevice.c_str() : "-",
                      (nullptr != pDet) ? pDet->m_f32Conf : 0.f,
                      (nullptr != pDet) ? pDet->m_f32Iou : 0.f, stCfg.m_stReport.m_sType.c_str(),
                      (true == stCfg.m_stPreview.m_bEnabled) ? "on" : "off",
                      stCfg.m_stPreview.m_s32Fps, stCfg.m_stPreview.m_s32HttpPort,
                      (true == stCfg.m_stPreview.m_bRtpEnabled) ? "on" : "off",
                      stCfg.m_stLogging.m_sLevel.c_str());
            NAWA_LOGD("effective config:\n%s", nawa::configToJson(stCfg).c_str());
        }
        if (false == nawa::getLogFilePath().empty()) {
            NAWA_LOGI("log file: %s", nawa::getLogFilePath().c_str());
        }

        // 控制面：热改参数与统计容器（在预览路由注册前就要就绪）
        upTunables = std::make_unique<nawa::RuntimeTunables>(stCfg);
        stServices.m_pStats = &stStats;
        stServices.m_pTunables = upTunables.get();
        stStats.setReport(stCfg.m_stReport.m_sType);

        // 上报层
        if ("stdout" == stCfg.m_stReport.m_sType) {
            upReporter = nawa::createStdoutReporter();
        } else {
            upReporter = nawa::createHttpReporter(stCfg.m_stReport.m_stHttp);
        }
        if (nullptr == upReporter.get()) {
            std::fprintf(stderr, "failed to create reporter\n");
            s32Ret = 1;
            break;
        }

        // 模型后端：同一模型被多个阶段引用时共享
        for (auto& stModel : stCfg.m_vecModels) {
            bool bUsed = false;
            bool bGpu = false;

            for (const auto& stStage : stCfg.m_stPipeline.m_vecStages) {
                if ("yolo_detect" == stStage.m_sType && stModel.m_sName == stStage.m_sModel) {
                    bUsed = true;
                    bGpu = ("cpu" != stStage.m_sDevice);
                    break;
                }
            }
            if (false == bUsed) {
                continue;
            }

            auto upBackend = nawa::createOnnxRuntimeBackend();
            if (nullptr == upBackend.get()) {
                std::fprintf(stderr, "inference backend unavailable (built without NAWA_WITH_ORT?)\n");
                s32Ret = 1;
                break;
            }
            nawa::BackendOptions stOpt;
            // 模型与标签同样支持相对路径的兜底解析
            stOpt.m_sModelPath = resolveExisting(stModel.m_sPath, vecRoots);
            if (stOpt.m_sModelPath != stModel.m_sPath) {
                NAWA_LOGI("model resolved: %s", stOpt.m_sModelPath.c_str());
            }
            // 标签文件同样要解析：否则从 build\ 启动时按 CWD 找不到，会静默回退到 COCO 类别名
            if (false == stModel.m_sLabelFile.empty()) {
                std::string sLabelPath = resolveExisting(stModel.m_sLabelFile, vecRoots);

                if (sLabelPath != stModel.m_sLabelFile) {
                    NAWA_LOGI("labels resolved: %s", sLabelPath.c_str());
                }
                stModel.m_sLabelFile = sLabelPath;
            }
            stOpt.m_enDevice = bGpu ? nawa::DeviceKind::NAWA_DEVICE_GPU : nawa::DeviceKind::NAWA_DEVICE_CPU;
            stOpt.m_s32GpuId = stCfg.m_stDevice.m_s32GpuId;
            stOpt.m_s32MaxInflight = stCfg.m_stDevice.m_s32MaxInflightPerGpu;
            if (false == upBackend->init(stOpt, sErr)) {
                std::fprintf(stderr, "backend init failed: %s\n", sErr.c_str());
                s32Ret = 1;
                break;
            }
            mapBackends[stModel.m_sName] = std::move(upBackend);
        }
        if (0 != s32Ret) {
            break;
        }

        // 调度层
        upPool = std::make_unique<nawa::ThreadPool>(
            stCfg.m_stScheduler.m_s32CpuThreads, static_cast<size_t>(stCfg.m_stScheduler.m_s32QueueCapacity),
            "drop_oldest" != stCfg.m_stScheduler.m_sDropPolicy);
        stServices.m_pCfg = &stCfg;
        stServices.m_pBackends = &mapBackends;
        stServices.m_pReporter = upReporter.get();

        // 预览层（旁路，失败不影响主流水线）
        if (true == stCfg.m_stPreview.m_bEnabled) {
            spHub = std::make_shared<nawa::PreviewHub>(stCfg.m_stPreview);
            upMjpeg = std::make_unique<nawa::MjpegSink>(spHub, stCfg.m_stPreview);

            // 调试台复用预览的 HTTP 端口，故必须先注入路由再启动
            stCtl.m_pStats = &stStats;
            stCtl.m_pTunables = upTunables.get();
            stCtl.m_pQueue = &stQueue;
            stCtl.m_pCfg = &stCfg;
            stCtl.m_pHub = spHub.get();
            stCtl.m_pMjpeg = upMjpeg.get();
            upMjpeg->setRouteRegistrar([&stCtl](httplib::Server& stServer) {
                nawa::registerControlRoutes(stServer, stCtl);
            });

            if (false == upMjpeg->start(sErr)) {
                NAWA_LOGW("preview disabled: %s", sErr.c_str());
                stCtl.m_pMjpeg = nullptr;
                stCtl.m_pHub = nullptr;
                upMjpeg.reset();
                spHub.reset();
            } else {
                stServices.m_spPreviewHub = spHub;
            }
        }
        if (nullptr != spHub.get() && true == stCfg.m_stPreview.m_bRtpEnabled) {
            upRtp = std::make_unique<nawa::RtpSink>(spHub, stCfg.m_stPreview);
            if (false == upRtp->start(sErr)) {
                NAWA_LOGW("rtp disabled: %s", sErr.c_str());
                upRtp.reset();
            }
        }

        // 编排层
        upRuntime = std::make_unique<nawa::PipelineRuntime>(*upPool);
        if (false == upRuntime->build(stCfg.m_stPipeline, stServices, sErr)) {
            std::fprintf(stderr, "pipeline build failed: %s\n", sErr.c_str());
            s32Ret = 1;
            break;
        }

        // 图像输入层
        upSource = nawa::createMediaFoundationSource();
        if (false == upSource->open(stCfg.m_stSource, sErr)) {
            std::fprintf(stderr, "source open failed: %s\n", sErr.c_str());
            s32Ret = 1;
            break;
        }
        stActiveSource = stCfg.m_stSource;
        stStats.setSource(stActiveSource.m_sType, stActiveSource.m_s32Index,
                          upSource->getStreamId());
        stStats.setSourceModes(upSource->getNativeModes());
        stStats.setSourceState("ok", "");

        szLimit = static_cast<size_t>(std::max(4, stCfg.m_stScheduler.m_s32QueueCapacity));
        tpStart = nawa::now();
        tpLastStat = tpStart;
        NAWA_LOGI("running (Ctrl+C to stop)");

        while (false == g_bStop.load()) {
            s64ElapsedSec = std::chrono::duration_cast<std::chrono::seconds>(nawa::now() - tpStart).count();
            if (0 < stArgs.m_s32Seconds && s64ElapsedSec >= stArgs.m_s32Seconds) {
                break;
            }
            if (0 < stArgs.m_u64Frames && u64Submitted >= stArgs.m_u64Frames) {
                break;
            }

            // 控制面的切源命令：只能在主循环线程执行，Media Foundation 资源由此保持单所有者
            if (true == stQueue.takeSource(stSourceCmd)) {
                std::string sRollbackErr;
                bool bSameCfg = (stSourceCmd.m_stCfg.m_sType == stActiveSource.m_sType) &&
                                (stSourceCmd.m_stCfg.m_s32Index == stActiveSource.m_s32Index) &&
                                (stSourceCmd.m_stCfg.m_sUri == stActiveSource.m_sUri) &&
                                (stSourceCmd.m_stCfg.m_s32Width == stActiveSource.m_s32Width) &&
                                (stSourceCmd.m_stCfg.m_s32Height == stActiveSource.m_s32Height) &&
                                (stSourceCmd.m_stCfg.m_s32Fps == stActiveSource.m_s32Fps);

                if (true == bSameCfg) {
                    // 参数未变化时跳过重开：MF 重新激活设备需要数秒，没必要付这个代价
                    stQueue.reportResult(stSourceCmd.m_u64Seq, true, "");
                    stStats.setSourceState("ok", "");
                } else {
                    NAWA_LOGI("source switch: type=%s index=%d %dx%d@%d",
                              stSourceCmd.m_stCfg.m_sType.c_str(), stSourceCmd.m_stCfg.m_s32Index,
                              stSourceCmd.m_stCfg.m_s32Width, stSourceCmd.m_stCfg.m_s32Height,
                              stSourceCmd.m_stCfg.m_s32Fps);
                    stStats.setSourceState("opening", "");
                    upRuntime->waitIdle();
                    upReporter->flush();
                    // 不在这里 close：open() 内部会判断能否原地重配（同设备换分辨率无需释放设备）
                    if (false == upSource->open(stSourceCmd.m_stCfg, sErr)) {
                        NAWA_LOGW("source switch failed: %s; rolling back", sErr.c_str());
                        if (false == upSource->open(stActiveSource, sRollbackErr)) {
                            NAWA_LOGW("source rollback failed: %s", sRollbackErr.c_str());
                            stQueue.reportResult(stSourceCmd.m_u64Seq, false, sErr);
                            stStats.setSourceState("error", sErr + " / rollback: " + sRollbackErr);
                            break;  // 无可用输入源，进入收尾
                        }
                        stQueue.reportResult(stSourceCmd.m_u64Seq, false, sErr);
                        // 回滚成功：旧源仍在正常出流，state 保持 ok，拒绝原因放在 error 字段
                        stStats.setSourceState("ok", sErr);
                    } else {
                        stActiveSource = stSourceCmd.m_stCfg;
                        stQueue.reportResult(stSourceCmd.m_u64Seq, true, "");
                        stStats.setSourceState("ok", "");
                        stStats.setSource(stActiveSource.m_sType, stActiveSource.m_s32Index,
                                          upSource->getStreamId());
                        stStats.setSourceModes(upSource->getNativeModes());
                        NAWA_LOGI("source switched: %s", upSource->getStreamId().c_str());
                    }
                    tpLastStat = nawa::now();
                    u64LastCaptured = u64Captured;
                    u64LastSubmitted = u64Submitted;
                }
            }

            spFrame = upSource->readNext();
            if (nullptr == spFrame.get()) {
                if (true == upSource->isEof()) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            ++u64Captured;
            stStats.onFrameCaptured();
            stStats.setFrameSize(spFrame->m_s32Width, spFrame->m_s32Height);

            // 背压：在途帧过多时丢弃最新帧
            if (upRuntime->getInflight() >= szLimit) {
                ++u64Dropped;
                stStats.onFrameDropped();
                continue;
            }

            spCtx = std::make_shared<nawa::PipelineContext>();
            spCtx->m_u64FrameId = spFrame->m_u64Id;
            spCtx->m_sStreamId = spFrame->m_sStreamId;
            spCtx->m_tpCapture = spFrame->m_tpCapture;
            spCtx->m_spImage = spFrame;
            upRuntime->submit(std::move(spCtx));
            ++u64Submitted;
            stStats.onFrameSubmitted();

            if (nawa::now() - tpLastStat >= std::chrono::seconds(1)) {
                stPoolStats = upPool->getStats();
                NAWA_LOGI("capture=%llu submit=%llu done=%llu inflight=%zu drop=%llu queue=%zu fps=%.1f",
                          static_cast<unsigned long long>(u64Captured),
                          static_cast<unsigned long long>(u64Submitted),
                          static_cast<unsigned long long>(upRuntime->getCompletedFrames()),
                          upRuntime->getInflight(), static_cast<unsigned long long>(u64Dropped),
                          stPoolStats.m_szQueued,
                          static_cast<double>(u64Submitted - u64LastSubmitted));
                stStats.setFps(static_cast<double>(u64Captured - u64LastCaptured),
                               static_cast<double>(u64Submitted - u64LastSubmitted));
                stStats.setBacklog(upRuntime->getInflight(), stPoolStats.m_szQueued,
                                   upSource->getFreeSlots(), upSource->getSlotCount());
                stStats.setCompleted(upRuntime->getCompletedFrames());
                stStats.setUptime(s64ElapsedSec);
                if (nullptr != upMjpeg.get()) {
                    stMjpegStats = upMjpeg->getStats();
                    stPreviewCounters.m_szSubscribers = stMjpegStats.m_szSubscribers;
                    stPreviewCounters.m_u64Encoded = stMjpegStats.m_u64Encoded;
                    stPreviewCounters.m_u64Failures = stMjpegStats.m_u64Failures;
                    stPreviewCounters.m_szLastJpegBytes = stMjpegStats.m_szLastJpegBytes;
                    stStats.setPreview(stPreviewCounters);
                }
                u64LastSubmitted = u64Submitted;
                u64LastCaptured = u64Captured;
                tpLastStat = nawa::now();
            }
        }

        NAWA_LOGI("stopping: waiting for in-flight frames...");
        upRuntime->waitIdle();
        NAWA_LOGD("teardown: runtime idle");
        upReporter->flush();
        NAWA_LOGD("teardown: reporter flushed");

        // 关闭顺序约束：必须先在 Media Foundation 仍存活时停掉调度线程池。
        // 若先关闭 MF 源再 join 工作线程，线程会卡在退出路径。
        upPool->shutdown();
        NAWA_LOGD("teardown: pool shutdown");
        if (nullptr != upRtp.get()) {
            upRtp->stop();
            NAWA_LOGD("teardown: rtp stopped");
        }
        if (nullptr != upMjpeg.get()) {
            upMjpeg->stop();
            NAWA_LOGD("teardown: mjpeg stopped");
        }
        if (nullptr != spHub.get()) {
            spHub->stop();
            NAWA_LOGD("teardown: hub stopped");
        }
        upSource->close();
        NAWA_LOGD("teardown: source closed");
        NAWA_LOGI("teardown complete");

        NAWA_LOGI("summary: captured=%llu submitted=%llu completed=%llu dropped=%llu",
                  static_cast<unsigned long long>(u64Captured),
                  static_cast<unsigned long long>(u64Submitted),
                  static_cast<unsigned long long>(upRuntime->getCompletedFrames()),
                  static_cast<unsigned long long>(u64Dropped));
    } while (0);

    upRuntime.reset();
    NAWA_LOGD("teardown: runtime released");
    upPool.reset();
    NAWA_LOGD("teardown: pool released");
    upRtp.reset();
    NAWA_LOGD("teardown: rtp released");
    upMjpeg.reset();
    NAWA_LOGD("teardown: mjpeg released");
    spHub.reset();
    NAWA_LOGD("teardown: hub released");
    upReporter.reset();
    NAWA_LOGD("teardown: reporter released");
    upSource.reset();      // 采集源最后释放：此时线程池已停止
    NAWA_LOGD("teardown: source released");
    upTunables.reset();    // 阶段已随 runtime 释放，热改参数可安全回收
    mapBackends.clear();   // 释放 Ort::Env / Session，必须早于 COM 反初始化
    NAWA_LOGD("teardown: backends released");
    nawa::closeLogFile();  // 最后关闭日志文件，保留前面所有收尾日志
    if (true == bComInit) {
        CoUninitialize();
    }
    NAWA_LOGD("teardown: com released");

    // 显式清理已经完成，直接结束进程：第三方运行时（Media Foundation /
    // ONNX Runtime）的 CRT 退出处理在部分环境下会死锁，跳过 CRT atexit。
    ::ExitProcess(static_cast<UINT>(s32Ret));
    return s32Ret;
}
// [AI-END]
