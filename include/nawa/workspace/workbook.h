/**
 * @file workbook.h
 * @brief 将结构化单元格生成单工作表的 XLSX
 */
#pragma once
#include <string>
#include "nlohmann/json.hpp"

namespace nawa {
/// 无效的单元格数据返回空串。
std::string buildWorkbook(const nlohmann::json& jRows);
}  // namespace nawa
