Json openBrowser(const std::string& sUrl) {
    Json jRet = {{"ok",false},{"error","invalid_https_url"}};
    if (0 == sUrl.find("https://") && sUrl.size() > 8 && sUrl.size() <= 2048 &&
        std::none_of(sUrl.begin(), sUrl.end(), [](unsigned char ch) {
            return ch <= 32 || ch == 127 || ch == '\\' || ch == '"' || ch == '<' || ch == '>';
        })) {
        const auto wsUrl = std::filesystem::u8path(sUrl).wstring();
        const auto rc = reinterpret_cast<INT_PTR>(
            ShellExecuteW(nullptr, L"open", wsUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
        jRet = rc > 32 ? Json{{"ok",true},{"status","navigation_requested"}} :
                         Json{{"ok",false},{"error","browser_launch_failed"}};
    }
    return jRet;
}

/// 启动已知的 Windows 应用。返回的是启动请求状态。
Json runBrowser(const WorkspaceConfig& stCfg, const std::string& sName, const Json& jArgs) {
    Json jRet = {{"ok",false},{"error","invalid_arguments"}};
    do {
        if ("browser.open" == sName) {
            if (jArgs.size() == 1 && jArgs.contains("url") && jArgs["url"].is_string()) {
                jRet = openBrowser(jArgs["url"].get<std::string>());
            }
            break;
        }
        return executeScript(L"node.exe","workspace_browser.mjs",stCfg,sName,jArgs);
    } while (0);
    return jRet;
}

void registerBrowser(Registry& registry) {
    registry.emplace("browser.navigate", Capability{"browser","在独立 Edge 中导航，args={url,tab?}，支持 HTTPS 和本机 HTTP",runBrowser});
    registry.emplace("browser.tabs", Capability{"browser","列出独立浏览器标签页，args={}",runBrowser});
    registry.emplace("browser.inspect", Capability{"browser","读取当前页面正文和控件选择器，args={tab?}",runBrowser});
    registry.emplace("browser.fill", Capability{"browser","按观察到的 selector 填写文本，args={selector,value,tab?}",runBrowser,true});
    registry.emplace("browser.click", Capability{"browser","点击观察到的可见控件，args={selector,tab?}",runBrowser,true});
    registry.emplace("browser.close", Capability{"browser","关闭独立浏览器，args={}",runBrowser});
    registry.emplace("browser.open", Capability{"browser","让默认浏览器打开 HTTPS 页面，args={url: HTTPS 地址}。只返回导航请求状态",runBrowser});
}
