/**
 * @file voice_profile.h
 * @brief 音色档案：克隆音色的持久化数据与配置叠加规则
 * @date 2026-12-18
 * @details 纯数据模块（不碰音频/推理），便于单测；文件为 JSON，可直接手改
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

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
 * @struct VoiceEntry
 * @brief 音色库里的一条档案（列表项）
 * @details 音色库布局：<库目录>/index.json 记录当前生效的名字，
 *          每个音色一个子目录 <库目录>/<名字>/{voice_profile.json, voice_reference.wav}
 */
struct VoiceEntry {
    std::string m_sName;           ///< 名字（同时是库里的目录名）
    std::string m_sReferenceText;  ///< 参考文本
    int64_t m_s64CreatedMs = 0;    ///< 录制时刻（毫秒）
    bool m_bActive = false;        ///< 是否当前生效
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

/**
 * @fn sanitizeVoiceName
 * @brief 把用户给的名字规整成可做目录名的形式
 * @param[in] sName 原始名字
 * @return 规整后的名字；空/非法返回空串
 * @details 去掉路径分隔符与 Windows 非法字符，空白换成下划线，最长 24 个码点
 */
std::string sanitizeVoiceName(const std::string& sName);

/**
 * @fn makeAutoVoiceName
 * @brief 没给名字时自动生成一个（voice_月日时分秒）
 * @return 名字
 */
std::string makeAutoVoiceName();

/**
 * @fn voiceDirOf
 * @brief 库中某个音色的目录
 * @param[in] sLibraryDir 音色库目录
 * @param[in] sName 名字
 * @return 目录路径；参数为空时返回空串
 */
std::string voiceDirOf(const std::string& sLibraryDir, const std::string& sName);

/**
 * @fn listVoiceLibrary
 * @brief 列出音色库里的所有音色
 * @param[in] sLibraryDir 音色库目录
 * @return 档案列表（按录制时间倒序）；目录不存在时为空
 */
std::vector<VoiceEntry> listVoiceLibrary(const std::string& sLibraryDir);

/**
 * @fn loadActiveVoiceName
 * @brief 读当前生效的音色名
 * @param[in] sLibraryDir 音色库目录
 * @return 名字；没有生效音色时为空串
 */
std::string loadActiveVoiceName(const std::string& sLibraryDir);

/**
 * @fn saveActiveVoiceName
 * @brief 写当前生效的音色名（空串 = 清掉，回退默认音色）
 * @param[in] sLibraryDir 音色库目录
 * @param[in] sName 名字
 * @return true 成功
 */
bool saveActiveVoiceName(const std::string& sLibraryDir, const std::string& sName);

/**
 * @fn migrateLegacyVoiceProfile
 * @brief 旧版单档案（<库目录>/voice_profile.json）迁移进音色库
 * @param[in] sLibraryDir 音色库目录
 * @param[in] sName 迁移后的名字
 * @return 迁移后的名字；无需迁移或失败时为空串
 * @details 旧版只有一个固定文件名的档案，升级后要保留用户已录的音色
 */
std::string migrateLegacyVoiceProfile(const std::string& sLibraryDir, const std::string& sName);

/**
 * @fn removeVoiceFromLibrary
 * @brief 从音色库删除一个音色（正在生效的话同时清掉生效指针）
 * @param[in] sLibraryDir 音色库目录
 * @param[in] sName 名字
 * @return true 删除成功或本来就没有
 */
bool removeVoiceFromLibrary(const std::string& sLibraryDir, const std::string& sName);

}  // namespace nawa
// [AI-END]
