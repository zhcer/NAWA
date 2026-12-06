/**
 * @file runtime_tunables.h
 * @brief 可热改参数的唯一存放点：检测阈值、预览编码参数、日志级别
 * @date 2026-12-06
 * @details 阶段实例在构造时只拿到指针，运行期一律现读，因此并发修改不会出现半更新状态
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "nawa/config/config.h"

namespace nawa {

// 单个检测阶段的热改参数（多帧并发读取，写入来自 HTTP 线程）
struct StageTune {
    std::atomic<float> m_f32Conf{0.25f};
    std::atomic<float> m_f32Iou{0.45f};
    std::atomic<int32_t> m_s32MaxDet{300};
    std::atomic<int32_t> m_s32EveryN{1};
};

// 一次热改请求的处理结果
struct PatchResult {
    std::vector<std::string> m_vecApplied;
    std::vector<std::string> m_vecNeedRestart;
    std::vector<std::string> m_vecRejected;
};

/**
 * @class RuntimeTunables
 * @brief 维护全部可热改参数，并负责补丁的校验与提交
 */
class RuntimeTunables {
public:
    /**
     * @fn RuntimeTunables
     * @brief 依据启动配置初始化热改参数
     * @param[in] stCfg 启动配置
     * @return 无
     */
    explicit RuntimeTunables(const AppConfig& stCfg);

    /**
     * @fn findStage
     * @brief 按阶段标识查找热改参数
     * @param[in] sStageId 阶段标识
     * @return 命中返回指针（生命周期与对象相同），否则返回 nullptr
     */
    StageTune* findStage(const std::string& sStageId);

    /**
     * @fn getOverlay
     * @brief 是否叠加检测框
     * @return true 叠加
     */
    bool getOverlay() const;

    /**
     * @fn getJpegQuality
     * @brief 获取 JPEG 质量
     * @return 质量值
     */
    int32_t getJpegQuality() const;

    /**
     * @fn getPreviewFps
     * @brief 获取预览发布帧率上限
     * @return 帧率
     */
    int32_t getPreviewFps() const;

    /**
     * @fn getPreviewWidth
     * @brief 获取预览缩放目标宽
     * @return 宽度（0 表示跟随采集）
     */
    int32_t getPreviewWidth() const;

    /**
     * @fn getPreviewHeight
     * @brief 获取预览缩放目标高
     * @return 高度（0 表示跟随采集）
     */
    int32_t getPreviewHeight() const;

    /**
     * @fn getLogLevel
     * @brief 获取日志级别名称
     * @return 级别名称
     */
    std::string getLogLevel() const;

    /**
     * @fn applyToConfig
     * @brief 把当前热改值写回配置副本，用于生成生效配置视图
     * @param[inout] stCfg 目标配置
     * @return 无
     */
    void applyToConfig(AppConfig& stCfg) const;

    /**
     * @fn applyPatch
     * @brief 校验并提交热改补丁（全量校验通过才提交，避免半应用）
     * @param[in] sPatchJson 只包含可热改字段的 JSON 补丁
     * @param[out] stResult 应用/需重启/被拒绝的明细
     * @return true 无任何字段被拒绝
     */
    bool applyPatch(const std::string& sPatchJson, PatchResult& stResult);

    /**
     * @fn toJson
     * @brief 输出当前热改值
     * @return JSON 字符串
     */
    std::string toJson() const;

private:
    std::map<std::string, std::unique_ptr<StageTune>> m_mapStages;
    mutable std::mutex m_mu;
    bool m_bOverlay = true;
    int32_t m_s32JpegQuality = 70;
    int32_t m_s32PreviewFps = 30;
    int32_t m_s32PreviewWidth = 0;
    int32_t m_s32PreviewHeight = 0;
    std::string m_sLogLevel = "info";
    // RTP 会话的分辨率是编码器与 SDP 的一部分，运行期不能改
    bool m_bRtpEnabled = false;
};

}  // namespace nawa
