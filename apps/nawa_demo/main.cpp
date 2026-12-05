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
    std::string m_sConfig = "configs/default.json";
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
                    "nawa_demo --config <file> [--source <uri|index>] [--backend cpu|gpu]\n"
                    "          [--report http|stdout] [--seconds N] [--frames N]\n");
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
        std::string sConfigPath = resolveExisting(stArgs.m_sConfig, vecRoots);
        if (sConfigPath != stArgs.m_sConfig) {
            NAWA_LOGI("config resolved: %s", sConfigPath.c_str());
        }

        if (false == nawa::loadConfig(sConfigPath, stCfg, sErr)) {
            std::fprintf(stderr, "config error: %s\n", sErr.c_str());
            std::fprintf(stderr, "searched: %s, %s\\..\\\\%s, %s\\%s\n",
                         stArgs.m_sConfig.c_str(), pathExeDir.u8string().c_str(),
                         stArgs.m_sConfig.c_str(), pathExeDir.u8string().c_str(),
                         stArgs.m_sConfig.c_str());
            s32Ret = 1;
            break;
        }
        if (false == sErr.empty()) {
            NAWA_LOGW("%s", sErr.c_str());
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
        NAWA_LOGI("effective config:\n%s", nawa::configToJson(stCfg).c_str());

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
        for (const auto& stModel : stCfg.m_vecModels) {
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
            if (false == upMjpeg->start(sErr)) {
                NAWA_LOGW("preview disabled: %s", sErr.c_str());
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

            spFrame = upSource->readNext();
            if (nullptr == spFrame.get()) {
                if (true == upSource->isEof()) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            ++u64Captured;

            // 背压：在途帧过多时丢弃最新帧
            if (upRuntime->getInflight() >= szLimit) {
                ++u64Dropped;
                continue;
            }

            spCtx = std::make_shared<nawa::PipelineContext>();
            spCtx->m_u64FrameId = spFrame->m_u64Id;
            spCtx->m_sStreamId = spFrame->m_sStreamId;
            spCtx->m_tpCapture = spFrame->m_tpCapture;
            spCtx->m_spImage = spFrame;
            upRuntime->submit(std::move(spCtx));
            ++u64Submitted;

            if (nawa::now() - tpLastStat >= std::chrono::seconds(1)) {
                stPoolStats = upPool->getStats();
                NAWA_LOGI("capture=%llu submit=%llu done=%llu inflight=%zu drop=%llu queue=%zu fps=%.1f",
                          static_cast<unsigned long long>(u64Captured),
                          static_cast<unsigned long long>(u64Submitted),
                          static_cast<unsigned long long>(upRuntime->getCompletedFrames()),
                          upRuntime->getInflight(), static_cast<unsigned long long>(u64Dropped),
                          stPoolStats.m_szQueued,
                          static_cast<double>(u64Submitted - u64LastSubmitted));
                u64LastSubmitted = u64Submitted;
                tpLastStat = nawa::now();
            }
        }

        NAWA_LOGI("stopping: waiting for in-flight frames...");
        upRuntime->waitIdle();
        upReporter->flush();

        // 关闭顺序约束：必须先在 Media Foundation 仍存活时停掉调度线程池。
        // 若先关闭 MF 源再 join 工作线程，线程会卡在退出路径。
        upPool->shutdown();
        if (nullptr != upRtp.get()) {
            upRtp->stop();
        }
        if (nullptr != upMjpeg.get()) {
            upMjpeg->stop();
        }
        if (nullptr != spHub.get()) {
            spHub->stop();
        }
        upSource->close();
        NAWA_LOGI("teardown complete");

        NAWA_LOGI("summary: captured=%llu submitted=%llu completed=%llu dropped=%llu",
                  static_cast<unsigned long long>(u64Captured),
                  static_cast<unsigned long long>(u64Submitted),
                  static_cast<unsigned long long>(upRuntime->getCompletedFrames()),
                  static_cast<unsigned long long>(u64Dropped));
    } while (0);

    upRuntime.reset();
    upPool.reset();
    upRtp.reset();
    upMjpeg.reset();
    spHub.reset();
    upReporter.reset();
    upSource.reset();      // 采集源最后释放：此时线程池已停止
    mapBackends.clear();   // 释放 Ort::Env / Session，必须早于 COM 反初始化
    if (true == bComInit) {
        CoUninitialize();
    }

    // 显式清理已经完成，直接结束进程：第三方运行时（Media Foundation /
    // ONNX Runtime）的 CRT 退出处理在部分环境下会死锁，跳过 CRT atexit。
    ::ExitProcess(static_cast<UINT>(s32Ret));
    return s32Ret;
}
// [AI-END]
