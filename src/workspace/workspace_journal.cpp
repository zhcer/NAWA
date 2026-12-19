/**
 * @file workspace_journal.cpp
 * @brief SQLite 工作区任务日志
 */
#include "nawa/workspace/workspace_journal.h"

#include <winsqlite/winsqlite3.h>

#include <algorithm>
#include <filesystem>
#include <memory>

namespace nawa {
namespace {

using Json = nlohmann::json;
using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

constexpr char kSchema[] =
    "CREATE TABLE IF NOT EXISTS workspace_tasks ("
    "id TEXT PRIMARY KEY DEFAULT (lower(hex(randomblob(16)))),"
    "goal TEXT NOT NULL, state TEXT NOT NULL, steps TEXT NOT NULL, pending TEXT NOT NULL,"
    "created_at INTEGER NOT NULL DEFAULT (strftime('%s','now')));"
    "CREATE TABLE IF NOT EXISTS workspace_schedule ("
    "id TEXT PRIMARY KEY DEFAULT(lower(hex(randomblob(16)))),goal TEXT NOT NULL,"
    "due INTEGER NOT NULL,state TEXT NOT NULL DEFAULT 'queued',task_id TEXT NOT NULL DEFAULT '');";

Database openJournal(const WorkspaceConfig& stCfg) {
    Database upDb(nullptr, sqlite3_close);
    sqlite3* pDb = nullptr;
    std::error_code ecDir;
    if (stCfg.m_bEnabled && !stCfg.m_sDirectory.empty()) {
        const auto pathDir = std::filesystem::u8path(stCfg.m_sDirectory) / ".nawa";
        std::filesystem::create_directories(pathDir, ecDir);
        if (!ecDir) {
            const auto sPath = (pathDir / "workspace-tasks.sqlite").u8string();
            const int s32Rc = sqlite3_open_v2(sPath.c_str(), &pDb,
                SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
            upDb.reset(pDb);
            if (SQLITE_OK != s32Rc || SQLITE_OK != sqlite3_busy_timeout(pDb, 200) ||
                SQLITE_OK != sqlite3_exec(pDb, kSchema, nullptr, nullptr, nullptr)) {
                upDb.reset();
            }
        }
    }
    return upDb;
}

Statement prepare(sqlite3* pDb, const char* pSql) {
    sqlite3_stmt* pStmt = nullptr;
    if (pDb) {
        sqlite3_prepare_v2(pDb, pSql, -1, &pStmt, nullptr);
    }
    return Statement(pStmt, sqlite3_finalize);
}

std::string column(sqlite3_stmt* pStmt, int s32Index) {
    const auto* pValue = sqlite3_column_text(pStmt, s32Index);
    const auto s32Bytes = sqlite3_column_bytes(pStmt, s32Index);
    return pValue ? std::string(reinterpret_cast<const char*>(pValue), s32Bytes) : "";
}

bool bindText(sqlite3_stmt* pStmt, int s32Index, const std::string& sText) {
    return SQLITE_OK == sqlite3_bind_text(pStmt, s32Index, sText.c_str(), -1, SQLITE_TRANSIENT);
}

}  // namespace

std::string beginWorkspaceTask(const WorkspaceConfig& stCfg, const std::string& sGoal) {
    auto upDb = openJournal(stCfg);
    auto upStmt = prepare(upDb.get(),
        "INSERT INTO workspace_tasks(goal,state,steps,pending) VALUES(?,'running','[]','null')");
    std::string sId;
    if (upStmt && bindText(upStmt.get(), 1, sGoal) && SQLITE_DONE == sqlite3_step(upStmt.get())) {
        upStmt = prepare(upDb.get(), "SELECT id FROM workspace_tasks WHERE rowid=last_insert_rowid()");
        if (upStmt && SQLITE_ROW == sqlite3_step(upStmt.get())) {
            sId = column(upStmt.get(), 0);
        }
    }
    return sId;
}

bool saveWorkspaceTask(const WorkspaceConfig& stCfg, const std::string& sId, const std::string& sState,
                       const Json& jSteps, const Json& jPending) {
    auto upDb = openJournal(stCfg);
    auto upStmt = prepare(upDb.get(), "UPDATE workspace_tasks SET state=?,steps=?,pending=? WHERE id=?");
    bool bRet = false;
    if (upStmt && bindText(upStmt.get(), 1, sState) &&
        bindText(upStmt.get(), 2, jSteps.dump(-1, ' ', false, Json::error_handler_t::replace)) &&
        bindText(upStmt.get(), 3, jPending.dump(-1, ' ', false, Json::error_handler_t::replace)) &&
        bindText(upStmt.get(), 4, sId)) {
        bRet = SQLITE_DONE == sqlite3_step(upStmt.get()) && 1 == sqlite3_changes(upDb.get());
    }
    return bRet;
}

Json loadWorkspaceTasks(const WorkspaceConfig& stCfg, const std::string& sId) {
    auto upDb = openJournal(stCfg);
    auto upStmt = prepare(upDb.get(),
        "SELECT id,goal,state,steps,pending,created_at FROM workspace_tasks"
        " WHERE (?='' OR id=?) ORDER BY created_at DESC,rowid DESC LIMIT 20");
    Json jRet = {{"ok",false},{"error","journal_unavailable"}};
    Json jTasks = Json::array();
    int s32Rc = SQLITE_ERROR;
    if (upStmt && bindText(upStmt.get(), 1, sId) && bindText(upStmt.get(), 2, sId)) {
        while (SQLITE_ROW == (s32Rc = sqlite3_step(upStmt.get()))) {
            Json jTask = {{"id",column(upStmt.get(), 0)},{"goal",column(upStmt.get(), 1)},
                          {"state",column(upStmt.get(), 2)},{"created_at",sqlite3_column_int64(upStmt.get(), 5)}};
            if (!sId.empty()) {
                jTask["steps"] = Json::parse(column(upStmt.get(), 3), nullptr, false);
                jTask["pending"] = Json::parse(column(upStmt.get(), 4), nullptr, false);
                if (jTask["steps"].is_discarded() || jTask["pending"].is_discarded()) {
                    jRet["error"] = "invalid_checkpoint";
                    break;
                }
            }
            jTasks.push_back(std::move(jTask));
        }
        if (SQLITE_DONE == s32Rc) {
            jRet = !sId.empty() && jTasks.empty() ? Json{{"ok",false},{"error","task_not_found"}} :
                Json{{"ok",true},{"tasks",jTasks}};
        }
    }
    return jRet;
}

Json executeScheduleTool(const WorkspaceConfig& stCfg, const std::string& sTool, const Json& jArgs) {
    Json jRet = {{"ok",false},{"error","schedule_disabled"}};
    do {
        if (!stCfg.m_bScheduleEnabled) {
            break;
        }
        auto upDb = openJournal(stCfg);
        jRet["error"] = "invalid_schedule_request";
        if ("schedule.create" == sTool && jArgs.size() == 2 && jArgs.contains("goal") &&
            jArgs["goal"].is_string() && jArgs.contains("delay_seconds") && jArgs["delay_seconds"].is_number_integer()) {
            const std::string sGoal = jArgs["goal"];
            const int64_t s64Delay = jArgs["delay_seconds"];
            if (sGoal.empty() || sGoal.size() > 3000 || s64Delay < 1 || s64Delay > 31536000) {
                break;
            }
            auto upStmt = prepare(upDb.get(), "INSERT INTO workspace_schedule(goal,due)"
                "VALUES(?,strftime('%s','now')+?) RETURNING id,due");
            if (upStmt && bindText(upStmt.get(),1,sGoal) &&
                SQLITE_OK == sqlite3_bind_int64(upStmt.get(),2,s64Delay) && SQLITE_ROW == sqlite3_step(upStmt.get())) {
                const auto sId = column(upStmt.get(),0);
                const auto s64Due = sqlite3_column_int64(upStmt.get(),1);
                if (SQLITE_DONE == sqlite3_step(upStmt.get())) {
                    jRet = {{"ok",true},{"id",sId},{"due_utc_epoch",s64Due},{"state","queued"}};
                }
            }
        } else if ("schedule.list" == sTool && jArgs.empty()) {
            auto upStmt = prepare(upDb.get(),"SELECT id,goal,due,state,task_id FROM workspace_schedule"
                " ORDER BY due DESC LIMIT 20");
            if (upStmt) {
                Json jItems = Json::array();
                int s32Rc = SQLITE_ERROR;
                while (SQLITE_ROW == (s32Rc = sqlite3_step(upStmt.get()))) {
                    jItems.push_back({{"id",column(upStmt.get(),0)},{"goal",column(upStmt.get(),1)},
                        {"due_utc_epoch",sqlite3_column_int64(upStmt.get(),2)},{"state",column(upStmt.get(),3)},
                        {"task_id",column(upStmt.get(),4)}});
                }
                if (SQLITE_DONE == s32Rc) {
                    jRet = {{"ok",true},{"schedules",jItems}};
                }
            }
        } else if ("schedule.cancel" == sTool && jArgs.size() == 1 && jArgs.contains("id") && jArgs["id"].is_string()) {
            auto upStmt = prepare(upDb.get(),"UPDATE workspace_schedule SET state='cancelled' WHERE id=? AND state='queued'");
            if (upStmt && bindText(upStmt.get(),1,jArgs["id"].get<std::string>()) &&
                SQLITE_DONE == sqlite3_step(upStmt.get()) && sqlite3_changes(upDb.get()) == 1) {
                jRet = {{"ok",true},{"state","cancelled"}};
            } else {
                jRet["error"] = "schedule_not_queued";
            }
        }
    } while (0);
    return jRet;
}

Json claimWorkspaceSchedule(const WorkspaceConfig& stCfg) {
    Json jRet;
    if (stCfg.m_bScheduleEnabled) {
        auto upDb = openJournal(stCfg);
        auto upStmt = prepare(upDb.get(),"UPDATE workspace_schedule SET state='running' WHERE id=("
            "SELECT id FROM workspace_schedule WHERE state='queued' AND due<=strftime('%s','now')"
            " ORDER BY due,rowid LIMIT 1) RETURNING id,goal");
        if (upStmt && SQLITE_ROW == sqlite3_step(upStmt.get())) {
            const Json jCandidate = {{"id",column(upStmt.get(),0)},{"goal",column(upStmt.get(),1)}};
            if (SQLITE_DONE == sqlite3_step(upStmt.get())) {
                jRet = jCandidate;
            }
        }
    }
    return jRet;
}

bool finishWorkspaceSchedule(const WorkspaceConfig& stCfg, const std::string& sId,
                             const std::string& sState, const std::string& sTaskId) {
    auto upDb = openJournal(stCfg);
    auto upStmt = prepare(upDb.get(),"UPDATE workspace_schedule SET state=?,task_id=? WHERE id=? AND state='running'");
    return upStmt && bindText(upStmt.get(),1,sState) && bindText(upStmt.get(),2,sTaskId) &&
        bindText(upStmt.get(),3,sId) && SQLITE_DONE == sqlite3_step(upStmt.get()) && sqlite3_changes(upDb.get()) == 1;
}

}  // namespace nawa
