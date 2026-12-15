/**
 * @file voice_profile.h
 * @brief 音色档案：克隆音色的持久化数据与配置叠加规则
 * @date 2026-12-18
 * @details 纯数据模块（不碰音频/推理），便于单测；文件为 JSON，可直接手改
 */
#pragma once

#include <cstdint>
#include <string>

#include "nawa/config/config.h"

namespace nawa {

/**
 * @struct VoiceProfile
 * @brief 一份已保存的克隆音色
 */
struct VoiceProfile {
    bool m_bValid = false;          ///< 字段完整且参考音存在
    std::string m_sReferenceAudio;  ///< 参考音 wav 路径
    std::string m_sReferenceText;   ///< 参考音对应文本（ASR 识别得到）
    std::string m_sModelDir;        ///< zipvoice 模型目录
    int64_t m_s64CreatedMs = 0;     ///< 生成时刻（毫秒）
};

/**
 * @fn applyCloneVoiceConfig
 * @brief 把克隆音色叠加到 TTS 配置上
 * @param[inout] stTts 目标配置
 * @param[in] stProfile 音色档案
 * @return 无
 * @details 必须切到 sherpa + zipvoice，并清空上一族的模型路径，
 *          否则 autoFillPaths 会因为字段已填而继续用旧模型
 */
void applyCloneVoiceConfig(TtsConfig& stTts, const VoiceProfile& stProfile);

/**
 * @fn voiceProfilePath
 * @brief 档案文件路径
 * @param[in] sProfileDir 档案目录
 * @return 路径；目录为空时返回空串
 */
std::string voiceProfilePath(const std::string& sProfileDir);

/**
 * @fn loadVoiceProfile
 * @brief 读取档案
 * @param[in] sPath 档案路径
 * @return 档案；文件不存在/损坏/参考音不存在时 m_bValid = false
 */
VoiceProfile loadVoiceProfile(const std::string& sPath);

/**
 * @fn saveVoiceProfile
 * @brief 写档案
 * @param[in] sPath 档案路径
 * @param[in] stProfile 档案
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool saveVoiceProfile(const std::string& sPath, const VoiceProfile& stProfile,
                      std::string& sErr);

}  // namespace nawa
// [AI-END]
