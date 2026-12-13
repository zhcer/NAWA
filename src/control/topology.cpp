/**
 * @file topology.cpp
 * @brief 架构图构建实现：静态六层骨架 + 配置驱动的帧图阶段 + 队列节点
 * @date 2026-12-13
 * @details 帧图阶段必须从配置读，改 pipeline.stages 后图要跟着变，
 *          否则「图」会变成一句过期的注释，反而误导排查。
 */
// [AI-BEGIN]
#include "nawa/control/topology.h"

#include <string>
#include <vector>

#include "nawa/config/config.h"

namespace nawa {
namespace {

/// 阶段节点 id 前缀，避免与静态节点（如 report）重名
const char* const kStagePrefix = "stage:";

/**
 * @fn addNode
 * @brief 追加一个节点
 * @param[out] stGraph 拓扑
 * @param[in] sId 节点 id
 * @param[in] sLabel 显示名
 * @param[in] sLayer 所属层
 * @param[in] sLane 所属泳道
 * @param[in] sKind 节点类型
 * @param[in] sTunable 热改键（可为空）
 * @return 无
 */
void addNode(TopoGraph& stGraph, const std::string& sId, const std::string& sLabel,
             const std::string& sLayer, const std::string& sLane, const std::string& sKind,
             const std::string& sTunable) {
    TopoNode stNode;

    stNode.m_sId = sId;
    stNode.m_sLabel = sLabel;
    stNode.m_sLayer = sLayer;
    stNode.m_sLane = sLane;
    stNode.m_sKind = sKind;
    stNode.m_sTunable = sTunable;
    stGraph.m_vecNodes.push_back(std::move(stNode));
    return;
}

/**
 * @fn addEdge
 * @brief 追加一条数据流边
 * @param[out] stGraph 拓扑
 * @param[in] sFrom 起点节点 id
 * @param[in] sTo 终点节点 id
 * @param[in] sTopic 消息主题
 * @param[in] sQueue 队列名（同步交接时为空）
 * @return 无
 */
void addEdge(TopoGraph& stGraph, const std::string& sFrom, const std::string& sTo,
             const std::string& sTopic, const std::string& sQueue) {
    TopoEdge stEdge;

    stEdge.m_sFrom = sFrom;
    stEdge.m_sTo = sTo;
    stEdge.m_sTopic = sTopic;
    stEdge.m_sQueue = sQueue;
    stGraph.m_vecEdges.push_back(std::move(stEdge));
    return;
}

/**
 * @fn stageNodeId
 * @brief 由阶段 id 生成节点 id
 * @param[in] sStageId 阶段 id
 * @return 节点 id
 */
std::string stageNodeId(const std::string& sStageId) { return kStagePrefix + sStageId; }

/**
 * @fn stageLabel
 * @brief 阶段显示名
 * @param[in] sType 阶段类型
 * @return 显示名
 */
std::string stageLabel(const std::string& sType) {
    std::string sRet = sType;

    if ("yolo_detect" == sType) {
        sRet = "目标检测";
    } else if ("face_emotion" == sType) {
        sRet = "人脸情绪";
    } else if ("report" == sType) {
        sRet = "结果上报";
    } else if ("preview" == sType) {
        sRet = "预览发布";
    }
    return sRet;
}

/**
 * @fn stageLayer
 * @brief 阶段所属层：算法节点在 L4，汇聚节点在 L6
 * @param[in] sType 阶段类型
 * @return 层 id
 */
std::string stageLayer(const std::string& sType) {
    std::string sRet = "L4";

    if ("report" == sType || "preview" == sType) {
        sRet = "L6";
    }
    return sRet;
}

/**
 * @fn stageKind
 * @brief 阶段节点类型
 * @param[in] sType 阶段类型
 * @return 类型名
 */
std::string stageKind(const std::string& sType) {
    std::string sRet = "algo";

    if ("report" == sType || "preview" == sType) {
        sRet = "sink";
    }
    return sRet;
}

}  // namespace

/**
 * @fn buildTopology
 * @brief 按配置构建架构图
 * @param[in] stCfg 应用配置
 * @param[in] bInteractionEnabled 交互层是否启用
 * @param[in] bPreviewEnabled 预览层是否启用
 * @param[out] stGraph 输出拓扑
 * @return true 成功
 */
bool buildTopology(const AppConfig& stCfg, bool bInteractionEnabled, bool bPreviewEnabled,
                   TopoGraph& stGraph) {
    bool bRet = false;
    size_t szIdx = 0;
    bool bHasStageReport = false;
    bool bHasStagePreview = false;

    stGraph.m_vecLayers.clear();
    stGraph.m_vecLanes.clear();
    stGraph.m_vecNodes.clear();
    stGraph.m_vecEdges.clear();

    do {
        stGraph.m_vecLayers.push_back({"L1", "图像/音频输入层"});
        stGraph.m_vecLayers.push_back({"L2", "预处理层"});
        stGraph.m_vecLayers.push_back({"L3", "调度层"});
        stGraph.m_vecLayers.push_back({"L4", "编排/算法层"});
        stGraph.m_vecLayers.push_back({"L5", "结果封装层"});
        stGraph.m_vecLayers.push_back({"L6", "输出/上报层"});

        // 泳道顺序即图上从上到下的排列，与线程创建顺序一致
        stGraph.m_vecLanes.push_back("main");
        stGraph.m_vecLanes.push_back("pool");
        stGraph.m_vecLanes.push_back("queues");
        stGraph.m_vecLanes.push_back("orch");
        stGraph.m_vecLanes.push_back("dialog");
        stGraph.m_vecLanes.push_back("audio");
        stGraph.m_vecLanes.push_back("mjpeg");
        stGraph.m_vecLanes.push_back("report");

        // ---- L1 输入层 ----
        addNode(stGraph, "src.camera", "相机采集", "L1", "main", "source", "");
        if (true == bInteractionEnabled) {
            addNode(stGraph, "src.audio", "麦克风采集", "L1", "audio", "source", "");
        }

        // ---- L2 预处理层 ----
        addNode(stGraph, "pre.nv12", "NV12 转 BGRA", "L2", "main", "pre", "");

        // ---- L3 调度层 ----
        addNode(stGraph, "sched.pool", "线程池", "L3", "pool", "sched", "");
        addNode(stGraph, "sched.dag", "帧图调度", "L3", "pool", "sched", "");

        // ---- L4 编排层：中枢 + 门控 + 五类队列 ----
        addNode(stGraph, "orch.pump", "中枢泵", "L4", "orch", "sched", "");
        addNode(stGraph, "gate", "注意力门控", "L4", "orch", "gate", "attention");
        // 队列单独一条泳道：它们是生产者线程与中枢之间的交接边界，
        // 挂在中枢泳道里会把那条泳道撑高，读图反而更难
        addNode(stGraph, "q.cmd", "命令队列", "L4", "queues", "queue", "");
        addNode(stGraph, "q.event", "事件队列", "L4", "queues", "queue", "");
        addNode(stGraph, "q.state", "状态队列", "L4", "queues", "queue", "");
        addNode(stGraph, "q.obs", "观测队列", "L4", "queues", "queue", "");
        addNode(stGraph, "q.data", "数据面队列", "L4", "queues", "queue", "");

        // ---- L4 算法节点：音频 ----
        if (true == bInteractionEnabled) {
            addNode(stGraph, "asr", "语音识别", "L4", "audio", "algo", "vad");
        }

        // ---- L4/L6 算法与汇聚节点：来自配置的帧图阶段 ----
        for (szIdx = 0; szIdx < stCfg.m_stPipeline.m_vecStages.size(); ++szIdx) {
            const StageConfig& stSpec = stCfg.m_stPipeline.m_vecStages[szIdx];
            std::string sNodeId = stageNodeId(stSpec.m_sId);

            if (std::string::npos != stSpec.m_sType.find("report")) {
                bHasStageReport = true;
            }
            if (std::string::npos != stSpec.m_sType.find("preview")) {
                bHasStagePreview = true;
            }
            addNode(stGraph, sNodeId, stageLabel(stSpec.m_sType) + " (" + stSpec.m_sId + ")",
                    stageLayer(stSpec.m_sType), "pool", stageKind(stSpec.m_sType),
                    (0 == szIdx) ? ("stage:" + stSpec.m_sId) : std::string());
        }

        // ---- L5 结果封装层 ----
        addNode(stGraph, "state.store", "状态字段合并", "L5", "orch", "state", "");
        if (true == bInteractionEnabled) {
            addNode(stGraph, "state.snapshot", "结果封装（人物状态表）", "L5", "dialog", "state",
                    "");
            addNode(stGraph, "dialog.turn", "回合编排", "L5", "dialog", "state", "dialog");
        }

        // ---- L6 输出层 ----
        if (true == bInteractionEnabled) {
            addNode(stGraph, "llm", "LLM 对话", "L6", "dialog", "algo", "llm");
            addNode(stGraph, "tts", "语音合成", "L6", "dialog", "sink", "tts");
        }
        if (true == bPreviewEnabled) {
            addNode(stGraph, "preview", "MJPEG 编码", "L6", "mjpeg", "sink", "preview");
        }
        addNode(stGraph, "http.report", "HTTP 上报", "L6", "report", "sink", "report");

        // ---- 边：图像数据流 ----
        addEdge(stGraph, "src.camera", "pre.nv12", "frame", "");
        addEdge(stGraph, "pre.nv12", "sched.dag", "frame", "");
        addEdge(stGraph, "sched.pool", "sched.dag", "task", "");
        for (szIdx = 0; szIdx < stCfg.m_stPipeline.m_vecStages.size(); ++szIdx) {
            const StageConfig& stSpec = stCfg.m_stPipeline.m_vecStages[szIdx];
            std::string sSelf = stageNodeId(stSpec.m_sId);
            size_t szIn = 0;

            if (true == stSpec.m_vecInputs.empty()) {
                addEdge(stGraph, "sched.dag", sSelf, "frame", "");
            }
            for (szIn = 0; szIn < stSpec.m_vecInputs.size(); ++szIn) {
                addEdge(stGraph, stageNodeId(stSpec.m_vecInputs[szIn]), sSelf, "frame", "");
            }
        }

        // ---- 边：算法结果 → 中枢队列 ----
        for (szIdx = 0; szIdx < stCfg.m_stPipeline.m_vecStages.size(); ++szIdx) {
            const StageConfig& stSpec = stCfg.m_stPipeline.m_vecStages[szIdx];
            std::string sSelf = stageNodeId(stSpec.m_sId);

            if ("face_emotion" == stSpec.m_sType) {
                addEdge(stGraph, sSelf, "q.obs", "OBSERVATION", "observation");
            } else if ("report" != stSpec.m_sType && "preview" != stSpec.m_sType) {
                addEdge(stGraph, sSelf, "q.state", "STATE_UPDATE", "state");
            }
        }

        // ---- 边：音频数据流 ----
        if (true == bInteractionEnabled) {
            addEdge(stGraph, "src.audio", "asr", "pcm", "");
            addEdge(stGraph, "asr", "q.event", "asr.final", "event");
            addEdge(stGraph, "asr", "q.state", "STATE_UPDATE", "state");
        }

        // ---- 边：中枢派发 ----
        addEdge(stGraph, "q.cmd", "orch.pump", "pump", "");
        addEdge(stGraph, "q.event", "orch.pump", "pump", "");
        addEdge(stGraph, "q.state", "orch.pump", "pump", "");
        addEdge(stGraph, "q.obs", "orch.pump", "pump", "");
        addEdge(stGraph, "q.data", "orch.pump", "pump", "");
        addEdge(stGraph, "orch.pump", "state.store", "publish", "");
        addEdge(stGraph, "orch.pump", "gate", "observation", "");

        // ---- 边：结果封装 → 对话 ----
        if (true == bInteractionEnabled) {
            addEdge(stGraph, "gate", "dialog.turn", "submit", "");
            addEdge(stGraph, "state.store", "state.snapshot", "snapshot", "");
            addEdge(stGraph, "state.snapshot", "dialog.turn", "state_block", "");
            addEdge(stGraph, "dialog.turn", "llm", "prompt", "");
            addEdge(stGraph, "llm", "dialog.turn", "reply", "");
            addEdge(stGraph, "dialog.turn", "tts", "speak", "");
        }

        // ---- 边：输出层 ----
        for (szIdx = 0; szIdx < stCfg.m_stPipeline.m_vecStages.size(); ++szIdx) {
            const StageConfig& stSpec = stCfg.m_stPipeline.m_vecStages[szIdx];
            std::string sSelf = stageNodeId(stSpec.m_sId);

            if ("report" == stSpec.m_sType) {
                addEdge(stGraph, sSelf, "http.report", "envelope", "report");
            } else if ("preview" == stSpec.m_sType && true == bPreviewEnabled) {
                addEdge(stGraph, sSelf, "preview", "snapshot", "");
            }
        }
        (void)bHasStageReport;
        (void)bHasStagePreview;
        bRet = true;
    } while (0);

    return bRet;
}

}  // namespace nawa
// [AI-END]
