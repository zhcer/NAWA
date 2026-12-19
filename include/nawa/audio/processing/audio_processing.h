/**
 * @file audio_processing.h
 * @brief 通用音频处理管线：有界队列、定长分帧、参考时间轴、可切换回声后端、指标与系统回环
 * @date 2026-12-20
 * @details P0 基础设施：采集与参考各自入队，由单线程 DSP 拉取处理；后端正向同一契约。
 */
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "nawa/config/config.h"
#include "nawa/audio/processing/barge_in.h"
#include "nawa/audio/processing/audio_timebase.h"

namespace nawa {

/// 统一处理域采样率（16 kHz 单声道 float）
constexpr int32_t kAudioProcessRate = 16000;

/// 回声处理后端
enum class EAudioBackend { LEGACY, BYPASS, WEBRTC };

/**
 * @struct AudioPacket
 * @brief 一块拥有所有权的 16 kHz 单声道 PCM 及时间/代次元数据
 */
struct AudioPacket {
    uint32_t m_u32Generation = 0;       ///< 设备/流代次
    uint64_t m_u64StreamId = 0;         ///< 流标识
    int32_t m_s32SampleRate = kAudioProcessRate;
    int32_t m_s32Channels = 1;
    int64_t m_s64StartFrame = 0;        ///< 流内起始采样帧
    int64_t m_s64QpcUs = 0;             ///< 单调时钟微秒
    int64_t m_s64SteadyMs = 0;          ///< 单调时钟毫秒（时间轴）
    int32_t m_s32Frames = 0;            ///< 每通道采样数
    uint32_t m_u32Flags = NAWA_AUDIO_FLAG_NONE;
    std::vector<float> m_vecPcm;        ///< 拥有所有权的 PCM
};

/**
 * @struct AudioFrame
 * @brief 定长处理帧（16 kHz 单声道）
 */
struct AudioFrame {
    int64_t m_s64StartFrame = 0;
    int64_t m_s64SteadyMs = 0;
    uint32_t m_u32Generation = 0;
    uint32_t m_u32Flags = NAWA_AUDIO_FLAG_NONE;
    std::vector<float> m_vecPcm;
};

/**
 * @class AudioPacketQueue
 * @brief 有界 PCM 包队列：非阻塞生产，溢出丢最旧并计数
 */
class AudioPacketQueue {
public:
    /**
     * @fn configure
     * @brief 设置容量（采样数）
     * @param[in] szMaxFrames 最大缓存采样数
     * @return 无
     */
    void configure(size_t szMaxFrames);
    /**
     * @fn push
     * @brief 非阻塞入队，满则丢弃最旧包
     * @param[in] stPacket 音频包
     * @return true 已入队
     */
    bool push(AudioPacket&& stPacket);
    /**
     * @fn tryPop
     * @brief 非阻塞取出一包
     * @param[out] stPacket 输出包
     * @return true 取到
     */
    bool tryPop(AudioPacket& stPacket);
    /**
     * @fn clear
     * @brief 清空队列
     * @return 无
     */
    void clear();
    /// 当前缓存采样数
    size_t depthFrames() const;
    /// 累计丢弃包数
    uint64_t droppedPackets() const;
    /// 累计丢弃采样数
    uint64_t droppedFrames() const;
    /// 配置容量（采样数）
    size_t capacityFrames() const { return m_szCapacity; }
    /// 历史峰值占用（采样数）
    size_t peakDepthFrames() const { return m_szPeakDepth; }

private:
    mutable std::mutex m_mu;
    std::deque<AudioPacket> m_deq;
    size_t m_szCapacity = 4800;
    size_t m_szDepth = 0;
    size_t m_szPeakDepth = 0;
    uint64_t m_u64DroppedPackets = 0;
    uint64_t m_u64DroppedFrames = 0;
};

/**
 * @class AudioFrameAssembler
 * @brief 不定长包 → 定长处理帧；跨包保留余数，discontinuity 重置
 */
class AudioFrameAssembler {
public:
    /**
     * @fn configure
     * @brief 设置每帧采样数
     * @param[in] s32FrameSamples 每帧采样数
     * @return 无
     */
    void configure(int32_t s32FrameSamples);
    /**
     * @fn reset
     * @brief 清空跨包余数与时间映射
     * @return 无
     */
    void reset();
    /**
     * @fn push
     * @brief 喂入一包，产出完整帧
     * @param[in] stPacket 音频包（16 kHz 单声道）
     * @param[out] vecOut 追加输出的定长帧
     * @return 无
     */
    void push(const AudioPacket& stPacket, std::vector<AudioFrame>& vecOut);
    /// 因不连续而丢弃的残余采样数
    uint64_t droppedPartial() const { return m_u64DroppedPartial; }

private:
    int32_t m_s32FrameSamples = 160;
    std::vector<float> m_vecCarry;
    int64_t m_s64CarryStartFrame = 0;
    int64_t m_s64CarrySteadyMs = 0;
    uint32_t m_u32Generation = 0;
    uint32_t m_u32Flags = NAWA_AUDIO_FLAG_NONE;
    uint64_t m_u64DroppedPartial = 0;
};

/**
 * @class AudioReferenceTimeline
 * @brief 参考信号时间轴：按单调时间保存最近若干秒，按时间窗切片并补零
 */
class AudioReferenceTimeline {
public:
    /**
     * @fn configure
     * @brief 设置保留时长
     * @param[in] s32HistoryMs 保留毫秒数
     * @return 无
     */
    void configure(int32_t s32HistoryMs);
    /**
     * @fn clear
     * @brief 清空历史
     * @return 无
     */
    void clear();
    /**
     * @fn add
     * @brief 追加一段 16 kHz 单声道参考
     * @param[in] stPacket 参考包
     * @return 无
     */
    void add(const AudioPacket& stPacket);
    /**
     * @fn slice
     * @brief 取时间窗内的参考，缺失部分补零
     * @param[in] s64BeginMs 起始毫秒
     * @param[in] s64EndMs 结束毫秒（不含）
     * @param[out] vecOut 输出采样
     * @return true 时间窗内有参考覆盖
     */
    bool slice(int64_t s64BeginMs, int64_t s64EndMs, std::vector<float>& vecOut) const;
    /// 最新参考包的时间戳（毫秒）
    int64_t newestMs() const;
    /// 在 nowMs 之前窗口内是否有参考
    bool hasRecent(int64_t s64NowMs, int64_t s64WindowMs) const;
    /// 当前保留的采样数
    size_t frames() const;

private:
    void trim(int64_t s64NowMs);
    mutable std::mutex m_mu;
    std::deque<AudioPacket> m_deq;
    int32_t m_s32HistoryMs = 2000;
    int64_t m_s64NewestMs = -1;
    size_t m_szFrames = 0;
};

/**
 * @class IAudioProcessor
 * @brief 回声处理后端契约：输入同帧的采集与参考，输出净化后的近端
 */
class IAudioProcessor {
public:
    virtual ~IAudioProcessor() = default;
    /**
     * @fn init
     * @brief 初始化
     * @param[in] stCfg 音频处理配置
     * @param[in] s32SampleRate 采样率
     * @param[in] s32FrameSamples 帧采样数
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    virtual bool init(const AudioProcessingConfig& stCfg, int32_t s32SampleRate,
                      int32_t s32FrameSamples, std::string& sErr) = 0;
    /**
     * @fn process
     * @brief 处理一帧
     * @param[in] pCapture 采集帧
     * @param[in] pReference 参考帧（可为 nullptr）
     * @param[in] s32Frames 帧采样数
     * @param[out] pOut 输出帧
     * @return true 成功
     */
    virtual bool process(const float* pCapture, const float* pReference, int32_t s32Frames,
                         float* pOut) = 0;
    /**
     * @fn reset
     * @brief 重置内部状态
     * @return 无
     */
    virtual void reset() = 0;
    /// 后端名
    virtual const char* name() const = 0;
};

/**
 * @fn createAudioProcessor
 * @brief 按后端创建处理器；不可用时返回 nullptr 并给出原因
 * @param[in] enBackend 后端
 * @param[out] sReason 不可用原因
 * @return 处理器实例
 */
std::unique_ptr<IAudioProcessor> createAudioProcessor(EAudioBackend enBackend, std::string& sReason);

/**
 * @fn createWebrtcProcessor
 * @brief 创建 WebRTC APM(AEC3) 处理器；未链接依赖时返回 nullptr 并给出原因
 * @param[out] sReason 不可用原因
 * @return 处理器实例
 */
std::unique_ptr<IAudioProcessor> createWebrtcProcessor(std::string& sReason);

/**
 * @fn resolveAudioBackend
 * @brief 解析配置到具体后端（auto 顺序：webrtc → legacy）
 * @param[in] stCfg 音频处理配置
 * @param[in] bEchoCancel 旧开关 echo_cancel 是否开启
 * @param[out] sReason 解析/降级原因
 * @return 解析出的后端
 */
EAudioBackend resolveAudioBackend(const AudioProcessingConfig& stCfg, bool bEchoCancel,
                                  std::string& sReason);

/// WebRTC APM 是否已链接（P0 默认关闭，后端不可用）
bool isWebrtcApmAvailable();

/**
 * @struct AudioMetricsSnapshot
 * @brief 音频处理指标快照（无原始内容）
 */
struct AudioMetricsSnapshot {
    std::string m_sBackend;
    std::string m_sReferenceSource;
    std::string m_sFallbackReason;
    bool m_bReferenceValid = false;
    bool m_bErleValid = false;
    bool m_bEndToEndValid = false;
    bool m_bNsEnabled = false;
    bool m_bAgc2Enabled = false;
    bool m_bClipWarning = false;
    int32_t m_s32Generation = 0;
    int64_t m_s64DelayMs = -1;
    float m_f32InputRms = 0.0F;
    float m_f32ReferenceRms = 0.0F;
    float m_f32OutputRms = 0.0F;
    float m_f32InputRmsP50 = 0.0F;
    float m_f32InputRmsP95 = 0.0F;
    float m_f32OutputRmsP50 = 0.0F;
    float m_f32OutputRmsP95 = 0.0F;
    float m_f32InputClipPct = 0.0F;
    float m_f32OutputClipPct = 0.0F;
    float m_f32ClipRate = 0.0F;
    float m_f32ReferenceActiveRatio = 0.0F;
    double m_d64ErleDb = 0.0;
    double m_d64EndToEndAttenuationDb = 0.0;
    size_t m_szQueueFrames = 0;
    size_t m_szQueueCapacity = 0;
    size_t m_szRecognitionQueueFrames = 0;
    size_t m_szRecognitionQueueCapacity = 0;
    size_t m_szRecognitionQueuePeakFrames = 0;
    uint64_t m_u64RecognitionDroppedFrames = 0;
    uint64_t m_u64RecognitionDroppedPackets = 0;
    uint64_t m_u64DroppedFrames = 0;
    uint64_t m_u64DroppedPackets = 0;
    uint64_t m_u64DroppedPartial = 0;
    uint64_t m_u64FramesProcessed = 0;
    uint64_t m_u64ErleValidFrames = 0;
    double m_d64ProcP50Ms = 0.0;
    double m_d64ProcP95Ms = 0.0;
    double m_d64ProcP99Ms = 0.0;
    bool m_bLoopbackRunning = false;
};

/**
 * @class AudioMetrics
 * @brief 指标累积：RMS、削波率、ERLE、队列与处理耗时分位数
 */
class AudioMetrics {
public:
    /**
     * @fn reset
     * @brief 清空
     * @return 无
     */
    void reset();
    /// 设置后端与参考来源
    void configure(const std::string& sBackend, const std::string& sReferenceSource,
                   const std::string& sFallbackReason, size_t szQueueCapacity);
    /// 更新队列与丢弃计数
    void setQueue(size_t szFrames, uint64_t u64DroppedFrames, uint64_t u64DroppedPackets);
    /// 设置代次
    void setGeneration(uint32_t u32Generation);
    /// 设置回环运行状态
    void setLoopbackRunning(bool bRunning);
    /// 设置降噪/自动增益开关（ERLE 仅在纯 AEC 时统计）
    void setEnhancements(bool bNs, bool bAgc2);
    /**
     * @fn recordFrame
     * @brief 记录一帧处理结果
     * @param[in] pIn 输入
     * @param[in] pRef 参考（可为空）
     * @param[in] pOut 输出
     * @param[in] s32Frames 采样数
     * @param[in] d64ProcMs 处理耗时
     * @param[in] bRefValid 参考是否有效
     * @param[in] bRefLoopback 参考是否来自回环
     * @return 无
     */
    void recordFrame(const float* pIn, const float* pRef, const float* pOut, int32_t s32Frames,
                     double d64ProcMs, bool bRefValid, bool bRefLoopback);
    /// 取快照
    AudioMetricsSnapshot snapshot() const;

private:
    /// 单帧窗口统计（不含原始音频）
    struct FrameStat {
        double m_d64InP = 0.0;
        double m_d64OutP = 0.0;
        double m_d64InRms = 0.0;
        double m_d64OutRms = 0.0;
        int32_t m_s32Samples = 0;
        int32_t m_s32InClip = 0;
        int32_t m_s32OutClip = 0;
        bool m_bRefActive = false;
        bool m_bErleEligible = false;
    };

    mutable std::mutex m_mu;
    std::string m_sBackend;
    std::string m_sReferenceSource;
    std::string m_sFallbackReason;
    bool m_bReferenceValid = false;
    bool m_bNsEnabled = false;
    bool m_bAgc2Enabled = false;
    int32_t m_s32Generation = 0;
    int64_t m_s64DelayMs = -1;
    float m_f32InputRms = 0.0F;
    float m_f32ReferenceRms = 0.0F;
    float m_f32OutputRms = 0.0F;
    float m_f32InputClipPct = 0.0F;
    float m_f32OutputClipPct = 0.0F;
    size_t m_szQueueFrames = 0;
    size_t m_szQueueCapacity = 0;
    uint64_t m_u64DroppedFrames = 0;
    uint64_t m_u64DroppedPackets = 0;
    uint64_t m_u64DroppedPartial = 0;
    uint64_t m_u64FramesProcessed = 0;
    uint64_t m_u64ErleValidFrames = 0;
    int64_t m_s64WindowSamples = 0;
    bool m_bLoopbackRunning = false;
    std::deque<double> m_deqProcMs;
    std::deque<FrameStat> m_deqFrames;
};

/**
 * @class PlaybackVolume
 * @brief 播报会话音量：保留用户基准，按相对增益应用，检测用户中途手动调节
 */
class PlaybackVolume {
public:
    /**
     * @fn bind
     * @brief 绑定底层读/写回调，记录当前会话音量为基准
     * @param[in] fnGet 读取当前会话主音量
     * @param[in] fnSet 写入当前会话主音量
     * @return 无
     */
    void bind(std::function<float()> fnGet, std::function<void(float)> fnSet);
    /**
     * @fn setRelativeGain
     * @brief 按相对基准的线性增益设置音量（1.0=基准）
     * @param[in] f32Relative 相对增益（0..1）
     * @return 无
     */
    void setRelativeGain(float f32Relative);
    /**
     * @fn unbind
     * @brief 解除绑定并恢复用户基准（含检测到的手动调节）
     * @return 无
     */
    void unbind();
    /// 当前基准增益
    float baseGain() const;
    /// 最近一次写入的实际增益
    float lastAppliedGain() const;

private:
    mutable std::mutex m_mu;
    std::function<float()> m_fnGet;
    std::function<void(float)> m_fnSet;
    float m_f32Base = 1.0F;
    float m_f32LastApplied = 1.0F;
    bool m_bAttached = false;
    bool m_bHasApplied = false;
};

/**
 * @class PlaybackGainRamp
 * @brief 相对增益渐变（duck/restore 按动作给出的 ramp 时长推进）
 */
class PlaybackGainRamp {
public:
    /// 复位到指定增益（停止/启动时用）
    void reset(float f32Gain = 1.0F);
    /**
     * @fn startRamp
     * @brief 从当前增益向目标渐变
     * @param[in] f32Target 目标相对增益
     * @param[in] s32RampMs 渐变时长（0 秒内到位）
     * @param[in] s64NowMs 当前单调毫秒
     * @return 无
     */
    void startRamp(float f32Target, int32_t s32RampMs, int64_t s64NowMs);
    /**
     * @fn update
     * @brief 推进渐变并返回当前增益
     * @param[in] s64NowMs 当前单调毫秒
     * @return 当前相对增益
     */
    float update(int64_t s64NowMs);
    /// 是否仍在渐变
    bool active() const { return m_bActive; }
    /// 当前相对增益
    float current() const { return m_f32Current; }

private:
    float m_f32Current = 1.0F;
    float m_f32Start = 1.0F;
    float m_f32Target = 1.0F;
    int64_t m_s64StartMs = 0;
    int32_t m_s32RampMs = 0;
    bool m_bActive = false;
};

/**
 * @class LoopbackCapture
 * @brief 默认渲染端点回环采集（16 kHz 单声道 float），独立线程与 COM 生命周期
 */
class LoopbackCapture {
public:
    LoopbackCapture();
    ~LoopbackCapture();
    /**
     * @fn start
     * @brief 打开默认渲染端点的回环并启动采集线程
     * @param[in] s32SampleRate 目标采样率
     * @param[in] fnHandler 采集块回调（16 kHz 单声道 float，单调毫秒）
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool start(int32_t s32SampleRate,
               std::function<void(const AudioCaptureChunk&)> fnHandler,
               std::string& sErr);
    /**
     * @fn stop
     * @brief 停止并释放资源（可重入）
     * @return 无
     */
    void stop();
    /// 是否运行中
    bool running() const;
    /// 流代次（每次 start 递增）
    uint32_t generation() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_upImpl;
};

/**
 * @struct AudioProcessingCallbacks
 * @brief 音频处理会话回调
 */
struct AudioProcessingCallbacks {
    /// 处理后的近端 PCM（DSP 线程回调，16 kHz 单声道）
    std::function<void(const float* pPcm, int32_t s32Frames, int64_t s64SteadyMs)> m_fnProcessed;
    /// 非致命提示（降级/回退）
    std::function<void(const std::string& sNotice)> m_fnNotice;
    /// 语音打断：停止当前播报（LLM/任务不受影响）
    std::function<void(const std::string& sReason)> m_fnBargeInStop;
    /// 识别输入不连续（队列溢出/采集断流/代次变化）：识别线程重置 VAD
    std::function<void(const std::string& sReason)> m_fnDiscontinuity;
};

/**
 * @class AudioProcessingSession
 * @brief 音频处理会话：采集/参考入队、单条 DSP 线程、参考选择与指标
 */
class AudioProcessingSession {
public:
    AudioProcessingSession();
    ~AudioProcessingSession();
    /**
     * @fn start
     * @brief 启动处理线程与参考源
     * @param[in] enBackend 已解析的后端
     * @param[in] stCfg 音频处理配置
     * @param[in] s32SampleRate 采集采样率（须为 16000）
     * @param[in] stCb 回调
     * @param[out] sErr 错误信息
     * @return true 成功
     */
    bool start(EAudioBackend enBackend, const AudioProcessingConfig& stCfg, int32_t s32SampleRate,
               AudioProcessingCallbacks stCb, std::string& sErr, bool bRequireKeyword = true);
    /**
     * @fn stop
     * @brief 停止并回收（可重入）
     * @return 无
     */
    void stop();
    /// 是否运行中
    bool running() const;
    /**
     * @fn pushCapture
     * @brief 采集线程写入一包（非阻塞）
     * @param[in] stPacket 采集包
     * @return 无
     */
    void pushCapture(AudioPacket&& stPacket);
    /// 指标快照
    AudioMetricsSnapshot metrics() const;
    /// 指标快照 JSON
    std::string snapshotJson() const;
    /**
     * @fn notifyBargeInConfirmed
     * @brief KWS 与可选声纹核验通过的事件；按播放代次绑定，旧代次事件丢弃
     * @param[in] u64Generation 事件发生时的播放代次
     * @return 无
     */
    void notifyBargeInConfirmed(uint64_t u64Generation);

private:
    void loop();
    void recognitionLoop();
    void pushReferencePacket(const AudioPacket& stPacket, bool bLoopback);
    std::string buildSnapshotJson() const;

    EAudioBackend m_enBackend = EAudioBackend::LEGACY;
    AudioProcessingConfig m_stCfg;
    AudioProcessingCallbacks m_stCb;
    std::unique_ptr<IAudioProcessor> m_upProcessor;
    std::unique_ptr<LoopbackCapture> m_upLoopback;
    AudioPacketQueue m_stCaptureQueue;
    AudioPacketQueue m_stRecognitionQueue;
    AudioReferenceTimeline m_stLoopbackTimeline;
    AudioReferenceTimeline m_stTapTimeline;
    AudioFrameAssembler m_stAssembler;
    AudioMetrics m_stMetrics;
    std::mutex m_muLoopback;
    std::atomic<bool> m_bRunning{false};
    std::atomic<bool> m_bStop{false};
    std::atomic<bool> m_bUseLoopback{false};
    std::atomic<bool> m_bUseTap{false};
    std::atomic<bool> m_bLoopbackOk{false};
    std::thread m_thLoop;
    std::thread m_thRecognition;
    int32_t m_s32SampleRate = kAudioProcessRate;
    int32_t m_s32FrameSamples = 160;
    std::atomic<int64_t> m_s64TapPackets{0};
    std::atomic<int64_t> m_s64LoopbackPackets{0};
    std::string m_sFallbackReason;
    BargeInController m_stBargeIn;
    bool m_bBargeEnabled = false;
    std::atomic<int64_t> m_s64LastTapMs{0};
    std::atomic<int32_t> m_s32BargeActions{0};
    std::atomic<bool> m_bNearEvidence{false};
    std::atomic<uint64_t> m_u64PlaybackGen{0};
    std::mutex m_muConfirm;
    std::deque<uint64_t> m_deqConfirmGen;
    PlaybackGainRamp m_stGainRamp;
    float m_f32LastAppliedGain = 1.0F;
    std::atomic<int64_t> m_s64LastTapEndMs{0};
};

/**
 * @fn setPlaybackTap
 * @brief 注册/清除 TTS 已提交播放 PCM 的参考回调（进程内单点）
 * @param[in] fn 回调：PCM（int16）、采样数、采样率
 * @return 无
 */
void setPlaybackTap(
    std::function<void(const int16_t* pPcm, int32_t s32Count, int32_t s32Rate, int64_t s64PlayAtMs)>
        fn);

/**
 * @fn publishPlaybackTap
 * @brief 播放线程发布已提交到渲染缓冲的 PCM
 * @param[in] pPcm PCM（int16）
 * @param[in] s32Count 采样数
 * @param[in] s32Rate 采样率
 * @param[in] s64PlayAtMs 预计首采样实际出声的单调毫秒；<=0 时用当前时刻
 * @return 无
 */
void publishPlaybackTap(const int16_t* pPcm, int32_t s32Count, int32_t s32Rate,
                        int64_t s64PlayAtMs = 0);

/**
 * @fn setPlaybackGainHook
 * @brief 注册/清除播报增益控制（TTS 会话音量），供打断 duck/restore 使用
 * @param[in] fn 相对基准的线性增益 0..1 回调（1.0=用户原音量）
 * @return 无
 */
void setPlaybackGainHook(std::function<void(float f32Gain)> fn);

/**
 * @fn applyPlaybackGain
 * @brief 应用播报相对增益（相对用户基准，1.0=原音量）
 * @param[in] f32Gain 相对线性增益
 * @return 无
 */
void applyPlaybackGain(float f32Gain);

/**
 * @fn setAudioRuntimeSnapshot
 * @brief 更新 /api/runtime/audio 的快照 JSON
 * @param[in] sJson 快照
 * @return 无
 */
void setAudioRuntimeSnapshot(const std::string& sJson);

/**
 * @fn audioRuntimeSnapshotJson
 * @brief 读取音频处理运行时快照 JSON（无会话时返回可用性说明）
 * @return JSON 字符串
 */
std::string audioRuntimeSnapshotJson();

}  // namespace nawa
