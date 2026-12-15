/**
 * @file ivoice_clone.h
 * @brief 音色克隆服务：录一段麦克风声音 → 落盘 wav → 识别参考文本 → 生成音色档案
 * @date 2026-12-18
 * @details 采集线程只负责往缓冲里塞样本（acceptPcm），对话线程负责 begin/finish，
 *          两者用互斥锁隔开；识别沿用 SenseVoice（与 ASR 同一条链路）
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "nawa/config/config.h"
#include "nawa/dialog/voice_profile.h"

namespace nawa {

/**
 * @struct VoiceCloneResult
 * @brief 一次克隆尝试的结果
 */
struct VoiceCloneResult {
    bool m_bOk = false;
    std::string m_sError;
    VoiceProfile m_stProfile;
    int32_t m_s32Samples = 0;     ///< 参考音采样数（16k 单声道）
    int32_t m_s32LatencyMs = 0;   ///< 落盘 + 识别耗时
};

/**
 * @class IVoiceCloneService
 * @brief 音色克隆服务
 */
class IVoiceCloneService {
public:
    /**
     * @fn ~IVoiceCloneService
     * @brief 析构函数
     * @return 无
     */
    virtual ~IVoiceCloneService() = default;

    /**
     * @fn loadSaved
     * @brief 读取音色库里「当前生效」的档案
     * @return 档案；没有生效音色或参考音已丢失时 m_bValid = false
     */
    virtual VoiceProfile loadSaved() const = 0;

    /**
     * @fn loadDefault
     * @brief 读取仓库自带的默认音色档案
     * @return 档案；未配置默认档案或参考音丢失时 m_bValid = false
     * @details 个人档案缺失时的回退：新克隆仓库开箱就带一份默认参考音
     */
    virtual VoiceProfile loadDefault() const = 0;

    /**
     * @fn defaultProfilePath
     * @brief 仓库自带默认档案的路径
     * @return 路径；未配置时为空串
     */
    virtual std::string defaultProfilePath() const = 0;

    /**
     * @fn setRecordName
     * @brief 指定下一次录制的音色名字
     * @param[in] sName 名字（用户说的「这台声音叫什么」）；空 = 自动按时间命名
     * @return 无
     * @details 同名的音色会被覆盖（旧参考音留 .bak）；不同名字各存一份，互不影响
     */
    virtual void setRecordName(const std::string& sName) = 0;

    /**
     * @fn listVoices
     * @brief 列出音色库里的全部音色
     * @return 档案列表（按录制时间倒序）
     */
    virtual std::vector<VoiceEntry> listVoices() const = 0;

    /**
     * @fn selectVoice
     * @brief 切换当前生效的音色
     * @param[in] sName 名字；空串表示不用个人音色（回退默认）
     * @return true 切换成功
     */
    virtual bool selectVoice(const std::string& sName) = 0;

    /**
     * @fn removeVoice
     * @brief 从音色库删除一个音色
     * @param[in] sName 名字
     * @return true 删除成功或本来就没有
     */
    virtual bool removeVoice(const std::string& sName) = 0;

    /**
     * @fn activeVoice
     * @brief 当前生效的个人音色名
     * @return 名字；空表示用默认音色
     */
    virtual std::string activeVoice() const = 0;

    /**
     * @fn beginRecord
     * @brief 开始录制（清空缓冲，准备接收 acceptPcm）
     * @return 无
     */
    virtual void beginRecord() = 0;

    /**
     * @fn acceptPcm
     * @brief 采集线程旁路送样本（采样率须与 audio.sample_rate 一致）
     * @param[in] pSamples 采样
     * @param[in] s32Count 数量
     * @return 无
     */
    virtual void acceptPcm(const float* pSamples, int32_t s32Count) = 0;

    /**
     * @fn recording
     * @brief 是否正在录制
     * @return true 录制中
     */
    virtual bool recording() const = 0;

    /**
     * @fn recordDone
     * @brief 是否已录满设定时长
     * @return true 录满
     */
    virtual bool recordDone() const = 0;

    /**
     * @fn finishRecord
     * @brief 结束录制：去静音 → 写 wav → 识别参考文本 → 存档案
     * @return 结果（失败时 m_sError 说明原因）
     */
    virtual VoiceCloneResult finishRecord() = 0;

    /**
     * @fn cloneFromWav
     * @brief 用现成 wav 直接克隆（调试/测试，不经过麦克风）
     * @param[in] sWavPath 16bit 单声道 wav
     * @return 结果
     */
    virtual VoiceCloneResult cloneFromWav(const std::string& sWavPath) = 0;

    /**
     * @fn clearProfile
     * @brief 不用个人音色（清掉生效指针，回退默认音色）
     * @return true 成功
     * @details 只改指针，音色库里的档案都留着，还能再切回来
     */
    virtual bool clearProfile() = 0;

    /**
     * @fn profilePath
     * @brief 档案文件路径
     * @return 路径
     */
    virtual std::string profilePath() const = 0;

    /**
     * @fn referencePath
     * @brief 参考音 wav 输出路径
     * @return 路径
     */
    virtual std::string referencePath() const = 0;
};

/**
 * @fn createVoiceCloneService
 * @brief 创建音色克隆服务
 * @param[in] stClone 克隆配置
 * @param[in] stAudio 采集配置（取采样率）
 * @param[in] stVad VAD 配置（识别用）
 * @param[in] stAsr ASR 配置（取参考文本用）
 * @return 实例
 */
std::unique_ptr<IVoiceCloneService> createVoiceCloneService(const VoiceCloneConfig& stClone,
                                                           const AudioCaptureConfig& stAudio,
                                                           const VadConfig& stVad,
                                                           const AsrConfig& stAsr);

}  // namespace nawa
// [AI-END]
