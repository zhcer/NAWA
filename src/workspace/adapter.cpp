/**
 * @file adapter.cpp
 * @brief 通过标准输入输出调用固定适配器脚本
 */
#include "nawa/workspace/adapter.h"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace nawa {
namespace {

struct AdapterFiles {
    std::filesystem::path m_pathInput;
    std::filesystem::path m_pathOutput;
    std::filesystem::path m_pathError;
    HANDLE m_hInput = INVALID_HANDLE_VALUE;
    HANDLE m_hOutput = INVALID_HANDLE_VALUE;
    HANDLE m_hError = INVALID_HANDLE_VALUE;

    ~AdapterFiles() {
        for (HANDLE hFile : {m_hInput, m_hOutput, m_hError}) {
            if (hFile != INVALID_HANDLE_VALUE) {
                CloseHandle(hFile);
            }
        }
        for (const auto& pathFile : {m_pathInput, m_pathOutput, m_pathError}) {
            if (!pathFile.empty()) {
                DeleteFileW(pathFile.c_str());
            }
        }
    }
};

std::filesystem::path temporaryFile() {
    wchar_t awchDir[MAX_PATH]{};
    wchar_t awchPath[MAX_PATH]{};
    const DWORD dwSize = GetTempPathW(MAX_PATH, awchDir);
    return dwSize && dwSize < MAX_PATH && GetTempFileNameW(awchDir,L"nwa",0,awchPath) ?
        std::filesystem::path(awchPath) : std::filesystem::path();
}
} // namespace

nlohmann::json executeScript(const wchar_t* pRuntime, const char* pScript, const WorkspaceConfig& stCfg, const std::string& sTool,
                              const nlohmann::json& jArguments) {
    using Json = nlohmann::json;
    Json jRet = {{"ok",false},{"error","adapter_unavailable"}};
    const auto pathScript = std::filesystem::absolute(std::filesystem::u8path(stCfg.m_sAdapterDirectory) / pScript);
    const auto pathWorkspace = std::filesystem::absolute(std::filesystem::u8path(stCfg.m_sDirectory));
    std::error_code ecPath;
    AdapterFiles stFiles;
    wchar_t awchRuntime[MAX_PATH]{};
    SECURITY_ATTRIBUTES stInherit{sizeof(SECURITY_ATTRIBUTES),nullptr,TRUE};
    STARTUPINFOEXW stStartup{};
    SIZE_T szAttributes = 0;
    std::vector<unsigned char> vecAttributes;
    bool bAttributeList = false;
    PROCESS_INFORMATION stProcess{};
    DWORD dwExit = 1;
    do {
        if (!std::filesystem::is_regular_file(pathScript,ecPath) ||
            !SearchPathW(nullptr,pRuntime,nullptr,MAX_PATH,awchRuntime,nullptr)) {
            break;
        }
        stFiles.m_pathInput = temporaryFile();
        stFiles.m_pathOutput = temporaryFile();
        stFiles.m_pathError = temporaryFile();
        if (stFiles.m_pathInput.empty() || stFiles.m_pathOutput.empty() || stFiles.m_pathError.empty()) {
            break;
        }
        {
            std::ofstream stInput(stFiles.m_pathInput, std::ios::binary);
            stInput << Json{{"tool",sTool},{"args",jArguments},{"workspace",pathWorkspace.u8string()}}.dump();
            stInput.close();
            if (!stInput) {
                break;
            }
        }
        stFiles.m_hInput = CreateFileW(stFiles.m_pathInput.c_str(),GENERIC_READ,FILE_SHARE_READ,&stInherit,OPEN_EXISTING,0,nullptr);
        stFiles.m_hOutput = CreateFileW(stFiles.m_pathOutput.c_str(),GENERIC_WRITE,FILE_SHARE_READ,&stInherit,TRUNCATE_EXISTING,0,nullptr);
        stFiles.m_hError = CreateFileW(stFiles.m_pathError.c_str(),GENERIC_WRITE,FILE_SHARE_READ,&stInherit,TRUNCATE_EXISTING,0,nullptr);
        if (stFiles.m_hInput == INVALID_HANDLE_VALUE || stFiles.m_hOutput == INVALID_HANDLE_VALUE ||
            stFiles.m_hError == INVALID_HANDLE_VALUE) {
            break;
        }
        stStartup.StartupInfo.cb = sizeof(stStartup);
        stStartup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        stStartup.StartupInfo.hStdInput = stFiles.m_hInput;
        stStartup.StartupInfo.hStdOutput = stFiles.m_hOutput;
        stStartup.StartupInfo.hStdError = stFiles.m_hError;
        InitializeProcThreadAttributeList(nullptr,1,0,&szAttributes);
        if (!szAttributes) {
            break;
        }
        vecAttributes.resize(szAttributes);
        stStartup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(vecAttributes.data());
        bAttributeList = !!InitializeProcThreadAttributeList(stStartup.lpAttributeList,1,0,&szAttributes);
        HANDLE arrHandles[] = {stFiles.m_hInput,stFiles.m_hOutput,stFiles.m_hError};
        if (!bAttributeList || !UpdateProcThreadAttribute(stStartup.lpAttributeList,0,
                PROC_THREAD_ATTRIBUTE_HANDLE_LIST,arrHandles,sizeof(arrHandles),nullptr,nullptr)) {
            break;
        }
        const std::wstring wsScript = pathScript.wstring();
        std::wstring wsCommand = L"\"" + std::wstring(awchRuntime) + L"\" \"" + wsScript + L"\"";
        if (!CreateProcessW(awchRuntime,wsCommand.data(),nullptr,nullptr,TRUE,
                            CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,nullptr,nullptr,
                            &stStartup.StartupInfo,&stProcess)) {
            break;
        }
        if (WaitForSingleObject(stProcess.hProcess,20000) != WAIT_OBJECT_0) {
            TerminateProcess(stProcess.hProcess,1);
            WaitForSingleObject(stProcess.hProcess,1000);
            jRet["error"] = "adapter_timeout";
            break;
        }
        GetExitCodeProcess(stProcess.hProcess,&dwExit);
        CloseHandle(stFiles.m_hOutput);
        stFiles.m_hOutput = INVALID_HANDLE_VALUE;
        if (dwExit || std::filesystem::file_size(stFiles.m_pathOutput,ecPath) > 65536 || ecPath) {
            jRet["error"] = "adapter_failed";
            break;
        }
        std::ifstream stOutput(stFiles.m_pathOutput,std::ios::binary);
        auto jResponse = Json::parse(stOutput,nullptr,false);
        if (jResponse.is_object() && jResponse.contains("ok") && jResponse["ok"].is_boolean()) {
            jRet = std::move(jResponse);
        } else {
            jRet["error"] = "invalid_adapter_reply";
        }
    } while (0);
    if (bAttributeList) {
        DeleteProcThreadAttributeList(stStartup.lpAttributeList);
    }
    if (stProcess.hThread) {
        CloseHandle(stProcess.hThread);
    }
    if (stProcess.hProcess) {
        CloseHandle(stProcess.hProcess);
    }
    return jRet;
}
} // namespace nawa
