/**
 * @file memory_store.cpp
 * @brief 本地长期记忆和 SQLite 持久化
 * @date 2026-12-18
 */
#include "nawa/memory/memory_store.h"

#include <winsqlite/winsqlite3.h>

#include "nawa/common/log.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string_view>

namespace nawa {
namespace {
using Json = nlohmann::json;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
constexpr int kDatabaseId = 0x4E415741;
constexpr int kSchemaVersion = 1;

Statement prepare(sqlite3* pDb, const char* pSql) {
    sqlite3_stmt* pStmt = nullptr;
    sqlite3_prepare_v2(pDb, pSql, -1, &pStmt, nullptr);
    return Statement(pStmt, sqlite3_finalize);
}

bool exec(sqlite3* pDb, const char* pSql) {
    return SQLITE_OK == sqlite3_exec(pDb, pSql, nullptr, nullptr, nullptr);
}

int scalar(sqlite3* pDb, const char* pSql) {
    auto upStmt = prepare(pDb, pSql);
    return upStmt && SQLITE_ROW == sqlite3_step(upStmt.get()) ?
        sqlite3_column_int(upStmt.get(), 0) : -1;
}

void bindText(sqlite3_stmt* pStmt, int s32Index, const std::string& sText) {
    sqlite3_bind_text(pStmt, s32Index, sText.data(), static_cast<int>(sText.size()), SQLITE_TRANSIENT);
}

std::string column(sqlite3_stmt* pStmt, int s32Index) {
    const auto* pData = sqlite3_column_text(pStmt, s32Index);
    return pData ? reinterpret_cast<const char*>(pData) : "";
}

std::string trim(std::string sText) {
    constexpr std::array<std::string_view, 8> kEnd = {" ", "\t", "\n", "。", "！", "？", "!", "?"};
    bool bChanged = true;
    while (bChanged && !sText.empty()) {
        bChanged = false;
        for (auto sEnd : kEnd) {
            if (sText.size() >= sEnd.size() &&
                0 == sText.compare(sText.size() - sEnd.size(), sEnd.size(), sEnd)) {
                sText.resize(sText.size() - sEnd.size());
                bChanged = true;
            }
        }
    }
    const size_t szStart = sText.find_first_not_of(" \t\r\n");
    return szStart == std::string::npos ? "" : sText.substr(szStart);
}

bool validField(const std::string& sText) {
    return !sText.empty() && sText.size() <= 300 && sText.find('\0') == std::string::npos;
}

Json row(sqlite3_stmt* pStmt) {
    return {{"id", sqlite3_column_int64(pStmt, 0)}, {"category", column(pStmt, 1)},
            {"key", column(pStmt, 2)}, {"value", column(pStmt, 3)}, {"pending", column(pStmt, 4)},
            {"source", column(pStmt, 5)}, {"updated_at", sqlite3_column_int64(pStmt, 6)},
            {"shared", 0 != sqlite3_column_int(pStmt, 7)}};
}

}  // namespace

MemoryStore::~MemoryStore() {
    if (m_pDb) {
        sqlite3_close(m_pDb);
    }
}

bool MemoryStore::open(const MemoryConfig& stConfig) {
    std::lock_guard<std::mutex> stLock(m_mu);
    sqlite3* pDb = nullptr;
    std::error_code ecDir;
    int s32Version = -1;
    int32_t s32Total = 0;
    int32_t s32Shared = 0;
    bool bRet = false;

    do {
        if (m_pDb) {
            bRet = true;
            break;
        }
        if (!stConfig.m_bEnabled || stConfig.m_sPath.empty()) {
            break;
        }
        const auto pathParent = std::filesystem::u8path(stConfig.m_sPath).parent_path();
        if (!pathParent.empty()) {
            std::filesystem::create_directories(pathParent, ecDir);
        }
        if (ecDir || SQLITE_OK != sqlite3_open_v2(stConfig.m_sPath.c_str(), &pDb,
                SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr)) {
            break;
        }
        sqlite3_busy_timeout(pDb, 150);
        s32Version = scalar(pDb, "PRAGMA user_version");
        if (0 == s32Version && (0 != scalar(pDb, "SELECT count(*) FROM sqlite_master WHERE name NOT LIKE 'sqlite_%'") ||
                                0 != scalar(pDb, "PRAGMA application_id"))) {
            break;
        }
        if (0 == s32Version && !exec(pDb,
            "BEGIN IMMEDIATE;"
            "CREATE TABLE IF NOT EXISTS memories(id INTEGER PRIMARY KEY, user_id TEXT NOT NULL,"
            "category TEXT NOT NULL, key TEXT NOT NULL, value TEXT NOT NULL,"
            "pending TEXT NOT NULL DEFAULT '', source TEXT NOT NULL, updated_at INTEGER NOT NULL,"
            "shared INTEGER NOT NULL DEFAULT 0, UNIQUE(user_id,category,key));"
            "PRAGMA application_id=1312905025; PRAGMA user_version=1; COMMIT;")) {
            break;
        }
        if (kSchemaVersion != scalar(pDb, "PRAGMA user_version") ||
            kDatabaseId != scalar(pDb, "PRAGMA application_id")) {
            break;
        }
        exec(pDb, "PRAGMA secure_delete=ON");
        s32Total = scalar(pDb, "SELECT count(*) FROM memories WHERE user_id='default'");
        s32Shared = scalar(pDb, "SELECT count(*) FROM memories WHERE user_id='default' AND shared=1");
        m_stConfig = stConfig;
        m_pDb = pDb;
        pDb = nullptr;
        bRet = true;
        NAWA_LOGI("[memory] opened %s (%d entries, %d shared)", stConfig.m_sPath.c_str(),
                  s32Total, s32Shared);
        if (0 < s32Total && 0 == s32Shared) {
            NAWA_LOGW("[memory] %d entries but none shared; nothing will be sent to the model",
                      s32Total);
        }
    } while (0);
    if (pDb) {
        sqlite3_close(pDb);
    }
    return bRet;
}

bool MemoryStore::available() const {
    std::lock_guard<std::mutex> stLock(m_mu);
    return nullptr != m_pDb;
}

bool MemoryStore::remember(const Json& jEntry, bool bExplicit) {
    const std::string sCategory = trim(jEntry.value("category", ""));
    const std::string sKey = trim(jEntry.value("key", ""));
    const std::string sValue = trim(jEntry.value("value", ""));
    const auto s64Id = jEntry.value("id", int64_t{0});
    const bool bShared = jEntry.value("shared", true);
    Statement upStmt(nullptr, sqlite3_finalize);
    bool bRet = false;

    do {
        if (!m_pDb || !validField(sCategory) || !validField(sKey) || !validField(sValue)) {
            break;
        }
        if (0 < s64Id) {
            upStmt = prepare(m_pDb, "UPDATE memories SET category=?,key=?,value=?,pending='',"
                "source='explicit',updated_at=strftime('%s','now'),shared=COALESCE(?,shared) WHERE user_id='default' AND id=?");
        } else {
            upStmt = prepare(m_pDb, bExplicit ?
                "INSERT INTO memories(category,key,value,source,shared,user_id,updated_at)"
                "VALUES(?,?,?,'explicit',?,'default',strftime('%s','now')) ON CONFLICT(user_id,category,key) DO UPDATE SET "
                "value=excluded.value,pending='',source='explicit',updated_at=excluded.updated_at,"
                "shared=CASE WHEN ? THEN excluded.shared ELSE memories.shared END" :
                "INSERT INTO memories(category,key,value,source,shared,user_id,updated_at)"
                "VALUES(?,?,?,'learned',?,'default',strftime('%s','now')) ON CONFLICT(user_id,category,key) DO UPDATE SET "
                "pending=excluded.value WHERE memories.value<>excluded.value AND memories.pending<>excluded.value");
        }
        if (!upStmt) {
            break;
        }
        bindText(upStmt.get(), 1, sCategory);
        bindText(upStmt.get(), 2, sKey);
        bindText(upStmt.get(), 3, sValue);
        if (s64Id > 0 && !jEntry.contains("shared")) {
            sqlite3_bind_null(upStmt.get(), 4);
        } else {
            sqlite3_bind_int(upStmt.get(), 4, bShared);
        }
        if (0 < s64Id) {
            sqlite3_bind_int64(upStmt.get(), 5, s64Id);
        } else if (bExplicit) {
            sqlite3_bind_int(upStmt.get(), 5, jEntry.contains("shared"));
        }
        bRet = SQLITE_DONE == sqlite3_step(upStmt.get()) &&
            (0 == s64Id || 0 < sqlite3_changes(m_pDb));
    } while (0);
    return bRet;
}

Json MemoryStore::promptContext() const {
    std::lock_guard<std::mutex> stLock(m_mu);
    Json jRet = Json::array();
    const size_t szLimit = static_cast<size_t>(std::clamp(m_stConfig.m_s32RecallLimit, 1, 20));
    size_t szBudget = 1500;

    if (m_pDb && m_stConfig.m_bCloudContext) {
        auto upStmt = prepare(m_pDb, "SELECT id,category,key,value FROM memories"
            " WHERE user_id='default' AND shared=1 ORDER BY updated_at DESC,id DESC");
        while (upStmt && jRet.size() < szLimit && SQLITE_ROW == sqlite3_step(upStmt.get())) {
            Json jItem = {{"id", sqlite3_column_int64(upStmt.get(), 0)}, {"category", column(upStmt.get(), 1)},
                          {"key", column(upStmt.get(), 2)}, {"value", column(upStmt.get(), 3)}};
            const size_t szSize = jItem.dump().size();
            if (szSize <= szBudget) {
                jRet.push_back(std::move(jItem));
                szBudget -= szSize;
            }
        }
    }
    return jRet;
}

bool MemoryStore::copyBackup(bool bRestore, const std::string& sName) {
    const auto pathDir = std::filesystem::u8path(m_stConfig.m_sPath).parent_path() / "backups";
    std::error_code ecDir;
    sqlite3* pFile = nullptr;
    sqlite3_backup* pCopy = nullptr;
    bool bRet = false;

    do {
        if (sName.find_first_not_of("0123456789") != std::string::npos || sName.empty()) {
            break;
        }
        std::filesystem::create_directories(pathDir, ecDir);
        const auto pathDb = pathDir / (sName + ".db");
        if (ecDir || (!bRestore && std::filesystem::exists(pathDb, ecDir))) {
            break;
        }
        if (SQLITE_OK != sqlite3_open_v2(pathDb.u8string().c_str(), &pFile,
                bRestore ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr)) {
            break;
        }
        if (bRestore && (kSchemaVersion != scalar(pFile, "PRAGMA user_version") ||
                kDatabaseId != scalar(pFile, "PRAGMA application_id") ||
                1 != scalar(pFile, "SELECT count(*) FROM pragma_quick_check WHERE quick_check='ok'"))) {
            break;
        }
        pCopy = sqlite3_backup_init(bRestore ? m_pDb : pFile, "main", bRestore ? pFile : m_pDb, "main");
        if (pCopy) {
            const int s32Step = sqlite3_backup_step(pCopy, -1);
            bRet = SQLITE_OK == sqlite3_backup_finish(pCopy) && SQLITE_DONE == s32Step;
        }
    } while (0);
    if (pFile) {
        sqlite3_close(pFile);
    }
    return bRet;
}

Json MemoryStore::applyOperation(const Json& jOp) {
    const std::string sOp = jOp.value("op", "");
    const bool bExplicit = jOp.value("explicit", false);
    std::lock_guard<std::mutex> stLock(m_mu);
    bool bOk = false;

    if (m_pDb && "save" == sOp && (bExplicit || m_stConfig.m_bAutoLearn)) {
        bOk = remember({{"category", jOp.value("category", "")}, {"key", jOp.value("key", "")},
                        {"value", jOp.value("value", "")}}, bExplicit);
        if (!bExplicit) {
            m_jLastLearning = {{"key", jOp.value("key", "")}, {"outcome", bOk ? "已处理候选" : "未保存"}};
        }
    } else if (m_pDb && "delete" == sOp && bExplicit) {
        const auto s64Id = jOp.value("id", int64_t{0});
        auto upStmt = prepare(m_pDb, "DELETE FROM memories WHERE user_id='default' AND shared=1 AND id=?");
        if (m_stConfig.m_bCloudContext && upStmt && s64Id > 0) {
            sqlite3_bind_int64(upStmt.get(), 1, s64Id);
            bOk = SQLITE_DONE == sqlite3_step(upStmt.get()) && 1 == sqlite3_changes(m_pDb);
        }
    }
    return {{"ok", bOk}, {"op", sOp}};
}

Json MemoryStore::manage(const Json& jRequest) {
    std::lock_guard<std::mutex> stLock(m_mu);
    Json jRet = {{"ok", false}, {"error", "记忆操作失败"}};
    const std::string sOp = jRequest.value("op", "list");
    Statement upStmt(nullptr, sqlite3_finalize);

    do {
        if (!m_pDb) {
            jRet["error"] = "本地记忆未启用或数据库无法打开";
            break;
        }
        if ("list" == sOp) {
            upStmt = prepare(m_pDb, "SELECT id,category,key,value,pending,source,updated_at,shared"
                " FROM memories WHERE user_id='default' ORDER BY updated_at DESC,id DESC");
            if (!upStmt) {
                break;
            }
            jRet = {{"ok", true}, {"entries", Json::array()}, {"backups", Json::array()},
                    {"cloud_context", m_stConfig.m_bCloudContext}, {"last_learning", m_jLastLearning},
                    {"database", {{"path", m_stConfig.m_sPath},
                                  {"version", scalar(m_pDb, "PRAGMA user_version")},
                                  {"table", "memories"}, {"user_id", "default"}}}};
            while (SQLITE_ROW == sqlite3_step(upStmt.get())) {
                jRet["entries"].push_back(row(upStmt.get()));
            }
            std::error_code ecDir;
            const auto pathDir = std::filesystem::u8path(m_stConfig.m_sPath).parent_path() / "backups";
            for (std::filesystem::directory_iterator it(pathDir, ecDir), end; !ecDir && it != end; it.increment(ecDir)) {
                const auto pathFile = it->path();
                if (".db" == pathFile.extension()) {
                    jRet["backups"].push_back(pathFile.stem().u8string());
                }
            }
        } else {
            if ("backup" != sOp) {
                m_jLastLearning = nullptr;
            }
            if ("save" == sOp && remember(jRequest, true)) {
                jRet = {{"ok", true}};
            } else if ("delete" == sOp) {
                upStmt = prepare(m_pDb, "DELETE FROM memories WHERE user_id='default' AND id=?");
                if (upStmt) {
                    sqlite3_bind_int64(upStmt.get(), 1, jRequest.value("id", int64_t{0}));
                    if (SQLITE_DONE == sqlite3_step(upStmt.get()) && 0 < sqlite3_changes(m_pDb)) {
                        jRet = {{"ok", true}};
                    }
                }
            } else if ("clear" == sOp && jRequest.value("confirm", false) &&
                       exec(m_pDb, "DELETE FROM memories WHERE user_id='default'")) {
                jRet = {{"ok", true}};
            } else if ("backup" == sOp) {
                const auto s64Time = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                if (copyBackup(false, std::to_string(s64Time))) {
                    jRet = {{"ok", true}, {"backup", std::to_string(s64Time)}};
                }
            } else if ("restore" == sOp && jRequest.value("confirm", false) &&
                       copyBackup(true, jRequest.value("backup", ""))) {
                jRet = {{"ok", true}};
            }
        }
    } while (0);
    return jRet;
}

}  // namespace nawa
