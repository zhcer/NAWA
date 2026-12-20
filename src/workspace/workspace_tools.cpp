/**
 * @file workspace_tools.cpp
 * @brief Windows 工作区列出、读取和创建文本文件
 */
#include "nawa/audio/wake_runtime.h"
#include "nawa/workspace/workspace_tools.h"
#include "nawa/workspace/workspace_journal.h"
#include "nawa/workspace/adapter.h"
#include "nawa/workspace/workbook.h"

#include <fstream>
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <map>
#include <filesystem>
#include <string_view>
#include <vector>

namespace nawa {
namespace {

using Json = nlohmann::json;
constexpr DWORD kReadLimit = 8192;
constexpr DWORD kWriteLimit = kReadLimit;
constexpr size_t kListLimit = 64;

bool isTextName(const std::string& sName) {
    bool bRet = !sName.empty() && sName.size() <= 180 && sName.find_first_of("/\\:*?\"<>|") == std::string::npos &&
        sName.find_first_of(" .") != 0 && sName.back() != ' ' && sName.back() != '.' &&
        std::none_of(sName.begin(), sName.end(), [](unsigned char ch) { return ch < 32; });
    if (bRet) {
        const auto pathName = std::filesystem::u8path(sName);
        const auto sExt = pathName.extension().u8string();
        std::string sBase = sName.substr(0, sName.find('.'));
        for (char& ch : sBase) {
            if ('a' <= ch && ch <= 'z') {
                ch -= 'a' - 'A';
            }
        }
        constexpr std::string_view kDevices[] = {"CON","PRN","AUX","NUL","COM1","COM2","COM3","COM4",
            "COM5","COM6","COM7","COM8","COM9","LPT1","LPT2","LPT3","LPT4","LPT5","LPT6","LPT7","LPT8","LPT9"};
        bRet = std::find(std::begin(kDevices), std::end(kDevices), sBase) == std::end(kDevices) &&
            (".txt" == sExt || ".md" == sExt || ".csv" == sExt || ".json" == sExt || ".log" == sExt || ".rtf" == sExt || ".xlsx" == sExt);
    }
    return bRet;
}

Json listFiles(const std::filesystem::path& pathRoot) {
    std::error_code ecList;
    Json jFiles = Json::array();
    bool bTruncated = false;
    for (std::filesystem::directory_iterator it(pathRoot, ecList), end; !ecList && it != end; it.increment(ecList)) {
        const auto& pathEntry = it->path();
        const DWORD dwAttributes = GetFileAttributesW(pathEntry.c_str());
        if (dwAttributes != INVALID_FILE_ATTRIBUTES &&
            !(dwAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
            isTextName(pathEntry.filename().u8string())) {
            if (jFiles.size() == kListLimit) {
                bTruncated = true;
                break;
            }
            jFiles.push_back(pathEntry.filename().u8string());
        }
    }
    return ecList ? Json{{"ok",false},{"error","list_failed"}} :
        Json{{"ok",true},{"files",jFiles},{"truncated",bTruncated}};
}

Json readText(const std::filesystem::path& pathFile) {
    Json jRet = {{"ok",false},{"error","read_failed"}};
    HANDLE hFile = CreateFileW(pathFile.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    BY_HANDLE_FILE_INFORMATION stInfo{};
    DWORD dwRead = 0;
    LARGE_INTEGER stSize{};
    std::string sText;
    do {
        if (INVALID_HANDLE_VALUE == hFile || FILE_TYPE_DISK != GetFileType(hFile) ||
            !GetFileInformationByHandle(hFile, &stInfo) ||
            (stInfo.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            !GetFileSizeEx(hFile, &stSize)) {
            break;
        }
        if (kReadLimit < stSize.QuadPart) {
            jRet["error"] = "file_too_large";
            break;
        }
        sText.resize(static_cast<size_t>(stSize.QuadPart));
        if (!ReadFile(hFile, sText.data(), static_cast<DWORD>(sText.size()), &dwRead, nullptr) ||
            dwRead != sText.size()) {
            break;
        }
        if (!sText.empty() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, sText.data(),
                                                   static_cast<int>(sText.size()), nullptr, 0)) {
            jRet["error"] = "invalid_utf8";
            break;
        }
        jRet = {{"ok",true},{"name",pathFile.filename().u8string()},{"content",sText}};
    } while (0);
    if (INVALID_HANDLE_VALUE != hFile) {
        CloseHandle(hFile);
    }
    return jRet;
}

Json createText(const std::filesystem::path& pathFile, const std::string& sText, DWORD dwLimit = kWriteLimit) {
    Json jRet = {{"ok",false},{"error","create_failed"}};
    HANDLE hFile = INVALID_HANDLE_VALUE;
    DWORD dwWritten = 0;
    bool bWritten = false;
    do {
        if (dwLimit < sText.size()) {
            jRet["error"] = "content_too_large";
            break;
        }
        hFile = CreateFileW(pathFile.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (INVALID_HANDLE_VALUE == hFile) {
            if (ERROR_FILE_EXISTS == GetLastError()) {
                jRet["error"] = "already_exists";
            }
            break;
        }
        bWritten = WriteFile(hFile, sText.data(), static_cast<DWORD>(sText.size()), &dwWritten, nullptr) &&
            dwWritten == sText.size() && FlushFileBuffers(hFile);
        if (bWritten) {
            jRet = {{"ok",true},{"name",pathFile.filename().u8string()},{"bytes",dwWritten}};
        } else {
            FILE_DISPOSITION_INFO stDelete{TRUE};
            if (!SetFileInformationByHandle(hFile, FileDispositionInfo, &stDelete, sizeof(stDelete))) {
                jRet["error"] = "partial_file_may_remain";
            }
        }
    } while (0);
    if (INVALID_HANDLE_VALUE != hFile) {
        CloseHandle(hFile);
    }
    return jRet;
}

/// 读取单个 CSV 页，支持引号、转义和字段内换行。
Json tablePage(const Json& jFile, size_t szOffset) {
    constexpr size_t kPageRows = 20;
    Json jRet = jFile;
    Json jRows = Json::array();
    Json jRow = Json::array();
    Json jHeader = Json::array();
    std::string sCell;
    size_t szRows = 0;
    bool bQuoted = false;
    bool bClosed = false;
    bool bValid = true;
    if (jFile.value("ok", false)) {
        std::string sCsv = jFile["content"];
        if (0 == sCsv.find("\xef\xbb\xbf")) {
            sCsv.erase(0, 3);
        }
        const auto appendRow = [&] {
            jRow.push_back(sCell);
            sCell.clear();
            if (jHeader.empty()) {
                jHeader = std::move(jRow);
            } else {
                bValid = jRow.size() == jHeader.size();
                if (szRows >= szOffset && jRows.size() < kPageRows) {
                    jRows.push_back(std::move(jRow));
                }
                ++szRows;
            }
            jRow = Json::array();
            bClosed = false;
        };
        for (size_t i = 0; i < sCsv.size() && bValid; ++i) {
            const char ch = sCsv[i];
            if (bQuoted) {
                if ('"' == ch && i + 1 < sCsv.size() && '"' == sCsv[i + 1]) {
                    sCell += '"';
                    ++i;
                } else if ('"' == ch) {
                    bQuoted = false;
                    bClosed = true;
                } else {
                    sCell += ch;
                }
            } else if (',' == ch) {
                jRow.push_back(sCell);
                sCell.clear();
                bClosed = false;
            } else if ('\r' == ch || '\n' == ch) {
                appendRow();
                if ('\r' == ch && i + 1 < sCsv.size() && '\n' == sCsv[i + 1]) {
                    ++i;
                }
            } else if ('"' == ch && !bClosed && sCell.empty()) {
                bQuoted = true;
            } else if (bClosed || '"' == ch) {
                bValid = false;
            } else {
                sCell += ch;
            }
        }
        if (bValid && !bQuoted && (!sCell.empty() || !jRow.empty() || bClosed)) {
            appendRow();
        }
        jRet = {{"ok",false},{"error","invalid_csv"}};
        if (bValid && !bQuoted && !jHeader.empty()) {
            const size_t szNext = szOffset + jRows.size();
            jRet = {{"ok",true},{"columns",jHeader},{"rows",jRows},{"total_rows",szRows},
                    {"next_offset",szNext < szRows ? Json(szNext) : Json(nullptr)}};
        }
    }
    return jRet;
}

Json openApp(const std::string& sId) {
    Json jRet = {{"ok",false},{"error","unknown_app"}};
    wchar_t awchSystem[MAX_PATH]{};
    const auto pathName = std::filesystem::u8path(sId);
    STARTUPINFOW stStart{};
    PROCESS_INFORMATION stProcess{};

    if (pathName == pathName.filename() && pathName.extension() == ".exe" && sId.find_first_of(":/\\") == std::string::npos) {
        jRet["error"] = "launch_failed";
        const UINT u32Length = GetSystemDirectoryW(awchSystem, MAX_PATH);
        if (u32Length && u32Length < MAX_PATH) {
            const auto pathExe = std::filesystem::path(awchSystem) / pathName;
            stStart.cb = sizeof(stStart);
            if (CreateProcessW(pathExe.c_str(), nullptr, nullptr, nullptr, FALSE, 0, nullptr,
                               nullptr, &stStart, &stProcess)) {
                jRet = {{"ok",true},{"app_id",sId},{"status","launch_requested"}};
                CloseHandle(stProcess.hThread);
                CloseHandle(stProcess.hProcess);
            }
        }
    }
    return jRet;
}

/// 从常规 Git 工作目录读取分支指针与可直接解析的提交号。
Json createDocument(const std::filesystem::path&,const std::string&);
Json runFiles(const WorkspaceConfig& stCfg, const std::string& sName, const Json& jArgs) {
    Json jRet = {{"ok",false},{"error","invalid_arguments"}};
    std::error_code ecRoot;
    do {
        if ("workspace.tasks" == sName) {
            if (jArgs.empty()) {
                jRet = loadWorkspaceTasks(stCfg);
            } else if (jArgs.size() == 1 && jArgs.contains("id") && jArgs["id"].is_string()) {
                const auto sId = jArgs["id"].get<std::string>();
                if (sId.size() == 32 && sId.find_first_not_of("0123456789abcdef") == std::string::npos) {
                    jRet = loadWorkspaceTasks(stCfg, sId);
                }
            }
            break;
        }
        const bool bList = "workspace.list" == sName;
        const bool bDocument = "workspace.document" == sName;
        const bool bWorkbook = "workspace.spreadsheet" == sName || "dataset.export_xlsx" == sName;
        const bool bCreate = "workspace.create" == sName || bDocument || bWorkbook;
        const bool bTable = "workspace.table" == sName;
        if ((bList && !jArgs.empty()) || (!bList &&
            (jArgs.size() != (bCreate || bTable ? 2u : 1u) || !jArgs.contains("name") || !jArgs["name"].is_string() ||
            (bCreate && !bWorkbook && (!jArgs.contains("content") || !jArgs["content"].is_string())) ||
            (bWorkbook && (!jArgs.contains("rows") || !jArgs["rows"].is_array()))))) {
            break;
        }
        if (bTable && (!jArgs.contains("offset") || !jArgs["offset"].is_number_integer() ||
            jArgs["offset"] < 0 || jArgs["offset"] > 8192)) {
            break;
        }
        const std::string sFile = bList ? "" : jArgs["name"].get<std::string>();
        if (!bList && !isTextName(sFile)) {
            jRet["error"] = "invalid_file_name";
            break;
        }
        const auto pathRoot = std::filesystem::u8path(stCfg.m_sDirectory);
        std::filesystem::create_directories(pathRoot, ecRoot);
        const DWORD dwAttributes = GetFileAttributesW(pathRoot.c_str());
        if (ecRoot || dwAttributes == INVALID_FILE_ATTRIBUTES || !(dwAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (dwAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            jRet["error"] = "workspace_unavailable";
            break;
        }
        const auto pathFile = pathRoot / std::filesystem::u8path(sFile);
        if (bList) {
            jRet = listFiles(pathRoot);
        } else if (bWorkbook) {
            const std::string sWorkbook = pathFile.extension() == ".xlsx" ? buildWorkbook(jArgs["rows"]) : "";
            jRet = sWorkbook.empty() ? Json{{"ok",false},{"error","invalid_workbook"}} :
                createText(pathFile, sWorkbook, 65536);
            if (sName=="dataset.export_xlsx" && jRet.value("ok",false)) {
                std::ifstream file(pathFile,std::ios::binary);
                std::string data(sWorkbook.size(),0);
                file.read(data.data(),static_cast<std::streamsize>(data.size()));
                const bool verified=file && data==sWorkbook && file.peek()==std::char_traits<char>::eof();
                jRet["ok"]=verified;
                jRet["verified"]=verified;
                jRet["row_count"]=jArgs["rows"].size();
                jRet["name"]=sFile;
                if(!verified) jRet["error"]="readback_failed";
            }
        } else if (bDocument) {
            const auto sContent = jArgs["content"].get<std::string>();
            jRet = pathFile.extension() == ".rtf" && sContent.size() <= kWriteLimit ?
                createDocument(pathFile, sContent) : Json{{"ok",false},{"error","invalid_document_target"}};
        } else if (bCreate) {
            jRet = pathFile.extension() != ".rtf" && pathFile.extension() != ".xlsx" ? createText(pathFile, jArgs["content"].get<std::string>()) :
                Json{{"ok",false},{"error","use_document_tool"}};
        } else if (bTable) {
            jRet = pathFile.extension() == ".csv" ? tablePage(readText(pathFile), jArgs["offset"].get<size_t>()) :
                Json{{"ok",false},{"error","expected_csv"}};
        } else {
            jRet = readText(pathFile);
        }
    } while (0);
    return jRet;
}

Json runApplication(const WorkspaceConfig& stCfg, const std::string& sName, const Json& jArgs) {
    Json jRet = {{"ok",false},{"error","invalid_arguments"}};
    do {
        if ("app.open" == sName) {
            if (jArgs.size() == 1 && jArgs.contains("app_id") && jArgs["app_id"].is_string() &&
                std::find(stCfg.m_vecApplications.begin(),stCfg.m_vecApplications.end(),jArgs["app_id"].get<std::string>()) != stCfg.m_vecApplications.end()) {
                jRet = openApp(jArgs["app_id"].get<std::string>());
            }
            break;
        }
    } while (0);
    return jRet;
}

Json executeAdapter(const WorkspaceConfig& stCfg,const std::string& sName,const Json& jArgs) {
    return executeScript(L"python.exe","workspace_general.py",stCfg,sName,jArgs);
}

using Handler = decltype(&runFiles);
struct Capability {
    std::string m_sGroup;
    std::string m_sDescription;
    Handler m_fnRun;
    bool m_bCheckDispatch = false; ///< 派发异常须暂停核对
};
using Registry = std::map<std::string,Capability>;

Json discover(const WorkspaceConfig& stCfg,const std::string& sName,const Json& jArgs);

#include "plugins/git.inc"
#include "plugins/browser.inc"
#include "plugins/office.inc"

/// 只返回本次调度后完成的观察。
Json observe(const WorkspaceConfig&,const std::string& name,const Json& args) {
    if (!args.empty()) return {{"ok",false},{"error","invalid_arguments"}};
    auto& r=wakeRuntime();
    const bool objects=name=="perception.objects";
    std::unique_lock<std::mutex> guard(r.visual);
    auto& demand=objects?r.needObjects:r.needFace;
    const auto& seq=objects?r.objectSeq:r.faceSeq;
    const auto previous=seq;
    demand=true;
    if (!r.updated.wait_for(guard,std::chrono::milliseconds(2200),[&]{return previous!=seq;})) {
        demand=false;
        return {{"ok",false},{"error","no_fresh_frame"}};
    }
    if (objects) return {{"ok",true},{"counts",r.objects}};
    return {{"ok",true},{"visible",r.visible},{"gaze",r.gaze},{"expression",r.expression}};
}

Registry buildRegistry(const WorkspaceConfig& stCfg) {
    Registry registry;
    if (!stCfg.m_bEnabled) { return registry; }
    const std::map<std::string,void(*)(Registry&)> plugins{
        {"browser",registerBrowser},{"git",registerGit},{"office",registerOffice}};
    for (const auto& id : stCfg.m_vecPlugins) {
        const auto it = plugins.find(id);
        if (it != plugins.end()) { it->second(registry); }
    }
    if (wakeRuntime().adaptive) {
        registry.emplace("perception.objects",Capability{"perception","摄像头实时目标类别和数量 {}，非完整画面理解",observe});
        registry.emplace("perception.face",Capability{"perception","摄像头人脸可见性、视线和表情估计 {}",observe});
    }
    registry.emplace("capability.list",Capability{"capability","刷新能力索引 {}",discover});
    registry.emplace("capability.describe",Capability{"capability","查询工具 {groups:[组名,...]}",discover});
    if (!stCfg.m_vecApplications.empty()) {
        registry.emplace("app.open",Capability{"app","启动系统程序 {app_id:文件名}，可选 "+Json(stCfg.m_vecApplications).dump(),runApplication});
    }
    if (stCfg.m_bDesktopEnabled) {
        registry.emplace("app.catalog",Capability{"app","枚举本机开始菜单快捷方式 {query?:名称子串,offset?:起始位置}",executeAdapter});
        registry.emplace("app.launch",Capability{"app","启动已发现的应用 {id:catalog返回的字符串}",executeAdapter,true});
        registry.emplace("app.link",Capability{"app","系统默认应用打开网页 {url:完整HTTPS地址,params?:查询参数对象，自动编码}，只确认已发出请求",executeAdapter,true});
        registry.emplace("desktop.activate",Capability{"desktop","切换到目标窗口 {window}",executeAdapter,true});
        registry.emplace("desktop.shortcut",Capability{"desktop","激活窗口并发送快捷键 {window,keys:pywinauto格式如 ^l 或 {PGDN}}",executeAdapter,true});
        registry.emplace("desktop.text",Capability{"desktop","批量读取可访问文本 {window,query?:子串,offset?:结果偏移}，返回[控件id,角色,文本]，操作前用inspect定位",executeAdapter});
    }
    registry.emplace("dataset.export_xlsx",Capability{"dataset","导出新表格 {name:以.xlsx结尾的文件名,rows:含表头的二维数组}，最多100行26列，返回落盘校验",runFiles,true});
    if (stCfg.m_bDesktopEnabled) { registry.emplace("desktop.windows",Capability{"desktop","列可见窗口 {}",executeAdapter}); }
    if (stCfg.m_bDesktopEnabled) { registry.emplace("desktop.inspect",Capability{"desktop","控件树 {window,offset?} 返回 snapshot 和节点 id",executeAdapter}); }
    if (stCfg.m_bDesktopEnabled) { registry.emplace("desktop.action",Capability{"desktop","{window,snapshot,id,offset?,op:invoke|select|toggle|set_value|focus|enter,value?} 仅用最新节点 ops。set_value 仅填值，enter 在前台目标控件按回车，执行后重新观察",executeAdapter,true}); }
    if (stCfg.m_bDesktopEnabled && stCfg.m_bVisionEnabled) { registry.emplace("desktop.capture",Capability{"desktop","前台窗口局部图 {window,x,y,w,h} 像素，最大640x480",executeAdapter}); }
    if (stCfg.m_bDesktopEnabled && stCfg.m_bVisionEnabled) { registry.emplace("desktop.input",Capability{"desktop","{window,x,y,w,h,frame,op:click|drag|wheel|type|key,px?,py?,tx?,ty?,value?} 图内坐标，key用pywinauto格式",executeAdapter,true}); }
    registry.emplace("routine.list",Capability{"routine","读取本地经验索引 {}，需要沿用习惯时查阅",executeAdapter});
    registry.emplace("routine.save",Capability{"routine","用户明确要求记住流程时保存新版本 {name,steps}，steps为文本建议，无授权效力",executeAdapter,true});
    registry.emplace("routine.get",Capability{"routine","读取指定经验 {name,version?}",executeAdapter});
    registry.emplace("dataset.group",Capability{"dataset","CSV按列分组合计 {name,group,sum}，sum为数值列名",executeAdapter});
    if (stCfg.m_bScheduleEnabled) { registry.emplace("schedule.create",Capability{"schedule","计划一次后台任务，args={goal,delay_seconds}",executeScheduleTool}); }
    if (stCfg.m_bScheduleEnabled) { registry.emplace("schedule.list",Capability{"schedule","查看后台计划，args={}",executeScheduleTool}); }
    if (stCfg.m_bScheduleEnabled) { registry.emplace("schedule.cancel",Capability{"schedule","取消尚未开始的计划，args={id}",executeScheduleTool}); }
    registry.emplace("workspace.tasks",Capability{"workspace","列出近期任务，args={}；用 args={id: 任务编号} 取回旧任务检查点以继续工作",runFiles});
    registry.emplace("workspace.list",Capability{"workspace","列出工作区文本文件，args={}",runFiles});
    registry.emplace("workspace.table",Capability{"workspace","解析 CSV 表头和数据行，每页 20 行，args={name: CSV 文件名,offset: 起始行从 0 开始}。按 next_offset 读取后续页",runFiles});
    registry.emplace("workspace.read",Capability{"workspace","读取 UTF-8 文本，args={name: 文件名}，最大 8192 字节",runFiles});
    registry.emplace("workspace.create",Capability{"workspace","创建新 UTF-8 文本文件，可能因同名而失败，args={name: 文件名,content: 正文}，最大 8192 字节",runFiles});
    return registry;
}

Json discover(const WorkspaceConfig& stCfg,const std::string& sName,const Json& jArgs) {
    if (sName=="capability.list" && jArgs.empty()) {
        return {{"ok",true},{"groups",workspaceIndex(stCfg)}};
    }
    if (sName!="capability.describe" || !jArgs.contains("groups") || !jArgs["groups"].is_array()) {
        return {{"ok",false},{"error","expected_groups_array"}};
    }
    Json tools = Json::object();
    const auto registry = buildRegistry(stCfg);
    for (const auto& group : jArgs["groups"]) {
        for (const auto& item : registry) {
            if (group == item.second.m_sGroup) { tools[item.first] = item.second.m_sDescription; }
        }
    }
    return {{"ok",!tools.empty()},{"tools",tools}};
}
}  // namespace

Json workspaceIndex(const WorkspaceConfig& stCfg) {
    Json index = Json::object();
    for (const auto& item : buildRegistry(stCfg)) { index[item.second.m_sGroup].push_back(item.first); }
    return index;
}

Json workspaceTools(const WorkspaceConfig& stCfg) {
    Json tools = Json::object();
    for (const auto& item : buildRegistry(stCfg)) { tools[item.first] = item.second.m_sDescription; }
    return tools;
}

Json executeWorkspaceTool(const WorkspaceConfig& stCfg,const std::string& sName,const Json& jArgs) {
    const auto registry = buildRegistry(stCfg);
    const auto it = registry.find(sName);
    if (it == registry.end() || stCfg.m_sDirectory.empty()) { return {{"ok",false},{"error","tool_disabled"}}; }
    if (!jArgs.is_object()) { return {{"ok",false},{"error","invalid_arguments"}}; }
    auto result = it->second.m_fnRun(stCfg,sName,jArgs);
    if (it->second.m_bCheckDispatch && !result.value("ok",false)) {
        const auto error = result.value("error","");
        if (error=="adapter_timeout" || error=="adapter_failed" || error=="invalid_adapter_reply" ||
            result.value("effect","")=="unknown") { result["dispatch_unknown"] = true; }
    }
    return result;
}

}  // namespace nawa
