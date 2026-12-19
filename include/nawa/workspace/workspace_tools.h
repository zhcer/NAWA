/**
 * @file workspace_tools.h
 * @brief 本机工作区的结构化工具
 */
#pragma once

#include "nawa/config/config.h"
#include "nlohmann/json.hpp"

namespace nawa {

/// 注册表同时用于提示词和白名单。
nlohmann::json workspaceTools(const WorkspaceConfig& stCfg);
/// 精简的分组索引。
nlohmann::json workspaceIndex(const WorkspaceConfig& stCfg);

/// 执行一次已注册的工作区操作并返回结构化回执。
nlohmann::json executeWorkspaceTool(const WorkspaceConfig& stCfg, const std::string& sName,
                                    const nlohmann::json& jArgs);

}  // namespace nawa
