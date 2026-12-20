/**
 * @file config.h
 * @brief 全局配置 schema 与加载/序列化接口
 * @date 2026-12-06
 * @details 合并顺序：内置默认值 -> 配置文件 -> 环境变量 -> 命令行
 */
// [AI-BEGIN]
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "nawa/sched/thread_pool.h"

namespace nawa {

// ---------------------------------------------------------------------------
// 配置层：全局唯一配置。合并顺序（后者覆盖前者）：
//   内置默认值 -> 配置文件 -> 环境变量 -> 命令行
// ---------------------------------------------------------------------------

struct AudioConfig {
    bool m_bEnabled = false;  // TODO(audio): 预留字段，当前加载时强制关闭
};

struct SourceConfig {
    std::string m_sType = "camera";  // camera | file | rtsp
    int32_t m_s32Index = 0;
    std::string m_sUri;
    int32_t m_s32Width = 1280;
    int32_t m_s32Height = 720;
    int32_t m_s32Fps = 30;
    AudioConfig m_stAudio;
};

struct PreprocessConfig {
    int32_t m_s32InputWidth = 640;
    int32_t m_s32InputHeight = 640;
    int32_t m_s32PadValue = 114;
};

struct ModelConfig {
    std::string m_sName;
    std::string m_sPath;
    int32_t m_s32InputWidth = 640;
    int32_t m_s32InputHeight = 640;
    std::string m_sOutputLayout = "v8";  // v8 | end2end
    std::string m_sLabelFile;
};

struct DeviceConfig {
    int32_t m_s32GpuId = 0;
    int32_t m_s32MaxInflightPerGpu = 1;
};

struct StageConfig {
    std::string m_sId;
    std::string m_sType;  // yolo_detect | report
    std::vector<std::string> m_vecInputs;
    std::string m_sModel;
    std::string m_sBackend = "onnxruntime";
    std::string m_sDevice = "gpu";  // gpu | cpu
    float m_f32Conf = 0.25f;
    float m_f32Iou = 0.45f;
    int32_t m_s32MaxDet = 300;
    int32_t m_s32EveryNFrames = 1;
};

struct PipelineConfig {
    std::vector<StageConfig> m_vecStages;
};

struct HttpReportConfig {
    std::string m_sUrl;
    int32_t m_s32BatchMax = 16;
    int32_t m_s32FlushIntervalMs = 100;
    int32_t m_s32ConnectTimeoutMs = 500;
    int32_t m_s32TotalTimeoutMs = 2000;
    int32_t m_s32MaxRetries = 3;
    int32_t m_s32RetryBackoffMs = 200;
    int32_t m_s32QueueCapacity = 256;
    std::string m_sDropPolicy = "drop_oldest";  // drop_oldest | block
    std::string m_sAuthBearer;
    std::string m_sFallbackFile;
};

struct ReportConfig {
    std::string m_sType = "http";  // http | stdout
    HttpReportConfig m_stHttp;
    bool m_bStdoutVerbose = false;  // true = 完整 JSONL（调试用）；false = 一行摘要
    int32_t m_s32StdoutEveryN = 30;  // 每 N 帧输出一次；<=1 表示每帧
};

struct LoggingConfig {
    std::string m_sLevel = "info";
    bool m_bFileEnabled = true;        // 是否落盘
    std::string m_sFileDir = "../logs";  // 相对路径按配置文件所在目录展开
    int32_t m_s32BufferLines = 2000;   // 内存环形缓冲行数（供网页实时日志）
    int32_t m_s32StatsIntervalMs = 5000;  // 运行统计日志间隔（0 表示关闭）
};

// 预览/推流层配置（旁路，不影响主流水线）
struct PreviewConfig {
    bool m_bEnabled = false;
    int32_t m_s32Width = 0;   // 0 = 跟随采集分辨率
    int32_t m_s32Height = 0;
    int32_t m_s32Fps = 30;    // 编码节流上限
    bool m_bOverlay = true;   // 叠加检测框
    int32_t m_s32JpegQuality = 70;
    int32_t m_s32HttpPort = 8081;
    bool m_bRtpEnabled = false;
    std::string m_sRtpHost = "127.0.0.1";
    int32_t m_s32RtpPort = 5004;
    std::string m_sRtpSdpFile;
    int32_t m_s32RtpBitrateKbps = 4000;
    int32_t m_s32RtpGopFrames = 60;
    bool m_bWebRtcEnabled = false;
    int32_t m_s32WebRtcPort = 8082;
    std::string m_sStun = "stun:stun.l.google.com:19302";
    int32_t m_s32WebRtcBitrateKbps = 3000;
};

// ---------------------------------------------------------------------------
// 交互层配置：LLM / ASR / VAD / 视觉情绪 / TTS / 对话策略
// 所有交互相关参数必须收敛在这里，禁止散落到模块内部硬编码
// ---------------------------------------------------------------------------

struct LlmConfig {
    std::string m_sBaseUrl = "https://api.deepseek.com";  // 不含 /chat/completions
    std::string m_sModel = "deepseek-chat";
    std::string m_sApiKey;                          // 优先取 api_key，其次取环境变量
    std::string m_sApiKeyEnv = "NAWA_LLM_API_KEY";
    std::string m_sProxy;  // 如 http://127.0.0.1:7897；空表示直连
    int32_t m_s32ConnectTimeoutMs = 3000;
    int32_t m_s32TotalTimeoutMs = 60000;
    float m_f32Temperature = 0.6f;
    int32_t m_s32MaxTokens = 512;
    std::string m_sResponseFormat = "json_object";  // json_object | text
    int32_t m_s32HistoryTurns = 6;                  // 保留的历史轮数
};

struct AudioCaptureConfig {
    bool m_bEnabled = true;
    int32_t m_s32DeviceIndex = -1;  // -1 表示系统默认输入设备
    int32_t m_s32SampleRate = 16000;
    int32_t m_s32Channels = 1;
};

struct VadConfig {
    std::string m_sModel = "models/silero_vad.onnx";
    float m_f32Threshold = 0.5f;
    int32_t m_s32MinSilenceMs = 500;
    int32_t m_s32MinSpeechMs = 250;
    int32_t m_s32MaxSegmentMs = 8000;
};

struct AsrConfig {
    bool m_bLiveInput=false;
    bool m_bGazeWake=false, m_bProactive=false;
    std::string m_sKeywords="n à w á @nawa\nn ā w ā @nawa\nn à w ā @nawa";
    float m_f32WakeVadThreshold=-1.f;
    int32_t m_s32WakeMinSpeechMs=0;
    float m_f32KwsThreshold=0.15f;
    float m_f32KwsRetrySpeed=1.f;
    bool m_bWake=false, m_bAdaptive=false, m_bEcho=false;
    std::string m_sKwsDir="models/kws", m_sSpeakerModel="models/speaker.onnx", m_sSpeakerReference;
    float m_f32SpeakerThreshold=0.55f;
    bool m_bEnabled = true;
    std::string m_sModel = "models/sensevoice.int8.onnx";
    std::string m_sTokens = "models/sensevoice.tokens.txt";
    std::string m_sVoicePrompt = "wake_word_detected 表示用户只叫了你的名字娜娃，简短自然地回应，只用 answer 或 noop，plan 为空，不操作记忆。voice_request 中 transcript 和 alternate 是同一段语音的候选，keyword 是声学命中。结合语境判断原意，有歧义先确认，别念出字段或描述识别流程。";
    std::string m_sBackend = "sensevoice";
    std::string m_sSecondaryModel = "";
    std::string m_sSecondaryTokens = "";
    std::vector<std::string> m_vecVocabulary = {};
    bool m_bCaptureSample = false;
    int m_s32WakeTailMs = 360;
    std::string m_sLanguage = "auto";
    bool m_bUseItn = true;
    int32_t m_s32Threads = 2;
    std::string m_sProvider = "cpu";
};

struct FaceConfig {
    std::string m_sFaceModel = "models/face_detection_yunet_2023mar.onnx";
    int32_t m_s32InputSize = 640;  // YuNet 输入边长；2023mar 导出模型固定 640
    float m_f32FaceConf = 0.6f;
    float m_f32NmsThreshold = 0.3f;
    int32_t m_s32TopK = 50;
    std::string m_sEmotionModel = "models/emotion-ferplus-8.onnx";
    int32_t m_s32EveryNFrames = 3;
};

struct TtsConfig {
    std::string m_sEngine = "sapi";  // sapi | sherpa | none
    std::string m_sVoice;            // SAPI 语音名；空表示使用系统默认语音
    int32_t m_s32Rate = 0;           // SAPI 语速 -10..10
    int32_t m_s32Volume = 100;       // 0..100，两种引擎都生效
    std::string m_sFamily = "zipvoice";  // sherpa 模型族：vits | kokoro | matcha | zipvoice（默认 zipvoice 音色克隆）
    std::string m_sModelDir = "models/tts/sherpa-onnx-zipvoice-distill-int8-zh-en-emilia";
    std::string m_sModel;            // 主模型 .onnx；留空表示在 model_dir 下自动查找
    std::string m_sVoices;           // kokoro voices.bin
    std::string m_sTokens;           // tokens.txt
    std::string m_sLexicon;          // lexicon.txt（vits/matcha/zipvoice 可用）
    std::string m_sVocoder;          // matcha / zipvoice 声码器
    std::string m_sEncoder;          // zipvoice 编码器
    std::string m_sDecoder;          // zipvoice 解码器
    std::string m_sRuleFsts;         // 文本正则化 FST，逗号分隔
    std::string m_sProvider = "cpu";  // 推理后端：cpu | cuda
    int32_t m_s32NumThreads = 4;      // 合成线程数：桌面机可给 8，嵌入式按核数下调
    int32_t m_s32Sid = 0;            // 说话人编号：zipvoice 固定 0（kokoro 多说话人时才用，如 zf_099=57）
    float m_f32Speed = 0.95F;        // 语速倍率：默认略慢，听感更柔和
    float m_f32SilenceScale = 0.2F;  // 句间静音缩放
    std::string m_sReferenceAudio = "configs/voice_default/voice_reference.wav";  // zipvoice 参考音（wav）
    std::string m_sReferenceText = "你好，我是那娃，很高兴认识你。";  // 参考音对应文本
};

struct DialogConfig {
    std::string m_sPromptFile;
    std::string m_sLoadedPromptFile;
    std::vector<std::string> m_vecPromptFileFields;
    std::string m_sConversation;
    std::string m_sMemoryContract;
    std::string m_sPersona;          // 空表示使用内置人设
    std::string m_sPersonaAppend;    // 追加在内置/自定义人设之后，用于小范围微调
    std::string m_sIntentContract;   // 空表示使用内置输出契约；改这里必须与 IntentValidator 对齐
    std::string m_sToolsHint;        // 可用工具清单；空表示按 voice_clone.enabled 自动生成
    int32_t m_s32StateBudgetTokens = 250;
    int32_t m_s32MaxPlanSteps = 4;
    float m_f32MinConfidence = 0.55f;
    int32_t m_s32ReplyMaxChars = 200;
};

/**
 * @struct VoiceCloneConfig
 * @brief 音色克隆：录一段用户声音做 zipvoice 参考音，产出「音色档案」
 * @details 由 LLM 判定用户想换音色后触发（工具名 clone_voice / reset_voice）
 */
struct VoiceCloneConfig {
    bool m_bEnabled = true;  // 是否把克隆工具交给 LLM
    std::string m_sModelDir = "models/tts/sherpa-onnx-zipvoice-distill-int8-zh-en-emilia";
    std::string m_sProfileDir = "configs/voice";  // 录音与档案目录（不放 out\：那是构建产物目录）
    std::string m_sDefaultProfileDir = "configs/voice_default";  // 仓库自带的默认档案（入库）；个人档案缺失时回退到它
    std::string m_sLegacyVoiceName = "XiaoHongBao";  // 旧版单档案迁进音色库时用的名字
    int32_t m_s32RecordSeconds = 5;           // 录制上限（秒）：录够一次参考音就提前停，这里只是兜底
    float m_f32MaxRefSeconds = 1.0F;          // 参考音最长保留多少秒：zipvoice 每句都要重算参考音，越长越慢
    std::string m_sPromptText;                // 引导用户朗读的参考句；空表示用内置
    std::string m_sStartupVoice = "auto";     // 启动音色：auto=有档案用档案 | clone=强制档案 | builtin=只用配置里的音色
};

/**
 * @struct AttentionConfig
 * @brief 注意力门控：决定何时把人物状态送进 LLM
 * @details score = Σ(wᵢ·sᵢ)。默认让「说话」成为主导信号：
 *          说满 vad_ms_full 时 vad 分量即可单独过阈，face/name/conversation 作为加分项。
 *          self_tts 为负权重用于一票否决。
 */
struct AttentionConfig {
    bool m_bEnabled = true;
    float m_f32Threshold = 0.55f;       ///< 进入关注/响应的阈值
    float m_f32ExitThreshold = 0.40f;   ///< 滞回退出阈值（低于它才离开关注态）
    int32_t m_s32CooldownMs = 5000;     ///< 回合结束后的冷却时间
    int32_t m_s32ConversationWindowMs = 30000;  ///< 会话延续窗口
    float m_f32VadMsFull = 500.0F;      ///< 语音持续多久算满分（0.5s 约等于"你好"这类短句）
    float m_f32VadWeight = 0.60F;       ///< 说话本身即强意图：说满即单独过阈
    float m_f32NameWeight = 0.40F;
    float m_f32FaceWeight = 0.15F;
    float m_f32EmotionJumpWeight = 0.05F;
    float m_f32ConversationWeight = 0.05F;
    float m_f32SelfTtsWeight = -1.50F;  ///< 必须比正权重和更负，保证播报期间分数必为负
    std::vector<std::string> m_vecWakeNames;  ///< 唤醒词（小写匹配，含 ASR 常见同音误识）
};

/// 本地长期记忆选项。
struct MemoryConfig {
    bool m_bEnabled = true;
    bool m_bAutoLearn = true;
    bool m_bCloudContext = true;
    std::string m_sPath = "data/memory/nawa.db";
    int32_t m_s32RecallLimit = 8;
};

struct WorkspaceConfig {
    bool m_bEnabled = false;
    std::string m_sDirectory = "data/workspace";
    std::string m_sProjectDirectory;
    std::string m_sGitExecutable;
    int32_t m_s32MaxSteps = 12;
    std::string m_sAdapterDirectory = "scripts";
    bool m_bScheduleEnabled = false;
    std::vector<std::string> m_vecPlugins{}; ///< 启用的专业插件
    std::vector<std::string> m_vecApplications{"notepad.exe","calc.exe"}; ///< 系统应用文件名
    bool m_bDesktopEnabled = false; ///< 允许交互桌面
    bool m_bVisionEnabled = false; ///< 允许发送局部截图
};

/// 双讲打断：候选证据 → 短斜坡压低播报 → 确认停止/恢复
struct AudioBargeInConfig {
    bool m_bEnabled = true;
    int32_t m_s32CandidateMs = 120;      ///< 连续近端证据多久进入候选
    int32_t m_s32DuckDb = -12;           ///< 候选时压低播报的增益（dB）
    int32_t m_s32ConfirmTimeoutMs = 1200; ///< 候选等待确认（KWS/声纹）的超时
    int32_t m_s32RestoreMs = 150;        ///< 误触发后恢复音量的斜坡时长
};

/// 诊断选项：默认不落盘原始音频
struct AudioDiagnosticsConfig {
    int32_t m_s32WaveformSeconds = 10;   ///< 波形包络保留时长
    bool m_bRecordingEnabled = false;    ///< 原始录音默认关闭
    int32_t m_s32MaxRecordSeconds = 30;  ///< 单次诊断录音上限
};

/**
 * @struct AudioProcessingConfig
 * @brief 通用音频处理：回声参考选择、可切换 AEC 后端与打断参数
 * @details 该段未出现在 JSON 中时 m_bConfigured=false，音频轨沿用旧路径；
 *          出现后按 backend 解析（auto 的选择顺序见 docs/audio-processing.md）。
 */
struct AudioProcessingConfig {
    bool m_bConfigured = false;
    std::string m_sBackend = "auto";    ///< auto | bypass | legacy | webrtc
    std::string m_sReference = "auto";  ///< auto | loopback | playback | none
    bool m_bSystemLoopback = false;     ///< 是否允许采集系统回环作为参考
    bool m_bNoiseSuppression = false;   ///< 降噪（P1，映射 APM noise_suppression）
    bool m_bAgc2 = false;               ///< 自动增益（P1，映射 APM gain_controller2/adaptive_digital）
    int32_t m_s32FrameMs = 10;          ///< 处理帧长
    int32_t m_s32QueueMs = 300;         ///< 采集/参考队列容量
    int32_t m_s32ReferenceHistoryMs = 2000; ///< 参考历史保留时长
    int32_t m_s32PrerollMs = 2000;      ///< 近端预录缓存时长（P2，当前仅解析）
    AudioBargeInConfig m_stBargeIn;
    AudioDiagnosticsConfig m_stDiagnostics;
};

struct InteractionConfig {
    WorkspaceConfig m_stWorkspace;
    MemoryConfig m_stMemory;
    bool m_bEnabled = true;
    LlmConfig m_stLlm;
    AudioCaptureConfig m_stAudio;
    VadConfig m_stVad;
    AsrConfig m_stAsr;
    FaceConfig m_stFace;
    TtsConfig m_stTts;
    DialogConfig m_stDialog;
    VoiceCloneConfig m_stVoiceClone;
    AttentionConfig m_stAttention;
    AudioProcessingConfig m_stAudioProcessing;
};

struct AppConfig {
    SourceConfig m_stSource;
    PreprocessConfig m_stPreprocess;
    DeviceConfig m_stDevice;
    SchedulerConfig m_stScheduler;
    PipelineConfig m_stPipeline;
    std::vector<ModelConfig> m_vecModels;
    ReportConfig m_stReport;
    PreviewConfig m_stPreview;
    LoggingConfig m_stLogging;
    InteractionConfig m_stInteraction;

    /**
     * @fn findModel
     * @brief 按名称查找模型配置
     * @param[in] sName 模型名
     * @return 命中返回配置指针，否则返回 nullptr
     */
    const ModelConfig* findModel(const std::string& sName) const;
};

/**
 * @fn loadConfig
 * @brief 加载配置：先取默认值，再叠加 JSON 文件与环境变量覆盖
 * @param[in] sPath 配置文件路径
 * @param[out] stOut 输出配置
 * @param[out] sErr 错误或警告信息
 * @return true 成功
 */
bool loadConfig(const std::string& sPath, AppConfig& stOut, std::string& sErr);

/**
 * @fn configToJson
 * @brief 序列化生效配置（用于启动快照日志）
 * @param[in] stCfg 配置对象
 * @return JSON 字符串
 */
std::string configToJson(const AppConfig& stCfg);

}  // namespace nawa
// [AI-END]
