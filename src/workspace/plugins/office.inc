/// 输出只包含程序生成的 RTF 控制字，正文逐字符转义。
Json createDocument(const std::filesystem::path& pathFile, const std::string& sBody) {
    const int s32Size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, sBody.data(),
                                           static_cast<int>(sBody.size()), nullptr, 0);
    Json jRet = {{"ok",false},{"error","invalid_document_text"}};
    std::wstring wsText;
    std::string sRtf = "{\\rtf1\\ansi\\uc1\\deff0{\\fonttbl{\\f0 Segoe UI;}}\\f0\\fs24 ";
    if (s32Size > 0) {
        wsText.resize(s32Size);
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, sBody.data(),
                                static_cast<int>(sBody.size()), wsText.data(), s32Size) == s32Size) {
            for (wchar_t wc : wsText) {
                if ('\n' == wc) {
                    sRtf += "\\par\n";
                } else if ('\t' == wc) {
                    sRtf += "\\tab ";
                } else if ('\\' == wc || '{' == wc || '}' == wc) {
                    sRtf += '\\';
                    sRtf += static_cast<char>(wc);
                } else if (32 <= wc && wc < 127) {
                    sRtf += static_cast<char>(wc);
                } else if (wc >= 128) {
                    sRtf += "\\u" + std::to_string(static_cast<int16_t>(wc)) + "?";
                }
            }
            sRtf += '}';
            jRet = createText(pathFile, sRtf);
        }
    }
    return jRet;
}

/// 向默认浏览器提交 HTTPS 导航请求。
Json runOffice(const WorkspaceConfig& stCfg,const std::string& sName,const Json& jArgs) {
    return sName.find("workspace.") == 0 ? runFiles(stCfg,sName,jArgs) : executeScript(L"python.exe","workspace_office.py",stCfg,sName,jArgs);
}
void registerOffice(Registry& registry) {
    registry.emplace("office.inspect", Capability{"office","查看工作区已有 docx 段落或 xlsx 表单元格，args={name,sheet?,offset?}",runOffice});
    registry.emplace("office.xlsx_set", Capability{"office","修改已有 xlsx 的非公式单元格，args={name,sheet,cell,value}",runOffice,true});
    registry.emplace("office.docx_replace", Capability{"office","精确替换已有 docx 普通段落中唯一匹配的文字，args={name,find,replace}",runOffice,true});
    registry.emplace("workspace.spreadsheet", Capability{"office","创建 Excel 的 XLSX 工作簿，args={name: .xlsx 文件名,rows: 二维数组}。每格是文本、数字、布尔或 null，最多 100 行和 26 列",runOffice});
    registry.emplace("workspace.document", Capability{"office","将纯文本导出成 Word 可打开的 RTF 文件，args={name: .rtf 文件名,content: 纯文本}。创建新文件",runOffice});
}
