/**
 * @file voice_profile.cpp
 * @brief 音色档案读写与配置叠加实现
 * @date 2026-12-18
 */
// [AI-BEGIN]
#include "nawa/dialog/voice_profile.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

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

/**
 * @fn sanitizeVoiceName
 * @brief 规整音色名字
 * @param[in] sName 原始名字
 * @return 名字
 */
std::string sanitizeVoiceName(const std::string& sName) {
    std::string sRet;
    size_t szCount = 0;
    size_t szBegin = 0;
    size_t szEnd = sName.size();
    size_t szI = 0;

    while (szBegin < szEnd && (' ' == sName[szBegin] || '\t' == sName[szBegin])) {
        ++szBegin;
    }
    while (szEnd > szBegin && (' ' == sName[szEnd - 1] || '\t' == sName[szEnd - 1])) {
        --szEnd;
    }
    szI = szBegin;
    while (szI < szEnd) {
        unsigned char u8Ch = static_cast<unsigned char>(sName[szI]);
        size_t szLen = 1;

        // 中文按码点计数与保留，不能按字节截断
        if (0x80 <= u8Ch) {
            if ((u8Ch & 0xF0) == 0xF0) {
                szLen = 4;
            } else if ((u8Ch & 0xE0) == 0xE0) {
                szLen = 3;
            } else if ((u8Ch & 0xC0) == 0xC0) {
                szLen = 2;
            }
        }
        if (szCount >= 24) {
            break;
        }
        if (szI + szLen > sName.size()) {
            break;
        }
        if (0x80 <= u8Ch) {
            sRet.append(sName, szI, szLen);
        } else if (('0' <= u8Ch && '9' >= u8Ch) || ('a' <= u8Ch && 'z' >= u8Ch) ||
                   ('A' <= u8Ch && 'Z' >= u8Ch) || '-' == u8Ch || '_' == u8Ch) {
            sRet.push_back(static_cast<char>(u8Ch));
        } else if (' ' == u8Ch || '\t' == u8Ch) {
            sRet.push_back('_');
        }
        szI += szLen;
        ++szCount;
    }
    // "." / ".." 之类不能做目录名
    if (true == sRet.empty() || "." == sRet || ".." == sRet) {
        sRet.clear();
    }
    return sRet;
}

/**
 * @fn makeAutoVoiceName
 * @brief 自动生成名字
 * @return 名字
 */
std::string makeAutoVoiceName() {
    const std::time_t ttNow = std::time(nullptr);
    std::tm stTm = {};
    char aBuf[32] = {};

    localtime_s(&stTm, &ttNow);
    std::snprintf(aBuf, sizeof(aBuf), "voice_%02d%02d_%02d%02d%02d", stTm.tm_mon + 1, stTm.tm_mday,
                  stTm.tm_hour, stTm.tm_min, stTm.tm_sec);
    return std::string(aBuf);
}

/**
 * @fn voiceDirOf
 * @brief 库中某个音色的目录
 * @param[in] sLibraryDir 音色库目录
 * @param[in] sName 名字
 * @return 目录路径
 */
std::string voiceDirOf(const std::string& sLibraryDir, const std::string& sName) {
    std::string sRet;
    std::string sClean = sanitizeVoiceName(sName);

    if (false == sLibraryDir.empty() && false == sClean.empty()) {
        sRet = (std::filesystem::u8path(sLibraryDir) / sClean).u8string();
    }
    return sRet;
}

/**
 * @fn listVoiceLibrary
 * @brief 列出音色库里的所有音色
 * @param[in] sLibraryDir 音色库目录
 * @return 档案列表
 */
std::vector<VoiceEntry> listVoiceLibrary(const std::string& sLibraryDir) {
    std::vector<VoiceEntry> vecRet;
    std::error_code ecErr;
    std::string sActive;
    std::filesystem::path pathLib;

    do {
        if (true == sLibraryDir.empty()) {
            break;
        }
        pathLib = std::filesystem::u8path(sLibraryDir);
        if (false == std::filesystem::is_directory(pathLib, ecErr)) {
            break;
        }
        sActive = loadActiveVoiceName(sLibraryDir);
        for (const std::filesystem::directory_entry& stItem :
             std::filesystem::directory_iterator(pathLib, ecErr)) {
            VoiceProfile stProfile;
            VoiceEntry stEntry;

            if (false == stItem.is_directory(ecErr)) {
                continue;
            }
            stEntry.m_sName = stItem.path().filename().u8string();
            stProfile = loadVoiceProfile(
                voiceProfilePath((pathLib / stItem.path().filename()).u8string()));
            if (false == stProfile.m_bValid) {
                continue;
            }
            stEntry.m_sReferenceText = stProfile.m_sReferenceText;
            stEntry.m_s64CreatedMs = stProfile.m_s64CreatedMs;
            stEntry.m_bActive = (stEntry.m_sName == sActive);
            vecRet.push_back(stEntry);
        }
        std::sort(vecRet.begin(), vecRet.end(), [](const VoiceEntry& stA, const VoiceEntry& stB) {
            if (stA.m_s64CreatedMs != stB.m_s64CreatedMs) {
                return stA.m_s64CreatedMs > stB.m_s64CreatedMs;
            }
            return stA.m_sName < stB.m_sName;
        });
    } while (0);

    return vecRet;
}

/**
 * @fn loadActiveVoiceName
 * @brief 读当前生效的音色名
 * @param[in] sLibraryDir 音色库目录
 * @return 名字
 */
std::string loadActiveVoiceName(const std::string& sLibraryDir) {
    std::string sRet;
    std::string sPath;
    std::ifstream ifsFile;
    std::string sText;
    nlohmann::json jDoc;

    do {
        if (true == sLibraryDir.empty()) {
            break;
        }
        sPath = (std::filesystem::u8path(sLibraryDir) / "index.json").u8string();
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
        sRet = jDoc.value("active", std::string());
    } while (0);

    return sRet;
}

/**
 * @fn saveActiveVoiceName
 * @brief 写当前生效的音色名
 * @param[in] sLibraryDir 音色库目录
 * @param[in] sName 名字（空 = 清掉）
 * @return true 成功
 */
bool saveActiveVoiceName(const std::string& sLibraryDir, const std::string& sName) {
    bool bRet = false;
    std::ofstream ofsFile;
    nlohmann::json jDoc;
    std::error_code ecErr;

    do {
        if (true == sLibraryDir.empty()) {
            break;
        }
        std::filesystem::create_directories(std::filesystem::u8path(sLibraryDir), ecErr);
        ofsFile.open(std::filesystem::u8path((std::filesystem::u8path(sLibraryDir) / "index.json")
                                                 .u8string()),
                     std::ios::binary | std::ios::trunc);
        if (false == ofsFile.is_open()) {
            break;
        }
        jDoc["active"] = sName;
        ofsFile << jDoc.dump(2);
        bRet = true;
    } while (0);

    return bRet;
}

/**
 * @fn migrateLegacyVoiceProfile
 * @brief 旧版单档案迁移进音色库
 * @param[in] sLibraryDir 音色库目录
 * @param[in] sName 迁移后的名字
 * @return 迁移后的名字；无需迁移/失败为空串
 */
std::string migrateLegacyVoiceProfile(const std::string& sLibraryDir, const std::string& sName) {
    std::string sRet;
    std::string sLegacy = voiceProfilePath(sLibraryDir);
    std::string sNameClean = sanitizeVoiceName(sName);
    std::string sDir;
    std::error_code ecErr;

    do {
        if (true == sLibraryDir.empty() || false == existsFile(sLegacy)) {
            break;
        }
        if (true == sNameClean.empty()) {
            sNameClean = makeAutoVoiceName();
        }
        sDir = voiceDirOf(sLibraryDir, sNameClean);
        if (true == sDir.empty()) {
            break;
        }
        if (true == std::filesystem::is_directory(std::filesystem::u8path(sDir), ecErr)) {
            break;  // 目标已存在，不覆盖
        }
        std::filesystem::create_directories(std::filesystem::u8path(sDir), ecErr);
        // 参考音与 .bak 跟着档案一起挪，文件名不变（loadVoiceProfile 有「档案目录 + 文件名」兜底）
        for (const char* pName : {"voice_profile.json", "voice_reference.wav",
                                  "voice_reference.wav.bak"}) {
            std::filesystem::path pathSrc = std::filesystem::u8path(sLibraryDir) / pName;

            if (false == existsFile(pathSrc.u8string())) {
                continue;
            }
            std::filesystem::rename(pathSrc, std::filesystem::u8path(sDir) / pName, ecErr);
        }
        saveActiveVoiceName(sLibraryDir, sNameClean);
        sRet = sNameClean;
    } while (0);

    return sRet;
}

/**
 * @fn removeVoiceFromLibrary
 * @brief 删除库中某个音色
 * @param[in] sLibraryDir 音色库目录
 * @param[in] sName 名字
 * @return true 删除成功或本来就没有
 */
bool removeVoiceFromLibrary(const std::string& sLibraryDir, const std::string& sName) {
    bool bRet = true;
    std::string sDir = voiceDirOf(sLibraryDir, sName);
    std::error_code ecErr;

    do {
        if (true == sDir.empty()) {
            break;
        }
        if (true == std::filesystem::exists(std::filesystem::u8path(sDir), ecErr)) {
            std::filesystem::remove_all(std::filesystem::u8path(sDir), ecErr);
            bRet = (0 == ecErr.value());
        }
        if (loadActiveVoiceName(sLibraryDir) == sanitizeVoiceName(sName)) {
            saveActiveVoiceName(sLibraryDir, std::string());
        }
    } while (0);

    return bRet;
}

}  // namespace nawa
// [AI-END]
