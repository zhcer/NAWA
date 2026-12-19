/**
 * @file workbook.cpp
 * @brief 用 Open XML 生成单工作表 XLSX 文件
 */
#include "nawa/workspace/workbook.h"

#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace nawa {
namespace {

void append16(std::string& sBytes, uint16_t u16Value) {
    sBytes.push_back(static_cast<char>(u16Value & 0xffu));
    sBytes.push_back(static_cast<char>(u16Value >> 8));
}

void append32(std::string& sBytes, uint32_t u32Value) {
    append16(sBytes, static_cast<uint16_t>(u32Value));
    append16(sBytes, static_cast<uint16_t>(u32Value >> 16));
}

uint32_t checksum(std::string_view sBytes) {
    uint32_t u32Crc = 0xffffffffu;
    for (unsigned char ch : sBytes) {
        u32Crc ^= ch;
        for (int i = 0; i < 8; ++i) {
            u32Crc = (u32Crc >> 1) ^ ((u32Crc & 1u) ? 0xedb88320u : 0u);
        }
    }
    return u32Crc ^ 0xffffffffu;
}

std::string storeZip(const std::vector<std::pair<std::string,std::string>>& vecParts) {
    std::string sZip;
    std::string sDirectory;
    for (const auto& stPart : vecParts) {
        const auto u32Offset = static_cast<uint32_t>(sZip.size());
        const auto u32Size = static_cast<uint32_t>(stPart.second.size());
        const auto u16Name = static_cast<uint16_t>(stPart.first.size());
        const auto u32Crc = checksum(stPart.second);

        std::string sHeader;
        append16(sHeader, 20);  // 解压所需版本
        append16(sHeader, 0);
        append16(sHeader, 0);   // STORE
        append16(sHeader, 0);
        append16(sHeader, 33);  // 1980-01-01
        append32(sHeader, u32Crc);
        append32(sHeader, u32Size);
        append32(sHeader, u32Size);
        append16(sHeader, u16Name);
        append16(sHeader, 0);
        append32(sZip, 0x04034b50u);
        sZip += sHeader + stPart.first + stPart.second;

        append32(sDirectory, 0x02014b50u);
        append16(sDirectory, 20);
        sDirectory += sHeader;
        append16(sDirectory, 0);  // 文件注释长度
        append16(sDirectory, 0);  // 磁盘编号
        append16(sDirectory, 0);  // 内部属性
        append32(sDirectory, 0);  // 外部属性
        append32(sDirectory, u32Offset);
        sDirectory += stPart.first;
    }
    const auto u32DirectoryOffset = static_cast<uint32_t>(sZip.size());
    sZip += sDirectory;
    append32(sZip, 0x06054b50u);
    append16(sZip, 0);
    append16(sZip, 0);
    append16(sZip, static_cast<uint16_t>(vecParts.size()));
    append16(sZip, static_cast<uint16_t>(vecParts.size()));
    append32(sZip, static_cast<uint32_t>(sDirectory.size()));
    append32(sZip, u32DirectoryOffset);
    append16(sZip, 0);
    return sZip;
}

std::string escapeXml(std::string_view sText) {
    std::string sEscaped;
    for (unsigned char ch : sText) {
        switch (ch) {
            case '&': sEscaped += "&amp;"; break;
            case '<': sEscaped += "&lt;"; break;
            case '>': sEscaped += "&gt;"; break;
            case '\r': sEscaped += "&#13;"; break;
            default:
                if (ch >= 32 || ch == '\n' || ch == '\t') {
                    sEscaped += static_cast<char>(ch);
                }
                break;
        }
    }
    return sEscaped;
}

}  // namespace

std::string buildWorkbook(const nlohmann::json& jRows) {
    std::string sRet;
    std::string sSheet = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><sheetData>";
    bool bValid = jRows.is_array() && !jRows.empty() && jRows.size() <= 100;
    size_t szRow = 0;
    if (bValid) {
        for (const auto& jRow : jRows) {
            if (!jRow.is_array() || jRow.empty() || jRow.size() > 26) {
                bValid = false;
                break;
            }
            const std::string sRow = std::to_string(++szRow);
            sSheet += "<row r=\"" + sRow + "\">";
            char chColumn = 'A';
            for (const auto& jCell : jRow) {
                const auto sAddress = chColumn++ + sRow;
                const std::string sPrefix = "<c r=\"" + sAddress + "\"";
                if (jCell.is_string() && jCell.get_ref<const std::string&>().size() <= 2048) {
                    sSheet += sPrefix + " t=\"inlineStr\"><is><t xml:space=\"preserve\">" +
                        escapeXml(jCell.get_ref<const std::string&>()) + "</t></is></c>";
                } else if (jCell.is_number()) {
                    sSheet += sPrefix + "><v>" + jCell.dump() + "</v></c>";
                } else if (jCell.is_boolean()) {
                    sSheet += sPrefix + " t=\"b\"><v>" + (jCell == true ? "1" : "0") + "</v></c>";
                } else if (!jCell.is_null()) {
                    bValid = false;
                    break;
                }
            }
            sSheet += "</row>";
            if (!bValid || sSheet.size() > 32768) {
                bValid = false;
                break;
            }
        }
    }
    if (bValid) {
        sSheet += "</sheetData></worksheet>";
        sRet = storeZip({
            {"[Content_Types].xml", R"xml(<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Override PartName="/xl/workbook.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"/><Override PartName="/xl/worksheets/sheet1.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/></Types>)xml"},
            {"_rels/.rels", R"xml(<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="xl/workbook.xml"/></Relationships>)xml"},
            {"xl/workbook.xml", R"xml(<workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"><sheets><sheet name="Sheet1" sheetId="1" r:id="rId1"/></sheets></workbook>)xml"},
            {"xl/_rels/workbook.xml.rels", R"xml(<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet" Target="worksheets/sheet1.xml"/></Relationships>)xml"},
            {"xl/worksheets/sheet1.xml", std::move(sSheet)}
        });
    }
    return sRet;
}

}  // namespace nawa
