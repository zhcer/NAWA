Json projectHead(const WorkspaceConfig& stCfg) {
    Json jRet = {{"ok",false},{"error","project_not_configured"}};
    if (!stCfg.m_sProjectDirectory.empty()) {
        const auto pathGit = std::filesystem::u8path(stCfg.m_sProjectDirectory) / ".git";
        const auto jHead = readText(pathGit / "HEAD");
        jRet = {{"ok",false},{"error","head_unavailable"}};
        if (jHead.value("ok", false)) {
            auto sHead = jHead["content"].get<std::string>();
            sHead.erase(sHead.find_last_not_of("\r\n") + 1);
            const bool bRef = 0 == sHead.find("ref: refs/heads/");
            if (bRef) {
                const std::string sRef = sHead.substr(5);
                jRet = {{"ok",true},{"branch",sRef.substr(11)}};
                if (sRef.find("..") == std::string::npos &&
                    sRef.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/_-.") ==
                    std::string::npos) {
                    const auto jRef = readText(pathGit / std::filesystem::u8path(sRef));
                    if (jRef.value("ok", false)) {
                        auto sCommit = jRef["content"].get<std::string>();
                        sCommit.erase(sCommit.find_last_not_of("\r\n") + 1);
                        if ((sCommit.size() == 40 || sCommit.size() == 64) &&
                            sCommit.find_first_not_of("0123456789abcdef") == std::string::npos) {
                            jRet["commit"] = sCommit;
                        }
                    }
                }
            } else if ((sHead.size() == 40 || sHead.size() == 64) &&
                       sHead.find_first_not_of("0123456789abcdef") == std::string::npos) {
                jRet = {{"ok",true},{"detached",true},{"commit",sHead}};
            }
        }
    }
    return jRet;
}

/// 运行固定的只读 Git 命令，子进程输出带长度和时间限制。
Json projectStatus(const WorkspaceConfig& stCfg) {
    Json jRet = {{"ok",false},{"error","project_git_not_configured"}};
    const auto pathGit = std::filesystem::u8path(stCfg.m_sGitExecutable);
    const auto pathProject = std::filesystem::u8path(stCfg.m_sProjectDirectory);
    SECURITY_ATTRIBUTES stAttr{sizeof(SECURITY_ATTRIBUTES),nullptr,TRUE};
    HANDLE hRead = nullptr;
    HANDLE hWrite = nullptr;
    HANDLE hNull = INVALID_HANDLE_VALUE;
    PROCESS_INFORMATION stProcess{};
    STARTUPINFOW stStart{};
    std::wstring wsArgs =
        L"git --no-optional-locks -c core.fsmonitor=false -c core.quotePath=true "
        L"status --porcelain=v1 --branch --untracked-files=normal --ignore-submodules=all";
    std::string sOutput;
    bool bDone = false;
    bool bTruncated = false;

    do {
        if (!pathGit.is_absolute() || pathProject.empty() || pathGit.extension() != L".exe") {
            break;
        }
        jRet["error"] = "git_launch_failed";
        if (!CreatePipe(&hRead, &hWrite, &stAttr, 0) ||
            !SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0)) {
            break;
        }
        hNull = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &stAttr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hNull == INVALID_HANDLE_VALUE) {
            break;
        }
        stStart.cb = sizeof(stStart);
        stStart.dwFlags = STARTF_USESTDHANDLES;
        stStart.hStdInput = hNull;
        stStart.hStdOutput = hWrite;
        stStart.hStdError = hWrite;
        if (!CreateProcessW(pathGit.c_str(), wsArgs.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                            nullptr, pathProject.c_str(), &stStart, &stProcess)) {
            break;
        }
        CloseHandle(hWrite);
        hWrite = nullptr;
        const ULONGLONG u64Deadline = GetTickCount64() + 5000;
        while (GetTickCount64() < u64Deadline) {
            DWORD dwAvailable = 0;
            DWORD dwRead = 0;
            char achBuffer[1024]{};
            if (PeekNamedPipe(hRead, nullptr, 0, nullptr, &dwAvailable, nullptr) && dwAvailable > 0) {
                if (!ReadFile(hRead, achBuffer, std::min<DWORD>(dwAvailable, sizeof(achBuffer)), &dwRead, nullptr)) {
                    break;
                }
                const size_t szRoom = 8192 - sOutput.size();
                sOutput.append(achBuffer, std::min<size_t>(dwRead, szRoom));
                bTruncated = bTruncated || dwRead > szRoom;
            } else if (bDone) {
                break;
            } else if (WAIT_OBJECT_0 == WaitForSingleObject(stProcess.hProcess, 15)) {
                // 进程在上一次 Peek 之后仍可能写入尾部，退出后再读一次。
                bDone = true;
            }
        }
        if (!bDone) {
            TerminateProcess(stProcess.hProcess, 1);
            WaitForSingleObject(stProcess.hProcess, 1000);
            jRet["error"] = "git_status_timeout";
            break;
        }
        DWORD dwExit = 1;
        GetExitCodeProcess(stProcess.hProcess, &dwExit);
        jRet = dwExit == 0 ? Json{{"ok",true},{"status_text",sOutput},{"truncated",bTruncated}} :
            Json{{"ok",false},{"error","git_status_failed"},{"exit_code",dwExit}};
    } while (0);
    if (stProcess.hThread) {
        CloseHandle(stProcess.hThread);
    }
    if (stProcess.hProcess) {
        CloseHandle(stProcess.hProcess);
    }
    if (hNull != INVALID_HANDLE_VALUE) {
        CloseHandle(hNull);
    }
    if (hWrite) {
        CloseHandle(hWrite);
    }
    if (hRead) {
        CloseHandle(hRead);
    }
    return jRet;
}

Json runGit(const WorkspaceConfig& stCfg, const std::string& sName, const Json& jArgs) {
    Json jRet = {{"ok",false},{"error","invalid_arguments"}};
    do {
        if ("project.status" == sName) {
            if (jArgs.empty()) {
                jRet = projectStatus(stCfg);
            }
            break;
        }
        if ("project.head" == sName) {
            if (jArgs.empty()) {
                jRet = projectHead(stCfg);
            }
            break;
        }
    } while (0);
    return jRet;
}

void registerGit(Registry& registry) {
    registry.emplace("project.status", Capability{"git","使用用户配置的 Git 程序读取项目分支和工作区改动，args={}。只运行固定 status 命令",runGit});
    registry.emplace("project.head", Capability{"git","读取已配置 Git 项目的分支和当前可解析的提交号，args={}",runGit});
}
