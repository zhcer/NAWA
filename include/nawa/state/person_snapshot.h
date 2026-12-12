/**
 * @file person_snapshot.h
 * @brief 人物状态快照：某一时刻的全部已注册字段值
 * @date 2026-12-13
 * @details 由中枢生成并注入消费方；调用方只持有值拷贝，绝不持有容器内部指针
 */
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "nawa/state/state_value.h"

namespace nawa {

/// 当前人物状态模板版本，与设计文档 §10.5 对应
constexpr uint32_t kPersonStateSchemaVer = 1;

/**
 * @struct PersonSnapshot
 * @brief 人物状态的不可变视图
 */
struct PersonSnapshot {
    int64_t m_s64TsMs = 0;
    uint32_t m_u32SchemaVer = kPersonStateSchemaVer;
    std::map<std::string, StateValue> m_mapFields;
    std::vector<std::string> m_vecMissing;  ///< 已注册但当前无效的字段名
};

/**
 * @fn findStateValue
 * @brief 从快照中取字段值
 * @param[in] stSnap 快照
 * @param[in] sField 字段名
 * @return 字段值指针；不存在返回 nullptr
 */
const StateValue* findStateValue(const PersonSnapshot& stSnap, const std::string& sField);

/**
 * @fn isStateValid
 * @brief 判断快照中某字段是否有效
 * @param[in] stSnap 快照
 * @param[in] sField 字段名
 * @return true 有效
 */
bool isStateValid(const PersonSnapshot& stSnap, const std::string& sField);

}  // namespace nawa
// [AI-END]
