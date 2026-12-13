/**
 * @file topology.h
 * @brief 运行框架拓扑：把六层架构 + 线程泳道描述成可被调试台绘制的一张图
 * @date 2026-12-13
 * @details 静态骨架（层/泳道/队列）+ 动态注入（帧图阶段来自配置），
 *          保证「图」始终与真实装配一致；节点指标由各组件运行期填充。
 */
// [AI-BEGIN]
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace nawa {

struct AppConfig;

/**
 * @struct TopoNode
 * @brief 架构图节点
 */
struct TopoNode {
    std::string m_sId;
    std::string m_sLabel;
    std::string m_sLayer;    ///< L1..L6
    std::string m_sLane;     ///< main | pool | orch | dialog | audio | mjpeg | report
    std::string m_sKind;     ///< source|pre|sched|algo|gate|state|sink|queue
    std::string m_sTunable;  ///< 非空表示该节点有热改参数，值对应 /api/config 的 patch 键
};

/**
 * @struct TopoEdge
 * @brief 架构图数据流边
 */
struct TopoEdge {
    std::string m_sFrom;
    std::string m_sTo;
    std::string m_sTopic;  ///< 交接的消息主题
    std::string m_sQueue;  ///< 非空表示经该队列异步交接
};

/**
 * @struct TopoGraph
 * @brief 架构图整体
 */
struct TopoGraph {
    std::vector<std::pair<std::string, std::string>> m_vecLayers;  ///< (L1, 输入层) ...
    std::vector<std::string> m_vecLanes;                           ///< 泳道顺序
    std::vector<TopoNode> m_vecNodes;
    std::vector<TopoEdge> m_vecEdges;
};

/**
 * @fn buildTopology
 * @brief 按配置构建架构图
 * @param[in] stCfg 应用配置
 * @param[in] bInteractionEnabled 交互层（对话/音频）是否启用
 * @param[in] bPreviewEnabled 预览层是否启用
 * @param[out] stGraph 输出拓扑
 * @return true 成功
 */
bool buildTopology(const AppConfig& stCfg, bool bInteractionEnabled, bool bPreviewEnabled,
                   TopoGraph& stGraph);

}  // namespace nawa
// [AI-END]
