# 音频处理（回声参考 / 系统回环 / 可切换后端）

> 2026-12-20 更新。整体架构见[工程设计](DESIGN.md)，语音入口见[唤醒与按需推理](wake-runtime.md)。

## 当前状态

| 项 | 状态 |
|---|---|
| 音频包/有界队列/10ms 定长分帧/参考时间轴 | ✅ 已实现并单测 |
| 后端切换：`bypass` / `legacy` | ✅ 实现（`legacy` 沿用旧音频轨路径） |
| AEC3（WebRTC APM）后端 | ✅ 已接通（webrtc-audio-processing 1.3 预编译包，需显式 `NAWA_WITH_WEBRTC_APM=ON`）；`auto` 在链接后选 webrtc，否则 legacy 并给出原因 |
| WASAPI 系统回环参考 | ✅ 已实现（独立线程/COM，16k 单声道 float；打开失败回退 TTS 旁路并记录原因） |
| TTS 已提交 PCM 参考（tap） | ✅ 已接入：`ReleaseBuffer` 成功后才计入参考 |
| 指标 + `/api/runtime/audio` | ✅ RMS/削波/ERLE(条件有效)/队列/丢帧/耗时分位数；P1 已分列纯 AEC ERLE、端到端衰减、窗口 RMS 与削波告警 |
| 降噪 / AGC2（P1） | 🟡 指标分列与四组离线对照完成（合成信号）；NS/AGC2 真实设备质量与 ASR 影响未验收 |
| 双讲打断（P2） | 🟡 状态机 + 确认事件（KWS/声纹后按播放代次绑定）+ 相对音量渐变 + 异步识别队列已接入；未做近端预录缓存与真实双讲验收 |
| 多设备/声纹降级（P3） | ⏸ 仅回环→tap→无参考的选择链 |
| 波形面板 / 诊断录音（P4） | ⏸ 未实现 |
| 参考延迟估计 / AEC 对齐 | ⏸ `delay_ms` 恒为 -1（待 AEC3 估计算法） |

## AEC3 依赖（已接入，2026-12-20）

- 版本与来源：webrtc-audio-processing **1.3**（freedesktop 源码裁剪包，BSD-3-Clause / WebRTC 许可）；
  Windows 预编译包来自 balacoon/webrtc_audio_processing release 1.3（`win_webrtc.tar.gz`，
  sha256 `61AD3FC56EFF9D44C288B396342ABAB0CAEC5F1A05E9D17FFC55B4C48602F108`），
  解包到 `C:\deps\webrtc-apm\pkg\win_webrtc`（`include/webrtc-audio-processing-1`、`include/absl`、
  `lib/webrtc-audio-processing-1.lib`、`bin/webrtc-*-1-3.dll`）。预编译包未附 LICENSE 文件，发布前需按上游补核验。
- 构建：`-DNAWA_WITH_WEBRTC_APM=ON -DNAWA_WEBRTC_APM_ROOT=C:/deps/webrtc-apm/pkg/win_webrtc`（默认 OFF）。
  CMake 检查头/库/absl 头，定义 `NAWA_WITH_WEBRTC_APM=1` 与 `WEBRTC_WIN`，链接 `webrtc-audio-processing-1.lib` + `winmm`，
  并把 `bin/*.dll` 拷到 exe 目录。`frame_ms` 必须为 10（160 采样）；否则 `WebrtcProcessor::init` 报错。
- CRT/ABI：预编译 DLL 只依赖 `KERNEL32.dll`/`WINMM.dll`（内部静态 CRT）；跨边界只传 POD（`StreamConfig`、`Config`、
  `float*` 数组），引用计数对象由 DLL 内 `Release()` 销毁；Debug `/MDd` 与 Release `/MD` 的 Nawa 工程均已验证（见下）。

## 配置（`interaction.audio_processing`，重启生效）

未出现该段时音频轨完全沿用旧路径（兼容旧配置）。出现后：

| 字段 | 默认 | 说明 |
|---|---|---|
| `backend` | `auto` | `auto`：链接 APM 时选 webrtc，否则 legacy（写原因）；`bypass`：走新管线但不做回声抵消（用于对照/验证时间轴）；`legacy`：旧路径；`webrtc`：不可用时明确降级为 legacy 并记录原因 |
| `reference` | `auto` | `auto`：开启 `system_loopback` 时回环优先，否则 TTS 旁路；`loopback` / `playback` / `none` |
| `system_loopback` | `false` | 是否允许采集默认渲染端点回环；`reference=playback|none` 时不打开 |
| `noise_suppression` / `agc2` | `false` | P1 开关：映射 APM `noise_suppression` 与 `gain_controller2`（含 `adaptive_digital`）；仅 webrtc 后端生效 |
| `frame_ms` | `10` | 处理帧长（5..20ms） |
| `queue_ms` | `300` | 采集队列容量（采样缓冲），溢出丢最旧并计数 |
| `reference_history_ms` | `2000` | 参考历史保留 |
| `preroll_ms` | `2000` | 近端预录缓存时长（P2 预留）；当前也作为识别队列容量（毫秒采样缓冲） |
| `barge_in.{enabled,candidate_ms,duck_db,confirm_timeout_ms,restore_ms}` | true/120/-12/1200/150 | P2 已接入：duck 相对用户原音量、restore 按 `restore_ms` 渐变；严格模式需 KWS+声纹确认 |
| `diagnostics.{waveform_seconds,recording_enabled,max_record_seconds}` | 10/false/30 | P4 预留；原始录音默认关闭 |

校验失败会指出具体字段并拒绝启动（不会悄悄降级）。

### 示例（本地实验配置，勿入库）

```json
"interaction": {
  "audio_processing": {
    "backend": "bypass",
    "reference": "auto",
    "system_loopback": true
  }
}
```

说明：`bypass` 只验证采集→分帧→参考→指标→VAD/ASR 的时间轴与降级链，不降低回声；要真正抵消回声需链接 APM 并选 `webrtc`/`auto`；`legacy` 路径保留旧的 `wakeRuntime` cancel 与文本域防线。

## 参考链与时间轴

- 采集（WASAPI 16k 单声道 → `AudioPacket`，单调毫秒时间戳）与参考各自入队；单线程 DSP 按 10ms 帧拉取处理，处理后 PCM 进入有界识别队列，由独立 worker 线程送 VAD/KWS/声纹/ASR（容量取 `preroll_ms`，溢出丢最旧并重置 VAD）。
- 采集与回环都读取 WASAPI `GetBuffer` 的设备位置/QPC 与缓冲标志：QPC 映射为共同单调时基，设备位置检测缺口/漂移，首包与代次重建标 `DISCONTINUITY`，时间戳异常外推并标 `TIMESTAMP_INVALID`。
- TTS 回放参考按预计实际出声时间（当前渲染缓冲 padding + `GetStreamLatency`）标记，不再用写入时刻；参考时间轴按播放代次切换时清空。
- 参考选择：回环有最近 500ms 数据时用回环；否则用 TTS tap；都没有时 `reference_valid=false`。
- 回环只用于本地 DSP，不写普通日志、不送 LLM。
- 采集中断/时间戳异常/不连续会清跨包余数并计数（`dropped_partial`），避免拼接不连续语句。

## 观测

`GET /api/runtime/audio`（仅本机回环，`no-store`）：返回 `available/running/backend/processor/configured_backend/reference_config/reference_source/reference_valid/fallback_reason/loopback_running/playback_tap/generation/input_rms/reference_rms/output_rms/input_clip_pct/output_clip_pct/erle_db/queue_frames/queue_capacity/recognition_queue_frames/recognition_queue_capacity/recognition_queue_peak_frames/recognition_dropped_frames/recognition_dropped_packets/dropped_frames/dropped_packets/dropped_partial/frames_processed/proc_p50_ms/proc_p95_ms/proc_p99_ms/barge_enabled/barge_state/barge_duck_db/barge_actions/near_end_evidence/barge_generation`。无会话时返回 `{"available":false,...}`。

ERLE 仅在参考有效、参考 RMS>0.001、采集 RMS<0.02 且输入/输出非零时计算，否则为 null（不等同纯 AEC 指标）。

## P1 指标口径与四组离线对照（已实现，2026-12-20）

### 指标口径

- 统计窗口：最近 6 秒（按采样数裁剪）；`frames_processed` 与 `erle_valid_frames` 为累计计数，与窗口分离。
- `erle_db`：**纯 AEC** 口径。仅当后端为 `webrtc` 且 `noise_suppression`/`agc2` 均关闭，且该帧「参考有效、参考 RMS>0.001、采集 RMS<0.02、输入/输出功率非零」时计入窗口；返回窗口内合格帧的 `10log10(Σ输入功率/Σ残留功率)`，无合格帧返回 null。`bypass` 或开启 NS/AGC2 时恒为 null。
- `end_to_end_attenuation_db`：**AEC + NS + AGC2** 的总衰减，单独字段。使用与 ERLE 相同的窗口和帧条件（参考有效、参考 RMS>0.001、采集 RMS<0.02、输入/输出非零），但允许 NS/AGC2 开启；无数据返回 null，不得与 `erle_db` 混用。
- `reference_active_ratio`：6 秒窗口内「参考有效且参考 RMS>0.001」的帧占比。
- `erle_valid_frames`：累计进入 ERLE 统计的合格帧数（不受窗口淘汰影响）。
- `input_rms_p50`/`input_rms_p95`/`output_rms_p50`/`output_rms_p95`：6 秒窗口内逐帧 RMS 的 P50/P95；`input_rms`/`reference_rms`/`output_rms` 仍为最近一帧值。
- `ns_enabled`/`agc2_enabled`：实际配置开关。
- `clip_rate`：6 秒窗口内削波样本数（输入+输出，`|x|≥0.999`）占输入输出样本总数的比例（0..1）；`clip_warning` 仅在 `clip_rate>0` 时为 true。`input_clip_pct`/`output_clip_pct` 保留最近一帧百分比。
- AGC2 需同时打开 `gain_controller2.enabled` 与 `adaptive_digital.enabled`；只开总开关时 APM 不做增益调整（本轮修正）。

### 四组离线对照

命令：`.\build\nawa_audio_offline_compare.exe`（CTest 名 `nawa_audio_offline_compare`；Debug 与 RelWithDebInfo 数值一致，proc 计时略有差异）。

合成输入：16 kHz/10 ms、10 s、固定种子 `20261220`；3 抽头回声（30/55/95 ms，系数 0.45/0.18/0.08），近端包含双讲、轻声短句（0.012）、大音量短促段（0.95）与本底噪声；四组使用同一输入并各自重建处理器。`far_att` 为远讲段（1.0–2.8 s、5.4–7.2 s）输入/输出功率比；`quiet`/`dt` 为轻声近端段与双讲段，`corr` 为输出与干净近端在 ±30 ms 时延搜索下的最大相关系数（`@` 后为最佳时延）；输入 RMS 窗口 P50/P95 四组相同（0.00943/0.03626），输入削波率约 0.0004。

| 组 | far_att (dB) | erle_db | e2e_db | ref_active | erle_frames | out_rms P50/P95 | clip_rate | 轻声 out/corr | 双讲 out/corr | proc P50 (ms) |
|---|---|---|---|---|---|---|---|---|---|---|
| bypass | 0.00 | null | 0.00 | 0.667 | 0 | 0.00943/0.03626 | 0.0004 | 0.00461/0.927@0ms | 0.01984/0.924@0ms | 0.0000 |
| AEC3 | 14.90 | 10.29 | 10.29 | 0.667 | 573 | 0.00163/0.02478 | 0.0004 | 0.00446/0.711@8ms | 0.01567/0.796@8ms | 0.061 |
| AEC3+NS | 20.49 | null | 12.60 | 0.667 | 0 | 0.00038/0.02118 | 0.0003 | 0.00122/0.700@14ms | 0.01278/0.749@14ms | 0.068 |
| AEC3+NS+AGC2 | 12.84 | null | 9.19 | 0.667 | 0 | 0.00131/0.02838 | 0.0004 | 0.00450/0.700@14ms | 0.03346/0.714@14ms | 0.086 |

离线结论（仅合成信号，不等同真实房间/设备验收）：

- `bypass` 精确透传；纯 AEC 的 `erle_db` 与总衰减在旁路下均为 0/不在统计口径内。
- AEC3 独立段回声衰减 14.90 dB，窗口纯 AEC ERLE 10.29 dB；轻声与双讲输出相对干净近端的相关系数 0.711/0.796（最佳时延 8 ms）。
- NS 让远讲段衰减升到 20.49 dB，轻声段输出 RMS 降到 0.00122，但轻声/双讲相关降至 0.700/0.749（最佳时延 14 ms）；是否伤 ASR 需真实录音判断。
- AGC2 把轻声段输出抬到 0.00450、双讲段抬到 0.03346，同时放大残余回声，因此总衰减降到 9.19 dB；不能用纯 AEC ERLE 评价 AGC2 组。大音量输入削波在四组都存在（`clip_warning=true`），AGC2 未消除采集端削波。
- 本对照未启用额外 RNNoise（避免与 APM NS 重复降噪）；设备驱动自带语音增强是否可关闭、真实录音/ASR 质量与召回影响，仍需现场记录。

## 验收修复（2026-12-20）

- **严格模式确认事件**：`asr_sherpa` 在 VAD 段通过 `admit`（KWS 命中且可选声纹核验通过）后、ASR 解码前触发 `KeywordConfirmedHandler`；`audio_track` 把事件连同当前 `wakeRuntime().playbackGeneration` 交给 `AudioProcessingSession::notifyBargeInConfirmed`；DSP 线程只接受与当前播放代次相同的事件。同代次只 STOP 一次，旧代次事件在代次切换后丢弃，任务/LLM 路径不受停播回调影响。
- **会话音量恢复**：`PlaybackVolume` 在绑定 TTS 会话主音量时记录用户基准（25% 场景即 0.25）；duck/restore 用相对基准的线性增益，`PlaybackGainRamp` 按动作给出的 ramp 时长逐帧渐变；用户中途手动调节会被识别为新基准，不覆盖其值；`close()`/退出恢复基准而非 1.0。
- **时间同步**：`AudioDeviceTimeline` 用 QPC 映射首采样单调毫秒、设备位置检测缺口/漂移、首包与重建代次标断流、时间戳异常外推；`wasapi_capture` 与 `loopback_capture` 读取 `GetBuffer` 的设备位置/QPC/缓冲标志；回放 tap 使用预计实际出声时间（渲染缓冲 padding + `GetStreamLatency`）。
- **DSP 不阻塞识别**：处理后的 PCM 进入有界识别队列（容量取 `preroll_ms`），独立识别 worker 执行 VAD/KWS/声纹/ASR；队列溢出丢最旧、记录 `recognition_dropped_*` 并回调重置 VAD；自然模式近端证据改为 `outRms>=0.02` 且参考存在时 `outRms>=0.15*refRms`，降低残余回声/噪声误触发。
- **回调生命周期**：tap/gain 回调登记项带在途计数；`setPlaybackTap(nullptr)`/`setPlaybackGainHook(nullptr)` 等待已复制回调执行完；session 停止顺序为停采集/DSP、等识别 worker、再注销回调和释放处理器。

## 验证（2026-12-20）

### 本轮验收修复（2026-12-20）

- `ctest --test-dir build --output-on-failure`（Debug，APM=ON）：7/7；`nawa_audio_tests` 162/162 断言（新增时间基、相对音量/渐变、回调在途等待、严格打断集成、异步识别队列与误打断证据断言），`nawa_audio_offline_compare` 32/32。
- `ctest --test-dir build-release --output-on-failure`（RelWithDebInfo，APM=ON）：7/7；`nawa_audio_tests` 162/162，`nawa_audio_offline_compare` 32/32。
- 硬件整机冒烟 `python -X utf8 scripts/test_wake_runtime.py` 退出码 0（未启用新音频处理段；摄像头/麦克风/扬声器 + 本地模型替身）。
- 显式回环冒烟（template 临时配置 `backend=webrtc`、`system_loopback=true`，15s）：`backend=webrtc`、`processor=webrtc`、`loopback_running=true`、`reference_source=loopback`、`reference_valid` 在 80/80 次采样中为 true、`fallback_reason=""`、最大 `frames_processed=1421`、识别队列容量 32000、峰值 1120、丢帧 0，进程退出码 0。该冒烟证明回环启用与参考有效，不等于 30 分钟媒体/真人双讲验收。
- 未重新构建 `build-noapm`。

### 本轮 P1（2026-12-20）

- `ctest --test-dir build --output-on-failure`（Debug，`NAWA_WITH_WEBRTC_APM=ON`）：7/7 通过；`nawa_audio_tests` 103/103 断言（新增 P1 指标分列/窗口/削波/快照字段断言），`nawa_audio_offline_compare` 32/32。
- `ctest --test-dir build-release --output-on-failure`（RelWithDebInfo，APM=ON）：7/7 通过；`nawa_audio_offline_compare` 32/32；四组数值与 Debug 一致（proc P50 计时差异）。
- 本轮未重建 `build-noapm`；离线对照工具在未链接 APM 时跳过 AEC 三组并标注不可用（代码路径保留）。

### 此前记录（P0/P2 阶段）

- `ctest --test-dir build --output-on-failure`（Debug，`NAWA_WITH_WEBRTC_APM=ON`）：6/6 通过；`nawa_audio_tests` 79 断言（队列/分帧/时间轴/旁路/后端解析/指标/会话 tap/合成 AEC3/打断状态机/NS+AGC2 开关冒烟）。
- `ctest --test-dir build-release --output-on-failure`（RelWithDebInfo，APM=ON）：6/6 通过（含新增打断断言）。
- `ctest --test-dir build-noapm --output-on-failure`（默认 OFF，未链接 APM）：6/6 通过；`auto`/`webrtc` 按预期回退 legacy 并给原因，合成 AEC3 用例跳过。
- 合成 AEC3 用例（Debug 与 Release 数值一致）：远端参考延迟 3 帧 × 0.5 被采集，稳态段能量 in=0.0320343 → out=4.18347e-05（约 28.8dB 衰减，纯离线合成、无近端，不等同真实房间验收）。
- 离线唤醒：`python -X utf8 scripts/test_wake_audio.py` 退出码 0；硬件整机测试 `python -X utf8 scripts/test_wake_runtime.py` 退出码 0（旧配置走 legacy 路径，摄像头/麦克风/扬声器 + 本地模型替身）。
- 硬件冒烟 A（`backend=bypass, system_loopback=true`）：9s 运行，`GET /api/runtime/audio` 返回 `backend=bypass`、`loopback_running=true`、`frames_processed=438`、退出码 0。
- 硬件冒烟 B（`backend=webrtc, system_loopback=true`）：9s 运行，`GET /api/runtime/audio` 返回 `backend=webrtc`、`processor=webrtc`、`loopback_running=true`、`loopback_packets=456`、`reference_source=loopback`、`reference_valid=true`、`frames_processed=433`、处理耗时 P50 0.0611ms / P95 0.1426ms / P99 0.1979ms、`fallback_reason=""`、退出码 0；ERLE 仅 0.038dB（当时接近静默，不能当作 AEC 效果证据）。本轮追加冒烟返回 `barge_enabled=true`、`barge_state=idle`、`barge_duck_db=0.0`（无播放，属预期）。
- 未验证：真实播放时回环参考关联与延迟、30 分钟媒体外放、100 句外放误唤醒、真人双讲（含 300ms 首次降音量 P95）、房间混响/蓝牙延迟/削波/长时间漂移、Release 现场整机、NS/AGC2 在真实录音/ASR 上的质量与召回影响、真实 TTS 会话上 25% 初始音量与用户中途调节、设备热切换与无参考故障矩阵。

## 下一步

1. AEC3 现场验证：真实外放单讲/双讲、房间混响、蓝牙延迟、削波、长时间漂移；补齐延迟估计（当前 `delay_ms` 恒为 -1）与 ERLE 条件口径校准。
2. P1 真实验收：用用户真实录音/ASR 复跑四组对照，评估 NS/AGC2 对轻声、短句、双讲与字错率的影响，再决定默认开关与 AGC2 目标电平；记录设备驱动自带语音增强。
3. P2 真实验收：近端预录缓存、真人双讲/媒体外放下的误打断与实际降音量 P95、KWS/声纹确认在真实模型链路上的延迟；补齐近端预录与按代次失效。
4. P3：多设备切换与声纹降级细节。
5. P4：实时监控音频区与波形包络（4 条同时间轴峰值/RMS），受控诊断录音默认关闭。
