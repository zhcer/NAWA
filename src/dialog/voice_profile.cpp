/**
 * @file voice_profile.cpp
 * @brief 音色档案读写与配置叠加实现
 * @date 2026-12-18
 */
// [AI-BEGIN]
#include "nawa/dialog/voice_profile.h"

#include <filesystem>
#include <fstream>
#include <string>

#include "nlohmann/json.hpp"

namespace nawa {
namespace {

/**
 * @fn existsFile
 * @brief 文件是否存在（UTF-8 路径）
 * @param[in] sPath 路径
 * @return true 存在且是普通文件
 */
bool existsFile(const std::string& sPath) {
    std::error_code ecErr;

    return (false == sPath.empty()) &&
           (true == std::filesystem::is_regular_file(std::filesystem::u8path(sPath), ecErr));
}

}  // namespace

/**
 * @fn applyCloneVoiceConfig
 * @brief 把克隆音色叠加到 TTS 配置上
 * @param[inout] stTts 目标配置
 * @param[in] stProfile 音色档案
 * @return 无
 */
void applyCloneVoiceConfig(TtsConfig& stTts, const VoiceProfile& stProfile) {
    do {
        if (false == stProfile.m_bValid) {
            break;
        }
        stTts.m_sEngine = "sherpa";
        stTts.m_sFamily = "zipvoice";
        stTts.m_sModelDir = stProfile.m_sModelDir;
        stTts.m_sReferenceAudio = stProfile.m_sReferenceAudio;
        stTts.m_sReferenceText = stProfile.m_sReferenceText;
        // 上一族的模型路径必须清掉，否则 sherpa 仍按旧字段建图
        stTts.m_sModel.clear();
        stTts.m_sVoices.clear();
        stTts.m_sTokens.clear();
        stTts.m_sLexicon.clear();
        stTts.m_sVocoder.clear();
        stTts.m_sEncoder.clear();
        stTts.m_sDecoder.clear();
        stTts.m_sRuleFsts.clear();
        stTts.m_s32Sid = 0;
    } while (0);

    return;
}

/**
 * @fn voiceProfilePath
 * @brief 档案文件路径
 * @param[in] sProfileDir 档案目录
 * @return 路径
 */
std::string voiceProfilePath(const std::string& sProfileDir) {
    std::string sRet;

    if (false == sProfileDir.empty()) {
        sRet = (std::filesystem::u8path(sProfileDir) / "voice_profile.json").u8string();
    }
    return sRet;
}

/**
 * @fn loadVoiceProfile
 * @brief 读取档案
 * @param[in] sPath 档案路径
 * @return 档案
 */
VoiceProfile loadVoiceProfile(const std::string& sPath) {
    VoiceProfile stRet;
    std::ifstream ifsFile;
    std::string sText;
    nlohmann::json jDoc;

    do {
        if (false == existsFile(sPath)) {
            break;
        }
        ifsFile.open(std::filesystem::u8path(sPath), std::ios::binary);
        if (false == ifsFile.is_open()) {
            break;
        }
        sText.assign(std::istreambuf_iterator<char>(ifsFile), std::istreambuf_iterator<char>());
        jDoc = nlohmann::json::parse(sText, nullptr, false);
        if (true == jDoc.is_discarded() || false == jDoc.is_object()) {
            break;
        }
        stRet.m_sReferenceAudio = jDoc.value("reference_audio", std::string());
        stRet.m_sReferenceText = jDoc.value("reference_text", std::string());
        stRet.m_sModelDir = jDoc.value("model_dir", std::string());
        stRet.m_s64CreatedMs = jDoc.value("created_ms", static_cast<int64_t>(0));
        // 档案目录被整体挪过位置（或写的是旧绝对路径）时，按「档案目录 + 文件名」兜底
        if (false == existsFile(stRet.m_sReferenceAudio) &&
            false == stRet.m_sReferenceAudio.empty()) {
            std::string sSibling = (std::filesystem::u8path(sPath).parent_path() /
                                    std::filesystem::u8path(stRet.m_sReferenceAudio).filename())
                                       .u8string();

            if (true == existsFile(sSibling)) {
                stRet.m_sReferenceAudio = sSibling;
            }
        }
        // 参考音被删了就没法克隆，此时按无档案处理，避免每次播报都失败
        stRet.m_bValid = (false == stRet.m_sReferenceText.empty()) &&
                         (true == existsFile(stRet.m_sReferenceAudio));
    } while (0);

    return stRet;
}

/**
 * @fn saveVoiceProfile
 * @brief 写档案
 * @param[in] sPath 档案路径
 * @param[in] stProfile 档案
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool saveVoiceProfile(const std::string& sPath, const VoiceProfile& stProfile,
                      std::string& sErr) {
    bool bRet = false;
    std::ofstream ofsFile;
    nlohmann::json jDoc;
    std::error_code ecErr;

    do {
        if (true == sPath.empty()) {
            sErr = "voice profile path is empty";
            break;
        }
        std::filesystem::create_directories(
            std::filesystem::u8path(sPath).parent_path(), ecErr);
        ofsFile.open(std::filesystem::u8path(sPath), std::ios::binary | std::ios::trunc);
        if (false == ofsFile.is_open()) {
            sErr = "create voice profile failed: " + sPath;
            break;
        }
        jDoc["reference_audio"] = stProfile.m_sReferenceAudio;
        jDoc["reference_text"] = stProfile.m_sReferenceText;
        jDoc["model_dir"] = stProfile.m_sModelDir;
        jDoc["created_ms"] = stProfile.m_s64CreatedMs;
        ofsFile << jDoc.dump(2);
        bRet = true;
    } while (0);

    return bRet;
}

}  // namespace nawa
// [AI-END]
