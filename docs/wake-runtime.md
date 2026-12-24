# 唤醒和按需推理

如需通过明确反馈训练个人唤醒模型，参见[本地自主学习](learning.md)。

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
| kws_retry_speed | 待机或会话短句未命中时按该速度复查前 1.5 秒，模板为 0.78，设 1 禁用。重采样也会改变音高。播报重叠段不复查，声纹和完整转写使用原速。KWS 调用计数包含流式送入与短句复查，不能当作唤醒次数 |
| kws_dir | 默认 models/kws，使用中文 Zipformer mobile 模型 |
| speaker_reference | 可选本人清晰的 16 kHz 单声道 WAV 路径，留空不做声纹比对。请放在受忽略的 configs/voice/ 下。启动时提取参考向量，仅保存在进程内 |
| speaker_model / speaker_threshold | 声纹模型和余弦相似度阈值，默认 0.55。需用本人和其他人的录音校准，不作为身份认证 |
| gaze_wake | 严格模式配置声纹参考后，可选允许连续两次朝向摄像头且声纹通过时免叫名字。播报重叠段仍需关键词 |
| echo_cancel | 以 Sherpa 合成器送入 WASAPI 的 PCM 为参考，按块估计延迟和增益，抵消强相关分量。主要处理直达回声，多径、混响及未接入参考的其他播放器仍可能残留 |
| adaptive_vision | 待机人脸检测约每秒一次，发现人脸后仅在语音会话或明确的观察请求中做表情估计。YOLO 仅由 perception.objects 触发。关闭后按原帧间隔运行 |
| proactive_return | 默认关闭。连续离开至少 60 秒再出现时，空闲才允许模型决定是否问候，冷却 30 分钟。只允许答复或静默，不派发动作或写入记忆 |

会话时长使用 interaction.attention.conversation_window_ms。待机保留摄像头采集、预览、音频采集和已加载模型，降低推理频率。流式 KWS 与 VAD 同时接收 16 kHz 音频。候选命中按采样位置关联到当前语段，短句会复核词边界。若未命中则保留整段检测和变速复查。声纹、回声和断句检查仍约束最终事件，语义由 LLM 判断。超长语音仍受 VAD 分段上限影响。

## WakeNet 与个人样本

可选模型位于 `<kws_dir>/wakenet`，默认目录为 `models/kws/wakenet`。没有模型时继续使用 KWS。每 100 ms 从最近 1.2 秒音频提取 40 维 log-Mel 特征。连续两次高分并通过可选的个人模板相似度检查才产生候选。个人模板只约束 WakeNet 的补充判定，不能代替独立声纹认证。影子模式只评分，启用模式允许在 KWS 未命中且没有播报重叠时补充唤醒。词边界不明确时保留整句转写。

在实时监控的「唤醒链路」中查看流式命中、模型版本、概率、相似度和运行状态。`streamLeadMs` 是相对完成断句的提前量，单位毫秒，负值表示暂无可用值。提前量不能作为从说完唤醒词到听见回答的延迟。验收以 `utterances[].keyword` 为准。

### 本地采集与训练

本机 Python 环境位于 `%LOCALAPPDATA%\NAWA\dev-agent\wake-env`。新环境需 Python 3.12、numpy、torch、onnx、onnxruntime，主动录音还需 sounddevice。以下操作从仓库根目录执行，录音仅在手动启动 record 并按回车后开始。不要把个人音频放入编码工作区。

~~~powershell
$py = "$env:LOCALAPPDATA\NAWA\dev-agent\wake-env\Scripts\python.exe"
& $py scripts/wake_samples.py record --count 10 --seconds 2
& $py scripts/wake_samples.py list
& $py scripts/wake_samples.py label --id $id --class positive --split enroll
~~~

把 `$id` 替换为列表中的完整样本 ID。人工确认「娜娃」呼唤用 positive，环境音、相似读音和误触发用 negative。train 用于训练，enroll 用于注册，test 用于独立验证。不同集合应来自不同录音，不能把同一段的变速版当成独立测试。训练正例尽量只保留唤醒词，测试要包含自然连读。数据和训练产物保存在本地忽略目录。

~~~powershell
$s = 'data/wake_samples'
$m = 'data/wake_training'
& $py scripts/wakenet_train.py train --positive "$s/train/positive" --negative "$s/train/negative" --arch cnn --epochs 20 --out "$m/candidate.onnx"
& $py scripts/wakenet_profile.py stage --model "$m/candidate.onnx" --training "$s/train" --enroll "$s/enroll/positive"
& $py scripts/wakenet_profile.py evaluate --positive "$s/test/positive" --negative "$s/test/negative"
& $py scripts/wakenet_profile.py status
~~~

未注册时省略 `--enroll`。增量训练使用 `--resume data/wake_training/candidate.pt`，输出改为新文件名，并传入累计的已标注数据。检查点保存权重和样本哈希，不复制原始录音。个人数据或误标需要彻底移除时，从清理后的集合重新训练。

stage 将新版本设为影子，重启 NAWA 后生效。若要保留现有正式模型在线运行，先在独立的 `--root` 目录试验。正式发布需人工核对数据来源，默认至少 20 条正例、100 条负例、召回率达到 95%、负例零误报，且不得较已有正式版本退化。这个门槛无法证明全天误唤醒率。

~~~powershell
& $py scripts/wakenet_profile.py promote --positive "$s/test/positive" --negative "$s/test/negative" --confirm
& $py scripts/wakenet_profile.py rollback --version $version
~~~

两条命令按需单独使用。回滚前用 status 确认版本号和是否曾正式发布。重启后核对监控中的版本和状态。

### 复测与排查

在仓库根目录指定同一组 WAV 和两个可执行文件。每组录音都应使用 16 kHz、单声道、PCM16，分别汇总真人和合成数据。基线与候选使用同一套模型目录，测试旧版时应确认它不读取候选配置。

~~~powershell
& $py scripts/wake_benchmark.py --baseline $oldExe --candidate $newExe --positive $positive --negative $negative --out build/wake-report.json
& $py scripts/wake_control_check.py $oldExe $newExe
& $py scripts/test_wakenet.py $newExe $model $positiveWav
$env:NAWA_EXE = $newExe
& $py scripts/test_wake_audio.py
& $py scripts/test_wake_runtime.py
~~~

`wake_control_check.py` 只在临时配置中使用模型附带的中文词表，检验通用流式检测有无退化，不能推算「娜娃」的召回率。`test_wakenet.py` 用临时词表隔离 KWS，分别检查模型缺失、损坏、影子与启用四种情况。`test_wake_audio.py` 默认动态合成测试语音，可通过 `NAWA_WAKE_FIXTURES` 指向包含 name.wav、brief.wav、positive.wav、negative.wav 的固定回归目录。固定样本须自带尾静音。

若离线可唤醒但麦克风不工作，检查日志中的 `recognizer reset: input discontinuity` 和 `recognition queue overflow`。WASAPI 自动重采样时，设备时钟和交付帧数可能使用不同单位。转换器在识别出计数方式后保持该模式，避免按不同采样率直接比较。设备首包重置正常，连续重置会使 VAD、KWS 与 WakeNet 无法积累足够的上下文。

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
