/**
 * @file state_store.cpp
 * @brief 人物状态容器实现：字段注册、合并规则、TTL 快照与时间对齐
 * @date 2026-12-13
 * @details 只做内存操作，不加锁外依赖；FUSE 采用置信度加权平均，分源明细待第二情绪源接入后启用
 */
// [AI-BEGIN]
#include "nawa/state/iperson_state_store.h"

#include <algorithm>
#include <mutex>

namespace nawa {
namespace {

/// 文本类字段的渲染截断上限（字节）
constexpr size_t kMaxTextBytes = 256;

/**
 * @fn clampConf
 * @brief 把置信度收敛到 [0,1]
 * @param[in] f32Conf 原始置信度
 * @return 收敛后的值
 */
float clampConf(float f32Conf) {
    float f32Ret = 0.0F;

    f32Ret = std::min(1.0F, std::max(0.0F, f32Conf));
    return f32Ret;
}

/**
 * @fn truncateText
 * @brief 按字节截断文本，保留合法长度
 * @param[in] sText 原文
 * @return 截断后的文本
 */
std::string truncateText(const std::string& sText) {
    std::string sRet = sText;

    if (sRet.size() > kMaxTextBytes) {
        sRet.resize(kMaxTextBytes);
    }
    return sRet;
}

/**
 * @fn mergeValue
 * @brief 按字段的合并规则把新值合入旧值
 * @param[in] stDef 字段定义
 * @param[in] stNew 新值
 * @param[inout] stOld 旧值
 * @return 无
 */
void mergeValue(const StateFieldDef& stDef, const StateValue& stNew, StateValue& stOld) {
    bool bReplace = true;

    if (false == stNew.m_bValid && true == stOld.m_bValid) {
        // unknown 不得覆盖已知值
        bReplace = false;
    } else if (EMergeRule::NAWA_MERGE_MAX_CONF == stDef.m_enMerge) {
        // 同置信度也刷新，否则单一来源的字段会因不更新而先过期
        bReplace = (false == stOld.m_bValid) || (stNew.m_f32Conf >= stOld.m_f32Conf);
    } else if (EMergeRule::NAWA_MERGE_PRIORITY == stDef.m_enMerge) {
        bReplace = (false == stOld.m_bValid) || (stNew.m_s32Priority >= stOld.m_s32Priority);
    } else if (EMergeRule::NAWA_MERGE_FUSE == stDef.m_enMerge) {
        double d64OldWeight = std::max(0.01, static_cast<double>(stOld.m_f32Conf));
        double d64NewWeight = std::max(0.01, static_cast<double>(stNew.m_f32Conf));
        double d64SumWeight = d64OldWeight + d64NewWeight;

        stOld.m_d64Float = (stOld.m_d64Float * d64OldWeight + stNew.m_d64Float * d64NewWeight) /
                           d64SumWeight;
        stOld.m_f32Conf = clampConf(static_cast<float>(d64SumWeight / 2.0));
        stOld.m_s64TsMs = stNew.m_s64TsMs;
        stOld.m_sSource = "fused";
        stOld.m_bValid = stNew.m_bValid;
        stOld.m_s64Int = static_cast<int64_t>(stOld.m_d64Float);
        bReplace = false;  // 已就地融合
    }
    if (true == bReplace) {
        stOld = stNew;
    }
    return;
}

/**
 * @class PersonStateStoreImpl
 * @brief 状态容器的互斥量保护实现
 */
class PersonStateStoreImpl final : public IPersonStateStore {
public:
    /**
     * @fn registerField
     * @brief 注册字段；名称为空或重复注册返回 false
     * @param[in] stDef 字段定义
     * @return true 成功
     */
    bool registerField(const StateFieldDef& stDef) override {
        bool bRet = false;

        do {
            if (nullptr == stDef.m_pName) {
                break;
            }
            std::lock_guard<std::mutex> stLock(m_mu);
            if (m_mapDefs.end() != m_mapDefs.find(std::string(stDef.m_pName))) {
                break;
            }
            m_mapDefs[std::string(stDef.m_pName)] = stDef;
            bRet = true;
        } while (0);

        return bRet;
    }

    /**
     * @fn hasField
     * @brief 判断字段是否已注册
     * @param[in] sField 字段名
     * @return true 已注册
     */
    bool hasField(const std::string& sField) const override {
        bool bRet = false;

        {
            std::lock_guard<std::mutex> stLock(m_mu);
            bRet = (m_mapDefs.end() != m_mapDefs.find(sField));
        }
        return bRet;
    }

    /**
     * @fn publish
     * @brief 发布字段事实并按合并规则合并
     * @param[in] sField 字段名
     * @param[in] stValue 字段值
     * @return true 已接受
     */
    bool publish(const std::string& sField, const StateValue& stValue) override {
        bool bRet = false;
        std::map<std::string, StateFieldDef>::iterator itDef;
        StateValue stNorm = stValue;

        stNorm.m_f32Conf = clampConf(stValue.m_f32Conf);
        stNorm.m_sText = truncateText(stValue.m_sText);
        do {
            std::lock_guard<std::mutex> stLock(m_mu);
            itDef = m_mapDefs.find(sField);
            if (m_mapDefs.end() == itDef) {
                break;
            }
            if (m_mapValues.end() == m_mapValues.find(sField)) {
                m_mapValues[sField] = stNorm;
                bRet = true;
                break;
            }
            mergeValue(itDef->second, stNorm, m_mapValues[sField]);
            bRet = true;
        } while (0);

        return bRet;
    }

    /**
     * @fn snapshot
     * @brief 取当前快照并施加 TTL
     * @param[in] s64NowMs 参考时刻
     * @param[in] s64MaxAgeMs 最大时效；<=0 表示只按字段自身 TTL 过滤
     * @return 快照
     */
    PersonSnapshot snapshot(int64_t s64NowMs, int64_t s64MaxAgeMs) const override {
        PersonSnapshot stRet;

        {
            std::lock_guard<std::mutex> stLock(m_mu);
            stRet.m_s64TsMs = s64NowMs;
            stRet.m_u32SchemaVer = kPersonStateSchemaVer;
            stRet.m_mapFields = m_mapValues;
            applyTtl(stRet, s64NowMs, s64MaxAgeMs);
        }
        return stRet;
    }

    /**
     * @fn snapshotBefore
     * @brief 取历史时刻快照；该时刻之后更新过的字段视为 unknown
     * @param[in] s64TsMs 观测时刻
     * @param[in] s64MaxAgeMs 相对该时刻的最大时效
     * @return 快照
     */
    PersonSnapshot snapshotBefore(int64_t s64TsMs, int64_t s64MaxAgeMs) const override {
        PersonSnapshot stRet;
        std::map<std::string, StateValue>::iterator itVal;

        {
            std::lock_guard<std::mutex> stLock(m_mu);
            stRet.m_s64TsMs = s64TsMs;
            stRet.m_u32SchemaVer = kPersonStateSchemaVer;
            stRet.m_mapFields = m_mapValues;
            for (itVal = stRet.m_mapFields.begin(); itVal != stRet.m_mapFields.end(); ++itVal) {
                if (itVal->second.m_s64TsMs > s64TsMs) {
                    itVal->second.m_bValid = false;  // 只保留最新值，故未来值不可回溯
                }
            }
            applyTtl(stRet, s64TsMs, s64MaxAgeMs);
        }
        return stRet;
    }

    /**
     * @fn fieldCount
     * @brief 已注册字段数量
     * @return 数量
     */
    size_t fieldCount() const override {
        size_t szRet = 0;

        {
            std::lock_guard<std::mutex> stLock(m_mu);
            szRet = m_mapDefs.size();
        }
        return szRet;
    }

private:
    /**
     * @fn applyTtl
     * @brief 按字段 TTL 与整体时效把过期字段置为 invalid 并计入 missing
     * @param[inout] stSnap 快照
     * @param[in] s64RefMs 参考时刻
     * @param[in] s64MaxAgeMs 整体时效
     * @return 无
     */
    void applyTtl(PersonSnapshot& stSnap, int64_t s64RefMs, int64_t s64MaxAgeMs) const {
        std::map<std::string, StateFieldDef>::const_iterator itDef;
        std::map<std::string, StateValue>::iterator itVal;
        int64_t s64AgeMs = 0;
        bool bExpired = false;

        stSnap.m_vecMissing.clear();
        for (itDef = m_mapDefs.begin(); itDef != m_mapDefs.end(); ++itDef) {
            itVal = stSnap.m_mapFields.find(itDef->first);
            if (stSnap.m_mapFields.end() == itVal) {
                stSnap.m_vecMissing.push_back(itDef->first);
                continue;
            }
            s64AgeMs = s64RefMs - itVal->second.m_s64TsMs;
            bExpired = (false == itVal->second.m_bValid);
            if (0 < itDef->second.m_s32TtlMs && s64AgeMs > itDef->second.m_s32TtlMs) {
                bExpired = true;
            }
            if (0 < s64MaxAgeMs && s64AgeMs > s64MaxAgeMs) {
                bExpired = true;
            }
            if (true == bExpired) {
                itVal->second.m_bValid = false;
                stSnap.m_vecMissing.push_back(itDef->first);
            }
        }
        return;
    }

    mutable std::mutex m_mu;
    std::map<std::string, StateFieldDef> m_mapDefs;
    std::map<std::string, StateValue> m_mapValues;
};

/**
 * @fn makeBase
 * @brief 构造公共字段
 * @param[in] enType 类型
 * @param[in] f32Conf 置信度
 * @param[in] sSource 来源
 * @param[in] s64TsMs 时刻
 * @return 状态值
 */
StateValue makeBase(EStateType enType, float f32Conf, const std::string& sSource, int64_t s64TsMs) {
    StateValue stRet;

    stRet.m_enType = enType;
    stRet.m_bValid = true;
    stRet.m_f32Conf = clampConf(f32Conf);
    stRet.m_sSource = sSource;
    stRet.m_s64TsMs = s64TsMs;
    return stRet;
}

}  // namespace

/**
 * @fn findStateValue
 * @brief 从快照中取字段值
 * @param[in] stSnap 快照
 * @param[in] sField 字段名
 * @return 字段值指针；不存在返回 nullptr
 */
const StateValue* findStateValue(const PersonSnapshot& stSnap, const std::string& sField) {
    const StateValue* pRet = nullptr;
    std::map<std::string, StateValue>::const_iterator itVal;

    itVal = stSnap.m_mapFields.find(sField);
    if (stSnap.m_mapFields.end() != itVal) {
        pRet = &itVal->second;
    }
    return pRet;
}

/**
 * @fn isStateValid
 * @brief 判断快照中某字段是否有效
 * @param[in] stSnap 快照
 * @param[in] sField 字段名
 * @return true 有效
 */
bool isStateValid(const PersonSnapshot& stSnap, const std::string& sField) {
    const StateValue* pValue = findStateValue(stSnap, sField);
    bool bRet = false;

    bRet = (nullptr != pValue) && (true == pValue->m_bValid);
    return bRet;
}

/**
 * @fn makeStateBool
 * @brief 构造布尔型状态值
 * @param[in] bValue 值
 * @param[in] f32Conf 置信度
 * @param[in] sSource 来源
 * @param[in] s64TsMs 时刻
 * @return 状态值
 */
StateValue makeStateBool(bool bValue, float f32Conf, const std::string& sSource, int64_t s64TsMs) {
    StateValue stRet = makeBase(EStateType::NAWA_STATE_BOOL, f32Conf, sSource, s64TsMs);

    stRet.m_bBool = bValue;
    stRet.m_s64Int = (true == bValue) ? 1 : 0;
    stRet.m_d64Float = (true == bValue) ? 1.0 : 0.0;
    stRet.m_sText = (true == bValue) ? "true" : "false";
    return stRet;
}

/**
 * @fn makeStateInt
 * @brief 构造整数型状态值
 * @param[in] s64Value 值
 * @param[in] f32Conf 置信度
 * @param[in] sSource 来源
 * @param[in] s64TsMs 时刻
 * @return 状态值
 */
StateValue makeStateInt(int64_t s64Value, float f32Conf, const std::string& sSource,
                        int64_t s64TsMs) {
    StateValue stRet = makeBase(EStateType::NAWA_STATE_INT, f32Conf, sSource, s64TsMs);

    stRet.m_s64Int = s64Value;
    stRet.m_d64Float = static_cast<double>(s64Value);
    stRet.m_bBool = (0 != s64Value);
    return stRet;
}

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
                          int64_t s64TsMs) {
    StateValue stRet = makeBase(EStateType::NAWA_STATE_FLOAT, f32Conf, sSource, s64TsMs);

    stRet.m_d64Float = d64Value;
    stRet.m_s64Int = static_cast<int64_t>(d64Value);
    stRet.m_bBool = (0.0 != d64Value);
    return stRet;
}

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
                           int64_t s64TsMs) {
    StateValue stRet = makeBase(EStateType::NAWA_STATE_STRING, f32Conf, sSource, s64TsMs);

    stRet.m_sText = sValue;
    stRet.m_bBool = false == sValue.empty();
    stRet.m_d64Float = static_cast<double>(sValue.size());
    return stRet;
}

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
                         int64_t s64TsMs) {
    StateValue stRet = makeBase(EStateType::NAWA_STATE_JSON, f32Conf, sSource, s64TsMs);

    stRet.m_sText = sJson;
    stRet.m_bBool = false == sJson.empty();
    stRet.m_d64Float = static_cast<double>(sJson.size());
    return stRet;
}

/**
 * @fn createPersonStateStore
 * @brief 创建状态容器
 * @return 容器实例
 */
std::unique_ptr<IPersonStateStore> createPersonStateStore() {
    std::unique_ptr<IPersonStateStore> upRet;

    upRet = std::make_unique<PersonStateStoreImpl>();
    return upRet;
}

/**
 * @fn registerDefaultStateFields
 * @brief 注册设计文档 §10.7.1 定义的全部字段
 * @param[inout] stStore 状态容器
 * @return 成功注册的字段数
 */
int32_t registerDefaultStateFields(IPersonStateStore& stStore) {
    int32_t s32Ret = 0;
    size_t szIdx = 0;
    const StateFieldDef arrDefs[] = {
        {"person.present", EStateType::NAWA_STATE_BOOL, 3000,
         EMergeRule::NAWA_MERGE_OVERWRITE, 0, nullptr, "present", "画面中是否有人"},
        {"person.face_visible", EStateType::NAWA_STATE_BOOL, 2000,
         EMergeRule::NAWA_MERGE_OVERWRITE, 0, nullptr, "face", "人脸是否可见"},
        {"person.distance_band", EStateType::NAWA_STATE_STRING, 2000,
         EMergeRule::NAWA_MERGE_OVERWRITE, 0, nullptr, "distance", "near/mid/far"},
        {"person.identity", EStateType::NAWA_STATE_STRING, 30000,
         EMergeRule::NAWA_MERGE_MAX_CONF, 0, nullptr, nullptr, "预留：人脸识别 ID"},
        {"emotion.label", EStateType::NAWA_STATE_STRING, 2000, EMergeRule::NAWA_MERGE_MAX_CONF, 0,
         nullptr, "emotion", "情绪标签"},
        {"emotion.conf", EStateType::NAWA_STATE_FLOAT, 2000, EMergeRule::NAWA_MERGE_MAX_CONF, 0,
         nullptr, nullptr, "情绪置信度（渲染进 emotion 对象）"},
        {"emotion.valence", EStateType::NAWA_STATE_FLOAT, 2000, EMergeRule::NAWA_MERGE_FUSE, 0,
         nullptr, nullptr, "效价 [-1,1]（不单独渲染）"},
        {"emotion.arousal", EStateType::NAWA_STATE_FLOAT, 2000, EMergeRule::NAWA_MERGE_FUSE, 0,
         nullptr, nullptr, "唤醒度 [0,1]（不单独渲染）"},
        {"emotion.held_ms", EStateType::NAWA_STATE_INT, 2000, EMergeRule::NAWA_MERGE_OVERWRITE, 0,
         "ms", "emotion_held_s", "当前情绪持续时长"},
        {"face.gaze", EStateType::NAWA_STATE_STRING, 1500, EMergeRule::NAWA_MERGE_OVERWRITE, 0,
         nullptr, "gaze", "camera/screen/away"},
        {"face.head_pose", EStateType::NAWA_STATE_JSON, 1500, EMergeRule::NAWA_MERGE_OVERWRITE, 0,
         nullptr, "head", "yaw/pitch/roll"},
        {"speech.speaking", EStateType::NAWA_STATE_BOOL, 500, EMergeRule::NAWA_MERGE_OVERWRITE, 0,
         nullptr, "speaking", "VAD 实时判定"},
        {"speech.partial_text", EStateType::NAWA_STATE_STRING, 1000,
         EMergeRule::NAWA_MERGE_OVERWRITE, 0, nullptr, nullptr, "仅展示，不进 LLM"},
        {"speech.last_text", EStateType::NAWA_STATE_STRING, 15000,
         EMergeRule::NAWA_MERGE_OVERWRITE, 0, nullptr, "last_utt", "最近一句 final"},
        {"speech.last_end_ms", EStateType::NAWA_STATE_INT, 15000, EMergeRule::NAWA_MERGE_OVERWRITE,
         0, "ms", nullptr, "最近一句结束时刻（渲染进 last_utt）"},
        {"speech.last_conf", EStateType::NAWA_STATE_FLOAT, 15000,
         EMergeRule::NAWA_MERGE_OVERWRITE, 0, nullptr, nullptr, "最近一句置信度（渲染进 last_utt）"},
        {"speech.language", EStateType::NAWA_STATE_STRING, 60000,
         EMergeRule::NAWA_MERGE_OVERWRITE, 0, nullptr, nullptr, "识别语言（渲染进 last_utt）"},
        {"physio.heart_rate_est", EStateType::NAWA_STATE_INT, 10000, EMergeRule::NAWA_MERGE_FUSE, 0,
         "bpm", nullptr, "预留：rPPG"},
        {"physio.blink_rate", EStateType::NAWA_STATE_FLOAT, 10000, EMergeRule::NAWA_MERGE_FUSE, 0,
         "/min", nullptr, "预留"},
        {"physio.fatigue", EStateType::NAWA_STATE_FLOAT, 10000, EMergeRule::NAWA_MERGE_FUSE, 0,
         nullptr, nullptr, "预留 [0,1]"},
        {"env.noise_db", EStateType::NAWA_STATE_FLOAT, 3000, EMergeRule::NAWA_MERGE_FUSE, 0, "dBFS",
         nullptr, "环境噪声"},
        {"interaction.dialog_state", EStateType::NAWA_STATE_STRING, 0,
         EMergeRule::NAWA_MERGE_OVERWRITE, 0, nullptr, "dialog", "状态机状态"},
        {"interaction.attention_score", EStateType::NAWA_STATE_FLOAT, 2000,
         EMergeRule::NAWA_MERGE_OVERWRITE, 0, nullptr, "attention", "门控分数"},
        {"interaction.since_last_ms", EStateType::NAWA_STATE_INT, 0,
         EMergeRule::NAWA_MERGE_OVERWRITE, 0, "ms", nullptr, "距上次交互完成"},
        {"interaction.tts_active", EStateType::NAWA_STATE_BOOL, 0,
         EMergeRule::NAWA_MERGE_OVERWRITE, 0, nullptr, nullptr, "是否正在播放"},
        {"scene.active_app", EStateType::NAWA_STATE_STRING, 10000,
         EMergeRule::NAWA_MERGE_OVERWRITE, 0, nullptr, nullptr, "预留"},
        {"scene.time_of_day", EStateType::NAWA_STATE_STRING, 300000,
         EMergeRule::NAWA_MERGE_OVERWRITE, 0, nullptr, nullptr, "预留"}};

    for (szIdx = 0; szIdx < sizeof(arrDefs) / sizeof(arrDefs[0]); ++szIdx) {
        if (true == stStore.registerField(arrDefs[szIdx])) {
            ++s32Ret;
        }
    }
    return s32Ret;
}

}  // namespace nawa
// [AI-END]
