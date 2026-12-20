# 音频处理阶段验收记录

验收对象为 61e7946 之后的本机未提交工作树，含 src/audio/processing 及两个新增测试。结论为基础集成通过，P0 至 P4 整体验收未通过。本次未改产品实现或本地配置。

本记录保留首次验收的数据。后续修复和当前进度见[音频处理](audio-processing.md)，下列问题对应首次验收时的代码。

## 实测

- build 的 CMake 缓存中 NAWA_WITH_WEBRTC_APM=ON。重新执行 Ninja，CTest 通过 7/7，离线比较通过 32/32。固定种子 20261220，10 秒合成信号，16 kHz，160 样本一帧。
- 使用 scripts/test_wake_runtime.py 的临时副本，分别移除 interaction.audio_processing 和指定 backend=webrtc、system_loopback=false。使用真实麦克风、摄像头和播报，本地 HTTP 替身提供固定对话决策。两次均正常退出。未开启系统回环，未保存原始音频。
- 本机 configs/local.json 无该配置段。缺段对照中 /api/runtime/audio 返回 available=false，原因 audio processing not started。resolveAudioBackend 在未配置时返回 LEGACY。编译支持和运行启用是两个独立条件。
- 显式配置组的最后一个采样显示 processor=webrtc，处理 965 帧，丢包、丢帧均为零，处理器 P95 为 0.588 ms，P99 为 0.648 ms。该耗时仅覆盖处理器调用。45 次轮询中 6 次参考有效，采样包含静音时段，不能据此推断播放期覆盖率。delay_ms=-1，barge_actions=0。临时日志已清理，统计保留于此。

| 离线组 | 远端衰减 dB | 轻声输出 RMS | 双讲相关性 |
|---|---:|---:|---:|
| 旁路 | 0.00 | 0.00461 | 0.924 |
| AEC3 | 14.90 | 0.00446 | 0.796 |
| AEC3 + NS | 20.49 | 0.00122 | 0.749 |
| AEC3 + NS + AGC2 | 12.84 | 0.00450 | 0.714 |

NS 同时显著降低了轻声输出。现有断言允许相关性大于 0.5，无法证明近端语音可懂度。默认先保留 NS 和 AGC2 关闭，补真实讲话的 ASR 字错率和唤醒召回对照。

## 必须修复和复验

1. **严格模式缺少确认事件。** src/audio/processing/audio_processing.cpp 984–992 只填入时间、代次、播放状态和能量证据，未给 m_bKeywordHit 赋值。barge_in.cpp 92、108、135 依赖该标志，tests/test_audio_processing.cpp 522 手工注入。旧的 ASR 完整断句后 interrupt 仍可生效。需把 KWS 和可选声纹核验后的事件与当前播放代次绑定，补不直接构造命中标志的集成测试，验证同代次只停一次、过期事件无效、任务继续。
2. **会话音量恢复错误。** src/dialog/tts_sherpa.cpp 523–527、563 直接设置会话绝对增益并恢复到 1.0，audio_processing.cpp 883 停止也会设满。未保留用户原值，控制器给出的渐变时长也没被执行。以 25% 初始音量测正常结束、超时、切换和退出，确保按原音量相对衰减，用户中途手动调节后不覆盖。
3. **时间同步不足。** wasapi_capture.cpp 251 和 loopback_capture.cpp 235 未获取设备位置或 QPC。播放旁路在 audio_processing.cpp 843 以写入时刻标记。使用同一时基的采集、回环和实际播放时间，加入延迟、漂移、断流和重建代次测试。需实际启用回环测媒体和双讲。
4. **DSP 仍同步运行识别。** audio_processing.cpp 1007 → audio_track.cpp 213、233 → asr_sherpa.cpp drainSegments。断句时 KWS、声纹、ASR 可阻塞 DSP；自然模式还以输出 RMS ≥ 0.02 为近端证据，残余回声或噪声可能触发停播。分离有界识别队列，测积压、误打断和真实降音量 P95。
5. **回调生命周期风险。** audio_processing.cpp 685–698、712–724 在锁内复制回调后锁外执行，注册对象捕获裸 this。注销不能撤回已经复制的回调。改用受控生命周期或等待在途回调结束，验证播放中反复停止和重启。此项为代码审查风险，本次未复现崩溃。

## 剩余交付

对照 docs/audio-aec-handoff.md，补齐设备热切换与降级恢复、预录缓存、HTML 波形及受控录音。至少完成 100 句外放、30 分钟媒体、真人双讲、切换设备和无参考故障测试，分别报告误唤醒、漏唤醒、错误打断、实际降低音量延迟与 ASR 字错率。此前不能将短时硬件冒烟测试当作整体验收。

## 修复与复验记录（2026-12-20）

针对上文“必须修复和复验”5 项的处理：

1. **严格模式确认事件**：`SherpaRecognizer` 新增 `KeywordConfirmedHandler`，在 KWS 命中且可选声纹核验通过后、ASR 解码前触发；`audio_track` 将事件连同 `wakeRuntime().playbackGeneration` 交给 `AudioProcessingSession::notifyBargeInConfirmed`，DSP 仅接受当前播放代次的事件。新增会话集成测试（不直接构造 `m_bKeywordHit`）：旧代次事件无效、同代次只停一次、代次切换后旧事件无效、新代次可停，且音频处理任务继续运行。
2. **会话音量恢复**：`PlaybackVolume` 绑定 TTS 会话主音量时记录用户基准，duck/restore 按相对增益应用；`PlaybackGainRamp` 按动作 ramp 时长逐帧渐变；用户中途手动调节被识别为新基准；`close()` 恢复基准而非 1.0。新增 25% 基准下的正常结束、确认超时、代次切换、退出、用户中途调节与首次应用前调节断言。
3. **时间同步**：新增 `AudioDeviceTimeline`，WASAPI 采集与系统回环读取 `GetBuffer` 的设备位置、QPC 与缓冲标志，映射到共同单调时基，检测缺口/漂移/重建代次，时间戳异常外推并标记；回放 tap 改为预计实际出声时间（padding + `GetStreamLatency`）。新增延迟映射、连续包漂移、设备位置缺口、时间戳失效、代次重建测试；真实启用回环 15s 冒烟得到 `loopback_running=true`、`reference_source=loopback`、80/80 次采样参考有效、丢帧 0。
4. **DSP 与识别解耦**：处理后 PCM 进入有界识别队列（容量取 `preroll_ms`），独立 worker 执行 VAD/KWS/声纹/ASR；溢出丢最旧并记录计数、回调重置 VAD；自然模式近端证据改为绝对电平 + 参考比例（`outRms>=0.02` 且参考存在时 `outRms>=0.15*refRms`）。新增阻塞回调积压测试（DSP 在回调阻塞时继续处理、队列丢帧并上报不连续）与误打断判定测试。
5. **回调生命周期**：tap/gain 回调登记项带在途计数，注销等待已复制回调结束；`AudioProcessingSession` 停止时先停采集/DSP、等待识别 worker，再注销 tap 与释放处理器。新增在途回调注销等待测试与播放中反复停止/重启会话测试。

本轮验证：Debug 与 RelWithDebInfo 的 CTest 均 7/7；`nawa_audio_tests` 162/162；`nawa_audio_offline_compare` 32/32；`scripts/test_wake_runtime.py` 硬件冒烟退出码 0；显式回环冒烟通过（详见 `docs/audio-processing.md`）。以上仍不等同于 100 句外放、30 分钟媒体、真人双讲、真实 TTS 会话音量、设备切换与无参考故障矩阵的现场验收。
