/**
 * @file iperson_state_store.h
 * @brief 人物状态容器接口：字段注册、事实合并、快照与时间对齐
 * @date 2026-12-13
 * @details 仅编排层（中枢）可写可读；其它模块只能投递 STATE_UPDATE 消息
 */
#pragma once

#include <memory>
#include <string>

#include "nawa/state/person_snapshot.h"
#include "nawa/state/state_value.h"

namespace nawa {

/**
 * @class IPersonStateStore
 * @brief 状态容器：唯一状态真相
 */
class IPersonStateStore {
public:
    /**
     * @fn ~IPersonStateStore
     * @brief 析构函数
     * @return 无
     */
    virtual ~IPersonStateStore() = default;

    /**
     * @fn registerField
     * @brief 注册字段（启动期完成；重复注册视为失败）
     * @param[in] stDef 字段定义
     * @return true 成功
     */
    virtual bool registerField(const StateFieldDef& stDef) = 0;

    /**
     * @fn hasField
     * @brief 判断字段是否已注册
     * @param[in] sField 字段名
     * @return true 已注册
     */
    virtual bool hasField(const std::string& sField) const = 0;

    /**
     * @fn publish
     * @brief 发布一次字段事实（按注册的合并规则合并）
     * @param[in] sField 字段名
     * @param[in] stValue 字段值
     * @return true 已接受；字段未注册返回 false
     */
    virtual bool publish(const std::string& sField, const StateValue& stValue) = 0;

    /**
     * @fn snapshot
     * @brief 取当前快照，超过 maxAgeMs 的字段置为 invalid
     * @param[in] s64NowMs 当前时刻
     * @param[in] s64MaxAgeMs 允许的最大时效；<=0 表示不按时间过滤
     * @return 快照
     */
    virtual PersonSnapshot snapshot(int64_t s64NowMs, int64_t s64MaxAgeMs) const = 0;

    /**
     * @fn snapshotBefore
     * @brief 取某个历史时刻的快照（用于与话语时间对齐）
     * @param[in] s64TsMs 观测时刻
     * @param[in] s64MaxAgeMs 相对该时刻的最大时效
     * @return 快照
     */
    virtual PersonSnapshot snapshotBefore(int64_t s64TsMs, int64_t s64MaxAgeMs) const = 0;

    /**
     * @fn fieldCount
     * @brief 已注册字段数量
     * @return 数量
     */
    virtual size_t fieldCount() const = 0;
};

/**
 * @fn createPersonStateStore
 * @brief 创建状态容器
 * @return 容器实例
 */
std::unique_ptr<IPersonStateStore> createPersonStateStore();

/**
 * @fn registerDefaultStateFields
 * @brief 注册设计文档 §10.7.1 定义的全部字段
 * @param[inout] stStore 状态容器
 * @return 成功注册的字段数
 */
int32_t registerDefaultStateFields(IPersonStateStore& stStore);

}  // namespace nawa
// [AI-END]
