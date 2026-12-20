# 唤醒和按需推理

## 使用

在 Windows 项目根目录运行以下命令安装声学模型。已有 VAD、SenseVoice、ZipVoice 和视觉模型继续使用原有路径。可选参数 -Speaker 安装声纹网络，安装本身不会建立个人声纹。脚本校验下载文件的 SHA256。

~~~powershell
./scripts/fetch_wake_models.ps1 -Speaker -Asr
build/nawa.exe --config configs/local.json
~~~

本机启用严格唤醒。可以说“娜娃，你能看见我吗”，也可按 Ctrl+Alt+N 开启语音会话。快捷键由运行中的主循环检测。默认 30 秒内可连续说话，语音回合完成后重新计时。播报时请带名字插话，或用快捷键停止播报。打字不需要先唤醒。关闭 interaction.audio.enabled 可停用麦克风。

## 配置

以下字段位于 interaction.asr。重启生效。

| 字段 | 作用 |
|---|---|
| strict_wake | 启用声学关键词检测。模板为 false，便于未安装模型时使用旧评分模式。启用后若模型加载失败则停用语音并记录错误 |
| keywords | 用换行分隔的拼音 token 序列和标签，需符合 KWS 词表。旧 attention.wake_names 仅用于评分模式 |
| wake_vad_threshold / wake_min_speech_ms | 唤醒识别器专用语音门槛，模板为 0.32 和 128 ms，旧配置未指定时沿用 vad。普通离线转写不受影响 |
| kws_threshold | 关键词门槛，默认 0.15。降低可能增加误唤醒 |
| kws_retry_speed | 待机或会话短句未命中时按该速度复查前 1.5 秒，模板为 0.78，设 1 禁用。重采样也会改变音高。播报重叠段不复查，声纹和完整转写使用原速。KWS 调用计数按语音段统计 |
| kws_dir | 默认 models/kws，使用中文 Zipformer mobile 模型 |
| speaker_reference | 可选本人清晰的 16 kHz 单声道 WAV 路径，留空不做声纹比对。请放在受忽略的 configs/voice/ 下。启动时提取参考向量，仅保存在进程内 |
| speaker_model / speaker_threshold | 声纹模型和余弦相似度阈值，默认 0.55。需用本人和其他人的录音校准，不作为身份认证 |
| gaze_wake | 严格模式配置声纹参考后，可选允许连续两次朝向摄像头且声纹通过时免叫名字。播报重叠段仍需关键词 |
| echo_cancel | 以 Sherpa 合成器送入 WASAPI 的 PCM 为参考，按块估计延迟和增益，抵消强相关分量。主要处理直达回声，多径、混响及未接入参考的其他播放器仍可能残留 |
| adaptive_vision | 待机人脸检测约每秒一次，发现人脸后仅在语音会话或明确的观察请求中做表情估计。YOLO 仅由 perception.objects 触发。关闭后按原帧间隔运行 |
| proactive_return | 默认关闭。连续离开至少 60 秒再出现时，空闲才允许模型决定是否问候，冷却 30 分钟。只允许答复或静默，不派发动作或写入记忆 |

会话时长使用 interaction.attention.conversation_window_ms。待机保留摄像头采集、预览、音频采集和已加载模型，降低推理频率。VAD 保留语音段，断句后 KWS 先检查整段，再决定是否将同段送入 ASR。使用声学命中标记辅助 LLM 理解短句，C++ 不根据转写决定业务动作。超长语音仍受 VAD 分段上限影响。声控打断要等待分段和识别完成。

开启 interaction.asr.adaptive_vision 后，对话模型可按需请求 perception.face 和 perception.objects，每轮各一次。只返回一次新观察的结构化摘要，等待上限 2.2 秒。无可用画面时报告 no_fresh_frame。没有可用摄像头时不能获取现场画面。启用云模型时，转写及所请求的观察摘要随对话发给模型。

## 调试

实时监控下展开“模型调度”，查看累计次数和每秒调用频次，悬停查看最近耗时、原因。VAD 按输入块计，KWS 按语音段计，TTS 计播报区间，回声处理按相关块计。调用次数为进程内累计，频率不等于 CPU 或 GPU 使用率。接口为 GET /api/runtime/models，只允许本机访问。

~~~powershell
build/nawa.exe --config configs/local.json --wake-test build/wake16.wav
python scripts/test_wake_audio.py
python scripts/test_wake_runtime.py
ctest --test-dir build --output-on-failure
~~~

--wake-test 接受 16 kHz WAV，并按文件时间模拟会话，没有输出任何语音事件时返回码为 1，单独唤醒可成功且转写为空。--asr 保留原始离线转写语义。音频测试临时合成正负样本并检查连续会话和声纹。整机测试需要摄像头、麦克风、扬声器和空闲的本机 18891 端口，会播报检查结果。它使用本地 HTTP 模型替身和临时配置，验证调用顺序与返回状态。实际房间噪声、真人插话、不同说话人的错误接受率和错误拒绝率仍需要单独评估。

## 语音事件与本机模型选型

配置位于 interaction.asr。当前 local.json 开启 strict_wake，模板保留原有关闭状态。需要严格唤醒时先安装 KWS，再打开该开关。

- 待机和播报时检测“娜娃”。会话中不超过一秒的语音也做检测，未命中仍可正常对话。首音开始不晚于 240 ms、总长不超过 950 ms、末音起点距段尾不超过 wake_tail_ms（默认 360 ms）时，命中会发出 wake_word_detected，transcript 为 null。时间戳缺失或边界不确定时保留完整语音转写。极短连读仍可能被误分段。
- voice_request 提供 transcript、keyword、lang 和可选的 alternate。voice_prompt 可编辑。vocabulary 只向 LLM 提供用户明确配置的发音参考词，不修改识别结果。两份候选交给同一次 LLM 请求，历史只保留不确定事件和答复。单独唤醒禁止执行工具和写记忆。
- backend、model、tokens 指定主模型。secondary_model 和 secondary_tokens 配置另一种模型，留空可关闭。启动时加载，主模型文件缺失时回退。语音不超过一秒或主结果为空时复核，SenseVoice 作主模型时非中文结果也复核。Paraformer 不提供 SenseVoice 的语言和情绪标签。
- 在本机调试台展开实时监控的模型调度区。capture_sample 默认关闭，打开并重启后可回放最近一段通过门控的语音，也可点“对比本机模型”。仅在内存保存前 10 秒，下一段覆盖。比较时临时加载模型，离线重跑不进入对话，不计入实时 ASR 次数。16 位 PCM 量化和独立解码可能使结果略有变化。普通转写日志仍按原配置保存。

### 真人普通话对比

本机 Intel Core Ultra 7 270K Plus，CPU 两线程。使用 [AISHELL-1](https://huggingface.co/datasets/AISHELL/AISHELL-1) train 中 S0002、S0050、S0100 各按文件名排序取前 12 条。36 条共 554 个参考字符，均产生转写。每条独立运行 --asr，禁用第二模型。去标点和空白、统一字母大小写，按字符编辑距离汇总。耗时为每文件各段解码之和，不包含启动、模型加载、VAD 等待、LLM 和播报，单轮结果会受本机负载影响。

| 模型 | 错误数 | 字错率 | 中位数 | P95 |
|---|---:|---:|---:|---:|
| Paraformer zh small INT8 2024-03-09 | 15 | 2.71% | 35 ms | 59 ms |
| Paraformer zh INT8 2025-10-07 川话模型 | 17 | 3.07% | 60.5 ms | 103 ms |
| SenseVoice INT8 auto | 55 | 9.93% | 83 ms | 145 ms |
| SenseVoice INT8 zh | 56 | 10.11% | 89.5 ms | 159 ms |

据此采用小型中文 Paraformer 主识别，SenseVoice auto 复核。样本取自公开训练集，可能与模型训练数据重叠，不能推断个人唤醒率、远场或多语种表现。复测使用每人 12 条 WAV 所在目录和原始参考文本。

~~~powershell
./scripts/fetch_wake_models.ps1 -CompareAsr
python scripts/benchmark_asr.py build/ref.txt build/bench/S0002 build/bench/S0050 build/bench/S0100
~~~

### 独立的合成语音回归

ZipVoice 单喊“娜娃”时，离线回放两款模型分别给出“米娜娃”和“皆は？”，实际唤醒路径跳过 ASR。连续两次呼唤也均得到独立事件。“娜娃，停”保留了整句，但两个模型均误识为含“听”的短句，切掉句首重新识别也未恢复原意。该用例只验证未丢弃指令和双模型调度，不代表正确理解或执行。需用真人短指令另测。原日志没有对应的麦克风原始录音。
