/**
 * @file adapter.h
 * @brief 本机浏览器及 Office 结构化工具适配器
 */
#pragma once
#include "nawa/config/config.h"
#include "nlohmann/json.hpp"

namespace nawa {
nlohmann::json executeScript(const wchar_t* pRuntime, const char* pScript, const WorkspaceConfig& stCfg, const std::string& sTool,
                              const nlohmann::json& jArguments);
}
