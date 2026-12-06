/**
 * @file infer_backend.h
 * @brief 推理后端抽象与选项（设备、模型路径、在途上限）
 * @date 2026-12-06
 * @details 上层只依赖接口，ONNX Runtime / TensorRT 可替换
 */
// [AI-BEGIN]
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nawa {

struct Tensor {
    std::vector<int64_t> m_vecShape;
    std::vector<float> m_vecData;
};

enum class DeviceKind {
    NAWA_DEVICE_CPU = 0,
    NAWA_DEVICE_GPU = 1
};

struct BackendOptions {
    std::string m_sModelPath;
    DeviceKind m_enDevice = DeviceKind::NAWA_DEVICE_CPU;
    int32_t m_s32GpuId = 0;
    int32_t m_s32MaxInflight = 1;
};

// 推理后端是可插拔的阶段服务：当前 ONNX Runtime，后续 TensorRT，接口不变。
class IInferBackend {
public:
    /**
     * @fn ~IInferBackend
     * @brief 析构函数
     * @return 无
     */
    virtual ~IInferBackend() = default;

    /**
     * @fn init
     * @brief 初始化后端并加载模型
     * @param[in] stOpt 后端选项
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    virtual bool init(const BackendOptions& stOpt, std::string& sErr) = 0;

    /**
     * @fn infer
     * @brief 执行一次推理
     * @param[in] pInput 输入数据指针
     * @param[in] vecShape 输入形状
     * @param[out] vecOutputs 输出张量列表
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    virtual bool infer(const float* pInput, const std::vector<int64_t>& vecShape,
                       std::vector<Tensor>& vecOutputs, std::string& sErr) = 0;

    /**
     * @fn getName
     * @brief 获取后端名称
     * @return 后端名称
     */
    virtual const std::string& getName() const = 0;
};

/**
 * @fn createOnnxRuntimeBackend
 * @brief 创建 ONNX Runtime 推理后端
 * @return 后端实例，未启用 NAWA_WITH_ORT 时返回 nullptr
 */
std::unique_ptr<IInferBackend> createOnnxRuntimeBackend();

}  // namespace nawa
// [AI-END]
