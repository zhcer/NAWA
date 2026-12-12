/**
 * @file state_value.h
 * @brief 人物状态的最小单元：带来源、时间戳与置信度的字段值
 * @date 2026-12-13
 * @details 三态语义由 m_bValid 表达：false 表示 unknown，绝不等同于布尔 false
 */
#pragma once

#include <cstdint>
#include <string>

namespace nawa {

/**
 * @enum EStateType
 * @brief 字段值类型
 */
enum class EStateType : uint8_t {
    NAWA_STATE_BOOL = 0,  ///< 布尔
    NAWA_STATE_INT,       ///< 整数
    NAWA_STATE_FLOAT,     ///< 浮点
    NAWA_STATE_STRING,    ///< 短字符串（枚举 / 文本）
    NAWA_STATE_JSON       ///< 复合值，按原样透传（如 head_pose）
};

/**
 * @enum EMergeRule
 * @brief 同字段多次发布时的合并规则
 */
enum class EMergeRule : uint8_t {
    NAWA_MERGE_OVERWRITE = 0,  ///< 后写覆盖
    NAWA_MERGE_MAX_CONF,       ///< 取置信度最高者
    NAWA_MERGE_FUSE,           ///< 置信度加权平均
    NAWA_MERGE_PRIORITY        ///< 高优先级覆盖低优先级
};

/**
 * @struct StateValue
 * @brief 一次字段发布的完整事实
 */
struct StateValue {
    EStateType m_enType = EStateType::NAWA_STATE_FLOAT;
    bool m_bValid = false;      ///< false → unknown
    int64_t m_s64TsMs = 0;      ///< 产生时刻（单调时钟毫秒）
    float m_f32Conf = 0.0F;     ///< 置信度 [0,1]
    int32_t m_s32Priority = 0;  ///< 冲突时的来源优先级
    std::string m_sSource;      ///< "video" / "audio" / "dialog" / "scene"
    bool m_bBool = false;
    int64_t m_s64Int = 0;
    double m_d64Float = 0.0;
    std::string m_sText;  ///< STRING 或 JSON 原文
};

/**
 * @struct StateFieldDef
 * @brief 字段注册定义（启动期一次性注册，运行期不再增删）
 */
struct StateFieldDef {
    const char* m_pName = nullptr;
    EStateType m_enType = EStateType::NAWA_STATE_FLOAT;
    int32_t m_s32TtlMs = 0;  ///< 0 表示永不过期（事件驱动型字段）
    EMergeRule m_enMerge = EMergeRule::NAWA_MERGE_OVERWRITE;
    int32_t m_s32Priority = 0;
    const char* m_pUnit = nullptr;
    const char* m_pPromptSlot = nullptr;  ///< 模板渲染名；nullptr 表示不渲染
    const char* m_pDesc = nullptr;
};

/**
 * @fn makeStateBool
 * @brief 构造布尔型状态值
 * @param[in] bValue 值
 * @param[in] f32Conf 置信度
 * @param[in] sSource 来源
 * @param[in] s64TsMs 时刻
 * @return 状态值
 */
StateValue makeStateBool(bool bValue, float f32Conf, const std::string& sSource, int64_t s64TsMs);

/**
 * @fn makeStateInt
 * @brief 构造整数型状态值
 * @param[in] s64Value 值
 * @param[in] f32Conf 置信度
 * @param[in] sSource 来源
 * @param[in] s64TsMs 时刻
 * @return 状态值
 */
StateValue makeStateInt(int64_t s64Value, float f32Conf, const std::string& sSource, int64_t s64TsMs);

/**
 * @fn makeStateFloat
 * @brief 构造浮点型状态值
 * @param[in] d64Value 值
 * @param[in] f32Conf 置信度
 * @param[in] sSource 来源
 * @param[in] s64TsMs 时刻
 * @return 状态值
 */
StateValue makeStateFloat(double d64Value, float f32Conf, const std::string& sSource,
                          int64_t s64TsMs);

/**
 * @fn makeStateString
 * @brief 构造字符串型状态值
 * @param[in] sValue 值
 * @param[in] f32Conf 置信度
 * @param[in] sSource 来源
 * @param[in] s64TsMs 时刻
 * @return 状态值
 */
StateValue makeStateString(const std::string& sValue, float f32Conf, const std::string& sSource,
                           int64_t s64TsMs);

/**
 * @fn makeStateJson
 * @brief 构造复合值型状态值
 * @param[in] sJson JSON 原文
 * @param[in] f32Conf 置信度
 * @param[in] sSource 来源
 * @param[in] s64TsMs 时刻
 * @return 状态值
 */
StateValue makeStateJson(const std::string& sJson, float f32Conf, const std::string& sSource,
                         int64_t s64TsMs);

}  // namespace nawa
// [AI-END]
