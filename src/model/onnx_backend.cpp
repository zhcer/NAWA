/**
 * @file onnx_backend.cpp
 * @brief ONNX Runtime 后端：CUDA 插件注册、依赖预检、预热与 CPU 回退
 * @date 2026-12-06
 * @details ORT 1.32 的 CUDA 是插件 DLL，设备名必须是 CUDAExecutionProvider
 */
// [AI-BEGIN]
#include "nawa/model/infer_backend.h"

#include <chrono>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "nawa/common/log.h"
#include "nawa/common/types.h"

#ifdef NAWA_WITH_ORT

#include <windows.h>

#include <cstdlib>

#include <onnxruntime_cxx_api.h>

namespace nawa {
namespace {

/**
 * @fn widen
 * @brief 将 UTF-8 字符串转换为宽字符串（ORT 在 Windows 上使用 wchar_t 路径）
 * @param[in] sText 输入字符串
 * @return 宽字符串
 */
std::wstring widen(const std::string& sText) {
    std::wstring wsRet;
    int32_t s32Len = 0;

    if (true == sText.empty()) {
        return wsRet;
    }
    s32Len = MultiByteToWideChar(CP_UTF8, 0, sText.c_str(), static_cast<int>(sText.size()),
                                 nullptr, 0);
    wsRet.resize(static_cast<size_t>(s32Len));
    MultiByteToWideChar(CP_UTF8, 0, sText.c_str(), static_cast<int>(sText.size()),
                        wsRet.data(), s32Len);
    return wsRet;
}

/**
 * @fn getExeDir
 * @brief 获取可执行文件所在目录
 * @return 目录路径（不含结尾分隔符）
 */
std::wstring getExeDir() {
    wchar_t awchPath[MAX_PATH] = {0};
    std::wstring wsDir;
    size_t szPos = 0;

    ::GetModuleFileNameW(nullptr, awchPath, MAX_PATH);
    wsDir = awchPath;
    szPos = wsDir.find_last_of(L"\\/");
    if (std::wstring::npos != szPos) {
        wsDir.resize(szPos);
    }
    return wsDir;
}

/**
 * @fn findCudaProviderDll
 * @brief 查找 ORT CUDA 执行提供者插件 DLL（新版 ORT 将 CUDA 作为独立插件）
 * @param[out] wsPath 命中的 DLL 路径
 * @param[out] sErr 错误信息
 * @return true 找到
 */
bool findCudaProviderDll(std::wstring& wsPath, std::string& sErr) {
    bool bRet = false;
    std::wstring wsCandidate;
    const char* pRoot = nullptr;

    do {
        wsCandidate = getExeDir() + L"\\onnxruntime_providers_cuda.dll";
        if (INVALID_FILE_ATTRIBUTES != ::GetFileAttributesW(wsCandidate.c_str())) {
            wsPath = wsCandidate;
            bRet = true;
            break;
        }
        pRoot = std::getenv("NAWA_ORT_ROOT");
        if (nullptr != pRoot) {
            wsCandidate = widen(std::string(pRoot) + "/bin/onnxruntime_providers_cuda.dll");
            if (INVALID_FILE_ATTRIBUTES != ::GetFileAttributesW(wsCandidate.c_str())) {
                wsPath = wsCandidate;
                bRet = true;
                break;
            }
        }
        sErr = "onnxruntime_providers_cuda.dll not found next to exe";
    } while (0);

    return bRet;
}

/**
 * @fn checkCudaDependencies
 * @brief 预检 CUDA 提供者所需 DLL 能否加载，避免运行中 fail-fast 崩溃
 * @param[out] sErr 缺失依赖说明
 * @return true 依赖齐全
 */
bool checkCudaDependencies(std::string& sErr) {
    bool bRet = true;
    const wchar_t* apDlls[] = {L"cublasLt64_13.dll", L"cublas64_13.dll", L"cudart64_13.dll",
                               L"cudnn64_9.dll"};
    std::string sMissing;
    HMODULE hModule = nullptr;
    size_t szIdx = 0;
    int32_t s32MissCount = 0;

    // cudnn64_9 (CUDA 12 build) additionally needs the CUDA 12 math runtime,
    // so check that set too when cuDNN is resolvable.
    const wchar_t* apCudnnDeps[] = {L"cublasLt64_12.dll", L"cublas64_12.dll", L"cudart64_12.dll"};

    for (szIdx = 0; szIdx < sizeof(apDlls) / sizeof(apDlls[0]); ++szIdx) {
        hModule = ::LoadLibraryW(apDlls[szIdx]);
        if (nullptr == hModule) {
            if (0 == s32MissCount) {
                sMissing = "missing CUDA runtime DLL(s): ";
            }
            sMissing += std::string(1, ' ') + std::string(apDlls[szIdx], apDlls[szIdx] + wcslen(apDlls[szIdx]));
            ++s32MissCount;
            continue;
        }
        ::FreeLibrary(hModule);
    }

    for (szIdx = 0; szIdx < sizeof(apCudnnDeps) / sizeof(apCudnnDeps[0]); ++szIdx) {
        hModule = ::LoadLibraryW(apCudnnDeps[szIdx]);
        if (nullptr == hModule) {
            if (0 == s32MissCount) {
                sMissing = "missing CUDA runtime DLL(s) required by cuDNN 9: ";
            } else {
                sMissing += ", ";
            }
            sMissing += std::string(1, ' ') + std::string(apCudnnDeps[szIdx], apCudnnDeps[szIdx] + wcslen(apCudnnDeps[szIdx]));
            ++s32MissCount;
            continue;
        }
        ::FreeLibrary(hModule);
    }

    if (0 != s32MissCount) {
        sErr = sMissing;
        bRet = false;
    }
    return bRet;
}

class OnnxRuntimeBackend : public IInferBackend {
public:
    /**
     * @fn init
     * @brief 初始化环境与会话，GPU 不可用时自动回退 CPU
     * @param[in] stOpt 后端选项
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool init(const BackendOptions& stOpt, std::string& sErr) override {
        bool bRet = false;
        bool bUseCuda = DeviceKind::NAWA_DEVICE_GPU == stOpt.m_enDevice;
        std::string sCudaErr;

        do {
            try {
                OrtLoggingLevel enLogLevel = ORT_LOGGING_LEVEL_WARNING;
                if (nullptr != std::getenv("NAWA_ORT_VERBOSE")) {
                    enLogLevel = ORT_LOGGING_LEVEL_VERBOSE;
                }
                m_upEnv = std::make_unique<Ort::Env>(enLogLevel, "nawa");
            } catch (const std::exception& stEx) {
                sErr = std::string("onnx env init failed: ") + stEx.what();
                break;
            }

            if (true == bUseCuda) {
                if (false == createCudaSession(stOpt, sCudaErr)) {
                    NAWA_LOGW("onnx: CUDA EP unavailable (%s), falling back to CPU",
                              sCudaErr.c_str());
                    bUseCuda = false;
                }
            }
            if (false == bUseCuda) {
                if (false == createCpuSession(stOpt, sErr)) {
                    break;
                }
            }

            m_sDeviceName = (true == bUseCuda) ? "cuda" : "cpu";
            m_sName = "onnxruntime-" + m_sDeviceName;

            readIoInfo(sErr);
            if (false == sErr.empty()) {
                break;
            }

            NAWA_LOGI("onnx: loaded %s (%s) input=%s output=%s", stOpt.m_sModelPath.c_str(),
                      m_sDeviceName.c_str(), m_sInputName.c_str(), m_sOutputName.c_str());
            runWarmup();
            bRet = true;
        } while (0);

        return bRet;
    }

    /**
     * @fn infer
     * @brief 执行一次推理
     * @param[in] pInput 输入数据指针
     * @param[in] vecShape 输入形状
     * @param[out] vecOutputs 输出张量列表
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool infer(const float* pInput, const std::vector<int64_t>& vecShape,
               std::vector<Tensor>& vecOutputs, std::string& sErr) override {
        bool bRet = false;
        int64_t s64Count = 1;
        Ort::MemoryInfo stMemInfo = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        std::vector<Ort::Value> vecOutValues;
        const char* pInputNames[1] = {nullptr};
        std::lock_guard<std::mutex> stLock(m_mu);

        do {
            try {
                for (const auto s64Dim : vecShape) {
                    s64Count *= s64Dim;
                }
                Ort::Value stInput = Ort::Value::CreateTensor<float>(
                    stMemInfo, const_cast<float*>(pInput), static_cast<size_t>(s64Count),
                    vecShape.data(), vecShape.size());

                pInputNames[0] = m_sInputName.c_str();
                vecOutValues =
                    m_upSession->Run(Ort::RunOptions{nullptr}, pInputNames, &stInput, 1,
                                     m_vecOutputPtrs.data(), m_vecOutputPtrs.size());

                vecOutputs.clear();
                for (auto& stValue : vecOutValues) {
                    Tensor stTensor;
                    auto stInfo = stValue.GetTensorTypeAndShapeInfo();
                    const float* pData = stValue.GetTensorData<float>();
                    size_t szCount = stInfo.GetElementCount();

                    stTensor.m_vecShape = stInfo.GetShape();
                    stTensor.m_vecData.assign(pData, pData + szCount);
                    vecOutputs.push_back(std::move(stTensor));
                }
                bRet = true;
            } catch (const std::exception& stEx) {
                sErr = std::string("onnx infer failed: ") + stEx.what();
            }
        } while (0);

        return bRet;
    }

    /**
     * @fn getName
     * @brief 获取后端名称
     * @return 后端名称
     */
    const std::string& getName() const override { return m_sName; }

private:
    /**
     * @fn createCpuSession
     * @brief 创建 CPU 推理会话
     * @param[in] stOpt 后端选项
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool createCpuSession(const BackendOptions& stOpt, std::string& sErr) {
        bool bRet = false;
        Ort::SessionOptions stOptions;

        do {
            try {
                stOptions.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
                stOptions.SetIntraOpNumThreads(1);
                // 只保留错误级：默认 W 级会刷出 EP 配置类告警
                stOptions.SetLogSeverityLevel(ORT_LOGGING_LEVEL_ERROR);
                m_upSession = std::make_unique<Ort::Session>(*m_upEnv,
                                                            widen(stOpt.m_sModelPath).c_str(),
                                                            stOptions);
                bRet = true;
            } catch (const std::exception& stEx) {
                sErr = stEx.what();
                m_upSession.reset();
            }
        } while (0);

        return bRet;
    }

    /**
     * @fn createCudaSession
     * @brief 注册 CUDA 插件与提供者设备，创建 GPU 会话
     * @param[in] stOpt 后端选项
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool createCudaSession(const BackendOptions& stOpt, std::string& sErr) {
        bool bRet = false;
        std::wstring wsDll;
        std::vector<Ort::ConstEpDevice> vecDevices;
        std::vector<Ort::ConstEpDevice> vecCuda;
        Ort::SessionOptions stOptions;
        std::unordered_map<std::string, std::string> mapOptions;

        do {
            if (false == findCudaProviderDll(wsDll, sErr)) {
                break;
            }
            // 依赖缺失时直接回退 CPU，避免在 ORT/CUDA 内部 fail-fast 崩溃
            if (false == checkCudaDependencies(sErr)) {
                break;
            }
            try {
                m_upEnv->RegisterExecutionProviderLibrary("CUDA", wsDll);
                vecDevices = m_upEnv->GetEpDevices();
            } catch (const std::exception& stEx) {
                sErr = std::string("register CUDA plugin failed: ") + stEx.what();
                break;
            }

            for (const auto& stDevice : vecDevices) {
                NAWA_LOGD("onnx: ep device '%s' vendor='%s'",
                          (nullptr != stDevice.EpName()) ? stDevice.EpName() : "?",
                          (nullptr != stDevice.EpVendor()) ? stDevice.EpVendor() : "?");
                // 插件注册后提供者名称为 "CUDAExecutionProvider"
                if (nullptr != stDevice.EpName() &&
                    std::string::npos != std::string(stDevice.EpName()).find("CUDA")) {
                    vecCuda.push_back(stDevice);
                }
            }
            if (true == vecCuda.empty()) {
                sErr = "no CUDA EP devices reported after plugin registration";
                break;
            }

            try {
                stOptions.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
                stOptions.SetIntraOpNumThreads(1);
                stOptions.SetLogSeverityLevel(ORT_LOGGING_LEVEL_ERROR);
                mapOptions["device_id"] = std::to_string(stOpt.m_s32GpuId);
                // 默认 EXHAUSTIVE 会对每个卷积做实测选优，小模型上开销极大
                mapOptions["cudnn_conv_algo_search"] = "HEURISTIC";
                mapOptions["do_copy_in_default_stream"] = "1";
                mapOptions["arena_extend_strategy"] = "kSameAsRequested";
                stOptions.AppendExecutionProvider_V2(*m_upEnv, vecCuda, mapOptions);
                m_upSession = std::make_unique<Ort::Session>(*m_upEnv,
                                                            widen(stOpt.m_sModelPath).c_str(),
                                                            stOptions);
                bRet = true;
            } catch (const std::exception& stEx) {
                sErr = std::string("cuda session failed: ") + stEx.what();
                m_upSession.reset();
            }
        } while (0);

        return bRet;
    }

    /**
     * @fn readIoInfo
     * @brief 读取会话的输入输出名称与输入形状
     * @param[out] sErr 错误信息
     * @return 无
     */
    void readIoInfo(std::string& sErr) {
        Ort::AllocatorWithDefaultOptions stAllocator;
        Ort::TypeInfo stTypeInfo;
        size_t szIdx = 0;

        do {
            try {
                auto upInputName = m_upSession->GetInputNameAllocated(0, stAllocator);
                auto upOutputName = m_upSession->GetOutputNameAllocated(0, stAllocator);
                m_sInputName = upInputName.get();
                m_sOutputName = upOutputName.get();

                // 多输出模型（如 YuNet 有 12 个输出）必须全部取回，否则解码无从下手
                m_vecOutputNames.clear();
                for (szIdx = 0; szIdx < m_upSession->GetOutputCount(); ++szIdx) {
                    auto upName = m_upSession->GetOutputNameAllocated(szIdx, stAllocator);

                    m_vecOutputNames.emplace_back(upName.get());
                }
                if (true == m_vecOutputNames.empty()) {
                    m_vecOutputNames.push_back(m_sOutputName);
                }
                m_vecOutputPtrs.clear();
                for (const std::string& sName : m_vecOutputNames) {
                    m_vecOutputPtrs.push_back(sName.c_str());
                }

                stTypeInfo = m_upSession->GetInputTypeInfo(0);
                m_vecInputShape = stTypeInfo.GetTensorTypeAndShapeInfo().GetShape();
            } catch (const std::exception& stEx) {
                sErr = std::string("onnx io introspection failed: ") + stEx.what();
            }
        } while (0);
        return;
    }

    /**
     * @fn runWarmup
     * @brief 用哑输入做一次预热，把 cuDNN 引擎构建等首帧开销前置到启动阶段
     * @return 无
     */
    void runWarmup() {
        std::vector<float> vecDummy;
        std::vector<int64_t> vecShape;
        std::vector<Tensor> vecOut;
        std::string sErr;
        TimePoint tpStart;
        double d64Ms = 0.0;

        do {
            if (nullptr != std::getenv("NAWA_NO_WARMUP")) {
                break;
            }
            if (4 != m_vecInputShape.size() || 0 >= m_vecInputShape[1] ||
                0 >= m_vecInputShape[2] || 0 >= m_vecInputShape[3]) {
                break;  // 动态形状模型跳过预热
            }
            vecShape = m_vecInputShape;
            vecDummy.assign(static_cast<size_t>(vecShape[1] * vecShape[2] * vecShape[3]), 0.f);

            tpStart = now();
            if (false == infer(vecDummy.data(), vecShape, vecOut, sErr)) {
                NAWA_LOGW("onnx: warmup skipped (%s)", sErr.c_str());
                break;
            }
            d64Ms = std::chrono::duration<double, std::milli>(now() - tpStart).count();
            NAWA_LOGI("onnx: warmup done in %.1f ms", d64Ms);
        } while (0);
        return;
    }

    std::unique_ptr<Ort::Env> m_upEnv;
    std::unique_ptr<Ort::Session> m_upSession;
    std::string m_sInputName;
    std::string m_sOutputName;
    std::vector<std::string> m_vecOutputNames;
    std::vector<const char*> m_vecOutputPtrs;
    std::string m_sDeviceName = "cpu";
    std::string m_sName = "onnxruntime";
    std::vector<int64_t> m_vecInputShape;
    std::mutex m_mu;
};

}  // namespace

/**
 * @fn createOnnxRuntimeBackend
 * @brief 创建 ONNX Runtime 推理后端
 * @return 后端实例
 */
std::unique_ptr<IInferBackend> createOnnxRuntimeBackend() {
    std::unique_ptr<IInferBackend> upRet;

    upRet = std::make_unique<OnnxRuntimeBackend>();
    return upRet;
}

}  // namespace nawa

#else  // !NAWA_WITH_ORT

namespace nawa {

/**
 * @fn createOnnxRuntimeBackend
 * @brief 未启用 ORT 时的空实现
 * @return 恒为 nullptr
 */
std::unique_ptr<IInferBackend> createOnnxRuntimeBackend() { return nullptr; }

}  // namespace nawa

#endif
// [AI-END]
