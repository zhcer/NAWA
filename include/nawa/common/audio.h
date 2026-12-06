/**
 * @file audio.h
 * @brief 音频数据流占位：AudioChunk 与音频事件结构
 * @date 2026-12-06
 * @details TODO(audio)：当前仅预留接口，NAWA_WITH_AUDIO 关闭时零开销
 */
// [AI-BEGIN]
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "nawa/common/types.h"

namespace nawa {

// TODO(audio): 仅定义数据结构，采集与解码暂不实现；通过 NAWA_WITH_AUDIO 编译开关关闭，
// 保证流水线结构完整且运行期零开销。
struct AudioChunk {
    TimePoint m_tpTs{};
    uint32_t m_u32SampleRate = 0;
    uint16_t m_u16Channels = 0;
    uint32_t m_u32Frames = 0;
    std::shared_ptr<const Buffer> m_spPcm;
};

// TODO(audio): 计划实现 WASAPI（Windows）与 GStreamer/ALSA（嵌入式），
// 当前仅有空实现占位。
class IAudioSource {
public:
    /**
     * @fn ~IAudioSource
     * @brief 析构函数
     * @return 无
     */
    virtual ~IAudioSource() = default;

    /**
     * @fn open
     * @brief 打开音频源
     * @param[in] sUri 音频源地址
     * @return true 成功
     */
    virtual bool open(const std::string& sUri) = 0;

    /**
     * @fn readNext
     * @brief 读取下一个音频块
     * @param[out] stChunk 输出音频块
     * @return true 成功
     */
    virtual bool readNext(AudioChunk& stChunk) = 0;

    /**
     * @fn close
     * @brief 关闭音频源
     * @return 无
     */
    virtual void close() = 0;
};

}  // namespace nawa
// [AI-END]
