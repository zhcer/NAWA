/**
 * @file memory_store.h
 * @brief SQLite 本地记忆、检索和异步学习
 * @date 2026-12-18
 */
#pragma once

#include <mutex>
#include <string>

#include "nawa/config/config.h"
#include "nlohmann/json.hpp"

struct sqlite3;

namespace nawa {

class MemoryStore {
public:
    ~MemoryStore();
    bool open(const MemoryConfig& stConfig);
    bool available() const;
    nlohmann::json promptContext() const;
    nlohmann::json applyOperation(const nlohmann::json& jOp);
    nlohmann::json manage(const nlohmann::json& jRequest);

private:
    bool remember(const nlohmann::json& jEntry, bool bExplicit);
    bool copyBackup(bool bRestore, const std::string& sName);

    MemoryConfig m_stConfig;
    sqlite3* m_pDb = nullptr;
    mutable std::mutex m_mu;
    nlohmann::json m_jLastLearning;
};

}  // namespace nawa
