/**
 * @file workspace_journal.h
 * @brief 工作区任务和执行检查点
 */
#pragma once

#include "nawa/config/config.h"
#include "nlohmann/json.hpp"

namespace nawa {

/// 为新任务分配持久化标识。
std::string beginWorkspaceTask(const WorkspaceConfig& stCfg, const std::string& sGoal);

/// 以单个数据库更新保存已完成步骤与待执行动作。
bool saveWorkspaceTask(const WorkspaceConfig& stCfg, const std::string& sId, const std::string& sState,
                       const nlohmann::json& jSteps, const nlohmann::json& jPending);

/// 查询最近任务或指定任务。
nlohmann::json loadWorkspaceTasks(const WorkspaceConfig& stCfg, const std::string& sId = {});

/// 对工作区计划队列执行结构化操作。
nlohmann::json executeScheduleTool(const WorkspaceConfig& stCfg, const std::string& sTool,
                                   const nlohmann::json& jArgs);
nlohmann::json claimWorkspaceSchedule(const WorkspaceConfig& stCfg);
bool finishWorkspaceSchedule(const WorkspaceConfig& stCfg, const std::string& sId,
                             const std::string& sState, const std::string& sTaskId);

}  // namespace nawa
