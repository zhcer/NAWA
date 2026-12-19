# NAWA 回声消除与自然打断开发交接

## 交接范围

用户本轮只要求记录方案，后续由另一位智能体接续开发。本文列出的 AEC3、系统回环、降噪、自动增益、双讲检测和波形面板均是待开发项。当前已有唤醒与简易回声处理，详见 [唤醒与模型调度](wake-runtime.md)。两个文档中的 P0 至 P4 属于不同迭代，请分别验收。

### 先保留现场

- 项目根目录为 C:\workspace\codeSrc\nawa，Windows、PowerShell、C++17、MSVC、Ninja。唤醒代码和本文一同提交，25db5b9 是此前的基线。接手时先执行 git status --short -uall 和 git diff --stat，保留后续本地改动。
- 确认仓库中包含 include/nawa/audio/wake_runtime.h、scripts/fetch_wake_models.ps1、scripts/test_wake_audio.py、scripts/test_wake_runtime.py、docs/wake-runtime.md 及本文。git diff 不包含未跟踪文件。工作树还含之前浏览器回车的独立修改，保留它们，避免混入音频修复。
- 用户坚持 LLM 理解业务含义、决定回应和任务走向。C++ 处理音频、时间、模型调用、资源调度、结构化事件和中断。勿写“停、继续、等一下”等语义词表，勿用固定业务话术。音频插话只暂停或终止当前播报，不能据此直接取消任务、重放工具或撤销已产生的副作用。
- 保持 configs/local.json 内 interaction.workspace.plugins 为空数组。保留本地密钥、模型、声纹、数据库和日志，不打印、不提交。用户以后要求推送时，同一提交同时推 origin/master（Gitee）与 github/main（GitHub），核对两个远端哈希。
- 后续已获用户明确开发指令时，按阶段持续迭代，不用逐阶段询问。单独记录硬件不可用、测试替身和未验证部分。项目以往使用 coding-school，接手时遵循当时会话中可用的技能与项目规则。

## 1. 问题、证据和目标

历史日志 logs/nawa_20261220_014006.log 中，01:41:10.595 开始播报，01:41:17.454 左右结束，01:41:19.525 ASR 返回近乎相同的句子，01:41:19.545 再次触发 respond。原有 1500 ms 保护按结果到达时间判断，漏掉晚到的转写。当前工作树已改成按语音段时间做保护。此日志是改造前基线，不能当作最新版仍复现的证据。

最终目标为外放时不自问自答，媒体播放时尽量减少误唤醒，用户插话时能迅速压低播报，保留近端原话。判断先看用户语音是否保留，再看回声是否降低。把麦克风静音也能得到很低的回声，但无法通过双讲验收。

| 当前证据 | 仍需验证 |
|---|---|
| 5 组 CTest 通过，包含合成直达回声用例 | 房间反射、蓝牙延迟、削波、双讲、长时间漂移 |
| 真实 ZipVoice、Silero VAD、中文 KWS、SenseVoice、声纹模型离线测试通过 | 真人召回率、不同距离和口音、说话人错误接受率 |
| 硬件测试打开实际摄像头、麦克风和扬声器，Edge 显示实时计数，进程正常退出 | 该测试用回环 HTTP 模型替身固定工具顺序，不能证明真实云模型自主决策或 AEC 效果 |
| 测试时待机 YOLO 为 0，显式请求后调用 1 次 | 缺少长期 CPU、内存、队列延迟和音频丢帧基线 |

## 2. 代码地图与已知风险

| 路径及搜索锚点 | 现状及接入要求 |
|---|---|
| src/audio/wasapi_capture.cpp，GetBuffer、ReleaseBuffer | 当前设备位置和 QPC 参数传 nullptr，释放后取 steady_clock。补采集包起点时间和设备帧位置，保留静音、时间戳异常及断流标志 |
| include/nawa/audio/iaudio_capture.h、src/audio/audio_track.cpp，onPcm | 当前先把原始流给录音旁路，再复制并 cancel，随后同步 acceptPcm。拆分采集、实时 DSP、推理。旁路原始声纹录制需保持明确授权和原有隔离 |
| src/dialog/tts_sherpa.cpp，两个 ReleaseBuffer | 首包预填、后续补写都调用 wakeRuntime().render。写入缓冲时间与实际出声时间不同。确认 ReleaseBuffer 成功后才计入已提交参考。检查 stop、flush、播放失败及尾部静音 |
| src/dialog/tts_sapi.cpp | 不能假设这里有 Sherpa 的 PCM 旁路。优先使用系统回环，无参考时明确报告降级 |
| include/nawa/audio/wake_runtime.h | 单例含 wake 状态、模型计数、4 kHz 参考环和按块相关性搜索。参考 8000 点，当前搜索约 500 ms，单延迟单增益，无法完整描述房间响应。采集与播放共用互斥锁，搜索时可能阻塞渲染。保留作 legacy 对照 |
| src/audio/asr_sherpa.cpp，drainSegments、admit | VAD 缓存完整语音段。根据段起始采样和累计输入反推时间。严格模式在断句后按段跑 KWS，命中后再跑可选声纹和 ASR。当前并非实时流式打断。移入独立线程后以采集时间为准 |
| apps/nawa_demo/main.cpp，asr.final、recentSpeech、setTtsStateHandler、interrupt | 已有播报重叠、文本回声比对、插话冷却和熔断。当前全局状态和 main 各存一份播放时间，统一为同一时间轴，避免规则分叉。显式输入继续绕过语音门控 |
| src/dialog/dialog_engine.cpp，interrupt、runWorkspace、workerLoop | 检查 interrupt 是否会改变动作代次或取消队列。新增仅针对播放的控制接口。语音、任务、工具回执生命周期分离 |
| include/nawa/config/config.h、src/config/config.cpp、configs/template.json | 现有 interaction.asr.echo_cancel、strict_wake、keywords、speaker_reference、adaptive_vision 等需兼容。模板 strict_wake=false，本机 true。会话默认 30000 ms |
| src/control/control_api.cpp、src/control/console_graph_html.cpp | GET /api/runtime/models 及 model-live 已提供计数、耗时、原因和会话状态。在实时监控内增设音频详情，保持已有模型和任务监控 |
| tests/test_dialog.cpp、scripts/test_wake_audio.py、scripts/test_wake_runtime.py | 保留既有回归，新增独立 DSP 测试目标和离线重放工具，不把硬件或网络作为 CTest 前提 |

两个容易引入回归的细节：

1. 当前 overlap 只检查段开始与最近播报结束加 350 ms。若转写跨越多次播报、排队或打断，可能拿错参考。保存最近若干次带起止时间和播放代次的区间，求区间交集。保留晚到语句对应的那次播报摘要，不按当前 TTS 状态一刀切。
2. 当前严格模式的 KWS 和声纹发生在 VAD 完整断句后。把同一个判定移到实时音频线程会堵塞采集。300 ms 指首次降低音量，最终确认打断和 ASR 转写分别计时。

## 3. 推荐架构

~~~mermaid
flowchart LR
    A[WASAPI 麦克风] --> B[有界采集队列]
    C[默认渲染端点 Loopback] --> D[参考选择与时间对齐]
    E[Sherpa 播放 PCM] --> D
    D --> F[单线程音频处理器]
    B --> F
    F --> G[清理后的 16 kHz 单声道]
    G --> H[快速近端语音检测]
    H --> I[播报音量控制]
    G --> J[语音段与预录缓存]
    J --> K[KWS 和可选声纹]
    K --> L[ASR]
    L --> M[LLM]
    M --> E
    F --> N[统计与受控诊断]
~~~

建议新增 include/nawa/audio/processing/ 和 src/audio/processing/，以下是拟议接口，具体名称可按项目规范调整。

| 模块 | 输入与输出 | 约束 |
|---|---|---|
| AudioPacket | 端点代次、流 ID、采样率、通道、起始帧、QPC 时间、帧数、标志、拥有所有权的 PCM | 不能持有 ReleaseBuffer 后的驱动指针 |
| LoopbackCapture | 输出端点 ID → 播放参考包 | 独立 COM 生命周期，停止事件可唤醒等待线程 |
| FrameAssembler | 不定长包 → 定长帧 | 跨包保留余数，重采样器跨块有状态，记录滤波延迟 |
| ReferenceSelector | 回环或播放旁路 → 唯一参考 | 每个处理帧最多选一个参考，切换时增加代次并清空旧映射 |
| AudioProcessor | initialize、pushRender、processCapture、reset、snapshot | 一条 DSP 线程拥有处理器。提供 bypass、legacy、webrtc 三个实现，共用相同输入输出契约 |
| BargeInController | 近端证据、参考活跃、播放代次 → duck、restore、stopPlayback | 可注入时钟，动作只对当前播放代次有效 |
| AudioMetrics | 无原始内容的数值和事件摘要 → 只读快照 | UI 线程不访问推理对象，不阻塞音频线程 |

### 线程和时间约定

- 采集线程仅复制、标时间、入队、释放缓冲。两个来源各自用一个预分配的单生产者单消费者队列。回调中禁止等网络、日志刷盘、ASR、复杂搜索及模型初始化。
- 建议第一版统一处理域为 16 kHz float 单声道，10 ms 为 160 样本。保留硬件原生格式元数据。比较 48 kHz APM 处理后再降到 16 kHz 的质量和 CPU，实测再决定。WASAPI 包大小、VAD 所需 512 样本与 APM 帧长彼此独立。
- QPC 和 steady_clock 不能直接混用。统一为单调时间，记录时钟校准、首帧时间和时长。时间戳错误时按相邻有效包与采样数外推，并打低可信标志。硬件时钟漂移按长期帧差平滑修正，避免频繁丢整帧。
- 回环静音缺包时按时间轴补静音，区分正常静音与设备错误。不能重复最后一帧。参考迟到时延迟预算封顶，宁可降级也不能无限等待。不要同时手动完全平移参考又向 APM 报告同一份延迟。
- 建议初始队列容量 300 ms，参考历史 2 秒，近端预录 2 秒。容量不代表主动等待时间。溢出时明确计数和 discontinuity，重置时间映射及受影响的 VAD/KWS 段，避免拼接不连续语句。原始输入和净化音频只在内存保留必要时长。
- 停机先禁止新任务，唤醒等待线程，停止采集和参考生产者，回收消费者，最后释放处理器、COM 与设备。异常路径和重复 stop 必须可重入。不要在音频回调内 join 自身。

## 4. 分阶段实施清单

### P0 基础设施、系统回环与 AEC3

1. 先跑第 7 节基线。记录编译器、运行库、设备及格式。在 build 下做依赖探针。确定可复现的 WebRTC APM 源码版本、许可证、编译方式和 Debug/Release x64 兼容性。当前尚未确定可用的 Windows 二进制，勿假定已有 SDK 或任意版本 API 可直接套用。
2. 新增 NAWA_WITH_WEBRTC_APM 构建开关、显式依赖路径与独立封装。先用无设备输入验证构造、喂入两路 10 ms 帧、reset、析构。检查 MSVC /MD 与 /MDd、迭代器调试级别、异常、RTTI 和链接依赖。若采用独立 DLL，用 C ABI、固定宽度标量和调用方缓冲隔离边界。不得跨模块释放对方分配的对象。
3. 检查所选版本的 AudioProcessingBuilder、ApplyConfig、ProcessReverseStream、ProcessStream 和延迟接口。先启用回声处理，禁用其余增强，用相同 PCM 与 bypass、legacy 对照。验证反向参考和正向麦克风参数顺序。若依赖暂不可用，继续完成时间轴、回环、重放和面板；明确标注 AEC3 尚未接通。
4. 以当前实际渲染端点为基准，WASAPI 共享模式打开 loopback。支持 float32、PCM16、可扩展混音格式，其他格式显式拒绝或转换。优先匹配实际扬声器。没有系统回环才退到 Sherpa PCM。回环覆盖自身播放时绝不叠加旁路。
5. 统一播放时间轴。以实际输出而非合成开始作为参考，保留音量变化后的信号。接入 audio_track，只有处理后的音频进入常规 VAD、KWS、声纹和 ASR。先保留现有末端回声防线，评估漏识别再调整。
6. 首个阶段交付为可切换后端、可重放、可看参考来源的完整链路。进入 P1 前要求无参考可透传、静音无残留、切换无崩溃、用单次脉冲和已知延迟信号证明对齐正确。

参考入口供接手时按实际依赖版本核验：[Microsoft Loopback Recording](https://learn.microsoft.com/en-us/windows/win32/coreaudio/loopback-recording)、[IAudioCaptureClient::GetBuffer](https://learn.microsoft.com/en-us/windows/win32/api/audioclient/nf-audioclient-iaudiocaptureclient-getbuffer)、[WebRTC Audio Processing 源码](https://webrtc.googlesource.com/src/+/refs/heads/main/modules/audio_processing/)。这些是查阅入口，未作为本次依赖验证结果。

### P1 降噪、自动增益与指标

- 做四组对照：旁路、仅 AEC、AEC 加 NS、AEC 加 NS 和 AGC2。先关闭额外 RNNoise，避免重复降噪。检查设备驱动自带语音增强，记录是否可关闭。优先保护轻声、短句和双讲。
- 可选开关独立控制。若选定 APM 后端内部已经排序增强处理，勿重复调用第二遍。增益限制、峰值保护和饱和计数应覆盖初始静音、突然大音量和设备切换。
- 保存近端输入 RMS、参考 RMS、处理后 RMS、削波率、估计延迟及有效标记、队列深度、丢帧、处理时长 P50/P95/P99。ERLE 仅在远端有声、近端无声且参考有效时统计，计算 10 log10(输入功率/残留功率)，无可用数据时返回 null。NS 或自动增益开启时单列端到端衰减，不冒充纯 AEC 指标。

### P2 双讲与实时打断

| 状态 | 条件 | 动作 |
|---|---|---|
| 播报中 | 出现持续的近端语音证据 | 保留预录缓存，进入候选 |
| 候选 | 例如连续 80 至 150 ms，参考无法解释近端语音 | 以短斜坡降低本次 TTS 约 12 dB，继续播放 |
| 待确认 | 严格模式命中 KWS，若配置声纹则通过核验 | 停止本次播报，保留近端完整语音段并送 ASR |
| 误触发 | 证据消失、回声占优或确认超时 | 平滑恢复音量，记录原因，不重复播放旧内容 |
| 已停止 | 旧代次回调晚到 | 丢弃旧控制事件，不影响下一句 |

不要等待 ASR 最终文本才开始 duck。快速检测用净化后的短窗、参考相关性和连续帧证据。必要时增加独立流式 KWS，核对短词和段尾补零；同一语音段用 utterance_id 去重。严格模式保留呼名插话和快捷键路径。可选自然模式须由用户配置，明确是否要求声纹。按键唤醒与退出不依赖语音。只有 LLM 能决定继续、改目标或取消业务任务。

### P3 声纹、多设备与降级

- 注册参考必须是用户提供或主动录制的本人样本，沿用 speaker_reference。不要拿 TTS 参考音、其他用户或测试声纹代替本人。短样本和低信噪比单列为未知。测试按参考人与录音场次隔离，不能以同一 WAV 自比证明实际准确率。
- 设备切换通过端点通知排队处理。默认设备改变、设备被拔除、独占占用或音频服务重启时，停止旧流、增加代次、重新协商格式、重置对齐和 AEC，再恢复采集。有限退避，显示重试次数。无麦克风时保留文字交互。
- 参考异常时 loopback → TTS 旁路 → 无参考保护。后端异常时按配置退到 legacy 或 bypass。无可靠参考时保留回声窗口和严格唤醒，勿自动降低用户开启的声纹要求。耳机可用显式配置绕开不必要的抵消。检查输出增益恢复，防止永久压低。
- 系统回环可能包含通话、会议和媒体内容。仅供本地 DSP 使用，禁止直接写普通日志、传 LLM 或存个人记忆。不可采集的受保护音频按参考不可用处理。

### P4 调试台、诊断录音与压力测试

- 在实时监控的模型调度面板旁加可折叠音频区，建议 GET /api/runtime/audio，同现有 allowMemoryAccess、本机限制和 no-store。提供版本、实际后端、降级原因、端点代次、时钟质量、参考来源、延迟、处理耗时、VAD、双讲、duck 增益、KWS、声纹和队列状态。
- 波形为麦克风、播放参考、AEC 输出、最终输出四条同时间轴的峰值/RMS 包络。保留约 10 秒，支持暂停、游标、事件标记、增量序号和断点。浏览器展开后约 5 Hz 拉取摘要，折叠或隐藏停止波形拉取。没有中间输出的后端标明不可用，勿复制最终结果伪装成 AEC 中间层。
- 即使无法自动识别真实误唤醒，也要保留事件序列。人工标注误唤醒或用受控脚本提供真值。区分 KWS 命中、ASR 启动、提交 LLM、实际打断和周期性计划。
- 原始录音默认关闭。仅用户主动点击本机诊断后短时保存，界面常驻红色提示和倒计时，可立即停止。限定路径、时长和容量，单独忽略目录，禁止自动打进日志 ZIP。分轨 WAV 配套元数据记录采样率、时钟、播放代次、参数和处理后端。未获授权时使用合成音频或内存统计。

## 5. 配置草案

以下为建议新增的 interaction.audio_processing，当前程序尚未解析。配置表需同时覆盖默认值、校验、模板、可见配置、文档和测试。保持现有 echo_cancel=false 可完全关闭回声抵消，旧配置无新段时沿用旧行为。线上启用新后端前先在临时测试配置验收。

~~~json
{
  "audio_processing": {
    "backend": "auto",
    "reference": "auto",
    "system_loopback": false,
    "noise_suppression": false,
    "agc2": false,
    "frame_ms": 10,
    "queue_ms": 300,
    "reference_history_ms": 2000,
    "preroll_ms": 2000,
    "barge_in": {
      "enabled": true,
      "candidate_ms": 120,
      "duck_db": -12,
      "confirm_timeout_ms": 1200,
      "restore_ms": 150
    },
    "diagnostics": {
      "waveform_seconds": 10,
      "recording_enabled": false,
      "max_record_seconds": 30
    }
  }
}
~~~

初值只用于实验。明确 auto 的选择顺序和实际后端，禁用系统回环时严禁自动打开。配置不合法就指出字段，不可悄悄降级为更宽松的唤醒模式。

## 6. 验收矩阵

先用固定随机种子离线重放，再做真实扬声器和麦克风实验。记录版本、设备、距离、音量、采样率、驱动增强、唤醒模式及测试样本。每组复用同一信号，单独报告失败样本。下列数值是用户上一轮方案中的目标或建议门槛，尚未达成。

| 用例 | 独立判据 |
|---|---|
| 远端单讲 | 外放 100 句，包含 NAWA 自己的名字和停顿。目标 0 次自触发 LLM，记录误 duck、KWS 命中、ASR 次数及有效 ERLE |
| 近端单讲 | 轻声、短词、呼名加任务、连续会话、非唤醒句。对照原始音频统计唤醒召回、ASR 字错率、首字丢失和尾部截断 |
| 双讲 | 用户在播报开头、中段、末尾插话。分别统计近端起声到增益实际降低、确认停止、ASR 完成的 P50/P95。首次降音量目标 P95 ≤ 300 ms |
| 延迟与混响 | 合成 0、50、150、350、700 ms 延迟，加入多个衰减副本、抖动和时钟漂移。超出能力时需准确报告，不得误消近端 |
| 系统媒体 | 播放本地已授权媒体 30 分钟，含人声和相似唤醒词，统计每小时误唤醒；叠加真人说话再测召回 |
| 晚到回声 | 重放旧日志所示的约 2 秒晚到转写、连续两段播报及跨代次结果，验证不重复提交、不吞用户紧接的下一句 |
| 设备切换 | 扬声器、耳机、可用时蓝牙，连续切换、拔插和无麦克风。验证无死锁、无重复流、无永久降音量 |
| 故障 | 无参考、静音、时间戳异常、模型缺失、队列满、对话中停止、AEC 初始化失败。程序正常退出并保留原因 |
| 资源 | 相同设备和输入下比较 bypass、legacy、AEC3，记录处理耗时分位数、CPU、内存、丢包及队列峰值，不能只看平均 FPS |
| 前端 | Edge 验证刷新、折叠、网络中断、历史游标、窄屏、录音超时及无权限访问。检查普通日志不含原始音频 |

若无法进行真人双讲，用两路独立录音构造可重放混合信号，单列为离线结果。不得将同一 TTS 模型生成的两段音频称为不同真实用户。软件判据可自动完成的先做完，再列出确需人或设备的剩余项。

## 7. 可直接执行的基线

在仓库根目录运行。已有 build 缓存指向本机 VS 18 BuildTools，先检查可执行文件是否在用。请勿强制结束用户正在使用的 NAWA。未装模型时才运行下载命令。

~~~powershell
git status --short -uall
git log -1 --oneline
Get-Process nawa_demo -ErrorAction SilentlyContinue
Get-Content docs/wake-runtime.md -Encoding utf8
./scripts/fetch_wake_models.ps1 -Speaker
cmd.exe /d /c 'call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul && ninja -C build -j 8'
if ($LASTEXITCODE -ne 0) { throw "build failed" }
ctest --test-dir build --output-on-failure
python -X utf8 scripts/test_wake_audio.py
python -X utf8 scripts/test_wake_runtime.py
git -c core.safecrlf=false diff --check
~~~

硬件测试会打开摄像头、麦克风、扬声器和本地 18891 端口，日志在 build/runtime-test.log。测试用本地 HTTP 替身，若需验证实际决策另开受控任务。离线唤醒测试以 16 kHz 单声道 WAV 为输入，普通 --asr 可用于比较转写。先保留原始基线，再对新后端运行同样的输入。

## 8. 可复制给接手智能体的任务

> 请先读取 docs/audio-aec-handoff.md 和 docs/wake-runtime.md，检查本地未提交及未跟踪文件。保留现有功能与用户改动，继续保持专业插件关闭。按本文 P0 至 P4 实施通用音频处理、双讲打断与监控，优先完成可重放的端到端最小链路和 AEC3 依赖验证。LLM 负责语义理解和业务决策，C++ 只执行音频处理、校验与调度。持续迭代，逐阶段运行真实测试，区分模拟、离线和硬件结果。不得把模型替身或未完成的压力测试写成真实验收通过。未要求时不要提交推送。最终汇报改动、复现命令、量化对照、未解决问题和设备条件。
