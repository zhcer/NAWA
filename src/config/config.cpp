/**
 * @file config.cpp
 * @brief 配置加载、环境变量覆盖、校验与序列化实现
 * @date 2026-12-06
 */
// [AI-BEGIN]
#include "nawa/config/config.h"

#include <cstdlib>
#include <fstream>
#include <filesystem>
#include <sstream>

#include "nlohmann/json.hpp"

namespace nawa {
namespace {

using Json = nlohmann::json;

/**
 * @fn readValue
 * @brief 从 JSON 节点读取指定键的值，缺失或类型不符时保持默认值
 * @param[in] jNode JSON 节点
 * @param[in] pKey 键名
 * @param[out] tDst 目标变量
 * @return 无
 */
template <typename T>
void readValue(const Json& jNode, const char* pKey, T& tDst) {
    Json::const_iterator itNode = jNode.find(pKey);

    if (itNode != jNode.end() && false == itNode->is_null()) {
        try {
            tDst = itNode->get<T>();
        } catch (...) {
            // 类型不符时保留默认值
        }
    }
    return;
}

/**
 * @fn parseSource
 * @brief 解析数据源配置
 * @param[in] jNode JSON 节点
 * @param[out] stCfg 数据源配置
 * @return 无
 */
void parseSource(const Json& jNode, SourceConfig& stCfg) {
    Json jAudio;

    readValue(jNode, "type", stCfg.m_sType);
    readValue(jNode, "index", stCfg.m_s32Index);
    readValue(jNode, "uri", stCfg.m_sUri);
    readValue(jNode, "width", stCfg.m_s32Width);
    readValue(jNode, "height", stCfg.m_s32Height);
    readValue(jNode, "fps", stCfg.m_s32Fps);
    if (jNode.contains("audio")) {
        jAudio = jNode["audio"];
        readValue(jAudio, "enabled", stCfg.m_stAudio.m_bEnabled);
    }
    return;
}

/**
 * @fn parsePreprocess
 * @brief 解析预处理配置
 * @param[in] jNode JSON 节点
 * @param[out] stCfg 预处理配置
 * @return 无
 */
void parsePreprocess(const Json& jNode, PreprocessConfig& stCfg) {
    readValue(jNode, "input_width", stCfg.m_s32InputWidth);
    readValue(jNode, "input_height", stCfg.m_s32InputHeight);
    readValue(jNode, "pad_value", stCfg.m_s32PadValue);
    return;
}

/**
 * @fn parseScheduler
 * @brief 解析调度配置
 * @param[in] jNode JSON 节点
 * @param[out] stCfg 调度配置
 * @return 无
 */
void parseScheduler(const Json& jNode, SchedulerConfig& stCfg) {
    readValue(jNode, "cpu_threads", stCfg.m_s32CpuThreads);
    readValue(jNode, "queue_capacity", stCfg.m_s32QueueCapacity);
    readValue(jNode, "drop_policy", stCfg.m_sDropPolicy);
    return;
}

/**
 * @fn parseStage
 * @brief 解析单个阶段配置
 * @param[in] jNode JSON 节点
 * @param[out] stCfg 阶段配置
 * @return 无
 */
void parseStage(const Json& jNode, StageConfig& stCfg) {
    readValue(jNode, "id", stCfg.m_sId);
    readValue(jNode, "type", stCfg.m_sType);
    readValue(jNode, "model", stCfg.m_sModel);
    readValue(jNode, "backend", stCfg.m_sBackend);
    readValue(jNode, "device", stCfg.m_sDevice);
    readValue(jNode, "conf", stCfg.m_f32Conf);
    readValue(jNode, "iou", stCfg.m_f32Iou);
    readValue(jNode, "max_det", stCfg.m_s32MaxDet);
    readValue(jNode, "every_n_frames", stCfg.m_s32EveryNFrames);
    if (jNode.contains("inputs")) {
        stCfg.m_vecInputs.clear();
        for (const auto& jItem : jNode["inputs"]) {
            stCfg.m_vecInputs.push_back(jItem.get<std::string>());
        }
    }
    return;
}

/**
 * @fn parseHttp
 * @brief 解析 HTTP 上报配置
 * @param[in] jNode JSON 节点
 * @param[out] stCfg HTTP 上报配置
 * @return 无
 */
void parseHttp(const Json& jNode, HttpReportConfig& stCfg) {
    readValue(jNode, "url", stCfg.m_sUrl);
    readValue(jNode, "batch_max", stCfg.m_s32BatchMax);
    readValue(jNode, "flush_interval_ms", stCfg.m_s32FlushIntervalMs);
    readValue(jNode, "connect_timeout_ms", stCfg.m_s32ConnectTimeoutMs);
    readValue(jNode, "total_timeout_ms", stCfg.m_s32TotalTimeoutMs);
    readValue(jNode, "max_retries", stCfg.m_s32MaxRetries);
    readValue(jNode, "retry_backoff_ms", stCfg.m_s32RetryBackoffMs);
    readValue(jNode, "queue_capacity", stCfg.m_s32QueueCapacity);
    readValue(jNode, "drop_policy", stCfg.m_sDropPolicy);
    readValue(jNode, "auth_bearer", stCfg.m_sAuthBearer);
    readValue(jNode, "fallback_file", stCfg.m_sFallbackFile);
    return;
}

/**
 * @fn parsePreview
 * @brief 解析预览/推流配置
 * @param[in] jNode JSON 节点
 * @param[out] stCfg 预览配置
 * @return 无
 */
void parsePreview(const Json& jNode, PreviewConfig& stCfg) {
    readValue(jNode, "enabled", stCfg.m_bEnabled);
    readValue(jNode, "width", stCfg.m_s32Width);
    readValue(jNode, "height", stCfg.m_s32Height);
    readValue(jNode, "fps", stCfg.m_s32Fps);
    readValue(jNode, "overlay", stCfg.m_bOverlay);
    readValue(jNode, "jpeg_quality", stCfg.m_s32JpegQuality);
    readValue(jNode, "http_port", stCfg.m_s32HttpPort);
    readValue(jNode, "rtp_enabled", stCfg.m_bRtpEnabled);
    readValue(jNode, "rtp_host", stCfg.m_sRtpHost);
    readValue(jNode, "rtp_port", stCfg.m_s32RtpPort);
    readValue(jNode, "rtp_sdp_file", stCfg.m_sRtpSdpFile);
    readValue(jNode, "rtp_bitrate_kbps", stCfg.m_s32RtpBitrateKbps);
    readValue(jNode, "rtp_gop_frames", stCfg.m_s32RtpGopFrames);
    readValue(jNode, "webrtc_enabled", stCfg.m_bWebRtcEnabled);
    readValue(jNode, "webrtc_port", stCfg.m_s32WebRtcPort);
    readValue(jNode, "webrtc_stun", stCfg.m_sStun);
    readValue(jNode, "webrtc_bitrate_kbps", stCfg.m_s32WebRtcBitrateKbps);
    return;
}

/**
 * @fn parseLlm
 * @brief 解析 LLM 配置
 * @param[in] jNode JSON 节点
 * @param[out] stCfg LLM 配置
 * @return 无
 */
void parseLlm(const Json& jNode, LlmConfig& stCfg) {
    readValue(jNode, "base_url", stCfg.m_sBaseUrl);
    readValue(jNode, "model", stCfg.m_sModel);
    readValue(jNode, "api_key", stCfg.m_sApiKey);
    readValue(jNode, "api_key_env", stCfg.m_sApiKeyEnv);
    readValue(jNode, "proxy", stCfg.m_sProxy);
    readValue(jNode, "connect_timeout_ms", stCfg.m_s32ConnectTimeoutMs);
    readValue(jNode, "total_timeout_ms", stCfg.m_s32TotalTimeoutMs);
    readValue(jNode, "temperature", stCfg.m_f32Temperature);
    readValue(jNode, "max_tokens", stCfg.m_s32MaxTokens);
    readValue(jNode, "response_format", stCfg.m_sResponseFormat);
    readValue(jNode, "history_turns", stCfg.m_s32HistoryTurns);
    return;
}

/**
 * @fn parseInteraction
 * @brief 解析交互层配置（音视频链路、对话策略全部收敛于此）
 * @param[in] jNode JSON 节点
 * @param[out] stCfg 交互配置
 * @return 无
 */
void parseInteraction(const Json& jNode, InteractionConfig& stCfg) {
    if (jNode.contains("workspace") && jNode["workspace"].is_object()) {
        readValue(jNode["workspace"], "enabled", stCfg.m_stWorkspace.m_bEnabled);
        readValue(jNode["workspace"], "directory", stCfg.m_stWorkspace.m_sDirectory);
        readValue(jNode["workspace"], "project_directory", stCfg.m_stWorkspace.m_sProjectDirectory);
        readValue(jNode["workspace"], "git_executable", stCfg.m_stWorkspace.m_sGitExecutable);
        readValue(jNode["workspace"], "max_steps", stCfg.m_stWorkspace.m_s32MaxSteps);
        readValue(jNode["workspace"], "adapter_directory", stCfg.m_stWorkspace.m_sAdapterDirectory);
        readValue(jNode["workspace"], "schedule_enabled", stCfg.m_stWorkspace.m_bScheduleEnabled);
        readValue(jNode["workspace"], "plugins", stCfg.m_stWorkspace.m_vecPlugins);
        readValue(jNode["workspace"], "applications", stCfg.m_stWorkspace.m_vecApplications);
        readValue(jNode["workspace"], "desktop_enabled", stCfg.m_stWorkspace.m_bDesktopEnabled);
        readValue(jNode["workspace"], "vision_enabled", stCfg.m_stWorkspace.m_bVisionEnabled);
    }
    if (jNode.contains("memory") && jNode["memory"].is_object()) {
        const Json& jMemory = jNode["memory"];
        readValue(jMemory, "enabled", stCfg.m_stMemory.m_bEnabled);
        readValue(jMemory, "auto_learn", stCfg.m_stMemory.m_bAutoLearn);
        readValue(jMemory, "cloud_context", stCfg.m_stMemory.m_bCloudContext);
        readValue(jMemory, "database_path", stCfg.m_stMemory.m_sPath);
        readValue(jMemory, "recall_limit", stCfg.m_stMemory.m_s32RecallLimit);
    }
    Json jEmpty = Json::object();

    readValue(jNode, "enabled", stCfg.m_bEnabled);
    if (jNode.contains("llm")) {
        parseLlm(jNode["llm"], stCfg.m_stLlm);
    }
    if (jNode.contains("audio")) {
        readValue(jNode["audio"], "enabled", stCfg.m_stAudio.m_bEnabled);
        readValue(jNode["audio"], "device_index", stCfg.m_stAudio.m_s32DeviceIndex);
        readValue(jNode["audio"], "sample_rate", stCfg.m_stAudio.m_s32SampleRate);
        readValue(jNode["audio"], "channels", stCfg.m_stAudio.m_s32Channels);
    }
    if (jNode.contains("vad")) {
        readValue(jNode["vad"], "model", stCfg.m_stVad.m_sModel);
        readValue(jNode["vad"], "threshold", stCfg.m_stVad.m_f32Threshold);
        readValue(jNode["vad"], "min_silence_ms", stCfg.m_stVad.m_s32MinSilenceMs);
        readValue(jNode["vad"], "min_speech_ms", stCfg.m_stVad.m_s32MinSpeechMs);
        readValue(jNode["vad"], "max_segment_ms", stCfg.m_stVad.m_s32MaxSegmentMs);
    }
    if (jNode.contains("asr")) {
        readValue(jNode["asr"], "wake_vad_threshold", stCfg.m_stAsr.m_f32WakeVadThreshold);
        readValue(jNode["asr"], "wake_min_speech_ms", stCfg.m_stAsr.m_s32WakeMinSpeechMs);
        readValue(jNode["asr"], "kws_threshold", stCfg.m_stAsr.m_f32KwsThreshold);
        readValue(jNode["asr"], "kws_retry_speed", stCfg.m_stAsr.m_f32KwsRetrySpeed);
        readValue(jNode["asr"], "keywords", stCfg.m_stAsr.m_sKeywords);
        readValue(jNode["asr"], "gaze_wake", stCfg.m_stAsr.m_bGazeWake);
        readValue(jNode["asr"], "proactive_return", stCfg.m_stAsr.m_bProactive);
        readValue(jNode["asr"], "strict_wake", stCfg.m_stAsr.m_bWake);
        readValue(jNode["asr"], "adaptive_vision", stCfg.m_stAsr.m_bAdaptive);
        readValue(jNode["asr"], "echo_cancel", stCfg.m_stAsr.m_bEcho);
        readValue(jNode["asr"], "kws_dir", stCfg.m_stAsr.m_sKwsDir);
        readValue(jNode["asr"], "speaker_model", stCfg.m_stAsr.m_sSpeakerModel);
        readValue(jNode["asr"], "speaker_reference", stCfg.m_stAsr.m_sSpeakerReference);
        readValue(jNode["asr"], "speaker_threshold", stCfg.m_stAsr.m_f32SpeakerThreshold);
        readValue(jNode["asr"], "enabled", stCfg.m_stAsr.m_bEnabled);
        readValue(jNode["asr"], "model", stCfg.m_stAsr.m_sModel);
        readValue(jNode["asr"], "tokens", stCfg.m_stAsr.m_sTokens);
        readValue(jNode["asr"], "backend", stCfg.m_stAsr.m_sBackend);
        readValue(jNode["asr"], "secondary_model", stCfg.m_stAsr.m_sSecondaryModel);
        readValue(jNode["asr"], "secondary_tokens", stCfg.m_stAsr.m_sSecondaryTokens);
        readValue(jNode["asr"], "vocabulary", stCfg.m_stAsr.m_vecVocabulary);
        readValue(jNode["asr"], "capture_sample", stCfg.m_stAsr.m_bCaptureSample);
        readValue(jNode["asr"], "wake_tail_ms", stCfg.m_stAsr.m_s32WakeTailMs);
        readValue(jNode["asr"], "voice_prompt", stCfg.m_stAsr.m_sVoicePrompt);
        readValue(jNode["asr"], "language", stCfg.m_stAsr.m_sLanguage);
        readValue(jNode["asr"], "use_itn", stCfg.m_stAsr.m_bUseItn);
        readValue(jNode["asr"], "threads", stCfg.m_stAsr.m_s32Threads);
        readValue(jNode["asr"], "provider", stCfg.m_stAsr.m_sProvider);
    }
    if (jNode.contains("face")) {
        readValue(jNode["face"], "face_model", stCfg.m_stFace.m_sFaceModel);
        readValue(jNode["face"], "input_size", stCfg.m_stFace.m_s32InputSize);
        readValue(jNode["face"], "face_conf", stCfg.m_stFace.m_f32FaceConf);
        readValue(jNode["face"], "nms_threshold", stCfg.m_stFace.m_f32NmsThreshold);
        readValue(jNode["face"], "top_k", stCfg.m_stFace.m_s32TopK);
        readValue(jNode["face"], "emotion_model", stCfg.m_stFace.m_sEmotionModel);
        readValue(jNode["face"], "every_n_frames", stCfg.m_stFace.m_s32EveryNFrames);
    }
    if (jNode.contains("tts")) {
        readValue(jNode["tts"], "engine", stCfg.m_stTts.m_sEngine);
        readValue(jNode["tts"], "voice", stCfg.m_stTts.m_sVoice);
        readValue(jNode["tts"], "rate", stCfg.m_stTts.m_s32Rate);
        readValue(jNode["tts"], "volume", stCfg.m_stTts.m_s32Volume);
        readValue(jNode["tts"], "family", stCfg.m_stTts.m_sFamily);
        readValue(jNode["tts"], "model_dir", stCfg.m_stTts.m_sModelDir);
        readValue(jNode["tts"], "model", stCfg.m_stTts.m_sModel);
        readValue(jNode["tts"], "voices", stCfg.m_stTts.m_sVoices);
        readValue(jNode["tts"], "tokens", stCfg.m_stTts.m_sTokens);
        readValue(jNode["tts"], "lexicon", stCfg.m_stTts.m_sLexicon);
        readValue(jNode["tts"], "vocoder", stCfg.m_stTts.m_sVocoder);
        readValue(jNode["tts"], "encoder", stCfg.m_stTts.m_sEncoder);
        readValue(jNode["tts"], "decoder", stCfg.m_stTts.m_sDecoder);
        readValue(jNode["tts"], "rule_fsts", stCfg.m_stTts.m_sRuleFsts);
        readValue(jNode["tts"], "provider", stCfg.m_stTts.m_sProvider);
        readValue(jNode["tts"], "num_threads", stCfg.m_stTts.m_s32NumThreads);
        readValue(jNode["tts"], "sid", stCfg.m_stTts.m_s32Sid);
        readValue(jNode["tts"], "speed", stCfg.m_stTts.m_f32Speed);
        readValue(jNode["tts"], "silence_scale", stCfg.m_stTts.m_f32SilenceScale);
        readValue(jNode["tts"], "reference_audio", stCfg.m_stTts.m_sReferenceAudio);
        readValue(jNode["tts"], "reference_text", stCfg.m_stTts.m_sReferenceText);
    }
    if (jNode.contains("dialog")) {
        readValue(jNode["dialog"], "prompt_file", stCfg.m_stDialog.m_sPromptFile);
        readValue(jNode["dialog"], "conversation", stCfg.m_stDialog.m_sConversation);
        readValue(jNode["dialog"], "memory_contract", stCfg.m_stDialog.m_sMemoryContract);
        readValue(jNode["dialog"], "persona", stCfg.m_stDialog.m_sPersona);
        readValue(jNode["dialog"], "persona_append", stCfg.m_stDialog.m_sPersonaAppend);
        readValue(jNode["dialog"], "intent_contract", stCfg.m_stDialog.m_sIntentContract);
        readValue(jNode["dialog"], "tools_hint", stCfg.m_stDialog.m_sToolsHint);
        readValue(jNode["dialog"], "state_budget_tokens", stCfg.m_stDialog.m_s32StateBudgetTokens);
        readValue(jNode["dialog"], "max_plan_steps", stCfg.m_stDialog.m_s32MaxPlanSteps);
        readValue(jNode["dialog"], "min_confidence", stCfg.m_stDialog.m_f32MinConfidence);
        readValue(jNode["dialog"], "reply_max_chars", stCfg.m_stDialog.m_s32ReplyMaxChars);
    }
    if (jNode.contains("voice_clone")) {
        const Json& jClone = jNode["voice_clone"];

        readValue(jClone, "enabled", stCfg.m_stVoiceClone.m_bEnabled);
        readValue(jClone, "model_dir", stCfg.m_stVoiceClone.m_sModelDir);
        readValue(jClone, "profile_dir", stCfg.m_stVoiceClone.m_sProfileDir);
        readValue(jClone, "default_profile_dir", stCfg.m_stVoiceClone.m_sDefaultProfileDir);
        readValue(jClone, "legacy_voice_name", stCfg.m_stVoiceClone.m_sLegacyVoiceName);
        readValue(jClone, "record_seconds", stCfg.m_stVoiceClone.m_s32RecordSeconds);
        readValue(jClone, "max_reference_seconds", stCfg.m_stVoiceClone.m_f32MaxRefSeconds);
        readValue(jClone, "prompt_text", stCfg.m_stVoiceClone.m_sPromptText);
        readValue(jClone, "startup", stCfg.m_stVoiceClone.m_sStartupVoice);
    }
    if (jNode.contains("audio_processing") && true == jNode["audio_processing"].is_object()) {
        const Json& jProc = jNode["audio_processing"];
        AudioProcessingConfig& stProc = stCfg.m_stAudioProcessing;

        stProc.m_bConfigured = true;
        readValue(jProc, "backend", stProc.m_sBackend);
        readValue(jProc, "reference", stProc.m_sReference);
        readValue(jProc, "system_loopback", stProc.m_bSystemLoopback);
        readValue(jProc, "noise_suppression", stProc.m_bNoiseSuppression);
        readValue(jProc, "agc2", stProc.m_bAgc2);
        readValue(jProc, "frame_ms", stProc.m_s32FrameMs);
        readValue(jProc, "queue_ms", stProc.m_s32QueueMs);
        readValue(jProc, "reference_history_ms", stProc.m_s32ReferenceHistoryMs);
        readValue(jProc, "preroll_ms", stProc.m_s32PrerollMs);
        if (jProc.contains("barge_in") && true == jProc["barge_in"].is_object()) {
            const Json& jBarge = jProc["barge_in"];

            readValue(jBarge, "enabled", stProc.m_stBargeIn.m_bEnabled);
            readValue(jBarge, "candidate_ms", stProc.m_stBargeIn.m_s32CandidateMs);
            readValue(jBarge, "duck_db", stProc.m_stBargeIn.m_s32DuckDb);
            readValue(jBarge, "confirm_timeout_ms", stProc.m_stBargeIn.m_s32ConfirmTimeoutMs);
            readValue(jBarge, "restore_ms", stProc.m_stBargeIn.m_s32RestoreMs);
        }
        if (jProc.contains("diagnostics") && true == jProc["diagnostics"].is_object()) {
            const Json& jDiag = jProc["diagnostics"];

            readValue(jDiag, "waveform_seconds", stProc.m_stDiagnostics.m_s32WaveformSeconds);
            readValue(jDiag, "recording_enabled", stProc.m_stDiagnostics.m_bRecordingEnabled);
            readValue(jDiag, "max_record_seconds", stProc.m_stDiagnostics.m_s32MaxRecordSeconds);
        }
    }
    if (jNode.contains("attention")) {
        const Json& jAtt = jNode["attention"];

        readValue(jAtt, "enabled", stCfg.m_stAttention.m_bEnabled);
        readValue(jAtt, "threshold", stCfg.m_stAttention.m_f32Threshold);
        readValue(jAtt, "exit_threshold", stCfg.m_stAttention.m_f32ExitThreshold);
        readValue(jAtt, "cooldown_ms", stCfg.m_stAttention.m_s32CooldownMs);
        readValue(jAtt, "conversation_window_ms", stCfg.m_stAttention.m_s32ConversationWindowMs);
        readValue(jAtt, "vad_ms_full", stCfg.m_stAttention.m_f32VadMsFull);
        if (jAtt.contains("weights")) {
            const Json& jW = jAtt["weights"];

            readValue(jW, "vad", stCfg.m_stAttention.m_f32VadWeight);
            readValue(jW, "name", stCfg.m_stAttention.m_f32NameWeight);
            readValue(jW, "face", stCfg.m_stAttention.m_f32FaceWeight);
            readValue(jW, "emotion_jump", stCfg.m_stAttention.m_f32EmotionJumpWeight);
            readValue(jW, "conversation", stCfg.m_stAttention.m_f32ConversationWeight);
            readValue(jW, "self_tts", stCfg.m_stAttention.m_f32SelfTtsWeight);
        }
        if (jAtt.contains("wake_names") && true == jAtt["wake_names"].is_array()) {
            stCfg.m_stAttention.m_vecWakeNames.clear();
            for (const auto& jName : jAtt["wake_names"]) {
                if (true == jName.is_string()) {
                    stCfg.m_stAttention.m_vecWakeNames.push_back(jName.get<std::string>());
                }
            }
        }
    }
    return;
}

/**
 * @fn interactionToJson
 * @brief 序列化交互层配置（密钥只输出长度，避免落日志）
 * @param[in] stCfg 交互配置
 * @return JSON 节点
 */
Json interactionToJson(const InteractionConfig& stCfg) {
    Json jRet;

    jRet["enabled"] = stCfg.m_bEnabled;
    jRet["llm"] = {{"base_url", stCfg.m_stLlm.m_sBaseUrl},
                   {"model", stCfg.m_stLlm.m_sModel},
                   {"api_key_len", stCfg.m_stLlm.m_sApiKey.size()},
                   {"api_key_env", stCfg.m_stLlm.m_sApiKeyEnv},
                   {"proxy", stCfg.m_stLlm.m_sProxy},
                   {"connect_timeout_ms", stCfg.m_stLlm.m_s32ConnectTimeoutMs},
                   {"total_timeout_ms", stCfg.m_stLlm.m_s32TotalTimeoutMs},
                   {"temperature", stCfg.m_stLlm.m_f32Temperature},
                   {"max_tokens", stCfg.m_stLlm.m_s32MaxTokens},
                   {"response_format", stCfg.m_stLlm.m_sResponseFormat},
                   {"history_turns", stCfg.m_stLlm.m_s32HistoryTurns}};
    jRet["audio"] = {{"enabled", stCfg.m_stAudio.m_bEnabled},
                     {"device_index", stCfg.m_stAudio.m_s32DeviceIndex},
                     {"sample_rate", stCfg.m_stAudio.m_s32SampleRate},
                     {"channels", stCfg.m_stAudio.m_s32Channels}};
    jRet["vad"] = {{"model", stCfg.m_stVad.m_sModel},
                   {"threshold", stCfg.m_stVad.m_f32Threshold},
                   {"min_silence_ms", stCfg.m_stVad.m_s32MinSilenceMs},
                   {"min_speech_ms", stCfg.m_stVad.m_s32MinSpeechMs}};
    jRet["asr"] = {{"enabled", stCfg.m_stAsr.m_bEnabled},
                   {"strict_wake",stCfg.m_stAsr.m_bWake},
                   {"echo_cancel",stCfg.m_stAsr.m_bEcho},
                   {"adaptive_vision",stCfg.m_stAsr.m_bAdaptive},
                   {"speaker_enabled",!stCfg.m_stAsr.m_sSpeakerReference.empty()},
                   {"gaze_wake",stCfg.m_stAsr.m_bGazeWake},
                   {"proactive_return",stCfg.m_stAsr.m_bProactive},
                   {"model", stCfg.m_stAsr.m_sModel},
                   {"tokens", stCfg.m_stAsr.m_sTokens},
                   {"backend", stCfg.m_stAsr.m_sBackend},
                   {"secondary_model", stCfg.m_stAsr.m_sSecondaryModel},
                   {"secondary_tokens", stCfg.m_stAsr.m_sSecondaryTokens},
                   {"vocabulary", stCfg.m_stAsr.m_vecVocabulary},
                   {"capture_sample", stCfg.m_stAsr.m_bCaptureSample},
                   {"wake_tail_ms", stCfg.m_stAsr.m_s32WakeTailMs},
                   {"voice_prompt", stCfg.m_stAsr.m_sVoicePrompt},
                   {"language", stCfg.m_stAsr.m_sLanguage},
                   {"threads", stCfg.m_stAsr.m_s32Threads}};
    jRet["face"] = {{"face_model", stCfg.m_stFace.m_sFaceModel},
                    {"input_size", stCfg.m_stFace.m_s32InputSize},
                    {"emotion_model", stCfg.m_stFace.m_sEmotionModel},
                    {"every_n_frames", stCfg.m_stFace.m_s32EveryNFrames}};
    jRet["tts"] = {{"engine", stCfg.m_stTts.m_sEngine},
                   {"voice", stCfg.m_stTts.m_sVoice},
                   {"rate", stCfg.m_stTts.m_s32Rate},
                   {"volume", stCfg.m_stTts.m_s32Volume},
                   {"family", stCfg.m_stTts.m_sFamily},
                   {"model_dir", stCfg.m_stTts.m_sModelDir},
                   {"model", stCfg.m_stTts.m_sModel},
                   {"voices", stCfg.m_stTts.m_sVoices},
                   {"tokens", stCfg.m_stTts.m_sTokens},
                   {"lexicon", stCfg.m_stTts.m_sLexicon},
                   {"vocoder", stCfg.m_stTts.m_sVocoder},
                   {"encoder", stCfg.m_stTts.m_sEncoder},
                   {"decoder", stCfg.m_stTts.m_sDecoder},
                   {"rule_fsts", stCfg.m_stTts.m_sRuleFsts},
                   {"provider", stCfg.m_stTts.m_sProvider},
                   {"num_threads", stCfg.m_stTts.m_s32NumThreads},
                   {"sid", stCfg.m_stTts.m_s32Sid},
                   {"speed", stCfg.m_stTts.m_f32Speed},
                   {"silence_scale", stCfg.m_stTts.m_f32SilenceScale},
                   {"reference_audio", stCfg.m_stTts.m_sReferenceAudio},
                   {"reference_text", stCfg.m_stTts.m_sReferenceText}};
    jRet["dialog"] = {{"state_budget_tokens", stCfg.m_stDialog.m_s32StateBudgetTokens},
                                        {"max_plan_steps", stCfg.m_stDialog.m_s32MaxPlanSteps},
                                        {"min_confidence", stCfg.m_stDialog.m_f32MinConfidence},
                                        {"persona_chars", static_cast<int32_t>(stCfg.m_stDialog.m_sPersona.size())},
                                        {"persona_append_chars",
                                         static_cast<int32_t>(stCfg.m_stDialog.m_sPersonaAppend.size())},
                                        {"intent_contract_custom", false == stCfg.m_stDialog.m_sIntentContract.empty()}};
    jRet["voice_clone"] = {{"enabled", stCfg.m_stVoiceClone.m_bEnabled},
                           {"model_dir", stCfg.m_stVoiceClone.m_sModelDir},
                           {"profile_dir", stCfg.m_stVoiceClone.m_sProfileDir},
                           {"default_profile_dir", stCfg.m_stVoiceClone.m_sDefaultProfileDir},
                           {"legacy_voice_name", stCfg.m_stVoiceClone.m_sLegacyVoiceName},
                           {"record_seconds", stCfg.m_stVoiceClone.m_s32RecordSeconds},
                           {"max_reference_seconds", stCfg.m_stVoiceClone.m_f32MaxRefSeconds},
                           {"prompt_chars",
                            static_cast<int32_t>(stCfg.m_stVoiceClone.m_sPromptText.size())},
                           {"startup", stCfg.m_stVoiceClone.m_sStartupVoice}};
    jRet["attention"] = {
        {"enabled", stCfg.m_stAttention.m_bEnabled},
        {"threshold", stCfg.m_stAttention.m_f32Threshold},
        {"exit_threshold", stCfg.m_stAttention.m_f32ExitThreshold},
        {"cooldown_ms", stCfg.m_stAttention.m_s32CooldownMs},
        {"conversation_window_ms", stCfg.m_stAttention.m_s32ConversationWindowMs},
        {"weights",
         {{"vad", stCfg.m_stAttention.m_f32VadWeight},
          {"name", stCfg.m_stAttention.m_f32NameWeight},
          {"face", stCfg.m_stAttention.m_f32FaceWeight},
          {"emotion_jump", stCfg.m_stAttention.m_f32EmotionJumpWeight},
          {"conversation", stCfg.m_stAttention.m_f32ConversationWeight},
          {"self_tts", stCfg.m_stAttention.m_f32SelfTtsWeight}}},
        {"wake_names", stCfg.m_stAttention.m_vecWakeNames}};
    jRet["audio_processing"] = {
        {"backend", stCfg.m_stAudioProcessing.m_sBackend},
        {"reference", stCfg.m_stAudioProcessing.m_sReference},
        {"system_loopback", stCfg.m_stAudioProcessing.m_bSystemLoopback},
        {"noise_suppression", stCfg.m_stAudioProcessing.m_bNoiseSuppression},
        {"agc2", stCfg.m_stAudioProcessing.m_bAgc2},
        {"frame_ms", stCfg.m_stAudioProcessing.m_s32FrameMs},
        {"queue_ms", stCfg.m_stAudioProcessing.m_s32QueueMs},
        {"reference_history_ms", stCfg.m_stAudioProcessing.m_s32ReferenceHistoryMs},
        {"preroll_ms", stCfg.m_stAudioProcessing.m_s32PrerollMs},
        {"barge_in",
         {{"enabled", stCfg.m_stAudioProcessing.m_stBargeIn.m_bEnabled},
          {"candidate_ms", stCfg.m_stAudioProcessing.m_stBargeIn.m_s32CandidateMs},
          {"duck_db", stCfg.m_stAudioProcessing.m_stBargeIn.m_s32DuckDb},
          {"confirm_timeout_ms",
           stCfg.m_stAudioProcessing.m_stBargeIn.m_s32ConfirmTimeoutMs},
          {"restore_ms", stCfg.m_stAudioProcessing.m_stBargeIn.m_s32RestoreMs}}},
        {"diagnostics",
         {{"waveform_seconds", stCfg.m_stAudioProcessing.m_stDiagnostics.m_s32WaveformSeconds},
          {"recording_enabled", stCfg.m_stAudioProcessing.m_stDiagnostics.m_bRecordingEnabled},
          {"max_record_seconds",
           stCfg.m_stAudioProcessing.m_stDiagnostics.m_s32MaxRecordSeconds}}}};
    return jRet;
}

/**
 * @fn validateAudioProcessing
 * @brief 校验音频处理配置，非法就指出字段（不悄悄降级）
 * @param[in] stProc 音频处理配置
 * @param[out] sErr 错误信息
 * @return true 合法或未配置
 */
bool validateAudioProcessing(const AudioProcessingConfig& stProc, std::string& sErr) {
    bool bRet = true;

    do {
        if (false == stProc.m_bConfigured) {
            break;
        }
        if ("auto" != stProc.m_sBackend && "bypass" != stProc.m_sBackend &&
            "legacy" != stProc.m_sBackend && "webrtc" != stProc.m_sBackend) {
            sErr = "interaction.audio_processing.backend must be auto|bypass|legacy|webrtc";
            bRet = false;
            break;
        }
        if ("auto" != stProc.m_sReference && "loopback" != stProc.m_sReference &&
            "playback" != stProc.m_sReference && "none" != stProc.m_sReference) {
            sErr = "interaction.audio_processing.reference must be auto|loopback|playback|none";
            bRet = false;
            break;
        }
        if (5 > stProc.m_s32FrameMs || 20 < stProc.m_s32FrameMs) {
            sErr = "interaction.audio_processing.frame_ms must be 5..20";
            bRet = false;
            break;
        }
        if (100 > stProc.m_s32QueueMs || 2000 < stProc.m_s32QueueMs) {
            sErr = "interaction.audio_processing.queue_ms must be 100..2000";
            bRet = false;
            break;
        }
        if (500 > stProc.m_s32ReferenceHistoryMs || 5000 < stProc.m_s32ReferenceHistoryMs) {
            sErr = "interaction.audio_processing.reference_history_ms must be 500..5000";
            bRet = false;
            break;
        }
        if (200 > stProc.m_s32PrerollMs || 5000 < stProc.m_s32PrerollMs) {
            sErr = "interaction.audio_processing.preroll_ms must be 200..5000";
            bRet = false;
            break;
        }
        if (40 > stProc.m_stBargeIn.m_s32CandidateMs ||
            500 < stProc.m_stBargeIn.m_s32CandidateMs) {
            sErr = "interaction.audio_processing.barge_in.candidate_ms must be 40..500";
            bRet = false;
            break;
        }
        if (-30 > stProc.m_stBargeIn.m_s32DuckDb || 0 < stProc.m_stBargeIn.m_s32DuckDb) {
            sErr = "interaction.audio_processing.barge_in.duck_db must be -30..0";
            bRet = false;
            break;
        }
        if (200 > stProc.m_stBargeIn.m_s32ConfirmTimeoutMs ||
            3000 < stProc.m_stBargeIn.m_s32ConfirmTimeoutMs) {
            sErr = "interaction.audio_processing.barge_in.confirm_timeout_ms must be 200..3000";
            bRet = false;
            break;
        }
        if (20 > stProc.m_stBargeIn.m_s32RestoreMs || 1000 < stProc.m_stBargeIn.m_s32RestoreMs) {
            sErr = "interaction.audio_processing.barge_in.restore_ms must be 20..1000";
            bRet = false;
            break;
        }
        if (1 > stProc.m_stDiagnostics.m_s32WaveformSeconds ||
            30 < stProc.m_stDiagnostics.m_s32WaveformSeconds) {
            sErr = "interaction.audio_processing.diagnostics.waveform_seconds must be 1..30";
            bRet = false;
            break;
        }
        if (1 > stProc.m_stDiagnostics.m_s32MaxRecordSeconds ||
            300 < stProc.m_stDiagnostics.m_s32MaxRecordSeconds) {
            sErr = "interaction.audio_processing.diagnostics.max_record_seconds must be 1..300";
            bRet = false;
            break;
        }
    } while (0);

    return bRet;
}

}  // namespace

/**
 * @fn findModel
 * @brief 按名称查找模型配置
 * @param[in] sName 模型名
 * @return 命中返回配置指针，否则返回 nullptr
 */
const ModelConfig* AppConfig::findModel(const std::string& sName) const {
    const ModelConfig* pRet = nullptr;

    for (const auto& stModel : m_vecModels) {
        if (stModel.m_sName == sName) {
            pRet = &stModel;
            break;
        }
    }
    return pRet;
}

/**
 * @fn loadConfig
 * @brief 加载配置：先取默认值，再叠加 JSON 文件与环境变量覆盖
 * @param[in] sPath 配置文件路径
 * @param[out] stOut 输出配置
 * @param[out] sErr 错误或警告信息
 * @return true 成功
 */
bool loadConfig(const std::string& sPath, AppConfig& stOut, std::string& sErr) {
    bool bRet = false;
    std::ifstream ifsFile;
    std::stringstream ssBuf;
    Json jRoot;
    Json jEmpty;
    const char* pEnv = nullptr;

    do {
        if (true == sPath.empty()) {
            bRet = true;
            break;
        }

        ifsFile.open(sPath);
        if (false == ifsFile.is_open()) {
            sErr = "config file not found: " + sPath;
            break;
        }
        ssBuf << ifsFile.rdbuf();
        ifsFile.close();

        try {
            jRoot = Json::parse(ssBuf.str());
        } catch (const std::exception& stEx) {
            sErr = std::string("config parse error: ") + stEx.what();
            break;
        }

        jEmpty = Json::object();
        parseSource(jRoot.value("source", jEmpty), stOut.m_stSource);
        parsePreprocess(jRoot.value("preprocess", jEmpty), stOut.m_stPreprocess);
        if (jRoot.contains("device")) {
            readValue(jRoot["device"], "gpu_id", stOut.m_stDevice.m_s32GpuId);
            readValue(jRoot["device"], "max_inflight_per_gpu", stOut.m_stDevice.m_s32MaxInflightPerGpu);
        }
        parseScheduler(jRoot.value("scheduler", jEmpty), stOut.m_stScheduler);

        if (jRoot.contains("models")) {
            for (const auto& jItem : jRoot["models"]) {
                ModelConfig stModel;
                readValue(jItem, "name", stModel.m_sName);
                readValue(jItem, "path", stModel.m_sPath);
                readValue(jItem, "input_width", stModel.m_s32InputWidth);
                readValue(jItem, "input_height", stModel.m_s32InputHeight);
                readValue(jItem, "output_layout", stModel.m_sOutputLayout);
                readValue(jItem, "label_file", stModel.m_sLabelFile);
                stOut.m_vecModels.push_back(std::move(stModel));
            }
        }

        if (jRoot.contains("pipeline") && jRoot["pipeline"].contains("stages")) {
            stOut.m_stPipeline.m_vecStages.clear();
            for (const auto& jItem : jRoot["pipeline"]["stages"]) {
                StageConfig stStage;
                parseStage(jItem, stStage);
                stOut.m_stPipeline.m_vecStages.push_back(std::move(stStage));
            }
        }

        if (jRoot.contains("report")) {
            readValue(jRoot["report"], "type", stOut.m_stReport.m_sType);
            readValue(jRoot["report"], "stdout_verbose", stOut.m_stReport.m_bStdoutVerbose);
            readValue(jRoot["report"], "stdout_every_n", stOut.m_stReport.m_s32StdoutEveryN);
            parseHttp(jRoot["report"].value("http", jEmpty), stOut.m_stReport.m_stHttp);
        }
        if (jRoot.contains("preview")) {
            parsePreview(jRoot["preview"], stOut.m_stPreview);
        }
        if (jRoot.contains("logging")) {
            readValue(jRoot["logging"], "level", stOut.m_stLogging.m_sLevel);
            readValue(jRoot["logging"], "file_enabled", stOut.m_stLogging.m_bFileEnabled);
            readValue(jRoot["logging"], "file_dir", stOut.m_stLogging.m_sFileDir);
            readValue(jRoot["logging"], "buffer_lines", stOut.m_stLogging.m_s32BufferLines);
            readValue(jRoot["logging"], "stats_interval_ms", stOut.m_stLogging.m_s32StatsIntervalMs);
        }
        if (jRoot.contains("interaction")) {
            parseInteraction(jRoot["interaction"], stOut.m_stInteraction);
        }
        DialogConfig& stDialog = stOut.m_stInteraction.m_stDialog;
        const bool bExplicit = !stDialog.m_sPromptFile.empty();
        const auto pathPrompt = std::filesystem::u8path(sPath).parent_path() /
            std::filesystem::u8path(bExplicit ? stDialog.m_sPromptFile : "dialog_prompt.json");
        std::error_code ecPrompt;
        if (bExplicit || std::filesystem::exists(pathPrompt, ecPrompt)) {
            std::ifstream ifsPrompt(pathPrompt, std::ios::binary);
            const Json jPrompt = ifsPrompt ? Json::parse(ifsPrompt, nullptr, false) : Json();
            if (!jPrompt.is_object()) {
                sErr = "cannot read dialog prompt JSON: " + pathPrompt.u8string();
                break;
            }
            stDialog.m_sLoadedPromptFile = std::filesystem::absolute(pathPrompt).lexically_normal().u8string();
            const std::pair<const char*, std::string*> arrFields[] = {
                {"persona", &stDialog.m_sPersona}, {"persona_append", &stDialog.m_sPersonaAppend},
                {"conversation", &stDialog.m_sConversation}, {"intent_contract", &stDialog.m_sIntentContract},
                {"memory_contract", &stDialog.m_sMemoryContract}, {"tools_hint", &stDialog.m_sToolsHint}
            };
            bool bValid = true;
            for (const auto& stField : arrFields) {
                if (!jPrompt.contains(stField.first)) {
                    continue;
                }
                const Json& jValue = jPrompt[stField.first];
                std::string sText;
                if (jValue.is_string()) {
                    sText = jValue.get<std::string>();
                } else if (jValue.is_array()) {
                    for (const auto& jLine : jValue) {
                        if (!jLine.is_string()) {
                            bValid = false;
                            break;
                        }
                        sText += jLine.get<std::string>() + '\n';
                    }
                } else {
                    bValid = false;
                }
                if (!bValid) {
                    sErr = std::string("invalid dialog prompt field: ") + stField.first;
                    break;
                }
                if (stField.second->empty() && !sText.empty()) {
                    stDialog.m_vecPromptFileFields.emplace_back(stField.first);
                    *stField.second = std::move(sText);
                }
            }
            if (!bValid) {
                break;
            }
        }
        bRet = true;
    } while (0);

    if (false == bRet) {
        return bRet;
    }

    // 环境变量覆盖（第三层）
    pEnv = std::getenv("NAWA_HTTP_URL");
    if (nullptr != pEnv) {
        stOut.m_stReport.m_stHttp.m_sUrl = pEnv;
    }
    pEnv = std::getenv("NAWA_SOURCE_URI");
    if (nullptr != pEnv) {
        stOut.m_stSource.m_sUri = pEnv;
    }
    pEnv = std::getenv("NAWA_LOG_LEVEL");
    if (nullptr != pEnv) {
        stOut.m_stLogging.m_sLevel = pEnv;
    }
    // 密钥优先取配置层显式值，其次取约定的环境变量
    if (true == stOut.m_stInteraction.m_stLlm.m_sApiKey.empty() &&
        false == stOut.m_stInteraction.m_stLlm.m_sApiKeyEnv.empty()) {
        pEnv = std::getenv(stOut.m_stInteraction.m_stLlm.m_sApiKeyEnv.c_str());
        if (nullptr != pEnv) {
            stOut.m_stInteraction.m_stLlm.m_sApiKey = pEnv;
        }
    }

    // 校验
    if (stOut.m_stSource.m_stAudio.m_bEnabled) {
        stOut.m_stSource.m_stAudio.m_bEnabled = false;
        sErr = "source.audio is deprecated; use interaction.audio instead";
    }
    if (true == stOut.m_stInteraction.m_bEnabled) {
        if (true == stOut.m_stInteraction.m_stLlm.m_sApiKey.empty()) {
            stOut.m_stInteraction.m_bEnabled = false;
            sErr = "interaction disabled: interaction.llm.api_key is empty (set it in config or env " +
                   stOut.m_stInteraction.m_stLlm.m_sApiKeyEnv + ")";
        } else if (true == stOut.m_stInteraction.m_stLlm.m_sBaseUrl.empty()) {
            sErr = "interaction.llm.base_url must not be empty";
            bRet = false;
        }
    }
    if (stOut.m_stReport.m_sType == "http" && stOut.m_stReport.m_stHttp.m_sUrl.empty()) {
        sErr = "report.type=http requires report.http.url";
        bRet = false;
    }
    {
        std::string sProcErr;

        if (false == validateAudioProcessing(stOut.m_stInteraction.m_stAudioProcessing, sProcErr)) {
            sErr = sProcErr;
            bRet = false;
        }
    }
    if (stOut.m_stPipeline.m_vecStages.empty()) {
        sErr = "pipeline.stages must not be empty";
        bRet = false;
    }
    return bRet;
}

/**
 * @fn configToJson
 * @brief 序列化生效配置（用于启动快照日志）
 * @param[in] stCfg 配置对象
 * @return JSON 字符串
 */
std::string configToJson(const AppConfig& stCfg) {
    Json jRoot;
    Json jModels = Json::array();
    Json jStages = Json::array();

    for (const auto& stModel : stCfg.m_vecModels) {
        jModels.push_back({{"name", stModel.m_sName},
                           {"path", stModel.m_sPath},
                           {"input_width", stModel.m_s32InputWidth},
                           {"input_height", stModel.m_s32InputHeight},
                           {"output_layout", stModel.m_sOutputLayout},
                           {"label_file", stModel.m_sLabelFile}});
    }
    for (const auto& stStage : stCfg.m_stPipeline.m_vecStages) {
        jStages.push_back({{"id", stStage.m_sId},
                           {"type", stStage.m_sType},
                           {"inputs", stStage.m_vecInputs},
                           {"model", stStage.m_sModel},
                           {"backend", stStage.m_sBackend},
                           {"device", stStage.m_sDevice},
                           {"conf", stStage.m_f32Conf},
                           {"iou", stStage.m_f32Iou},
                           {"max_det", stStage.m_s32MaxDet},
                           {"every_n_frames", stStage.m_s32EveryNFrames}});
    }

    jRoot["source"] = {{"type", stCfg.m_stSource.m_sType},
                       {"index", stCfg.m_stSource.m_s32Index},
                       {"uri", stCfg.m_stSource.m_sUri},
                       {"width", stCfg.m_stSource.m_s32Width},
                       {"height", stCfg.m_stSource.m_s32Height},
                       {"fps", stCfg.m_stSource.m_s32Fps},
                       {"audio", {{"enabled", stCfg.m_stSource.m_stAudio.m_bEnabled}}}};
    jRoot["preprocess"] = {{"input_width", stCfg.m_stPreprocess.m_s32InputWidth},
                           {"input_height", stCfg.m_stPreprocess.m_s32InputHeight},
                           {"pad_value", stCfg.m_stPreprocess.m_s32PadValue}};
    jRoot["device"] = {{"gpu_id", stCfg.m_stDevice.m_s32GpuId},
                       {"max_inflight_per_gpu", stCfg.m_stDevice.m_s32MaxInflightPerGpu}};
    jRoot["scheduler"] = {{"cpu_threads", stCfg.m_stScheduler.m_s32CpuThreads},
                          {"queue_capacity", stCfg.m_stScheduler.m_s32QueueCapacity},
                          {"drop_policy", stCfg.m_stScheduler.m_sDropPolicy}};
    jRoot["models"] = std::move(jModels);
    jRoot["pipeline"] = {{"stages", std::move(jStages)}};
    jRoot["report"] = {
        {"type", stCfg.m_stReport.m_sType},
        {"stdout_verbose", stCfg.m_stReport.m_bStdoutVerbose},
        {"stdout_every_n", stCfg.m_stReport.m_s32StdoutEveryN},
        {"http", {{"url", stCfg.m_stReport.m_stHttp.m_sUrl},
                  {"batch_max", stCfg.m_stReport.m_stHttp.m_s32BatchMax},
                  {"flush_interval_ms", stCfg.m_stReport.m_stHttp.m_s32FlushIntervalMs},
                  {"connect_timeout_ms", stCfg.m_stReport.m_stHttp.m_s32ConnectTimeoutMs},
                  {"total_timeout_ms", stCfg.m_stReport.m_stHttp.m_s32TotalTimeoutMs},
                  {"max_retries", stCfg.m_stReport.m_stHttp.m_s32MaxRetries},
                  {"queue_capacity", stCfg.m_stReport.m_stHttp.m_s32QueueCapacity}}}};
    jRoot["logging"] = {{"level", stCfg.m_stLogging.m_sLevel},
                        {"file_enabled", stCfg.m_stLogging.m_bFileEnabled},
                        {"file_dir", stCfg.m_stLogging.m_sFileDir},
                        {"buffer_lines", stCfg.m_stLogging.m_s32BufferLines},
                        {"stats_interval_ms", stCfg.m_stLogging.m_s32StatsIntervalMs}};
    jRoot["preview"] = {{"enabled", stCfg.m_stPreview.m_bEnabled},
                        {"width", stCfg.m_stPreview.m_s32Width},
                        {"height", stCfg.m_stPreview.m_s32Height},
                        {"fps", stCfg.m_stPreview.m_s32Fps},
                        {"overlay", stCfg.m_stPreview.m_bOverlay},
                        {"jpeg_quality", stCfg.m_stPreview.m_s32JpegQuality},
                        {"http_port", stCfg.m_stPreview.m_s32HttpPort},
                        {"rtp_enabled", stCfg.m_stPreview.m_bRtpEnabled},
                        {"rtp_host", stCfg.m_stPreview.m_sRtpHost},
                        {"rtp_port", stCfg.m_stPreview.m_s32RtpPort},
                        {"webrtc_enabled", stCfg.m_stPreview.m_bWebRtcEnabled},
                        {"webrtc_port", stCfg.m_stPreview.m_s32WebRtcPort}};
    jRoot["interaction"] = interactionToJson(stCfg.m_stInteraction);
    return jRoot.dump(2);
}

}  // namespace nawa
// [AI-END]
