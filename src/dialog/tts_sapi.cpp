/**
 * @file tts_sapi.cpp
 * @brief Windows SAPI 语音合成实现
 * @date 2026-12-13
 * @details 按标点分句、逐句异步朗读并在句间检查打断标志；
 *          语音名可选，留空走系统默认
 */
// [AI-BEGIN]
#include "nawa/dialog/itts.h"

#include <windows.h>
#include <sapi.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <cwctype>
#include <string>
#include <thread>
#include <vector>

#include "nawa/common/log.h"
#include "nawa/dialog/sentence_split.h"

namespace nawa {
namespace {

/**
 * @fn widen
 * @brief UTF-8 转 UTF-16
 * @param[in] sText UTF-8 文本
 * @return 宽字符串
 */
std::wstring widen(const std::string& sText) {
    std::wstring wsRet;
    int32_t s32Len = 0;

    if (false == sText.empty()) {
        s32Len = MultiByteToWideChar(CP_UTF8, 0, sText.c_str(), static_cast<int>(sText.size()),
                                     nullptr, 0);
        if (0 < s32Len) {
            wsRet.resize(static_cast<size_t>(s32Len));
            MultiByteToWideChar(CP_UTF8, 0, sText.c_str(), static_cast<int>(sText.size()),
                                wsRet.data(), s32Len);
        }
    }
    return wsRet;
}

/**
 * @fn isBlank
 * @brief 宽字符串是否全是空白
 * @param[in] wsText 宽字符串
 * @return true 全空白
 */
bool isBlank(const std::wstring& wsText) {
    bool bRet = true;

    for (wchar_t wcChar : wsText) {
        if (0 == std::iswspace(wcChar)) {
            bRet = false;
            break;
        }
    }
    return bRet;
}

/**
 * @class SapiTts
 * @brief ISpVoice 封装
 */
class SapiTts final : public ITts {
public:
    /**
     * @fn ~SapiTts
     * @brief 释放 COM 资源
     * @return 无
     */
    ~SapiTts() override {
        if (nullptr != m_pVoice) {
            m_pVoice->Release();
            m_pVoice = nullptr;
        }
        if (true == m_bComReady) {
            CoUninitialize();
        }
    }

    /**
     * @fn init
     * @brief 初始化 COM 与语音对象
     * @param[in] stCfg 配置
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool init(const TtsConfig& stCfg, std::string& sErr) override {
        bool bRet = false;
        HRESULT hRes = E_FAIL;

        do {
            if ("none" == stCfg.m_sEngine) {
                sErr = "tts disabled by config";
                break;
            }
            hRes = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            if (SUCCEEDED(hRes)) {
                m_bComReady = true;
            } else if (RPC_E_CHANGED_MODE != hRes) {
                sErr = "CoInitializeEx failed";
                break;
            }
            hRes = CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice,
                                    reinterpret_cast<void**>(&m_pVoice));
            if (FAILED(hRes) || nullptr == m_pVoice) {
                sErr = "CoCreateInstance(SpVoice) failed";
                break;
            }
            m_pVoice->SetRate(static_cast<long>(stCfg.m_s32Rate));
            m_pVoice->SetVolume(static_cast<USHORT>(stCfg.m_s32Volume));
            if (false == stCfg.m_sVoice.empty()) {
                // 语音名选择需要 ATL(SpFindBestToken)，M0 先用系统默认语音
                logMessage(LogLevel::NAWA_LOG_LEVEL_WARN,
                           "[tts] interaction.tts.voice is ignored in M0 (uses system default)");
            }
            bRet = true;
        } while (0);

        return bRet;
    }

    /**
     * @fn speak
     * @brief 分句异步朗读，句间检查打断标志
     * @param[in] sText UTF-8 文本
     * @return true 正常播完；false 失败或被打断
     */
    bool speak(const std::string& sText) override {
        bool bRet = false;
        std::vector<std::string> vecChunks;
        std::wstring wsChunk;
        HRESULT hRes = E_FAIL;
        SPVOICESTATUS stStatus;
        bool bChunkDone = false;
        bool bAborted = false;

        do {
            if (nullptr == m_pVoice || true == sText.empty()) {
                break;
            }
            vecChunks = splitSpeechSentences(sText);
            if (true == vecChunks.empty()) {
                break;
            }
            m_bStopRequested = false;
            m_bSpeaking = true;
            logMessage(LogLevel::NAWA_LOG_LEVEL_DEBUG, "[tts] speaking %zu sentence(s)",
                       vecChunks.size());
            for (const std::string& sChunk : vecChunks) {
                if (true == m_bStopRequested.load()) {
                    break;
                }
                wsChunk = widen(sChunk);
                if (true == wsChunk.empty() || true == isBlank(wsChunk)) {
                    continue;
                }
                // 异步启动 + 自行轮询：这样 stop() 才能及时打断（同步 Speak 无法中断）
                hRes = m_pVoice->Speak(wsChunk.c_str(), SPF_ASYNC | SPF_PURGEBEFORESPEAK, nullptr);
                if (FAILED(hRes)) {
                    logMessage(LogLevel::NAWA_LOG_LEVEL_WARN, "[tts] Speak failed: %ld",
                               static_cast<long>(hRes));
                    bAborted = true;
                    break;
                }
                bChunkDone = false;
                while (false == m_bStopRequested.load()) {
                    std::memset(&stStatus, 0, sizeof(stStatus));
                    if (FAILED(m_pVoice->GetStatus(&stStatus, nullptr))) {
                        break;
                    }
                    if (SPRS_DONE == stStatus.dwRunningState) {
                        bChunkDone = true;
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
                // GetStatus 失败时不再继续后面的句子
                if (false == bChunkDone && false == m_bStopRequested.load()) {
                    bAborted = true;
                    break;
                }
            }
            m_bSpeaking = false;
            if (true == m_bStopRequested.load()) {
                m_pVoice->Speak(nullptr, SPF_PURGEBEFORESPEAK, nullptr);
                logMessage(LogLevel::NAWA_LOG_LEVEL_INFO, "[tts] interrupted by user");
            } else if (false == bAborted) {
                bRet = true;
            }
        } while (0);

        return bRet;
    }

    /**
     * @fn stop
     * @brief 中断播报（可从任意线程调用）
     * @return 无
     */
    void stop() override {
        m_bStopRequested = true;
        return;
    }

    /**
     * @fn isSpeaking
     * @brief 是否正在播报
     * @return true 播报中
     */
    bool isSpeaking() const override { return m_bSpeaking.load(); }

private:
    ISpVoice* m_pVoice = nullptr;
    bool m_bComReady = false;
    std::atomic<bool> m_bStopRequested{false};
    std::atomic<bool> m_bSpeaking{false};
};

}  // namespace

/**
 * @fn createSapiTts
 * @brief 创建 SAPI 语音合成器
 * @return 实例
 */
std::unique_ptr<ITts> createSapiTts() {
    std::unique_ptr<ITts> upRet;

    upRet = std::make_unique<SapiTts>();
    return upRet;
}

}  // namespace nawa
// [AI-END]
