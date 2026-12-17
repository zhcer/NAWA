# nawa 设计文档

> Windows 平台实时多模态交互框架（C++17），面向未来嵌入式（Jetson / TensorRT）移植。
> 本文档描述**软件框架、数据流、控制流、关键线程**以及由此推导出的硬性约束，是实现的唯一依据。

> **文档状态：定稿（2026-12-12）**。第 1~9 章为已实现的图像推理框架；第 10 章为多模态交互框架的
> **定稿设计**——字段名、接口签名、配置键、阈值、报文 schema 均为最终值，可直接据此动工；
> 第 11 章为**模型与算法选型**（含许可、体积、运行位置与下载策略）。
> 实现进度只记录在下方"实现状态"表，不再改动设计内容。

| 项目 | 内容 |
|---|---|
| 版本 | 1.0.0 |
| 更新日期 | 2026-12-12 |
| 运行平台 | Windows 10/11 + NVIDIA GPU（本机 RTX 5070 Ti / sm_120） |
| 语言与标准 | C++17，MSVC 19.5x，`/utf-8 /W3 /EHsc` |
| 主要依赖 | ONNX Runtime 1.32（CUDA 插件）/ Media Foundation / WASAPI / WinHTTP / WIC / cpp-httplib / nlohmann-json |
| 目标形态 | 可移植的边缘多模态实时 Agent 框架；3D 形象等表现层由前端自由对接 |

**实现状态**

| 章节 | 能力 | 状态 |
|---|---|---|
| 1~9 | 图像推理框架（采集 / 检测 / 跟踪 / 预览 / 上报 / 控制面） | ✅ 已实现 |
| 10.4~10.8 | 双图编排、状态容器、字段字典、模板渲染 | ✅ 已实现（与设计有偏差，见 docs/NOTES-现状差异.md） |
| 10.9~10.11 | 状态机、注意力门控、音频子系统 | ✅ 已实现（音频为 sherpa 内置 VAD，非自研状态机） |
| 10.12~10.13 | ASR / LLM / TTS 接入、意图与执行 | 🟡 部分实现（LLM 非流式；工具链 M4 未实现） |
| 10.16 | 观测接口与面板 | ✅ 已实现（/api/graph、/api/dialog/* 等） |
| 11 | 模型与算法选型（人脸/情绪/VAD/ASR） | ✅ 已接入并跑通（YuNet/ferplus/Silero/SenseVoice） |

---

## 1. 目标与设计原则

**当前目标**：相机进、结果出。一条可配置、可观测、可远程调试的实时多阶段推理流水线，并能平滑替换推理后端（ORT → TensorRT）。

**框架目标**（详见第 10 章）：在保持上述流水线不变的前提下，新增**音频事件轨**与**双图编排**，
把多条管线的事实汇聚成唯一的「人物状态上下文」，以固定模板喂给 LLM 做意图分析，
再驱动语音回应与设备指令执行。**表现层（桌宠/数字人）不属于内核职责。**

**原则**

1. **单向依赖**：`common` ← 各层，任何层都不反向依赖上层实现（输入层不认识编排层，编排层不认识具体推理后端）。
2. **零拷贝优先**：图像只在采集时拷贝一次（相机缓冲 → 帧池槽位），之后全链路传句柄。
3. **旁路不侵入**：预览、控制面都是 side-car，主数据流不因它们存在与否而改变行为；无观看者时零开销。
4. **失败可截断**：旁路层启动失败只降级（打警告并跳过），不阻止主流水线运行。
5. **会话属性不可热改**：凡是编码器 / SDP / 线程池在启动时固定的参数，运行期一律归 `requires_restart`。

---

## 2. 软件框架

### 2.1 分层总览

```
 ┌────────────────────────────────────────────────────────────────────────────┐
 │ 应用层         apps/nawa_demo        装配 · 主循环宿主 · 退出              │
 ├────────────────────────────────────────────────────────────────────────────┤
 │ ② 配置层       config/               单一 schema · 校验 · 生效快照         │
 │ ① 图像输入层   io/ preprocess/       采集 · NV12→BGRA · 帧池 · letterbox   │
 │ ③ 调度层       sched/                有界队列 · 线程池 · 背压              │
 │ ④ 编排层 ★     MessageRouter         中枢：跨模块消息唯一入口              │
 │                FrameGraph pipeline/  帧图：阶段 DAG · 汇总 · 派发          │
 │                TurnGraph turn/       回合图：上下文 → LLM → 计划 → TTS     │
 │                model/ postprocess/   推理后端 · 解码 · NMS · 跟踪          │
 │ ⑤ 结果封装层   result/               ResultEnvelope（帧报文）              │
 │                state/                PersonState（仅中枢可写）             │
 │ ⑥ 上报层       report/               HTTP 批量 · stdout · 重试退避         │
 ├─ ⑦ 交互面（只与中枢通信 · 独立线程）                                      ─┤
 │ ⑦a 音频轨      audio/                采集 · VAD · ASR · TTS · 播放         │
 │ ⑦b 意图与对话  dialog/               Prompt · 意图分析 · 校验 · 计划       │
 │ ⑦c 能力执行    tools/                白名单 · 权限 · 执行                  │
 ├─ 旁路 side-car（失败仅降级）                                              ─┤
 │ 旁路 A         preview/              MJPEG · RTP/H.264 · SDP               │
 │ 旁路 B         control/              调试台 API · 统计 · 热改 · 日志       │
 └────────────────────────────────────────────────────────────────────────────┘
```

**读图要点**

1. **④ 编排层是系统的唯一中枢**（`MessageRouter` + 两张图）。除"数据句柄订阅"外，
   **任何模块之间的交互都必须经过中枢**：控制命令、事件、状态写入、状态查询，一律以消息形式投递。
2. **编排层承担两张图**：
   - **帧图**（`pipeline/`）—— 每帧执行一次，负责"看"与"打包"；
   - **回合图**（`turn/`）—— 一次交互执行一次，负责"想"与"说"。
3. **两条输入管线各自完成"人物状态量化"**：
   - 视频管线（帧图 `face_emotion` 阶段）产出 `person.*` / `emotion.*` / `face.*`
   - 音频管线（⑦a 独立线程）产出 `speech.*` / `env.*`
   二者都**以 `STATE_UPDATE` 消息投递给中枢**，由中枢统一合并落库。
4. **`PersonState` 只能由中枢写入**：其它模块不持有 `PersonStateStore` 的句柄，只发消息、收快照。
5. **后处理由中枢分派**：帧图的 `report` / `preview` 分支负责上报与预览；
   回合图的 `llm_stream` / `plan_execute` / `tts` 负责 LLM 对接与执行。
6. **⑦ 交互面只与中枢通信**（`audio/`、`dialog/`、`tools/`），运行在独立常驻线程，
   **不得复用 `ThreadPool`**。
7. **数据面例外**：帧、PCM、JPEG 等大块数据不排进消息队列，以**句柄**传递；
   中枢只登记订阅关系（`subscribeData`），不搬运数据（见 10.2.2）。
8. **旁路 `preview/`、`control/` 失败只降级**，不阻止主干运行。
9. 依赖方向始终向上：任何下层都不反向依赖上层实现。

中枢契约见 [10.2](#102-总体架构编排层作为中枢)，状态字段字典见 [10.7](#107-personstate-字段字典定稿)。

### 2.2 分层职责与边界

| 层 | 目录 | 职责 | 明确不负责 |
|---|---|---|---|
| ① 图像输入层 | `io/`、`preprocess/` | 设备/文件采集、原生 NV12 协商与 YUV→BGRA 转换、帧池槽位管理、letterbox 预处理 | 不认识推理与上报 |
| ② 配置层 | `config/` | 单一 `AppConfig` schema；默认值→文件→环境变量→命令行；校验与快照序列化 | 不改运行期状态 |
| ③ 调度层 | `sched/` | 有界任务队列 + 固定工作线程池；显式背压（`block` / `drop_oldest`）；统计 | 不认识阶段语义 |
| ④ 编排层 | `pipeline/`、`turn/`、`model/`、`postprocess/` | **中枢**：唯一消息入口（`post`/`request`/`subscribeData`）、状态合并与快照注入、线程托管、看门狗；**帧图**：阶段 DAG 构建（含环检测）、就绪派发、fan-out/fan-in、`state_aggregate` / `result_pack` 节点；**回合图**：`context_render → llm_stream → plan_execute → tts → report_turn` 的串行执行 | 不实现节点业务语义；不直接操作线程或 IO |
| ⑤ 结果封装层 | `result/`、`state/` | `PipelineContext` → `ResultEnvelope`（带 schema 版本）；`PersonStateStore`（字段注册、合并、TTL、快照、模板视图）——**最终人物状态上下文的唯一载体** | 不发送、不调 LLM |
| ⑥ 上报层 | `report/` | `IReporter`：HTTP 批量异步 / stdout JSONL；重试、退避、兜底 | 不组装报文 |
| 旁路 A | `preview/` | 快照发布中枢、MJPEG、RTP/H.264、SDP | 不阻塞主流水线 |
| 旁路 B | `control/` | 统计聚合、热改校验、切源命令、日志面板与文件管理、页面 | 不改 `AppConfig` 本体 |
| ⑦ 交互面 | `audio/`、`dialog/`、`tools/` | **音频轨**：采集/VAD/ASR/TTS 播放；**意图与对话**：Prompt、意图分析、校验、计划生成；**能力执行**：工具注册与执行 | 不含表现层；不直接互相调用（只经中枢） |

### 2.3 目录与文件映射

```
apps/nawa_demo/main.cpp        装配 + 主循环 + 退出流程
include/nawa/ + src/
  common/    types / frame / context / result / log / audio(预留)
  config/    config
  io/        frame_pool / frame_source / mf_source / mf_runtime / video_devices
  preprocess/preprocess
  model/     infer_backend / onnx_backend
  postprocess/yolo_decode、tracker（IoU 贪心多目标关联）
  sched/     thread_pool
  pipeline/  orchestrator / message_router / interaction_event（帧图 + 中枢）
             runtime / stage / stages
  turn/      turn_graph / turn_node / turn_executor（回合图）
  result/    envelope（帧报文封装，⑤ 之一）
  state/     person_state / person_snapshot / state_field_def / state_store / merge_rule（⑤ 之一）
  report/    reporter / http_reporter / stdout_reporter / http_client / winhttp_client
  preview/   preview_hub / jpeg_encoder / mjpeg_sink / h264_encoder / rtp_sink / text_draw（5x7 点阵字体）
  control/   runtime_stats / runtime_tunables / command_queue / control_api / console_html
  audio/     iaudio_source / wac_audio_source / iaudio_sink / wac_audio_sink
             pcm_block / audio_ring / audio_dsp / ivad / vad_silero / speech_segmenter / utterance
  dialog/    context_builder / prompt_builder / intent / intent_validator / plan_executor
             attention_gate / conversation
             iasr(sherpa) / illm_client(openai) / itts(sapi)
  tools/     itool / tool_registry
tests/       test_core / test_thread_pool / test_control（无框架最小单测）
             test_state / test_segmenter / test_context_builder / test_turn_graph
scripts/     build.cmd|ps1 / fetch_deps / stage_cuda_dlls / export_onnx / mock_server / rtp_probe / verify_parity
configs/     template.json（唯一模板）/ nawa.json（入口指针，写用哪份 profile）/ local.json（本地 profile，不入库）
models/      模型一律不入库，由 scripts/fetch_models.ps1 一键下载：
             yolo26n.onnx（COCO 80，官方 YOLO26 导出）/ coco80.names
             face_detection_yunet_2023mar.onnx（人脸）/ emotion-ferplus-8.onnx（情绪）
             silero_vad.onnx（VAD）/ asr/sherpa-onnx-sense-voice-.../（ASR，选型见第 11 章）
docs/        DESIGN.md（本文档）
```

---

## 3. 数据流

### 3.1 图像数据流（主链路）

```
相机 (Media Foundation)
   │  ReadSample 同步阻塞取帧
   ▼
IMFSourceReader ── 设备原生 NV12 缓冲（零协商开销，无 Video Processor）
   │  nv12ToBgra(SSE2) 写入帧池槽位（1080p 约 3 ms）
   ▼
FramePool[4] ──► FrameHandle (shared_ptr<Frame> + shared_ptr<Buffer>)
   │                句柄析构 → 槽位归还帧池
   ▼
PipelineContext.m_spImage                                   （结果数据流载体诞生）
   │
   ├─► YoloDetectStage
   │      letterbox → ImageView(NCHW) → IInferBackend::infer → decodeYolo/NMS
   │      SimpleTracker：IoU 贪心关联，给每个目标分配 ID + 独立计时
   │      写 ctx.m_vecDetections + ctx.m_vecTrace
   │
   ├─► PreviewStage（旁路，有订阅者才动作）
   │      PreviewHub::publish(view, dets) → 缩放+叠加框+「类别名 时长s」→ 快照信箱
   │
   └─► ReportStage
          ResultEnvelope（detections 内含 track_id / age_ms）
          → IReporter::report → 队列 → sender 线程 → HTTP/stdout
```

**零拷贝要点**：图像只有一次「相机缓冲 → 帧池槽位」的拷贝；此后 `FrameHandle` 引用计数传递，最后一个持有者释放时槽位自动回收。`ImageView` 是非拥有视图，核心组件不依赖 `cv::Mat`。

**帧池背压**：槽位固定 4 个。若在途帧过多（`inflight >= max(4, queue_capacity)`）主循环丢弃新帧并计数 `drop`，不阻塞采集。

### 3.2 结果数据流（逐步富化）

`PipelineContext` 每帧新建，各阶段只写自己的槽位，因此并行分支互不争用：

| 字段 | 写入者 | 说明 |
|---|---|---|
| `m_u64FrameId` / `m_sStreamId` / `m_tpCapture` / `m_spImage` | 主循环 | 采集元信息 |
| `m_vecDetections` | YoloDetectStage | 原图坐标检测框；含 `m_s32TrackId` 与 `m_f32AgeSec`（目标持续时间，每个目标独立计时） |
| 模型输出布局 | — | 解码器按形状自动分流：`1xNx6` 走 end2end（NMS 内嵌）；`1x(4+nc)xN` 或 `1xNx(4+nc)` 走 anchor-free + 内置 NMS |
| `m_vecTracks` / `m_vecClassifications` / `m_vecAudioEvents` | 预留 | 跟踪/分类/音频事件 |
| `m_vecAudio` | — | 音频不经帧上下文传递；音频轨产出 `Utterance` 以 `post(EVENT)` 投递中枢（见 10.6.4） |
| `m_vecTrace` | 各阶段 | `{stage, ms, startNs}` 阶段耗时 |
| `m_enStatus` / `m_sError` | 任意阶段失败时 | 错误传播 |

上报层把上下文压平为 `ResultEnvelope`（`schema: nawa.result/1`），字段固定、带版本号，供外部模块对接。

### 3.3 双图数据流与中枢路由

编排层是**唯一消息中枢**。下图中的箭头只有两类：**投递消息**（细线）与**订阅数据句柄**（粗线）。

```
      ⑦a 音频轨 ──┐
      ⑦b 意图对话 ─┤   OrchestratorMessage
      ⑦c 能力执行 ─┼──────────────┐
      旁路 B 控制面 ┘              │
                                   ▼
                    ┌─────────────────────────────────┐
                    │ ④ 编排层  MessageRouter（中枢）  │
                    │  · 唯一入口 post() / request()   │
                    │  · 状态合并队列                  │
                    │  · 快照注入                      │
                    └────────┬──────────────┬─────────┘
                             │ 派发          │ 注入快照
                             ▼              ▼
        ┌────────────────────────────┐  ┌──────────────────────────┐
        │ 帧图 FrameGraph（ThreadPool）│  │ 回合图 TurnGraph（单线程）│
        │ face_emotion               │  │ context_render            │
        │ state_aggregate            │  │ llm_stream                │
        │ result_pack                │  │ plan_execute              │
        │ report / preview           │  │ tts / report_turn         │
        └──────────┬─────────────────┘  └──────────────────────────┘
                   │ 写（经中枢）
                   ▼
        ┌─────────────────────────────┐        ⑥ 上报层 ◄── 报文
        │ ⑤ 结果封装层  state/          │
        │ PersonStateStore             │
        │  视频分区 / 音频分区 / 交互分区│
        └─────────────────────────────┘
```

**分区规则**

| 分区 | 内容 | 事实来源 | 唯一写者 |
|---|---|---|---|
| 视频 | `person.*` / `emotion.*` / `face.*` | 帧图 `face_emotion` | **中枢**（`state_aggregate` 落库） |
| 音频 | `speech.*` / `env.*` | ⑦a 音频轨 | **中枢**（消费 `STATE_UPDATE` 合并） |
| 交互 | `interaction.*` | 回合图 | **中枢**（回合图发消息） |

> 三个分区的事实来源不同，但**写者统一是中枢**。任何模块都不得直接调用 `IPersonStateStore::publish()`。

**两条管线各自完成量化**

| 管线 | 量化产物 | 运行位置 | 投递方式 |
|---|---|---|---|
| 视频 | 人脸在场、距离档位、情绪标签/效价/唤醒度、视线、头姿 | 帧图（`face_emotion`，`ThreadPool`） | 直接写 `ctx`，由 `state_aggregate` 汇总 |
| 音频 | 是否在说话、上一句文本/置信度/结束时刻、环境噪声 | ⑦a 独立线程（**不进帧图**） | `post(STATE_UPDATE)` → 中枢合并队列 |

**音频为什么不进帧图**：音频是 1600 块/秒的连续流，语义是"一句话一次"而非"每帧一次"；
按帧投递会击穿 `ThreadPool` 的有界队列。音频轨只把**量化结果**以消息投递给中枢。

**中枢路由表**

| 消息 | 来源 | 中枢动作 | 目标 |
|---|---|---|---|
| `COMMAND/source.switch` | 旁路 B 控制面 | 校验 → 排队 | 主循环宿主（唯一执行者） |
| `COMMAND/dialog.interrupt` | 控制面 / 键盘 | 置 `CancelToken` | 回合图执行器 |
| `COMMAND/config.patch` | 控制面 | 校验 → 写 `RuntimeTunables` | 全体（下一帧/下一回合生效） |
| `STATE_UPDATE` | ⑦a、场景探针 | 入合并队列 | 下一帧 `state_aggregate` |
| `EVENT/asr.final` | ⑦a | 写 `speech.last_*` → 触发新回合 | 回合图 |
| `EVENT/tts.start｜end` | ⑦a 播放 | 写 `interaction.tts_active` | 回合图 |
| `EVENT/tool.result` | ⑦c | 入回灌队列 | 回合图 |
| `DATA_READY` | 任意数据生产者 | 更新最新句柄 | 订阅者（不搬运数据） |
| `QUERY/state.snapshot` | 回合图、HTTP | 取快照并注入 | 请求方 |
| `QUERY/stats` | 旁路 B | 汇总统计 | 请求方 |

**后处理由中枢分派**

| 图 | 节点 | 承担 |
|---|---|---|
| 帧图 | `report` / `preview` | 帧报文上报、预览推流 |
| 回合图 | `llm_stream` | LLM 对接（意图分析） |
| 回合图 | `plan_execute` / `tts` | 设备指令执行、语音合成 |
| 回合图 | `report_turn` | 对话回合报文上报 |

帧图绝不等待回合图：`state_aggregate` 只做内存合并（≤ 0.2 ms），回合图由 `ASR_FINAL`
或网页打字输入触发，跑在独立的单线程执行器上。

### 3.4 预览旁路数据流

```
PipelineContext.image + detections
        │  PreviewStage.run()
        ▼
PreviewHub（单槽信箱：只保留最新快照，seq 单调递增，按 preview.fps 节流）
        │  无订阅者 → 直接返回（不缩放、不拷贝）
        ├────────────► MjpegSink.encodeLoop（独立线程）
        │                    JPEG（WIC）→ m_vecLatestJpeg + m_u64JpegSeq
        │                    → httplib chunked（multipart/x-mixed-replace）
        └────────────► RtpSink.loop（独立线程）
                             BGR→NV12 → MF H.264 MFT（事件驱动）→ RFC6184 打包 → UDP
```

---

## 4. 控制流

### 4.1 启动流程

```
main()
 ├─ parseArgs：--config 可选（缺省自动找入口 configs/nawa.json，再按其中的 config 字段加载 profile）
 ├─ CoInitializeEx(MTA) + SetConsoleCtrlHandler
 ├─ 解析路径：当前目录 → exe 目录 → exe 上一级（仓库根）
 ├─ loadConfig：默认值 → 文件 → 环境变量，校验后打印一行摘要
 ├─ 日志：可选的 logs/nawa_YYYYMMDD_HHMMSS.log + 内存环形缓冲
 ├─ RuntimeTunables（热改参数）+ RuntimeStats（统计）
 ├─ 上报层：createHttpReporter / createStdoutReporter（失败即退出）
 ├─ 推理后端：按 models[] + stages[].device 决定 CPU/GPU，逐个 init
 │      GPU 路径：注册 CUDA 插件 DLL → 依赖预检 → 预热（约 1.4 s）；失败自动回退 CPU
 ├─ 调度层：ThreadPool(cpu_threads, queue_capacity, drop_policy)
 ├─ 预览层（旁路）：PreviewHub → MjpegSink(start，期间注入控制面路由) → RtpSink(start)
 │      失败只告警并降级，不影响主流水线
 ├─ 编排层：PipelineRuntime::build(DAG + 环检测)
 ├─ 图像输入层：createMediaFoundationSource → open（原生 NV12 协商，打印 nominal fps）
 └─ 进入主循环
```

### 4.2 主循环（采集线程）

```
while (!g_bStop):
    ① 处理控制面命令（切源）——见 4.4
    ② readNext()                      阻塞等待相机帧；返回 nullptr 时短暂 sleep 或判 EOF
    ③ 背压检查                          inflight >= limit → drop++ → 丢弃该帧
    ④ 构造 PipelineContext 并 submit   接管帧句柄，交给编排层
    ⑤ 每 1 s 打点                      写 RuntimeStats（fps/积压/预览/检测耗时）+ 一行 INFO
```

主循环**只做采集与提交**，不做推理，因此不会因为推理慢而阻塞相机读取；积压由 ③ 兜住。

实测（1920×1080 / GPU / 无观看者）：`capture=submit=30 fps`，`inflight=1`，`drop=0` —— 说明节奏由设备交付决定，而非流水线拖慢。

### 4.3 编排层调度

```
submit(ctx)
   └─ 为入口节点创建 FrameExec{ctx, pending, remaining}
        └─ 每个就绪节点 submit 到 ThreadPool：
             worker: stage->run(ctx) → finishNode()
                        ├─ remaining-- （原子）
                        └─ remaining == 0 → 该帧完成：inflight--、completed++、通知 waitIdle
             后继节点的入度在该节点完成后递减，为 0 则再次 submit（fan-in）
```

- **串行化点**：同一个阶段实例会被多帧并发调用，而推理后端是串行的，因此 `YoloDetectStage` 内部用 `m_muStage` 串行化整段逻辑（顺带保护 `m_vecLast` 与跟踪器状态）。
- **多目标关联**：检测完成后 `SimpleTracker::update()` 用 IoU 贪心匹配（同类、阈值 0.3）把当前帧检测关联到历史目标，为每个目标维护 `trackId`、首次出现时间与连续丢失计数；连续丢失超过 15 帧后删除。目标持续时间 = `now - firstSeen`，**每个目标独立计时**，供叠加框显示与报文输出；不做运动预测，快速移动目标会发生 ID 切换。
- **降频**：`every_n_frames > 1` 时非采样帧直接复用上一帧检测结果（含跟踪 ID 与时长），保证下游结果连续。
- **统计**：阶段把 pre / infer / post 耗时与类别计数写入 `RuntimeStats`。

### 4.4 控制面控制流

```
浏览器 ──HTTP──► httplib::Server（与 MJPEG 共用端口）
   GET /                      → console_html.cpp 里的整页（HTML+CSS+JS）
   GET /api/stats             → RuntimeStats::toJson
   GET/POST /api/config       → RuntimeTunables::applyPatch（白名单+范围校验）
   GET /api/devices           → MF 枚举（线程内自备 COM）
   GET/POST /api/source       → orchestrator->post(COMMAND/source.switch)
   GET /api/logs?since&max    → 日志环形缓冲增量
   GET /api/logfiles|logfile  → logs/ 目录列举、尾部预览、下载
   DELETE /api/logfile        → 删除历史日志（当前文件拒绝）
```

**热改双通道**：

| 类型 | 通道 | 生效时机 |
|---|---|---|
| 检测阈值 / 预览编码参数 / 日志级别 | `RuntimeTunables` 的原子量，消费方逐帧现读 | 下一帧 / 下一发布周期 |
| 输入源切换 | `post(COMMAND/source.switch)` → 中枢派发 | 主循环下一轮 |
| 会话属性（分辨率、RTP、线程池、拓扑…） | 直接返回 `requires_restart` | 重启进程 |

**两段式提交**：先全量校验（含范围与未知字段），任一字段非法则整包拒绝，绝不出现「一半生效」。

### 4.5 切源控制流（经中枢的唯一跨线程命令）

```
HTTP 线程: POST /api/source
              → orchestrator->post(COMMAND/"source.switch", payload=SourceConfig)
              → 中枢校验（范围 / 白名单）→ 入 COMMAND 队列 → 立即返回 accepted + seq

中枢消息泵: 取出 source.switch → 派发给「主循环宿主」（唯一执行者）
主循环:   takeCommand(cmd)
            ├─ 目标配置与当前一致 → 回 ok（不做任何动作）
            ├─ 同设备但只改尺寸 → 拒绝并保持原流（驱动缺陷，见第 7 章）
            └─ 否则：
                 stats.state = opening
                 runtime->waitIdle()   // 在途帧全部落地
                 reporter->flush()
                 source->close()       // 旧帧池释放；在途 Frame 仍持 shared_ptr<Buffer>，安全
                 source->open(新配置)
                    ├─ 失败 → 回滚 open(旧配置)；回滚也失败 → 标记 error 并进入收尾
                    └─ 成功 → 更新 activeSource / 重置统计基准
结果:     主循环 → orchestrator->post(EVENT/"source.result") → 中枢回填 CommandQueue 状态
```

**为什么要绕中枢**：HTTP 线程不再直接持有 `CommandQueue`，它只知道"投一条命令"；
命令的**校验、排队、派发、结果回填**全部由中枢负责。这样新增命令类型（切音频设备、
重载工具表）不需要改动控制面与执行者之间的任何直连代码。

### 4.6 退出流程（顺序是硬约束）

```
g_bStop（Ctrl+C / --seconds N / --frames N）
  → dialog->stop()               ★ 先停交互：cancel 当前回合 → 停 Tts/Playback → 停 Asr → 停 AudioCapture
  → runtime->waitIdle()          在途帧处理完
  → reporter->flush()            收尾上报（此期间不重试，上限 2 s）
  → pool->shutdown()             ★ 必须先于关闭 MF：否则 worker 卡在退出路径
  → rtp->stop() → mjpeg->stop() → hub->stop()    旁路线程先停，再释放 hub
  → source->close()
  → 释放 runtime / pool / sinks / hub / reporter / source / state / events / tools
  → backends.clear()             ★ 释放 Ort::Env / Session，必须早于 COM 反初始化
  → closeLogFile()
  → CoUninitialize()
  → ExitProcess()                ★ 跳过 CRT atexit：第三方运行时退出处理会死锁
```

**为什么交互层必须先停**：回合图执行器可能正持有一个停不下来的 LLM 请求；若先 `waitIdle()`，
在途帧会等一个与它无关的网络超时。先 `cancel()` 再停播放/采集，能保证退出耗时与 LLM 无关。

---

## 5. 关键线程说明

| # | 线程 | 创建者 | 数量 | 主要工作 | 阻塞点 | 关闭方式 |
|---|---|---|---|---|---|---|
| 1 | 主线程（采集循环） | 进程 | 1 | 读相机、背压、提交上下文、执行切源命令、1 Hz 打点 | `IMFSourceReader::ReadSample` | `g_bStop` 后走退出流程 |
> **相机起流失败会连带「看不见人」**：IMFSourceReader::ReadSample 失败（典型  xc00d3704：设备被别的程序占着/驱动没放开）
> 只打一条 WARN，之后永久拿不到帧 → person.present/person.face_visible 过期进 missing →
> LLM 只能答「没拿到画面」。现在：eadNext 里连续 2 s 读不到样本就 open() 重开一次（kReopenAfterFailMs），
> 采集循环每 5 s 打 
o frame from source ... 并把 source state 标成 stalled；
> 系统提示里也写明「状态没有 face = 画面没过来，要说画面没过来而不是看不见你」。
| 2 | 工作线程（调度层） | `ThreadPool` 构造 | `scheduler.cpu_threads`（默认 4） | 执行阶段：预处理 → 推理 → 后处理 / 预览发布 / 上报入队 | 队列条件变量；推理后端串行段 | `ThreadPool::shutdown()` join |
| 3 | 上报发送线程 | `HttpReporter` 构造 | 1 | 聚合批次、WinHTTP POST、重试退避、兜底落盘 | 队列条件变量；网络超时 | 析构：`m_bStop` + `join` |
| 4 | HTTP 服务线程池 | `MjpegSink::start`（httplib） | 由 httplib 决定 | 处理 `/`、`/api/*`、`/stream`、`/snapshot.jpg` | socket 读写 | `Server::stop()` |
| 5 | MJPEG 编码线程 | `MjpegSink::start` | 1 | 取最新快照 → WIC JPEG → 供各连接推送 | 快照条件变量（200 ms 超时轮询） | `stop()`：置位 + notify + join |
| 6 | RTP 编码/发送线程 | `RtpSink::start` | 1 | 取快照 → NV12 → MF H.264（事件驱动）→ RTP 打包发送 | 快照条件变量；MFT 事件 | `stop()`：置位 + join + 释放 MFT |
| 7 | 相机/设备回调线程 | Media Foundation 内部 | 由驱动决定 | 填充相机缓冲 | — | 随 `source->close()` 释放 |
| 8 | MessagePump（中枢） | `IOrchestrator` | 1 | 消费消息队列、合并状态、注入快照、派发命令与事件、看门狗 | 消息队列条件变量 | 停止位 + join |
| 9 | AudioCapture | `WacAudioSource` | 1 | WASAPI 事件回调取 10 ms 块 → SPSC 环形缓冲 | `WaitForSingleObject` | 停止位 + 取消事件 + join |
| 10 | Vad/Segmenter | `SpeechSegmenter` | 1 | 从环形缓冲取块 → VAD 打分 → 断句 → `post(STATE_UPDATE)` | 环形缓冲条件变量 | 停止位 + join |
| 11 | Asr | `TurnRuntime` | 1 | 消费语音段 → 流式识别 → `post(EVENT/ASR_*)` | ASR 队列（容量 4） | 停止位 + `IAsr::stop()` + join |
| 12 | TurnExecutor（回合图） | `TurnRuntime` | 1 | 状态机 + `context_render` + LLM 流式 + plan 执行 | 回合队列 / LLM 网络 | 停止位 + cancel + join |
| 13 | Tts | `TurnRuntime` | 1 | 切句 → 合成 → 播放队列（容量 32） | 合成/播放队列 | 停止位 + `stop()` + join |
| 14 | Playback | `WacAudioSink` | 1 | WASAPI 渲染（预留 AEC 参考信号） | 音频设备 | 停止位 + join |

> 线程 8~14 的完整规格（队列容量、优先级、共享对象保护）见 [10.14](#1014-线程与同步定稿)。
> **8~14 全部由中枢创建与托管**，且一律不得复用调度层 `ThreadPool`：音频流会击穿其有界队列，
> 并让 `waitIdle()` 被长调用挂起。

**跨线程共享与同步**

| 共享对象 | 保护方式 | 说明 |
|---|---|---|
| `FramePool` 空闲表 | `std::mutex` | 采集线程 acquire，worker 释放归还 |
| `ThreadPool` 队列 | `mutex` + 2 个 `condition_variable` | 满时 `block` 或直接拒绝 |
| `PreviewHub` 最新快照 | `mutex` + `condition_variable` | 单槽覆盖式信箱，`seq` 单调递增；消费者「只要新帧」 |
| `MjpegSink` 最新 JPEG | `mutex` + `condition_variable` + `seq` | 编码线程产、连接线程消 |
| `RuntimeStats` | `mutex` | 数据流线程写、HTTP 线程读 |
| `RuntimeTunables::StageTune` | `std::atomic` | HTTP 写、阶段每帧读 |
| `CommandQueue`（中枢内部） | `mutex` | 控制面只 `post`；派发与结果回填由中枢负责 |
| 日志环形缓冲 / 文件 | `mutex` | 所有线程写，`seq` 支持增量拉取 |
| `PersonStateStore` | `mutex` + `map` | 帧图/音频轨/回合图分区写，回合图与 HTTP 读；快照返回值拷贝 |
| 中枢消息队列（中枢内部） | 各自 `mutex` + `condition_variable` | 有界，满则丢最旧并计数（见 10.2.3） |
| 音频环形缓冲 | SPSC 无锁（`atomic<uint64_t>` 读写指针） | 单生产者（采集）、单消费者（VAD） |
| 语音段 / 播放队列 | `mutex` + `condition_variable` | 容量分别 4 / 32，满则丢最旧并计数 |
| `CancelToken` | `std::atomic<bool>` | 贯穿 LLM / TTS / 播放，`cancel()` 幂等 |

**线程模型三条纪律**

1. **Media Foundation 资源只归主线程**：打开、读帧、关闭都在主循环，HTTP 线程只投递命令。
2. **HTTP 工作线程调用 MF 前必须自备 COM**：`enumerateVideoDevices` 内部 `CoInitializeEx(MTA)` / `CoUninitialize`。
3. **旁路线程只读共享对象**：预览与上报都不反向调用主流水线。

---

## 6. 配置与热改边界

| 配置项 | 级别 | 机制 |
|---|---|---|
| `pipeline.stages[].conf / iou / max_det / every_n_frames` | 🟢 热改 | `StageTune` 原子量，阶段逐帧现读 |
| `preview.overlay / jpeg_quality / fps` | 🟢 热改 | `PreviewHub/updateConfig`、`MjpegSink/updateConfig` |
| `preview.width / height` | 🟡 条件热改 | RTP 关闭时可热改；RTP 开启时编码器与 SDP 已固化 → `requires_restart` |
| `logging.level` | 🟢 热改 | `setLogLevel` 立即生效 |
| `source.index / width / height / fps / type` | 🟡 切源 | 命令队列 + 主循环执行；同设备同尺寸为 no-op，尺寸变更被拒绝 |
| `interaction.attention.threshold / weights / cooldown_ms` | 🟢 热改 | 门控每 100 ms 现读 |
| `interaction.orchestrator.watchdog_ms` | 🟢 热改 | 下次心跳检查生效 |
| `interaction.orchestrator.mailbox_capacity / state_queue_capacity / query_capacity / batch_max` | 🔴 需重启 | 队列在启动期固定 |
| `interaction.dialog.attending_timeout_ms / idle_timeout_ms / history_turns` | 🟢 热改 | 下一回合生效 |
| `interaction.dialog.clarify_confidence / max_clarify_times / plan_max_steps` | 🟢 热改 | 下一回合生效 |
| `interaction.state.prompt_budget_tokens / snapshot_max_age_ms` | 🟢 热改 | 下次渲染生效 |
| `interaction.llm.temperature / max_tokens` | 🟢 热改 | 下一回合生效 |
| `interaction.tts.voice / rate` | 🟢 热改 | 下一句生效 |
| `interaction.audio.vad.*`（阈值与时长） | 🟢 热改 | 下一帧生效 |
| `interaction.tools.allow / enabled` | 🟡 重载 | 重建工具注册表，不停流水线 |
| `interaction.audio.device_index / sample_rate`、`asr.model`、`llm.base_url / model`、`tts.backend` | 🔴 需重启 | 返回 `requires_restart` |
| 流水线拓扑、`models`、`device`、`backend`、`scheduler`、`preprocess`、`report`、`preview.http_port`、`preview.rtp_*`、`preview.webrtc_*` | 🔴 需重启 | 返回 `requires_restart`，页面黄条提示 |

配置改动**只作用于内存**，不写回 `configs/*.json`。

---

## 7. 关键约束与已知坑

| 约束 / 坑 | 原因 | 规避 |
|---|---|---|
| 退出必须先停线程池再关 MF | 否则 worker 卡在退出路径 | 见 4.6 顺序 |
| 收尾用 `ExitProcess` | CRT `atexit` 与第三方运行时组合会死锁 | 显式释放后直接结束进程 |
| 阶段实例必须串行化 | 同一实例被多帧并发调用，推理后端串行 | `YoloDetectStage::m_muStage` |
| `ThreadPool` 任务变量必须每轮局部 | 否则空闲 worker 持有上一帧句柄 → 帧池耗尽 | `workerLoop` 内局部 `fnTask` 并置空 |
| `MjpegSink` 的已发送序号必须每连接独立 | chunked provider 回调会被反复调用 | 序号放 `shared_ptr`，清理回调里退订 |
| MF H.264 MFT 是异步的 | 同步调用返回 `E_UNEXPECTED` | `METransformNeedInput/HaveOutput` 事件驱动 |
| 叠加文字只支持 ASCII | 内置 5x7 点阵字体覆盖 0x20~0x5F，避免引入 FreeType/GDI | 中文类别名会渲染为 `?`；需要中文时替换为位图字体 |
| H.264 编码器尺寸在 `open` 时固化 | NV12 缓冲按该尺寸分配 | 尺寸不符的帧直接丢弃；热改尺寸归 `requires_restart` |
| `CreateStreamOnHGlobal` 必须传 `fDeleteOnRelease=FALSE` | 否则 `IStream::Release` 与 `GlobalFree` 双重释放 → 堆损坏 | 由 `encodeJpegBgr` 统一释放一次 |
| 相机被上次进程占用 | MF 报 `0xC00D3704` | 杀进程后等数秒再启动 |
| 驱动对 `SetCurrentMediaType(RGB32 + 任意尺寸)` 返回 `S_OK` 却静默忽略尺寸 | 本机 USB 相机实测：等 5 s，输出仍是原生 1920x1080 | 采集改走**原生 NV12** 类型匹配（0 ms），颜色由 `nv12ToBgra` 自行转换 |
| 相机出流后改媒体类型（含仅改尺寸）会让流永久停摆 | 本机驱动实测：先回一个 `MF_SOURCE_READERF_STREAMTICK` 再无声；`Flush`/`Stop+Shutdown`/`MFShutdown`/复用读取器均无效 | 运行时**拒绝**分辨率变更；同尺寸切换保持现状不做动作；要改采集尺寸就重启进程 |
| 同设备"原地重配"连重建帧池都会导致停流 | 实测：no-op 存活，重建 `FramePool` 即阻塞 | 同尺寸切源完全不做动作（不重建池、不碰 MF） |
| 硬重开后设备可能不再出样本 | 驱动释放相机后需要数秒才真正停流 | `close()` 用 `Stop+Shutdown`，重开前等 `kDeviceSettleMs`（4.5 s）；仅用于切设备索引 |
| 相机只提供 NV12/MJPG/YUY2，无 RGB32 | 原生模式枚举结果（71 个组合 / 6 种尺寸） | NV12 直接匹配；非 NV12 兜底才回退 RGB32（会走 Video Processor） |
| `nv12ToBgra` 必须 SSE2 | 标量实现在 Debug 构建下 1080p 需 ~50 ms（掉到 20 fps） | SSE2 版 2.7~3 ms，30 fps 稳定 |
| 相对路径不绑死 CWD | 从 `build\` 启动也要能找到配置/模型 | 依次在 当前目录 / exe 目录 / exe 上一级 查找 |
| 离线场景下 HTTP 上报会持续失败 | 服务端未启动 | 失败日志按 1/100 次节流；`drop_oldest` 不阻塞流水线 |
| 事件/状态两轨不可混用同一队列 | 30fps 的视觉若走事件队列会击穿队列 | 状态用「快照 + TTL」，只有一次性信号走 `EVENT` 消息 |
| 陈旧状态必须降级为 `unknown` | 8 s 前的情绪与现在不是一回事 | 字段带 TTL，`snapshotBefore(utt.end, maxAge)` 二次过滤 |
| 状态块不得进对话历史 | 否则每轮重复计入 token 且污染语义 | 只渲染为独立 `role=system`，每轮整体替换 |
| `ContextBuilder` 输出必须逐字节稳定 | 否则 prompt 缓存失效、行为不可复现 | 固定字段顺序 + golden file 单测 |
| LLM/TTS 不得放进 DAG | 会被 `ThreadPool` 队列与阶段锁阻塞，拖死 `waitIdle()` | 独立常驻线程，`CancelToken` 贯穿全链 |
| 半双工期间必须关 ASR | 否则 TTS 播放会被自己识别成用户说话 | `SPEAKING` 状态禁用 ASR，只保留采集供未来 AEC |

---

## 8. 扩展点

| 方向 | 接入方式 |
|---|---|
| 换推理后端（TensorRT / OpenVINO） | 实现 `IInferBackend` 并在 `createOnnxRuntimeBackend` 同级添加工厂；阶段与流水线不改 |
| 多模型协作 | 在 `pipeline.stages[]` 里声明多个 `yolo_detect` 阶段并连边，fan-out/fan-in 由 DAG 表达 |
| 音频数据流 | 独立事件轨：`IAudioSource`(WASAPI) → VAD → `IAsr` → `Utterance` → `post(EVENT)` → 中枢；见第 10 章 |
| **新增一条感知管线** | ① 在 `StateFieldDef` 表注册字段 → ② 阶段内 `IPersonStateStore::publish()` → ③ 渲染模板自动适配，LLM 侧零改动 |
| 换 ASR / LLM / TTS 后端 | 实现 `IAsr` / `ILlmClient` / `ITts`，在 `TurnRuntime` 装配处按配置分支；状态机与模板不改 |
| 新增设备能力 | 实现 `ITool::spec()/invoke()` 并 `ToolRegistry::registerTool()`；需加入 `tools.allow` 才可被执行 |
| 表现层对接（桌宠/数字人） | 订阅中枢对外的状态与 `TTS_START/END`、`ATTENTION` 事件，通过 WebSocket 推送状态与口型事件 |
| 新上报协议（MQTT / WebSocket） | 实现 `IReporter`，`main` 里按 `report.type` 分支创建 |
| WebRTC 预览 | 复用 `MfH264Encoder` 输出，新增 `WebRtcSink`，在 `MjpegSink` 的路由钩子里加信令接口 |
| 新调试项 | `RuntimeStats` 加字段 + `toJson`，或 `StageTune` 加原子量 + `parseXxxPatch` 校验 |
| 其他平台 | 替换 `io/mf_source.cpp`（GStreamer/V4L2）、`preview/h264_encoder.cpp`、`report/winhttp_client.cpp` |

---

## 9. 性能基线（本机实测）

| 指标 | 数值 | 条件 |
|---|---|---|
| 采集/提交帧率 | 30 fps | 1920×1080，GPU 后端 |
| 预处理 | 15~23 ms | letterbox 1080p → 640×640（纯 CPU） |
| 推理 | 6 ms | RTX 5070 Ti，CUDA EP，640×640 |
| 后处理 | < 1 ms | end2end 1×300×6 解码 + 软 NMS |
| 端到端（单帧） | 22~30 ms | 采集到结果 |
| 启动预热 | ~1.4 s | CUDA EP + cuDNN 算法搜索（`HEURISTIC`） |
| MJPEG 单帧 | 80~150 KB | 1080p，质量 70 |
| RTP 码率 | ~0.8 Mbps | 720p / 2.5 Mbps 上限内的实际均值 |
| 退出收尾 | ~2.6 s | 含 1 s 上报 flush + MF/ORT 释放 |
| NV12→BGRA | 2.7~3 ms | 1080p，SSE2 |
| 状态快照 | ≤ 0.2 ms | 250 token 预算下 |

**交互链路目标（SLO）**

| 指标 | 目标 | 说明 |
|---|---|---|
| 端到端首响 | P50 ≤ 1500 ms / P95 ≤ 2500 ms | 说完 → 出声 |
| ASR final | ≤ 300 ms | 10 s 音频，GPU |
| LLM 首 token | ≤ 800 ms | 首句要求短 |
| TTS 首包 | ≤ 400 ms | 按句切分合成 |
| 音频线程 CPU | ≤ 8% 单核 | 不得影响 30 fps 视觉链 |
| 门控误触发 | ≤ 5 次/分钟 | 无人说话时 |

拆解：`VAD 200~300 + ASR 150~300 + LLM 首 token 400~800 + TTS 首包 200~400 + 起播 ~50`

---

## 10. 多模态交互框架（定稿）

> 本章为**定稿设计**，可直接作为实现依据。字段名、接口签名、配置键、阈值、报文 schema 均为最终值。
> 实现顺序见 [10.19](#1019-实施顺序)。

### 10.1 定位与范围

**一句话**：一个**持续在场**地感知人、按**显著性**自主决定是否介入、并能**调用本机/设备能力**
完成任务的**边缘多模态实时 Agent 框架**。3D 桌宠/数字人是它的表现层，不属于内核。

| 维度 | 能力 | 归属 |
|---|---|---|
| 看 | 摄像头 → 人脸 → 表情 / 情绪 / 视线 | 帧图（`face_emotion` 阶段） |
| 听 | 麦克风 → VAD → ASR → `Utterance` | 音频轨（`audio/`） |
| 想 | 人物状态 → LLM 意图分析 → 结构化计划 | `turn/` + `dialog/` |
| 说 | 文本 → 流式 TTS → 扬声器 | `dialog/` |
| 做 | 计划 → 工具注册表（白名单 + 权限）→ 执行 | `tools/` |

**差异化定位**（不是"能看到听到"——大厂已具备；真正差异是下面四条）：

| # | 差异点 | 为何大厂做不到 |
|---|---|---|
| ① | **持续在场** | 会话式助手是"你叫它它才在"；本框架常驻感知，`presence ≠ invocation` |
| ② | **能动手** | 调用本机 / 设备能力；云端助手被沙盒限制，这是结构性优势 |
| ③ | **可私有化** | 本地 ASR/TTS，原始音视频不出机，只发文本 |
| ④ | **表现层自由** | 内核无头，形象由前端自由对接；同一内核可落 PC 也可落 Jetson |

**本期范围（v1）**

| 纳入 | 不纳入 |
|---|---|
| 语音闭环：采集 → VAD → ASR → LLM → TTS → 播放 | 3D / Live2D 渲染（属表现层） |
| 人脸情绪作为对话上下文 | 全双工 AEC（v1 走半双工） |
| 交互状态机 + 注意力门控 | 长期记忆 / 人格编辑器 |
| 工具调用框架（注册、白名单、权限、执行） | 具体业务工具实现（按需注册） |
| 网页面板 + MJPEG 状态叠加作为观测面 | 多说话人分离（字段预留） |

### 10.2 总体架构：编排层作为中枢

**编排层是系统的唯一中枢**，职责有四条，缺一不可：

| # | 职责 | 说明 |
|---|---|---|
| 1 | **消息路由** | 跨模块的控制命令、事件、状态更新、查询，全部经 `MessageRouter` 投递 |
| 2 | **图调度** | 帧图（每帧）与回合图（每回合）的构建、派发、超时与取消 |
| 3 | **状态唯一写者** | 只有中枢可以写 `PersonStateStore`；其它模块只能发 `STATE_UPDATE` |
| 4 | **线程托管** | 音频、VAD、ASR、TTS、播放、回合图执行器全部由中枢创建与停止 |

#### 10.2.1 中枢契约

```cpp
// include/nawa/pipeline/iorchestrator.h
enum class EMsgKind : uint8_t {
    NAWA_MSG_COMMAND,        // 切源 / 启停 / 取消 / 热改
    NAWA_MSG_STATE_UPDATE,   // 字段级状态更新（音频轨、场景探针）
    NAWA_MSG_EVENT,          // SPEECH_* / ASR_FINAL / TTS_* / TOOL_RESULT
    NAWA_MSG_DATA_READY,     // 数据面就绪（payload 内是句柄，不搬运数据）
    NAWA_MSG_QUERY           // 同步查询：快照 / 统计
};

struct OrchestratorMessage {
    EMsgKind    m_enKind = EMsgKind::NAWA_MSG_EVENT;
    int64_t     m_s64TsMs = 0;        // 产生时刻（单调时钟）
    std::string m_sTopic;             // "source.switch" / "speech.last_text" / "asr.final"
    std::string m_sPayload;           // JSON；STATE_UPDATE 时为 StateValue 序列化
    uint64_t    m_u64RequestId = 0;   // QUERY 配对用
};

class IOrchestrator {
public:
    virtual ~IOrchestrator() = default;

    /// 唯一入口：非阻塞投递；队列满则丢最旧并计数
    virtual bool post(const OrchestratorMessage& stMsg) = 0;

    /// 同步请求（快照 / 统计），带超时；超时返回 false
    virtual bool request(const OrchestratorMessage& stReq, OrchestratorMessage& stResp,
                         int32_t s32TimeoutMs) = 0;

    /// 只登记数据面订阅关系；中枢不搬运数据，仅传递句柄
    virtual SubscriptionId subscribeData(EDataTopic enTopic, DataCallback fnCb) = 0;
};
```

**谁可以调用什么**

| 角色 | `post` | `request` | `subscribeData` | 允许直接持有 |
|---|---|---|---|---|
| ⑦a 音频轨 | ✅ | ❌ | ❌ | 自己的设备对象 |
| ⑦b/⑦c 节点实现 | ✅ | ✅（仅在节点执行期间） | ✅ | 无 |
| 旁路 B 控制面 | ✅ | ✅ | ❌ | 无 |
| 应用层（主循环宿主） | ✅ | ❌ | ✅ | `IFrameSource`（唯一所有者） |
| 帧图 / 回合图节点 | ✅ | ✅ | ✅ | 由中枢**注入**的入参（含快照） |
| ⑤ 状态容器 / ⑥ 上报层 | ❌ | ❌ | ❌ | 由中枢调用，不对外暴露句柄 |

> **禁止**：任何模块持有 `IPersonStateStore`、`IEventBus`、`CommandQueue` 的公开句柄。
> 这三者降级为中枢内部实现。

#### 10.2.2 数据面例外（句柄订阅）

大块数据**不进消息队列**，否则每次 30 fps 的 8 MB 帧都会多一次拷贝并让中枢成为背压瓶颈。

| 数据 | 传递方式 |
|---|---|
| `FrameHandle` | 主循环 → 帧图（`submit`）→ 帧内节点 |
| `PreviewSnapshotPtr` | 帧图 → 旁路 A（`subscribeData(DATA_PREVIEW)`） |
| PCM 块 | 音频轨 → 内部 SPSC 环形缓冲（**音频子系统私有**，不经中枢） |
| JPEG / H.264 帧 | 旁路 A 内部 |

中枢只保存"最新句柄 + 序号"，订阅者拉取时取最新值；**它不排队、不拷贝、不做背压**。

#### 10.2.3 消息队列与背压

| 队列 | 容量 | 满策略 |
|---|---|---|
| `COMMAND` | 64 | 丢最旧 + `dropped_commands++` |
| `STATE_UPDATE` | 256 | 同字段覆盖（合并），不改字段数 |
| `EVENT` | 64 | 丢最旧 + `dropped_events++` |
| `QUERY` | 32 | 立即返回超时 |
| 状态合并落地 | 每帧一次 | 按帧节拍批量合并，避免 30×/s 的 map 争用 |

#### 10.2.4 两张图

编排层承担**两张图**，它们共用同一份 `PersonState`，但**不共享线程池、互不阻塞**：

| 图 | 触发 | 频率 | 执行者 | 职责 |
|---|---|---|---|---|
| **帧图** | 主循环 `submit(ctx)` | 每帧（30 fps） | `ThreadPool` | 看（视觉量化）+ 汇总 + 打包 + 上报/预览 |
| **回合图** | `ASR_FINAL` 或网页打字输入 | 一次交互一次 | 单线程串行执行器 | 想（LLM 意图）+ 说（TTS）+ 做（工具） |

```
【中枢 · MessageRouter】
  post() / request() / subscribeData()  —— 所有跨模块交互的唯一入口
     │
     ├─► 帧图（ThreadPool）
     │     face_emotion → state_aggregate → result_pack → report / preview
     │                                      │ 写视频分区
     ├─► 回合图（单线程）
     │     context_render → llm_stream → plan_execute → tts → report_turn
     │                                      │ 读快照（中枢注入）· 写交互分区
     └─► ⑤ state/  ·  ⑥ report/  ·  旁路 A/B
```

#### 10.2.5 帧图

| 节点 | 语义 | 备注 |
|---|---|---|
| `face_emotion` | 人脸检测 → crop → 情绪分类 → 写 `ctx` 的视频量化结果 | 新增阶段类型 |
| `state_aggregate` | 读本帧视频量化 + 消费中枢的状态合并队列 → 按 `EMergeRule` 合并 → 写视频分区 → 把快照挂到 `ctx` | **纯内存操作，≤ 0.2 ms**；不等待任何外部调用 |
| `result_pack` | 产出 `PersonStateSnapshot` 与 `ResultEnvelope` | 交给 ⑤ 结果封装层 |
| `report` | 帧报文上报（`nawa.result/1`） | 已有阶段 |
| `preview` | 预览推流 | 已有阶段 |

**帧图禁止**：任何网络调用、任何阻塞等待、任何超过 1 ms 的外部 IO。
`state_aggregate` 是**唯一写状态的地方**，其它节点只能读 `ctx`。

#### 10.2.6 回合图

| 节点 | 语义 | 超时 |
|---|---|---|
| `context_render` | 用中枢**注入**的快照 + 历史 + 工具清单 → messages | — |
| `llm_stream` | 调 `ILlmClient::streamChat`，流式增量切句 | `first_token_timeout_ms` / `total_timeout_ms` |
| `plan_execute` | `IntentValidator` 校验 → 按 `plan[]` 依次执行 `speak` / `tool` | `tools.timeout_ms` |
| `tts` | 句子 → `ITts::speakStream` → 播放队列 | — |
| `report_turn` | 产出 `nawa.dialog/1` 报文 | — |

**回合图约束**

1. **一次只跑一个回合**（单线程串行执行器），新的 `ASR_FINAL` 在回合进行中被丢弃并计数。
2. `CancelToken` 贯穿全部节点，`cancel()` 幂等；取消后状态机回 `IDLE`。
3. 回合图**不得占用 `ThreadPool`**——否则会让帧图的 `waitIdle()` 等一个网络超时。
4. 节点**不得自行读取状态存储**：快照由中枢在节点执行前注入，保证同一回合内视图一致。

#### 10.2.7 双图的三条硬约束（不可违反）

| # | 约束 | 原因 |
|---|---|---|
| 1 | **LLM/TTS 不进帧图** | 会被有界队列与阶段互斥量阻塞，拖死 `waitIdle()` 与切源/退出 |
| 2 | **音频不按帧投递** | 1600 块/秒会击穿队列；音频语义是"一句话一次" |
| 3 | **跨模块只发消息，不持句柄** | 否则中枢失去唯一入口，可观测性与拓扑可配性全部失效 |

#### 10.2.8 与"各管线独立量化"的对应关系

| 环节 | 承担者 | 产物 | 通信方式 |
|---|---|---|---|
| 视频管线量化 | 帧图 `face_emotion` | `person.*` / `emotion.*` / `face.*` | 写 `ctx`（帧内） |
| 音频管线量化 | ⑦a 音频轨线程 | `speech.*` / `env.*` | `post(STATE_UPDATE)` |
| **汇总** | 帧图 `state_aggregate`（中枢的一部分） | 合并后的事实集 | 消费合并队列 |
| **封装最终上下文** | ⑤ 结果封装层 `state/` | `PersonStateSnapshot`（+ 模板视图） | 中枢写入 |
| **后处理分派** | 帧图 `report` / 回合图 `llm_stream`… | 上报 / LLM / 执行 / TTS | 中枢派发 |

#### 10.2.9 中枢自身的可靠性

| 风险 | 缓解 |
|---|---|
| 中枢线程卡死 → 全系统停摆 | 心跳看门狗（`orchestrator.watchdog_ms`，默认 2000）：超时置 `orchestrator.state=stalled`，停止派发并告警 |
| 消息积压 | 每类独立有界队列 + 丢最旧 + 计数器，`/api/stats` 可见 |
| 中枢重启 | 不支持热重启；异常即进入收尾（与 §4.6 一致） |

### 10.3 三条铁律

| # | 铁律 | 违反后果 |
|---|---|---|
| 1 | **状态是覆盖写，不是追加日志** | 情绪是"现在怎么样"，不是"曾经发生过什么"。追加式会让状态无界增长且语义漂移 |
| 2 | **`false` ≠ `unknown`** | 三态必须显式：`null`（没数据）/ 具体值 / 明确 false。否则 LLM 把"没拍到"当成"不开心" |
| 3 | **陈旧值不许骗 LLM** | 每字段带 TTL，过期降级为 `unknown` 并在 `missing` 中显式列出 |

### 10.4 分层职责

| 编号 | 层 / 模块 | 目录 | 职责 | 不负责 |
|---|---|---|---|---|
| ④ | 编排层 · **中枢** | `pipeline/orchestrator`、`message_router` | **唯一消息入口**（`post` / `request` / `subscribeData`）、状态合并队列、快照注入、线程托管、看门狗 | 不实现节点业务语义 |
| ④ | 编排层 · 帧图 | `pipeline/` | 阶段 DAG 构建与派发；`state_aggregate` 汇总、`result_pack` 打包、`report` / `preview` 分支 | 不实现节点业务语义 |
| ④ | 编排层 · 回合图 | `turn/` | `context_render → llm_stream → plan_execute → tts → report_turn` 的**单线程串行**执行、取消、超时 | 不直接操作音频设备 |
| ⑤ | 结果封装层 · 状态容器 | `state/` | 字段注册、事实合并、TTL 清理、快照与时间对齐、模板视图 —— **最终人物状态上下文的唯一载体**（**仅中枢可写**） | 不渲染 prompt、不调 LLM |
| ⑤ | 结果封装层 · 帧报文 | `result/` | `PipelineContext` → `ResultEnvelope` | 不发送 |
| ⑦a | 交互面 · 音频轨 | `audio/` | WASAPI 采集/渲染、VAD 断句、`Utterance` 产出；量化结果以 `STATE_UPDATE` 上报 | 不做语义理解；不直写状态 |
| ⑦b | 交互面 · 意图与对话 | `dialog/` | `PromptBuilder` / `ContextBuilder`、**意图分析**、`IntentValidator`、`PlanExecutor`、`Conversation` | 不含表现层；不持状态句柄 |
| ⑦c | 交互面 · 能力执行 | `tools/` | 工具注册表、白名单、权限、执行 | 不决定"要不要做" |

> 编号说明：`④` 是同一层的**中枢 + 两张图**，`⑤` 是同一层的两个产物（状态上下文 / 帧报文）。
> 事件总线已降级为中枢内部实现（`pipeline/message_router`），不再是独立模块。

### 10.5 状态型 vs 事件型（强制二分）

若把 30fps 的情绪也塞进事件队列，队列必被击穿。

| 类型 | 例子 | 投递方式 |
|---|---|---|
| **状态型**（持续存在） | 在场、情绪、视线、音量、疲劳度 | **快照 + TTL**，谁用谁拉 |
| **事件型**（一次性有序） | 语音开始/结束、ASR final、TTS 开始/结束、被打断、工具结果 | **队列 + 按序消费** |

回合图的消费方式是「**收事件 + 拉快照**」，而不是被每帧推着走。

---

### 10.6 数据契约

#### 10.6.1 状态值

```cpp
// include/nawa/state/state_value.h
enum class EStateType : uint8_t {
    NAWA_STATE_BOOL,
    NAWA_STATE_INT,
    NAWA_STATE_FLOAT,
    NAWA_STATE_STRING,
    NAWA_STATE_JSON      // 复合值（如 head_pose），按原样透传给模板
};

enum class EMergeRule : uint8_t {
    NAWA_MERGE_OVERWRITE,   // 后写覆盖
    NAWA_MERGE_MAX_CONF,    // 取置信度最高者，记录 source
    NAWA_MERGE_FUSE,        // 加权平均，保留分源
    NAWA_MERGE_PRIORITY     // 高 priority 覆盖低
};

struct StateValue {
    EStateType  m_enType = EStateType::NAWA_STATE_FLOAT;
    bool        m_bValid = false;        // false → unknown（对外渲染为 null）
    int64_t     m_s64TsMs = 0;           // 单调时钟毫秒（steady_clock）
    float       m_f32Conf = 0.0F;        // [0,1]
    int32_t     m_s32Priority = 0;       // 冲突时的来源优先级，越大越优先
    std::string m_sSource;               // "video" / "audio" / "dialog" / "scene"
    bool        m_bBool = false;
    int64_t     m_s64Int = 0;
    double      m_d64Float = 0.0;
    std::string m_sText;                 // STRING 或 JSON 原文
};
```

#### 10.6.2 快照

```cpp
// include/nawa/state/person_snapshot.h
struct PersonSnapshot {
    int64_t m_s64TsMs = 0;               // 快照生成时刻
    uint32_t m_u32SchemaVer = 1;
    std::map<std::string, StateValue> m_mapFields;   // 仅含已注册字段
    std::vector<std::string> m_vecMissing;           // 过期或从未发布的字段名
};
```

`m_mapFields` 中**允许出现 `m_bValid == false` 的项**（表示"这一层本应有但当前没有"），
渲染时统一转 `null`；`m_vecMissing` 只用于模板末尾的 `missing` 数组与调试面板。

#### 10.6.3 状态存储

```cpp
// include/nawa/state/iperson_state_store.h
class IPersonStateStore {
public:
    virtual ~IPersonStateStore() = default;

    /// 发布一个字段事实；字段未注册时返回 false（不抛异常、不自动注册）
    virtual bool publish(const std::string& sField, const StateValue& stValue) = 0;

    /// 取当前快照，超过 maxAgeMs 的字段置为 invalid
    virtual PersonSnapshot snapshot(int64_t s64MaxAgeMs) const = 0;

    /// 取"某个时刻"的快照（用于与话语时间对齐）；ts 之后发布的字段不参与
    virtual PersonSnapshot snapshotBefore(int64_t s64TsMs, int64_t s64MaxAgeMs) const = 0;

    /// 注册字段（启动期完成，运行期不再增删）
    virtual bool registerField(const StateFieldDef& stDef) = 0;

    /// 导出原始状态（调试台）
    virtual std::string toJson(const PersonSnapshot& stSnap) const = 0;
};
```

**线程安全与访问限制**：内部单 `std::mutex` + `std::map`，`snapshot()` 返回**值拷贝**。

| 操作 | 允许调用者 | 说明 |
|---|---|---|
| `registerField` | 仅中枢（启动期） | 运行期不再增删字段 |
| `publish` | **仅中枢**（`state_aggregate` 与消息合并器） | 其它模块只能 `post(STATE_UPDATE)` |
| `snapshot` / `snapshotBefore` | **仅中枢** | 由中枢**注入**给回合图节点，节点不持句柄 |
| `toJson` | 仅中枢（供旁路 B 调试台） | 外部通过 `QUERY/state.snapshot` 获取 |

> 这条限制是"编排层为中枢"的核心体现：**状态容器不对外暴露句柄**，只在中枢内部被调用。

#### 10.6.4 话语

```cpp
// include/nawa/audio/utterance.h
struct Utterance {
    std::string m_sText;             // final 或 partial 文本
    int64_t     m_s64StartMs = 0;    // 语音起点（单调时钟）
    int64_t     m_s64EndMs = 0;      // 断句点
    int64_t     m_s64DurationMs = 0;
    float       m_f32Confidence = 0.0F;
    bool        m_bFinal = false;    // false = 中间结果，只喂 UI
    int32_t     m_s32SpeakerId = 0;  // 预留
    std::string m_sLanguage;         // "zh" / "en" / ""（未知）
};
```

**partial 绝不进 LLM**：流式 ASR 的中间结果会反复改写，送进模型会答非所问且白烧 token。

#### 10.6.5 事件（中枢内部）

事件不再是独立模块的公共接口，而是**中枢消息的一种**（`EMsgKind::NAWA_MSG_EVENT`）。
下面的枚举用于 `m_sTopic` 的规范化与中枢内部路由表。

```cpp
// include/nawa/pipeline/interaction_event.h（中枢内部，不对外暴露）
enum class EEventKind : uint8_t {
    NAWA_EVT_SPEECH_START,     // VAD 判定开口
    NAWA_EVT_SPEECH_END,       // VAD 判定断句（含未识别音频段）
    NAWA_EVT_ASR_PARTIAL,      // 中间识别结果（只给 UI）
    NAWA_EVT_ASR_FINAL,        // 最终结果（触发新回合）
    NAWA_EVT_ATTENTION,        // 门控分数变化（节流 100ms）
    NAWA_EVT_TTS_START,
    NAWA_EVT_TTS_END,
    NAWA_EVT_INTERRUPT,        // 用户/UI 请求打断
    NAWA_EVT_TOOL_RESULT,
    NAWA_EVT_SOURCE_RESULT,    // 切源命令执行结果回填
    NAWA_EVT_ERROR
};

struct InteractionEvent {
    EEventKind  m_enKind = EEventKind::NAWA_EVT_ERROR;
    int64_t     m_s64TsMs = 0;
    double      m_d64Score = 0.0;    // ATTENTION 专用
    Utterance   m_stUtterance;       // ASR / SPEECH_* 专用
    std::string m_sPayload;          // JSON：tool 结果、错误详情
};
```

**投递规则**：所有事件一律 `orchestrator->post(EVENT/...)`，由中枢按 10.2.1 路由表分发。
**不再存在 `IEventBus::subscribe` / `publish` 的公共接口**——订阅关系只在中枢内部维护，
订阅者不持有总线句柄。

`post()` 与中枢内部派发**必须非阻塞**：订阅者不得在派发线程上做 IO 或长耗时计算，
需要重活的一律转到自己的线程。中枢每类消息带独立有界队列（见 10.2.3），满时丢最旧并计数。

---

### 10.7 PersonState 字段字典（定稿）

字段名一经发布不得改名（改名视为新字段 + 旧字段标 `deprecated`）。

#### 10.7.1 分层与 TTL

| 字段 | 类型 | 单位 | TTL | 合并规则 | 来源 | 说明 |
|---|---|---|---|---|---|---|
| `person.present` | BOOL | — | 3000 ms | OVERWRITE | video | 画面中是否有人 |
| `person.face_visible` | BOOL | — | 2000 ms | OVERWRITE | video | 人脸是否可见（可判"确定没人脸"） |
| `person.distance_band` | ENUM | — | 2000 ms | OVERWRITE | video | `near` / `mid` / `far`，由人脸框面积估算 |
| `person.identity` | STRING | — | 30000 ms | MAX_CONF | video | 预留：人脸识别 ID |
| `emotion.label` | ENUM | — | 2000 ms | MAX_CONF | video | `neutral/happy/sad/angry/surprised/fear/tired` |
| `emotion.conf` | FLOAT | — | 2000 ms | MAX_CONF | video | 与 label 同源 |
| `emotion.valence` | FLOAT | — | 2000 ms | FUSE | video | `[-1,1]` |
| `emotion.arousal` | FLOAT | — | 2000 ms | FUSE | video | `[0,1]` |
| `emotion.held_ms` | INT | ms | 2000 ms | OVERWRITE | video | 当前情绪已持续时长 |
| `face.gaze` | ENUM | — | 1500 ms | OVERWRITE | video | `camera` / `screen` / `away` |
| `face.head_pose` | JSON | — | 1500 ms | OVERWRITE | video | `{"yaw":0,"pitch":0,"roll":0}`（度） |
| `speech.speaking` | BOOL | — | 500 ms | OVERWRITE | audio | VAD 实时判定 |
| `speech.partial_text` | STRING | — | 1000 ms | OVERWRITE | audio | 仅展示，不进 LLM |
| `speech.last_text` | STRING | — | 15000 ms | OVERWRITE | audio | 最近一句 final |
| `speech.last_end_ms` | INT | ms | 15000 ms | OVERWRITE | audio | 最近一句 final 的结束时刻 |
| `speech.last_conf` | FLOAT | — | 15000 ms | OVERWRITE | audio | 最近一句 final 的置信度 |
| `speech.language` | ENUM | — | 60000 ms | OVERWRITE | audio | `zh` / `en` / `unknown` |
| `physio.heart_rate_est` | INT | bpm | 10000 ms | FUSE | video | 预留：rPPG |
| `physio.blink_rate` | FLOAT | /min | 10000 ms | FUSE | video | 预留 |
| `physio.fatigue` | FLOAT | — | 10000 ms | FUSE | video | 预留 `[0,1]` |
| `env.noise_db` | FLOAT | dBFS | 3000 ms | FUSE | audio | 环境噪声估计 |
| `interaction.dialog_state` | ENUM | — | 0（永不过期） | OVERWRITE | dialog | 见 10.9 |
| `interaction.attention_score` | FLOAT | — | 2000 ms | OVERWRITE | dialog | 见 10.10 |
| `interaction.since_last_ms` | INT | ms | 0（永不过期） | OVERWRITE | dialog | 距上次交互完成 |
| `interaction.tts_active` | BOOL | — | 0（永不过期） | OVERWRITE | dialog | 是否正在播放 |
| `scene.active_app` | STRING | — | 10000 ms | OVERWRITE | scene | 预留 |
| `scene.time_of_day` | ENUM | — | 300000 ms | OVERWRITE | scene | 预留：`morning/afternoon/evening/night` |

TTL 为 `0` 表示"事件驱动型字段"：不按时间过期，只由明确事件更新。

#### 10.7.2 声明式 Schema

```cpp
// include/nawa/state/state_field_def.h
struct StateFieldDef {
    const char* m_pName;        // 上表字段名
    EStateType  m_enType;
    int32_t     m_s32TtlMs;     // 0 = 永不过期
    EMergeRule  m_enMerge;
    int32_t     m_s32Priority;  // 默认 0
    const char* m_pUnit;        // 可为 nullptr
    const char* m_pPromptSlot;  // 模板中的渲染名，nullptr = 不渲染（仅内部用）
    const char* m_pDesc;        // 调试台展示用
};
```

**新增一条管线 = 注册若干字段 + 调 `publish()`，LLM 侧零改动。**

#### 10.7.3 合并算法

`publish()` 对同一字段的合并规则：

| 规则 | 实现 |
|---|---|
| `OVERWRITE` | 无条件替换（除 `m_bValid==false` 且已存在有效值时忽略） |
| `MAX_CONF` | 新值 `conf > 旧值 conf` 才替换；写入 `m_sSource` |
| `PRIORITY` | 新值 `priority >= 旧值 priority` 才替换 |
| `FUSE` | 保留分源：`m_sText` 存 `{"video":"tired:0.72","voice":"neutral:0.55"}`，`m_d64Float` 存加权均值 |

**冲突不静默消解**：表情与语气不一致往往意味着"在强撑"——**冲突本身是信息**。

#### 10.7.4 时间对齐

对话取状态**不能取"现在"**，必须对齐到"这句话说完的时刻"：

```cpp
PersonSnapshot stSnap = pStore->snapshotBefore(stUtt.m_s64EndMs, stCfg.m_s64SnapshotMaxAgeMs);
```

`snapshotBefore` 语义：只采纳 `m_s64TsMs <= s64TsMs` 的字段，再按 `maxAgeMs` 对
`s64TsMs` 做二次过滤。`maxAgeMs` 默认 2000 ms（配置 `interaction.state.snapshot_max_age_ms`）。

---

### 10.8 上下文渲染规范（定稿）

#### 10.8.1 硬约束

| 约束 | 原因 |
|---|---|
| **固定字段顺序**：L1→L2→L3→L4→L5→L6，层内按 10.7.1 表序 | 稳定 → prompt 可缓存，行为可复现 |
| **只渲染有值字段**，未知集中进 `missing` | 控 token |
| **相对时间**（`end_s_ago`）而非绝对时间戳 | 对模型更有意义、更省 token |
| **单块 `role: system`**，标注 `【人物状态 v1】` | 不污染对话历史，每轮整体刷新 |
| **预算 ≤ 250 token**（配置 `state.prompt_budget_tokens`） | 超了说明字段设计有问题 |
| **带 `schema_ver`** | 换版本可对比行为差异 |

#### 10.8.2 渲染输出

```jsonc
【人物状态 v1】
{"present":true,"face":"visible","distance":"near",
 "emotion":{"video":"tired:0.72","voice":"neutral:0.55","fused":"tired:0.64"},
 "emotion_held_s":180,
 "gaze":"screen","head":{"yaw":-4,"pitch":12,"roll":0},
 "speaking":false,
 "last_utt":{"text":"我今天好累啊","end_s_ago":0.8,"conf":0.93,"lang":"zh"},
 "attention":0.81,"dialog":"THINKING",
 "missing":["physio.heart_rate","physio.blink_rate","physio.fatigue","env.noise","scene.active_app"]}
```

渲染规则（`ContextBuilder` 实现）：

1. 顶层键顺序固定为：`present`、`face`、`distance`、`emotion`、`emotion_held_s`、`gaze`、
   `head`、`speaking`、`last_utt`、`attention`、`dialog`、`missing`
2. `emotion` 为对象：按 `m_sSource` 分键，再给 `fused`
3. `last_utt.end_s_ago = (now - speech.last_end_ms) / 1000`，保留 1 位小数
4. 任何单字段超过 64 字节的文本截断为前 64 字节 + `…`
5. 总长度超过预算时按顺序丢弃：`head` → `emotion_held_s` → `distance` → `physio.*`，并把丢弃项加入 `missing`
6. `missing` 常量化：只列**已注册但当前 invalid** 的字段，不列未注册字段

#### 10.8.3 messages 装配

```jsonc
[
 {"role":"system","content":"你是 nawa…（人格 / 规则 / 工具清单，静态）"},
 {"role":"system","content":"【人物状态 v1】{…}"},     ← 每轮刷新，不进历史
 {"role":"user","content":"我今天好累啊"},               ← 历史轮次（最近 N 轮）
 {"role":"assistant","content":"听起来今天挺熬人的…"},
 {"role":"user","content":"那帮我放点安静的"}
]
```

| 参数 | 值 | 说明 |
|---|---|---|
| 历史轮数 | `dialog.history_turns`，默认 8 | 超过则丢弃最旧 |
| 历史总字符 | `dialog.conversation_max_chars`，默认 4000 | 超限先丢最旧整轮 |
| 摘要 | `dialog.summary_enabled`，默认 false | 开启后用 LLM 压缩丢弃部分 |
| 状态块位置 | 历史之前、人格之后 | 保证优先级最高且不参与滚动 |

**状态只进 system 侧**；对话历史只保留纯对话文本，绝不写入状态。

---

### 10.9 交互状态机（定稿）

#### 10.9.1 状态定义

| 状态 | 含义 | 允许的活跃动作 |
|---|---|---|
| `IDLE` | 常驻感知，低功耗 | 采集、VAD、人脸/情绪、门控打分 |
| `ATTENDING` | 已注意用户，等待是否有实质内容 | 同上 + 高精度 ASR partial |
| `LISTENING` | 用户正在说话 | 同上 + 持续 ASR |
| `THINKING` | 已断句，等 LLM 首 token | LLM 流式请求 |
| `SPEAKING` | 正在播放 TTS | TTS 合成与播放；麦克风半双工静音 |
| `ERROR` | 本回合失败 | 仅等待用户重试或超时复位 |

#### 10.9.2 迁移表

| 当前 | 事件 / 条件 | 下一状态 | 动作 |
|---|---|---|---|
| `IDLE` | 门控分数 ≥ `threshold` | `ATTENDING` | 建会话上下文；置冷却计时 |
| `IDLE` | `ASR_FINAL` 且门控分数 ≥ `threshold` | `LISTENING` | 直接进入听（用户已开口） |
| `ATTENDING` | `SPEECH_START` | `LISTENING` | 记会话起点 |
| `ATTENDING` | `attending_timeout_ms`（默认 5000）超时 | `IDLE` | 丢弃上下文 |
| `LISTENING` | `SPEECH_END` + 有 final 文本 | `THINKING` | `snapshotBefore` + `ContextBuilder` + 发起 LLM |
| `LISTENING` | `SPEECH_END` + 无文本 | `IDLE` | 丢弃（可能是咳嗽/噪声） |
| `LISTENING` | `idle_timeout_ms`（默认 20000）无语音 | `IDLE` | 丢弃 |
| `THINKING` | LLM 首 token | `SPEAKING` | 起 TTS 流水（边出边切句） |
| `THINKING` | LLM 完成但无内容 / 超时 | `ERROR` | 播放降级语（"我这边有点慢"） |
| `THINKING` | `INTERRUPT` | `IDLE` | `CancelToken.cancel()` |
| `SPEAKING` | TTS 播放完毕 且 plan 内无后续 `speak` | `IDLE` | 若 plan 有 `tool` 则先执行 |
| `SPEAKING` | `INTERRUPT` | `IDLE` | 停 TTS、清播放队列 |
| `SPEAKING` | `barge_in = keyboard` 且按下打断键 | `LISTENING` | 停播后立即开听 |
| `ERROR` | 用户重新开口 / 超时 5 s | `IDLE` | 复位 |

**同一时刻只允许一个交互**（串行）。任何状态迁移都必须：写日志、更新
`interaction.dialog_state`、发 `NAWA_EVT_ATTENTION`（便于 UI 跟随）。

#### 10.9.3 并发规则

- 状态机由**回合图执行器**单线程持有，**外部不得直接改状态**，只能投事件。
- 一个回合内 `CancelToken` 贯穿 LLM / TTS / 播放；`cancel()` 幂等。
- 回合结束后才允许开始下一回合（新 `ASR_FINAL` 在 `THINKING/SPEAKING` 期间被丢弃并计数）。

---

### 10.10 注意力门控（定稿）

#### 10.10.1 信号与归一化

| 信号 | 归一化方式 | 默认权重 |
|---|---|---|
| `s_vad` | `min(1.0, speech_duration_ms / 1000)` | 0.30 |
| `s_name` | ASR partial/final 命中唤醒词（默认 `nawa`/`那瓦`/`nava`）→ 1.0 | 0.40 |
| `s_face` | `f(area_ratio, center_offset)`，见下 | 0.15 |
| `s_emotion` | `min(1.0, abs(Δvalence) / 0.5)`（与 3 s 前比较） | 0.15 |
| `s_self` | `interaction.tts_active ? 1.0 : 0.0` | **-1.00** |

```
s_face = clamp(  (area_ratio / 0.06)                        # 人脸占画面 ≥6% 记满分
               * (1.0 - min(1.0, center_offset / 0.35)),    # 偏离中心 35% 记 0
                 0.0, 1.0)
```

#### 10.10.2 融合与滞回

```
score = clamp( Σ wᵢ · sᵢ , 0.0, 1.0 )
```

| 参数 | 默认 | 说明 |
|---|---|---|
| `threshold` | 0.55 | 进入 `ATTENDING` 的门限 |
| 退出阈值 | `threshold - 0.15` | 滞回，防抖 |
| `cooldown_ms` | 5000 | 一次交互结束后冷却，期内不再主动升级 |
| 评分周期 | 100 ms | 与 `NAWA_EVT_ATTENTION` 节流一致 |

`s_self` 用负权，保证"自己正在说话时不会因为听到自己的声音而升级"。
正权之和恰为 1.0，`self_tts = -1.00` 使"播放中且各项信号满分"的总分恰好归零 → 绝不自触发。

---

### 10.11 音频处理链路（定稿）

音频是**双向**的：上行（麦克风 → 文本）、下行（文本 → 扬声器）。两条链路共用同一套
PCM 约定与同一组 WASAPI 服务线程，但**互不共享队列**。

#### 10.11.1 端到端链路总览

```
【上行 · 听】
 麦克风
   │ WASAPI 事件回调，每 10 ms 一块（160 采样 @16k/mono/16bit）
   ▼
 AudioCapture 线程 ──► SPSC 环形缓冲（200 块 = 2 s，满则丢最旧）
   │
   ▼
 Vad/Segmenter 线程
   ├─ 前处理：DC 去除 → RMS/dBFS 估计（写 env.noise_db）
   ├─ VAD：32 ms 窗打分（Silero）
   └─ 断句：ONSET/SPEECH/TAIL 状态机 + 300 ms 预卷
   │ SpeechSegment（PCM + 起止时刻）
   ▼
 语音段队列（容量 4，满则丢最旧并计数）
   │
   ▼
 Asr 线程 ──► IAsr::feed()/finish()
   ├─ partial（节流 200 ms）──► 写 speech.partial_text + 发 ASR_PARTIAL（只给 UI）
   └─ final ─────────────────► 写 speech.last_* + 发 ASR_FINAL（触发对话）

【下行 · 说】
 回合图 tts 节点 ──► Tts 线程（ITts::speakStream）
   │ 16k/mono/16bit PCM 块
   ▼
 播放队列（容量 32 块 ≈ 100 ms×32）
   │
   ▼
 Playback 线程 ──► WASAPI 渲染（AUTOCONVERTPCM，由系统转成设备混音格式）
   │
   ▼
 扬声器
```

**两端格式统一为 16 kHz / 单声道 / 16 bit PCM**，所有重采样交给 Windows 的
`AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | SRC_DEFAULT_QUALITY`，**内核不实现重采样器**。

#### 10.11.2 采集层（WASAPI 捕获）

| 项 | 取值 | 说明 |
|---|---|---|
| 设备 | `interaction.audio.device_index`，`-1` = 系统默认（`eCapture` + `eConsole`） | 枚举走 `IMMDeviceEnumerator` |
| 共享模式 | `AUDCLNT_SHAREMODE_SHARED` | 不独占设备，与其它应用共存 |
| 标志 | `AUDCLNT_STREAMFLAGS_EVENTCALLBACK \| AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM \| AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY` | 事件驱动 + 系统重采样 |
| 客户端格式 | `WAVEFORMATEX{ wFormatTag=PCM, nChannels=1, nSamplesPerSec=16000, wBitsPerSample=16, nBlockAlign=2, nAvgBytesPerSec=32000 }` | 请求值，实际由系统转换 |
| 周期 | `hnsBufferDuration = 100 ms`，`hnsPeriodicity = 0`（共享模式必须 0） | 缓冲 100 ms |
| 每块采样 | 10 ms × 16 kHz = **160 采样 = 320 字节** | 块长常量 `kAudioBlockSamples = 160` |
| 线程优先级 | MMCSS `AvSetMmThreadCharacteristicsW(L"Audio", &dwTaskIndex)` | 退出时 `AvRevertMmThreadCharacteristics` |
| 关闭顺序 | `IAudioClient::Stop()` → `SetEventHandle(nullptr)` → `Release()` | 先停再释放，避免回调重入 |

采集循环（伪代码）：

```
SetEventHandle(hEvent); IAudioClient::Start();
while (!m_bStop) {
    WaitForSingleObject(hEvent, 200);          // 200 ms 超时用于响应停止位
    IAudioCaptureClient::GetBuffer(&pData, &frames, &flags, &devPos, &qpc);
    if (flags & AUDCLNT_BUFFERFLAGS_SILENT)  → 按零填充处理（仍推进时间）
    else                                     → memcpy 到环（或直接写环）
    ReleaseBuffer(frames);
    // 时间戳：qpc（100 ns）→ 单调时钟毫秒，写入 PcmBlock.m_s64TsMs
}
Stop(); Reset();  // Reset 清掉积压，避免下次启动收到旧数据
```

**纪律**：该线程**不得分配堆内存、不得加锁、不得做 IO**。环形缓冲写入失败（满）
只记计数并丢最旧块。

#### 10.11.3 块与环形缓冲

```cpp
// include/nawa/audio/pcm_block.h
constexpr int32_t kAudioSampleRate   = 16000;
constexpr int32_t kAudioChannels     = 1;
constexpr int32_t kAudioBlockSamples = 160;                 // 10 ms
constexpr int32_t kAudioRingBlocks   = 200;                 // 2 s

struct PcmBlock {
    int16_t m_arrPcm[kAudioBlockSamples];   // 单声道 16 bit
    int64_t m_s64TsMs;                      // 块起始时刻（单调时钟）
    uint32_t m_u32Seq;                      // 块序号，用于检测丢块
    uint32_t m_u32Flags;                    // 0 = 正常, 1 = 静音填充
};
```

| 属性 | 实现 |
|---|---|
| 结构 | SPSC 环形缓冲：`std::array<PcmBlock, 200>` + `std::atomic<uint64_t> m_u64Write`/`m_u64Read` |
| 满策略 | 写者覆盖最旧（`m_u64Read` 前进），并 `m_u64Dropped++`；读取侧由 `m_u32Seq` 跳变感知 |
| 容量 | 2 s，远大于"VAD 32 ms 帧 + 300 ms 预卷"需求，起抗抖动作用 |
| 读接口 | `size_t read(PcmBlock* pDst, size_t szMaxBlocks, int32_t s32TimeoutMs)` 批量取 |
| 内存 | 启动期一次性分配（约 200×320 B ≈ 64 KB），运行期零分配 |

#### 10.11.4 前处理（VAD 之前）

| 步骤 | 参数 | 目的 |
|---|---|---|
| DC 去除 | 一阶高通 `y[n] = x[n] - x[n-1] + 0.995·y[n-1]` | 去直流偏置，避免 VAD 把恒定偏置当能量 |
| 增益 | **不做 AGC、不做增益** | 任何增益都会破坏 ASR 的声学模型输入分布 |
| 能量估计 | 每 100 ms：`rms = sqrt(Σx²/N)`，`dBFS = 20·log10(rms/32768)` | 写 `env.noise_db`（FUSE，TTL 3 s） |
| 静音判定 | `dBFS < -55` 且 VAD 概率 < 0.1 | 供降级 VAD 与门控 `s_vad` 使用 |

前处理就地修改环形缓冲取出的**副本**，不写回环（原始数据保留给未来的 AEC 参考与调试落盘）。

#### 10.11.5 VAD 与断句（状态机）

```
                 prob≥0.50 ×3 帧          持续 speech
   ┌────────┐ ───────────────► ┌────────┐ ─────────► ┌────────┐
   │SILENCE │                  │ ONSET  │            │ SPEECH │
   └────────┘ ◄─────────────── └────────┘            └────────┘
       ▲          prob<0.35           ▲                    │
       │                              │                    │ prob<0.35
       │        ┌────────┐            │                    ▼
       └────────│ TAIL   │◄───────────┴────────────────────┘
        时间到  └────────┘  尾部静音累计 ≥ 500 ms → 断句
```

| 状态 | 行为 |
|---|---|
| `SILENCE` | 只更新预卷环（环形保存最近 300 ms）；概率连续 3 帧 ≥ 0.50 → `ONSET` |
| `ONSET` | 从预卷环取出 300 ms 一起作为段首；累计语音 < 250 ms 且概率回落 → 丢弃回 `SILENCE` |
| `SPEECH` | 持续累积 PCM；概率 < 0.35 开始计尾部静音 |
| `TAIL` | 尾部静音 < 500 ms 时概率回升 → 回 `SPEECH`（同一句）；≥ 500 ms → 断句产出 `SpeechSegment` |
| 强制切分 | `SPEECH/TAIL` 累计 ≥ 30 s → 强制断句（`reason=max_len`），继续下一段 |

```cpp
// include/nawa/audio/speech_segment.h
struct SpeechSegment {
    std::vector<int16_t> m_vecPcm;   // 含 300 ms 预卷
    int64_t m_s64StartMs;            // 预卷起点时刻
    int64_t m_s64EndMs;              // 断句点（含尾部静音）
    int64_t m_s64SpeechMs;           // 实际语音时长（不含预卷与尾部静音）
    EEndReason m_enReason;           // NAWA_END_SILENCE / NAWA_END_MAX_LEN / NAWA_END_STOP
};
```

`m_s64EndMs` 是**时间对齐的基准**：`snapshotBefore(utt.m_s64EndMs, maxAge)` 用它。

#### 10.11.6 ASR 送料

| 时机 | 动作 |
|---|---|
| `ONSET` 进入 `SPEECH` | 若 ASR 为流式：先 `feed(预卷)`，之后每块 `feed()` |
| `SPEECH/TAIL` 期间 | 逐块 `feed()`（10 ms）；ASR 内部自行攒窗 |
| 断句 | `finish()` 要求尽快给 final；超时 `asr.final_timeout_ms`（默认 1500）则用最后一条 partial 升级为 final 并标 `conf=0` |
| partial 回调节流 | 距上次回调 < 200 ms 的 partial 直接丢弃（只保留最新） |
| 送料队列 | 容量 4 个 `SpeechSegment`；满则丢最旧并 `dropped++`（说明 ASR 跟不上，属于异常） |

**`SPEAKING` 状态（半双工）**：`feed()` 不调用，`SpeechSegment` 直接被丢弃，
但采集与 VAD 仍在跑（用于统计与未来的 AEC 参考），`speech.speaking` 照常发布。

#### 10.11.7 结果落地

| 结果 | 投递消息（音频轨 → 中枢） | 后续 |
|---|---|---|
| partial | `post(STATE_UPDATE, speech.partial_text / speech.language)` + `post(EVENT/ASR_PARTIAL)` | 仅 UI 与门控的 `s_name` 判定 |
| final | `post(STATE_UPDATE, speech.last_text / last_end_ms / last_conf / language)` + `post(EVENT/ASR_FINAL)` | 中枢写状态后触发新回合 |

**音频轨不写状态容器**：它只投消息；`speech.*` 的落库由中枢在下一帧 `state_aggregate` 完成。
`EVENT/ASR_FINAL` 由中枢处理时**先合并本条状态、再触发回合**，保证回合读到刚产生的那句话。

`Utterance.m_s64EndMs` 取自 `SpeechSegment.m_s64EndMs`（不是 ASR 回调时刻），保证与视觉时间对齐。

#### 10.11.8 下行：TTS → 播放

| 环节 | 规格 |
|---|---|
| 合成输出 | `ITts::speakStream` 通过 `PcmCallback` 回调 **16k/mono/16bit** 块（块大小不固定，直接入队） |
| 播放队列 | 容量 32 个块；满则丢最旧并 `dropped++`（说明渲染跟不上，属于异常） |
| 渲染客户端 | `AUDCLNT_SHAREMODE_SHARED` + `AUTOCONVERTPCM` + `SRC_DEFAULT_QUALITY`，客户端格式同为 16k/mono/16bit，系统自动转成设备混音格式（通常 48 kHz/2ch/float） |
| 缓冲 | `hnsBufferDuration = 100 ms`，事件驱动，每 10 ms 供一次 |
| 欠载处理 | 队列空 → 提交静音块并 `m_u64Underrun++`；**不阻塞、不等待** |
| 播放结束判定 | 队列空 **且** 最后一包已 `ReleaseBuffer` → 发 `NAWA_EVT_TTS_END`，状态机 `SPEAKING → IDLE` |
| 停止 | `ITts::stop()` → 清播放队列 → `IAudioClient::Reset()`（丢弃未播数据）→ 状态 `IDLE` |
| 首包延迟 | 从第一块入队到首次出声 ≤ 100 ms（一个缓冲周期） |

**不做变速/变调**：`tts.rate` 由 SAPI 合成端处理，播放端恒速播放，避免时间戳失真。

#### 10.11.9 回声与半双工

| 状态 | 采集 | VAD | ASR | 播放 |
|---|---|---|---|---|
| `IDLE` / `ATTENDING` / `LISTENING` / `THINKING` | ✅ | ✅ | ✅ | — |
| `SPEAKING` | ✅（继续跑） | ✅ | ❌ | ✅ |
| `ERROR` | ✅ | ✅ | ❌ | — |

| 项 | v1 取值 |
|---|---|
| 打断方式 | 键盘快捷键 / 网页按钮 / `POST /api/dialog/interrupt`；**不支持语音打断** |
| 原因 | 无 AEC 时 TTS 输出会被自身麦克风采集，必然自问自答 |
| 预留 | `Playback` 把每块已提交 PCM 另存一份作为 AEC 参考；未来接 AEC3 只需在 `Vad/Segmenter` 前插入滤波器 |

#### 10.11.10 设备热插拔与重连

| 事件 | 处理 |
|---|---|
| 默认设备变化 | `IMMNotificationClient::OnDefaultDeviceChanged` → 若 `device_index == -1` 则重建采集/渲染客户端（最多 2 次，间隔 500 ms） |
| `AUDCLNT_E_DEVICE_INVALIDATED` | 停止当前客户端 → 重新 `GetDefaultAudioEndpoint` → 重建 → 从 `SILENCE` 状态恢复（不保留半句） |
| 重连期间 | `audio.state = degraded`，写 `RuntimeStats`；视觉链不受影响 |
| 重连失败 | `audio.state = unavailable`，禁用音频轨；网页打字输入仍可用 |

#### 10.11.11 错误码与降级

| HRESULT | 含义 | 处理 |
|---|---|---|
| `AUDCLNT_E_DEVICE_INVALIDATED` | 设备被拔出/切换 | 按 10.11.10 重连 |
| `AUDCLNT_E_UNSUPPORTED_FORMAT` | 系统不支持请求格式转换 | 退回设备混音格式 + 自研线性重采样（仅此一处例外） |
| `AUDCLNT_E_BUFFER_TOO_SMALL` | 请求缓冲过小 | 提升到 200 ms 后重试 |
| `AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED` | 设备被独占 | 换默认设备；仍失败则 `unavailable` |
| `E_OUTOFMEMORY` / `0x8007000E` | 内存不足 | `unavailable` + `ERROR` 日志一次 |
| 环形缓冲丢块 | `seq` 跳变 | `WARN`（每 5 s 节流）+ `dropped_blocks` 计数 |

#### 10.11.12 一句话的完整时序

| 时刻 | 事件 | 归属 |
|---|---|---|
| `t0` | 用户开口，VAD 连续 3 帧 ≥ 0.50 → `ONSET` | Vad 线程 |
| `t0` | `SpeechStart` → 状态机 `IDLE/ATTENDING → LISTENING` | 中枢 → 回合图 |
| `t0~t1` | 逐块 `feed()`，partial 每 200 ms 更新 UI | Asr 线程 |
| `t1` | 尾部静音 ≥ 500 ms → `SpeechSegment` 产出 | Vad 线程 |
| `t1` | `finish()` → final（≤ 300 ms） | Asr 线程 |
| `t1+ε` | 写 `speech.last_*` → 发 `ASR_FINAL` | Asr 线程 |
| `t1+ε` | `snapshotBefore(utt.end)` + `ContextBuilder` → LLM 流式请求 | 回合图 |
| `t2` | 首 token → 切句 → `ITts::speakStream` 首块入队 | 回合图 / Tts |
| `t2+100 ms` | 首次出声 | Playback |
| `t3` | 队列空 + 播完 → `TTS_END` → `IDLE` | Playback → 回合图 |

目标：`t1 - t0` 由用户说话长度决定；`t2 - t1 ≤ 1.1 s`；`t3 - t2` 由回复长度决定。

#### 10.11.13 隐私与落盘

| 项 | 默认 |
|---|---|
| 原始音频落盘 | **关闭**。仅在内存环形缓冲保留最近 2 s |
| 调试落盘 | `interaction.audio.debug_dump_wav = true` 时才把每段 `SpeechSegment` 写成 WAV（目录 `logs/audio/`，环形保留最近 20 个） |
| 上传 | 只有**文本**会离开本机；音频与视频帧不出机 |
| 日志 | 不打印 PCM 内容，只打印时长、dBFS、置信度 |

---

### 10.12 ASR / LLM / TTS 接口（定稿）

#### 10.12.1 接口声明

```cpp
// include/nawa/dialog/iasr.h
class IAsr {
public:
    virtual ~IAsr() = default;
    virtual bool init(const AsrConfig& stCfg, std::string& sErr) = 0;
    virtual bool start() = 0;
    /// 送入一段 16k/16bit/mono PCM；结果通过回调异步返回
    virtual bool feed(const int16_t* pPcm, size_t szSamples) = 0;
    /// 结束当前语句，要求尽快给出 final
    virtual bool finish() = 0;
    virtual void setCallback(AsrCallback fnPartial, AsrCallback fnFinal) = 0;
    virtual void stop() = 0;
};

// include/nawa/dialog/illm_client.h
class ILlmClient {
public:
    virtual ~ILlmClient() = default;
    virtual bool init(const LlmConfig& stCfg, std::string& sErr) = 0;
    /// 流式；fnDelta 逐片回调，fnDone 结束时回调（含 tool_calls 与用量）
    virtual bool streamChat(const ChatRequest& stReq, DeltaCallback fnDelta,
                            DoneCallback fnDone, CancelToken& stCancel) = 0;
};

// include/nawa/dialog/itts.h
class ITts {
public:
    virtual ~ITts() = default;
    virtual bool init(const TtsConfig& stCfg, std::string& sErr) = 0;
    /// 流式合成：边合成边通过 fnPcm 交回 16k/16bit/mono PCM
    virtual bool speakStream(const std::string& sText, PcmCallback fnPcm,
                             DoneCallback fnDone, CancelToken& stCancel) = 0;
    /// 立即停止当前合成与播放（幂等）
    virtual bool stop() = 0;
};
```

#### 10.12.2 后端选型（定稿）

| 件 | v1 实现 | 说明 | 替换点 |
|---|---|---|---|
| ASR | `sherpa-onnx` + SenseVoice-Small | C++ API 可直接链接，中文强，GPU 上 10 s 音频约 150 ms | `IAsr` |
| LLM | OpenAI 兼容 `/chat/completions`，`stream=true`（SSE） | 鉴权走 `Authorization: Bearer`，密钥从环境变量读 | `ILlmClient` |
| TTS | Windows SAPI（COM，零依赖） | 先用系统语音验证链路 | `ITts` |

> 上述三件的体积、许可、耗时与备选方案见 [11.2](#112-音频侧vad-与语音识别) / [11.3](#113-大模型与语音合成)。

**密钥不得写入配置文件**：只读环境变量（`interaction.llm.api_key_env` 指定变量名）。

#### 10.12.3 流式切句

不要"等 LLM 说完再合成"：

```
LLM delta 累积 → 遇到 [。！？；\n] 或长度 ≥ 40 字 → 立即送 TTS 合成 → 边合成边播
```

system prompt 中要求"**第一句先给结论**"，把首包延迟从 ~3 s 压到 ~800 ms。

#### 10.12.4 取消语义

| 层 | 取消行为 |
|---|---|
| LLM | 断开 HTTP 流；已收到的 delta 丢弃 |
| 切句 | 丢弃未送出的句子缓冲 |
| TTS | `ITts::stop()`，丢弃合成中缓冲 |
| 播放 | 清空播放队列，立即静音 |

`CancelToken` 由回合图执行器持有，`cancel()` 幂等，且取消后状态机必须回到 `IDLE`。

---

### 10.13 意图分析层与计划执行（定稿）

意图分析层是**唯一由 LLM 承担的语义决策环节**：把「人物状态 + 用户这句话 + 会话历史 + 可用能力」
变成一条**结构化意图**，再展开为可执行的计划。它不做感知、不做音频、不直接操作设备。

#### 10.13.1 在链路中的位置

```
 PersonState（快照）  ─┐
 会话历史（最近 N 轮）─┤
 用户这句话（Utterance）┼─► ContextBuilder ─► messages ─► LLM（意图分析）
 可用能力（工具清单）  ─┘                                        │
                                                                 ▼
                                                    ┌──────────────────────┐
                                                    │ Intent（结构化输出）  │
                                                    │ act / slots / reply   │
                                                    │ confidence / plan     │
                                                    └──────────┬───────────┘
                                                               ▼
                                                     IntentValidator（校验）
                                                               │
                                        ┌──────────────────────┴─────────┐
                                        ▼                                ▼
                                  PlanExecutor                    直接发声
                                 （speak / tool）                  （reply）
```

**职责边界**

| 负责 | 不负责 |
|---|---|
| 组 messages、调 LLM、解析结构化结果 | 状态聚合（属 `state/`） |
| 意图分类、槽位抽取、置信度评估 | 音频采集与识别（属 `audio/`） |
| 生成 `reply` 与 `plan` | 工具实现（属 `tools/`） |
| 低置信度时生成澄清问题 | 会话历史存储裁剪（由 `Conversation` 提供） |

#### 10.13.2 输入构造

messages 由四段拼成，**顺序固定**（静态在前，利于 prompt 缓存命中）：

| # | 段 | 内容 | 变化频率 | role |
|---|---|---|---|---|
| 1 | 人格与规则 | 身份、语气、长度约束、"先给结论"、禁止编造能力 | 静态 | `system` |
| 2 | 输出契约 | JSON schema 说明 + 一个正例 | 静态 | `system` |
| 3 | 人物状态 | 10.8 渲染出的 `【人物状态 v1】{…}` | **每轮** | `system` |
| 4 | 历史 | 最近 `dialog.history_turns` 轮纯对话 | 每轮 | `user`/`assistant` |
| 5 | 本轮输入 | 用户这句话（+ 工具结果回灌） | 每轮 | `user`/`system` |

**工具清单裁剪**：只注入 `tools.allow` 中已注册的工具；每个工具描述截断到 120 字；
工具数 > 12 时按"名字与当前话语的词面相似度"取前 12。

#### 10.13.3 意图体系（act 枚举）

| act | 含义 | 典型触发 | 是否发声 | 可否带 plan |
|---|---|---|---|---|
| `greet` | 打招呼 / 唤醒应答 | "你好"、"在吗" | ✅ | ❌ |
| `answer` | 回答问题 / 闲聊 / 建议 | 一般提问、倾诉 | ✅ | ❌ |
| `request_action` | 请求执行设备动作 | "放首歌"、"打开记事本" | ✅ | ✅ |
| `clarify` | 信息不足，需要反问 | 槽位缺失、置信度低 | ✅（问句） | ❌ |
| `confirm` | 确认上一步危险操作 | "确认"、"好，执行" | ✅ | ✅ |
| `noop` | 判定无需响应 | 环境噪声、自言自语、非指向性话语 | ❌ | ❌ |

**判定优先级**：`confirm` > `request_action` > `clarify` > `greet` > `answer` > `noop`。
（有 `pending_confirm` 时优先按确认处理；否则先看是否需要动作。）

#### 10.13.4 槽位定义

| 槽位 | 类型 | 说明 |
|---|---|---|
| `slots.action` | string | 动作名，取自工具清单的 `name`（`request_action` 必填） |
| `slots.target` | string | 作用对象：应用名 / 设备名 / 媒体名 |
| `slots.style` | string | 风格/语气要求，如 `calm`、`fast` |
| `slots.quantity` | number | 数量 |
| `slots.time` | string | 时间表达（自然语言，执行侧解析） |
| `slots.raw` | object | 透传给工具的原始参数，必须符合该工具的参数 schema |

**工具参数校验以注册表为准**：`ITool::spec()` 提供 `m_sArgsSchema`（JSON Schema 子集），
`IntentValidator` 用它做类型与必填检查，不通过则视为"槽位缺失"→ `clarify`。

#### 10.13.5 输出契约

```jsonc
{
  "act": "request_action",
  "confidence": 0.86,
  "reply": "好，放点安静的。",
  "slots": { "action": "media.play", "style": "calm", "raw": { "playlist": "calm" } },
  "plan": [
    { "op": "speak", "text": "好，放点安静的。" },
    { "op": "tool",  "name": "media.play", "args": { "playlist": "calm" } }
  ],
  "clarify": null
}
```

`act = clarify` 时：

```jsonc
{
  "act": "clarify",
  "confidence": 0.42,
  "reply": "想听哪种类型的？",
  "slots": { "action": "media.play" },
  "plan": [],
  "clarify": { "question": "想听哪种类型的？", "missing": ["style"] }
}
```

**字段约束**

| 字段 | 约束 |
|---|---|
| `act` | 必须是 10.13.3 的枚举值 |
| `confidence` | `[0,1]`；`< 0.55` 时按 10.13.8 处理 |
| `reply` | `act != noop` 时非空；**首句 ≤ 30 字**，便于尽早 TTS |
| `slots` | 可为空对象，不得为 null |
| `plan` | 可为空数组；非空时每步必须符合 10.13.10 |
| `clarify` | 仅 `act = clarify` 时非空 |

#### 10.13.6 结构化输出强制

按优先级三级回退：

| 级别 | 方式 | 适用 |
|---|---|---|
| 1 | `response_format = {"type":"json_schema", "json_schema":{...strict:true}}` | 供应商支持时首选 |
| 2 | `tool_calls`：注册单一函数 `submit_intent`，参数即上述 schema，`tool_choice="required"` | 不支持 json_schema 时 |
| 3 | prompt 内嵌 schema + 解析时剥离 ```json 围栏 + 单次重试（附上解析错误） | 兜底 |

三级全部失败 → `act=answer`、`reply` 取原始输出前 200 字、不产生 plan。

#### 10.13.7 校验与降级

校验顺序与失败动作：

| # | 检查 | 失败动作 |
|---|---|---|
| 1 | JSON 可解析 | 重试 1 次；仍失败 → 兜底 `answer` |
| 2 | `act` 合法 | 按 `answer` 处理 |
| 3 | `reply` 非空（`act != noop`） | 若 `plan` 有 `speak` 步则用其 `text`；否则 `noop` |
| 4 | `plan` 每步 `op` ∈ {`speak`,`tool`} | 丢弃该步并记 `ERROR`，其余继续 |
| 5 | `tool.name` ∈ `tools.allow` | 丢弃该步，`reply` 追加"（该操作未授权）" |
| 6 | `tool.args` 符合工具 schema | 将 `act` 降级为 `clarify`，`missing` 填缺失字段 |
| 7 | `plan` 步数 ≤ 4 | 截断到前 4 步并 `WARN` |

#### 10.13.8 低置信度与澄清策略

| 条件 | 处理 |
|---|---|
| `confidence < 0.55` 且 `act == request_action` | 强制改 `clarify`，问最关键的缺失槽位 |
| 必填槽位缺失 / 参数不合法 | `clarify`，`missing` 列出缺失项 |
| 连续 `clarify` ≥ 2 次 | 降级为 `answer` + 提示"换个说法试试"，并清空 `pending_intent` |
| `act == confirm` 且无 `pending_confirm` | 视为 `answer`（用户可能在回答别的） |

`clarify` 的回复必须**只问一个问题**，且给出 2~3 个候选（如"想听安静的、有节奏的，还是随便？"）。

#### 10.13.9 多轮上下文

| 机制 | 说明 |
|---|---|
| `pending_intent` | `clarify` 后保留上一步的 `act` + `slots`；下一轮用户补全后**合并**再执行，用户不必重说整句 |
| `pending_confirm` | 危险操作产生的待确认项（工具名 + 参数 + 过期时间 60 s）；只有 `confirm` 才执行 |
| 指代消解 | 交给 LLM（历史里有上文），但在 system 里显式告知"存在 pending_intent 时优先补全它" |
| 状态不进历史 | 人物状态每轮替换，不写入 `user`/`assistant` 轮次 |

#### 10.13.10 计划生成约束

| 约束 | 说明 |
|---|---|
| 步数上限 | 4 步（超出截断） |
| 首步要求 | 含 `tool` 的 plan，**第一步必须是 `speak`**（先给"好，我这就…"再执行，避免长时间静默） |
| `speak` 语义 | 入 TTS 队列（非阻塞），可与后续 `tool` 并行 |
| `tool` 语义 | **串行**执行；失败即停止剩余步骤 |
| 参数来源 | 只能来自 `slots` / 工具 schema 已声明的字段，**不得杜撰设备名或路径** |
| 空 plan | 允许；此时只播报 `reply` |

#### 10.13.11 执行语义

| op | 语义 | 超时 | 失败处理 |
|---|---|---|---|
| `speak` | 入 TTS 队列，非阻塞 | — | 合成失败 → 文本回退到网页面板 |
| `tool` | 同步执行（在回合图执行器线程） | `tools.timeout_ms`（默认 5000） | 停止剩余 plan，回灌 `TOOL_RESULT` 给 LLM 决定下一句 |

**执行结果回灌到「对话」，不是「人物状态」。** 工具是否成功是**事件**，不是人物特征。
回灌方式：把 `TOOL_RESULT` 作为一条 `role=system` 消息追加到下一轮请求。

#### 10.13.12 权限模型

| 层级 | 机制 |
|---|---|
| 注册 | 启动期 `ToolRegistry::registerTool()`；运行期不可增删（`tools.allow` 变更触发注册表重建） |
| 白名单 | 仅 `tools.allow` 列出的名字可执行（空列表 = 全部禁用） |
| 危险操作 | 工具 `spec()` 标 `dangerous=true`，或名字在 `tools.require_confirm` 中 → 必须先 `confirm` |
| 参数约束 | 只能使用 `slots` 与工具 schema 声明的字段；路径/设备名需在工具侧二次校验 |
| 回滚 | 工具自行实现幂等或提供 `undo`；注册表不负责业务回滚 |

#### 10.13.13 超时、重试与取消

| 项 | 值 | 说明 |
|---|---|---|
| 连接超时 | `llm.connect_timeout_ms`（2000） | 建连失败重试 1 次（退避 300 ms） |
| 首 token 超时 | `llm.first_token_timeout_ms`（3000） | 超时 → 播降级语，**不重试同一请求** |
| 总超时 | `llm.total_timeout_ms`（20000） | 中断流，播已收到部分 |
| JSON 非法 | 重试 1 次（附错误） | 仍失败走 10.13.6 兜底 |
| 取消 | `CancelToken` 贯穿 LLM/TTS/播放 | 取消后**不重试**，状态机回 `IDLE` |

#### 10.13.14 成本与延迟优化

| 手段 | 效果 |
|---|---|
| 静态段（人格 + 契约）置于最前 | 命中 prompt 缓存，降低首 token 延迟与费用 |
| 状态块 ≤ 250 token、只渲染有值字段 | 每轮固定开销可控 |
| 工具清单裁剪（≤ 12 个、描述 ≤ 120 字） | 减少无用 token |
| `reply` 首句 ≤ 30 字 | 尽早出首包给 TTS |
| `temperature = 0.4`（可配 `llm.temperature`） | 兼顾意图稳定与回复自然 |
| 历史 8 轮 + 4000 字上限 | 防止上下文膨胀，超限先丢最旧整轮 |

#### 10.13.15 评测指标

| 指标 | 目标 | 方式 |
|---|---|---|
| `act` 分类准确率 | ≥ 90% | 自测集 ≥ 60 条（每个 act ≥ 8 条 + 边界 20 条） |
| 槽位召回率 | ≥ 85% | 同上，逐字段比对 |
| `plan` 合法率 | ≥ 98% | 校验器通过率统计 |
| `clarify` 误触发率 | ≤ 10% | 明确指令集上的澄清次数 |
| 端到端意图段耗时 | ≤ 800 ms（首 token） | 埋点 |

回归方式：`scripts/eval_intent.py` 批量跑自测集，输出混淆矩阵与失败样本。
**自测集与 prompt 同版本管理**，改 prompt 必须重跑。

---

### 10.14 线程与同步（定稿）

#### 10.14.1 线程清单（在 §5 基础上新增）

**所有线程均由中枢（`IOrchestrator`）创建、托管与停止**；任何模块不得自行 `std::thread`。

| # | 线程 | 数量 | 主要工作 | 阻塞点 | 关闭方式 |
|---|---|---|---|---|---|
| 8 | MessagePump（中枢） | 1 | 消费消息队列、合并状态、注入快照、派发命令与事件、看门狗 | 消息队列条件变量 | 停止位 + join |
| 9 | AudioCapture | 1 | WASAPI 事件回调取块 → SPSC 环形缓冲 | `WaitForSingleObject` | 置停止位 + 取消事件 + join |
| 10 | Vad/Segmenter | 1 | 从环形缓冲取块 → VAD 打分 → 断句 → `post(STATE_UPDATE)` | 环形缓冲条件变量 | 停止位 + join |
| 11 | Asr | 1 | 消费语音段 → 流式识别 → `post(EVENT/ASR_*)` | ASR 队列（容量 4） | 停止位 + `IAsr::stop()` + join |
| 12 | TurnExecutor（回合图） | 1 | 状态机 + `context_render` + LLM 流式 + plan 执行 | 回合队列 / LLM 网络 | 停止位 + cancel + join |
| 13 | Tts | 1 | 切句 → 合成 → 播放队列（容量 32） | 合成/播放队列 | 停止位 + `stop()` + join |
| 14 | Playback | 1 | WASAPI 渲染（预留 AEC 参考信号） | 音频设备 | 停止位 + join |

**8~14 一律不得使用现有 `ThreadPool`**——现池为有界队列 + 背压设计，音频流会把它击穿，
且会导致 `waitIdle()` 被长调用挂起。

#### 10.14.2 共享对象与保护

| 共享对象 | 保护方式 | 说明 |
|---|---|---|
| 中枢消息队列（5 类） | 各自 `mutex` + `condition_variable` | 有界，满则丢最旧并计数（见 10.2.3） |
| `PersonStateStore` | `std::mutex` + `std::map` | **仅中枢读写**；快照返回值拷贝 |
| 状态合并队列 | `mutex` | 音频轨 `STATE_UPDATE` 入队，`state_aggregate` 批量消费 |
| 音频环形缓冲 | SPSC 无锁（`atomic<uint64_t>` 读写指针） | 单生产者（采集）、单消费者（VAD）；**音频子系统私有** |
| 语音段队列 | `mutex` + `condition_variable`，容量 4 | 满则丢最旧段并计 `drop` |
| 播放队列 | `mutex` + `condition_variable`，容量 32 | 满则丢最旧块并计数 |
| 回合图会话态 | 内部 `mutex`，仅执行器线程持有 | 外部只投消息 |
| `CancelToken` | `std::atomic<bool>` | 幂等取消 |
| 数据面句柄槽 | `std::atomic` + 序号 | 中枢只存"最新句柄 + seq"，不排队 |

#### 10.14.3 关键纪律

1. **音频链路不得分配堆内存**（预分配缓冲，或用池）。
2. **消息处理器不得做 IO**；需要重活的转到自己的队列。
3. **模块间不共享对象**：帧图、音频轨、回合图之间只通过中枢消息与数据句柄交互。
4. **线程只由中枢创建/停止**；应用层 `main` 只做装配与主循环宿主。
5. **所有线程退出走统一顺序**：见 §4.6，交互线程在 `runtime->waitIdle()` **之前**停止。

---

### 10.15 配置项（定稿）

```jsonc
"interaction": {
  "enabled": true,
  "orchestrator": {
    "mailbox_capacity": 64,        // COMMAND / EVENT 队列容量
    "state_queue_capacity": 256,   // STATE_UPDATE 合并队列
    "query_capacity": 32,
    "watchdog_ms": 2000,           // 中枢心跳超时阈值
    "batch_max": 64                // 单次泵循环最多处理的消息数
  },
  "audio": {
    "enabled": true,
    "device_index": -1,                  // -1 = 系统默认
    "sample_rate": 16000,
    "channels": 1,
    "block_ms": 10,
    "ring_ms": 2000,
    "debug_dump_wav": false,
    "vad": {
      "model_path": "models/silero_vad.onnx",
      "start_threshold": 0.50,
      "end_threshold": 0.35,
      "min_speech_ms": 250,
      "trailing_silence_ms": 500,
      "pre_roll_ms": 300,
      "max_utterance_ms": 30000
    },
    "aec": { "enabled": false, "mode": "half_duplex" }
  },
  "asr": {
    "backend": "sherpa_onnx",
    "model": "models/sensevoice.int8.onnx",
    "tokens": "models/sensevoice.tokens.txt",
    "language": "zh",
    "partial_enabled": true,
    "partial_interval_ms": 200,          // partial 回调节流
    "final_timeout_ms": 1500             // finish 后等 final 的上限
  },
  "llm": {
    "backend": "openai_compatible",
    "base_url": "https://api.example.com/v1",
    "model": "gpt-4o-mini",
    "api_key_env": "NAWA_LLM_KEY",
    "temperature": 0.7,
    "max_tokens": 512,
    "connect_timeout_ms": 2000,
    "first_token_timeout_ms": 3000,
    "total_timeout_ms": 20000
  },
  "tts": {
    "backend": "sapi",
    "voice": "",
    "rate": 0,
    "sentence_split": true
  },
  "dialog": {
    "history_turns": 8,
    "conversation_max_chars": 4000,
    "summary_enabled": false,
    "attending_timeout_ms": 5000,
    "idle_timeout_ms": 20000,
    "barge_in": "keyboard",              // keyboard | none
    "clarify_confidence": 0.55,          // 低于此值且 request_action → 强制澄清
    "max_clarify_times": 2,              // 连续澄清上限，超出降级为 answer
    "confirm_ttl_ms": 60000,             // 危险操作确认有效期
    "plan_max_steps": 4
  },
  "attention": {
    "threshold": 0.55,
    "cooldown_ms": 5000,
    "weights": {
      "vad": 0.30, "name": 0.40, "face": 0.15, "emotion_jump": 0.15, "self_tts": -1.00
    }
  },
  "state": {
    "snapshot_max_age_ms": 2000,
    "prompt_budget_tokens": 250
  },
  "tools": {
    "enabled": false,
    "allow": [],
    "timeout_ms": 5000,
    "require_confirm": []
  }
}
```

#### 10.15.1 M0 实际生效的配置结构（以实现为准）

M0 把交互相关参数全部收敛进 `configs/*.json` 的 `interaction` 段，代码中不再出现任何模型路径、密钥或超时硬编码。
与上文理想结构相比，M0 先把 `vad`/`asr`/`face` 提为平级块（`aec`/`tools`/`state` 尚未拆出；`attention` 已在同一段内实现）：

```jsonc
"interaction": {
  "enabled": true,
  "llm": {
    "base_url": "https://api.deepseek.com",   // 不含 /chat/completions
    "model": "deepseek-flash",
    "api_key": "",                            // 本地配置写值，入库配置留空
    "api_key_env": "NAWA_LLM_API_KEY",        // api_key 为空时回落该环境变量
    "proxy": "",                              // 如 http://127.0.0.1:7897；空=直连
    "connect_timeout_ms": 8000,
    "total_timeout_ms": 60000,
    "temperature": 0.6,
    "max_tokens": 512,
    "response_format": "json_object",         // json_object | text
    "history_turns": 6
  },
  "audio":  { "enabled": true, "device_index": -1, "sample_rate": 16000, "channels": 1 },
  "vad":    { "model": "models/silero_vad.onnx", "threshold": 0.5,
              "min_silence_ms": 500, "min_speech_ms": 250,
              "max_segment_ms": 8000 },
  "asr":    { "enabled": true,
              "model": "models/sensevoice.int8.onnx",
              "tokens": "models/sensevoice.tokens.txt",
              "language": "auto", "use_itn": true, "threads": 2, "provider": "cpu" },
  "face":   { "face_model": "models/face_detection_yunet_2023mar.onnx", "face_conf": 0.6,
              "nms_threshold": 0.3, "top_k": 50,
              "emotion_model": "models/emotion-ferplus-8.onnx", "every_n_frames": 3 },
  "tts":    { "engine": "sapi", "voice": "", "rate": 0, "volume": 100 },
  "dialog": { "persona": "", "persona_append": "", "intent_contract": "",
              "state_budget_tokens": 250, "max_plan_steps": 4,
              "min_confidence": 0.55, "reply_max_chars": 200 }
}
```

> **已移除的死配置**（只解析不消费，2026-12-13 清理）：`interaction.half_duplex`、`interaction.audio.ring_frames`、
> `interaction.vad.preroll_ms`、`scheduler.io_threads`。半双工语义实际由「文本域自回声判别 + 打断白名单」实现，
> 不由开关控制；`interaction.face.every_n_frames` 现在优先于 `pipeline.stages[].every_n_frames` 生效。

**提示词的三处可配置点**（装配实现在 [prompt_builder.cpp](../../src/dialog/prompt_builder.cpp)）：

| 键 | 空值行为 | 说明 |
|---|---|---|
| `dialog.persona` | 用内置人设 | 整体替换，适合完全换角色 |
| `dialog.persona_append` | 不追加 | **追加**在内置/自定义人设之后，适合只微调一两句，不必抄整段 |
| `dialog.intent_contract` | 用内置契约 | 覆盖输出契约；**字段约束必须与 `IntentValidator` 对齐**，否则模型输出会被校验丢弃，`/api/dialog/prompt` 会给出告警 |

**密钥不入库**：`configs/local.json` 被 `.gitignore` 忽略；入库的 `configs/template.json` 的 `api_key` 留空，
此时 `interaction.enabled` 自动降级为 `false` 并给出警告，进程仍可只跑视觉/推理链路。

**配置的收敛形态（单一模板 + 入口指针）**：

| 文件 | 入库 | 角色 |
|---|---|---|
| `configs/template.json` | ✅ | **唯一模板**：全部默认值（视觉 + 交互 + 音色），只缺 `llm.api_key` |
| `configs/nawa.json` | ✅ | **入口指针**：`{"config": "local.json"}`，决定这次跑哪份 profile |
| `configs/local.json` | ❌ gitignore | 复制自模板，填 `llm.api_key` / `llm.proxy`；其余键可删，缺省即落回 `config.h` |

加载流程：不带 `--config` → 找 `configs/nawa.json` → 读 `config` 字段 → 相对入口目录解析出 profile →
`loadConfig`（默认值 → JSON → 环境变量 → 命令行）。profile 不存在时回退 `template.json` 并告警，
「克隆即可跑」不会被密钥缺失卡住；`--config <file>` 既可直接给 profile，也可直接给 `nawa.json`。

**与理想结构的差异（M0 待补）**：`attention`（门控）、`tools`（工具白名单）、`state`（快照时效单独配置）、
`audio.aec`、`asr.partial_*` 尚未落地，分别在 M2/M3 随对应模块引入。
`tts.sentence_split` 已按内置规则实现（见 §10.15.3），但尚未做成可配置项。

#### 10.15.3 对话与打断落地（M0 已实现）

| 环节 | 实现 | 关键文件 |
|---|---|---|
| 唤醒门控 | 三态 `IGNORE/ATTEND/RESPOND`；权重 `vad 0.60 / name 0.40 / face 0.15 / emotion_jump 0.05 / conversation 0.05 / self_tts -1.00`（`self_tts` 另有硬否决） | [attention_gate.cpp](../../src/dialog/attention_gate.cpp) |
| 自回声判别 | `looksLikePureSelfEcho()`：相似度 ≥ 0.55 **且** 新增字符占比 ≤ 0.25 才算纯回声；「回声 + 插话」混合段用 `extractNovelContent()`（码点级 LCS）剥离出用户真正说的话 | [speech_echo.cpp](../../src/dialog/speech_echo.cpp) |
| 打断（barge-in） | `asr.final` 命中插话 → `interrupt()` 停播报，并在同一线程**立即清 `m_bTtsActive`** | [main.cpp](../../apps/nawa_demo/main.cpp) |
| 打断防误判 | ①剥掉自己的声音后实义字 **< 5** 判为碎片丢弃（打断指令白名单豁免，`停`/`别说了` 等）；②两次打断最小间隔 **1.5s**；③同一文本 5s 内重复判为回声残留；④**熔断**：10s 内打断 3 次 → 静默倾听 8s | 同上 |
| TTS 播报 | 按标点分句：句末标点必断；超 16 码点在逗号处断；无标点最长 32 码点。逐句 `Speak(SPF_ASYNC)` + 20ms 轮询 `GetStatus`，句间检查打断位 | [tts_sapi.cpp](../../src/dialog/tts_sapi.cpp) |
| ASR 段长 | `vad.max_segment_ms = 8000`（原 15000），缩短「强制切段」到出 final 的等待 | [config.h](../../include/nawa/config/config.h) |

**已知限制（无 AEC 的必然结果）**：播报期间麦克风同时收到扬声器输出与用户语音，Silero VAD 持续判为「有语音」，
段内不会出现 500ms 静音，`asr.final` 必然晚于播报结束、或晚于 `max_segment_ms` 的强制切段。
因此当前打断的**最坏延迟约等于 `max_segment_ms`**，典型值取决于句间停顿。
要压到 1 秒内必须补「播放期间」的实时信号：① WASAPI 通信模式 AEC；② 采集 PCM 能量双讲检测。
`speech.speaking` 不能用——播报期间被扬声器占满，恒为 `true`，没有 `false→true` 边沿。

**踩坑记录**：

1. `interrupt()` 的 `stop()` 只是置位，`notifyTtsState(false)` 要等对话线程 20ms 轮询退出后才回调；
   若不在 `asr.final` 处理时立刻清 `m_bTtsActive`，紧接着那条 `OBSERVATION` 会在门控里被 `self_tts` 硬否决，
   整句被丢弃（表现为「插话被吞」）。
2. `main(int, char**)` 拿到的是 **ANSI（代码页 936 = GBK）** 字节。直接当 UTF-8 用会让
   `nlohmann::json::dump()` 抛 `type_error.316`，在对话线程内无人捕获 → `std::terminate` → `abort`（退出码 3，且无任何日志）。
   入口已统一 `ansiToUtf8()`；`buildRequestBody()` 另用 `error_handler_t::replace` 兜底。
3. `--say` / `--asr` 诊断模式曾**跳过** `setLogLevel`（调用点在早退分支之后），导致这两个模式永远只有 INFO、也不落日志文件。
4. 半双工下用户插话与 TTS 输出会落在**同一个 VAD 段**，ASR 拼成一句（如「听得见很清楚，你在哪？」），
   只看整体相似度会连用户的话一起误杀——必须用新增内容占比判别。
5. **ASR 对扬声器播放会幻觉出通顺短句**（实测播报「那是我听岔了，抱歉。你想说什么，我重新听。」
   被识别成「你想问我什么？」）。这类幻觉与播报文本相似度不高、判不出回声，剥离后往往只剩
   2~4 个字（"问我"/"懂想"/"得很清楚"/"一直"）。**若把这些碎片当用户输入提交，LLM 只能瞎猜，
   回复更短 → 更容易被再次误判 → 形成持续性自言自语**。
   因此打断必须先过「实义字 ≥ 5 或命中指令白名单」这道坎，并叠加冷却、去重与熔断。

#### 10.15.2 视觉链路落地（M0 已实现）

| 环节 | 实现 | 关键文件 |
|---|---|---|
| 帧图节点 | 新增阶段类型 `face_emotion`（`pipeline.stages[]` 中一行即接入帧图） | [face_stage.cpp](../../src/pipeline/face_stage.cpp) |
| 人脸检测 | YuNet，输入固定 **640×640**（该导出模型不接受动态尺寸），BGRA→RGB 拉伸送入 | [face_analyzer.cpp](../../src/vision/face_analyzer.cpp) |
| 情绪 | ferplus，取最大人脸框外扩 15% 后裁 64×64 灰度，softmax 出 8 类 | 同上 |
| 头姿/视线 | 5 关键点几何近似（见 §11.1.2 偏差说明） | 同上 |
| 状态写入 | 阶段**不直接写状态**，把 `STATE_UPDATE` 消息投递中枢，由泵线程写 | `StageServices::m_pOrch` |

**踩坑记录（务必保留）**：

1. YuNet 导出模型输入尺寸**固定 640**，配置 `interaction.face.input_size` 必须与模型一致，否则 ORT 直接报维度错。
2. YuNet 有 **12 个输出**（`cls/obj/bbox/kps` × stride 8/16/32）。旧版 `onnx_backend` 只取 `output[0]`，
   已改为按会话输出数量全量取回；解码时 **cls 与 obj 末维都是 1，必须按出现顺序区分**，用 `map<维度, 张量>` 会互相覆盖。
3. 打分公式为 `sqrt(cls × obj)`；只用 `cls` 会让 stride-8 的弱响应全部过阈值，产生几十个碎框。
4. 情绪字段 `emotion.conf` 用 `MAX_CONF` 合并：**同置信度也要刷新**，否则单一来源的字段会先于 TTL 过期（已修为 `>=`）。

---

**模型与静态库落位**

| 资产 | 路径 | 说明 |
|---|---|---|
| 全部模型 | `models/`（扁平存放：小模型直接入库；SenseVoice 以 `sensevoice.int8.onnx.part1..3` 切片入库） | 克隆后跑 `scripts/fetch_models.ps1` 拼装并校验 SHA256；切片缺失时才回退联网下载 |
| 小模型入 git | `models/face_detection_yunet_2023mar.onnx`、`models/silero_vad.onnx` | 均 < 2MB，`.gitignore` 白名单 |
| sherpa-onnx 静态库 | `C:\deps\sherpa-onnx`（Release）与 `C:\deps\sherpa-onnx-debug`（Debug） | 静态链入 onnxruntime，避免与本工程 `onnxruntime.dll` 重名；Debug/Release 的 CRT 不通用，两套都要有 |
| c-api 头 | `C:\deps\sherpa-onnx\include\sherpa-onnx\c-api\c-api.h` | 从对应 tag 源码取，静态库包内不含头文件 |

---


| 配置项 | 级别 |
|---|---|
| `attention.threshold / weights / cooldown_ms` | 🟢 立即生效 |
| `dialog.attending_timeout_ms / idle_timeout_ms / history_turns` | 🟢 立即生效 |
| `state.prompt_budget_tokens / snapshot_max_age_ms` | 🟢 立即生效 |
| `llm.temperature / max_tokens` | 🟢 下一回合生效 |
| `tts.voice / rate` | 🟢 下一句生效 |
| `audio.vad.start/end_threshold / trailing_silence_ms` | 🟢 下一帧生效 |
| `audio.device_index / sample_rate` | 🔴 需重启 |
| `asr.model / backend`、`llm.base_url / model`、`tts.backend` | 🔴 需重启 |
| `tools.allow / enabled` | 🟡 重载注册表（不停流水线） |

---

### 10.16 观测与调试接口（定稿）

#### 10.16.1 新增 HTTP 端点

| 方法 | 路径 | 说明 |
|---|---|---|
| `GET` | `/api/graph` | **架构图**：6 层 × 线程泳道拓扑 + 每节点实时指标 + 边（队列交接带 `queue` 标记）。只返回数字，不回传 payload |
| `GET` | `/api/graph/node?id=` | **单节点输入/输出**：按节点 id 返回 `in` / `out` 两段 JSON（如 `state.snapshot` 的输入是各状态字段、输出是渲染后的人物状态表） |
| `GET` | `/api/person_state` | 原始状态 + 渲染后的模板文本 + `missing` 列表 |
| `GET` | `/api/dialog` | 状态机状态、当前回合、最近 N 轮问答、**最近一次意图（act/slots/confidence/plan）**、门控分数分解 |
| `GET` | `/api/dialog/prompt?text=` | **查看当前提示词**：`preview`（按当前配置与历史装配，`text` 为假设输入）、`last_request`（最近一次真正发给 LLM 的消息，事实记录）、`system_prompt`（单独拎出的 system 正文）、`effective`（人设/契约实际来源）、`warnings` |
| `POST` | `/api/dialog/input` | `{"text":"..."}` 打字输入，跳过 ASR（M0 起可用） |
| `POST` | `/api/dialog/interrupt` | 取消当前回合 |
| `POST` | `/api/dialog/reset` | 清空会话历史与状态（不重启进程） |
| `GET` | `/api/audio/devices` | WASAPI 采集/播放设备列表 |

`/api/stats` 扩展字段：

```jsonc
"orchestrator": {
  "state": "running",          // running | stalled | stopped
  "heartbeat_ms": 12,          // 距上次泵循环耗时
  "queued": { "command": 0, "event": 0, "state": 3, "query": 0 },
  "dropped": { "commands": 0, "events": 0, "queries": 0 },
  "dispatched_total": 18422
},
"dialog": {
  "state": "LISTENING",
  "attention": 0.62,
  "asr_active": true,
  "tts_active": false,
  "turns": 12,
  "last_utt_ms": 800,
  "last_reply_ms": 1320,
  "dropped_events": 0
},
"audio": {
  "state": "ready",            // ready | degraded | unavailable
  "capture_running": true,
  "render_running": false,
  "noise_db": -48.2,
  "dropped_blocks": 0,         // 环形缓冲溢出
  "dropped_segments": 0,       // 语音段队列溢出
  "underruns": 0,              // 播放欠载
  "last_vad_prob": 0.03
}
```

#### 10.16.2 页面

调试台为单页三标签，**架构图即实时监控主页面**（默认打开）：

| 面板 | 内容 |
|---|---|
| 实时监控（架构图） | 6 层（列）× 线程泳道（行）拓扑；节点卡片显示实时指标与健康色，虚线边表示经队列异步交接；点节点弹出详情面板看 `in`/`out`/指标；`src.camera`、`stage:pv`、`preview` 三个节点的详情内嵌 MJPEG 实时画面 |
| 采集与调参 | 原单屏三列布局（实时画面、指标、输入源、检测参数、预览与日志设置、实时日志），只承担采集/调参，不再当观测主面 |
| 日志文件 | 日志列表 + 内容预览/下载 |

节点详情面板用**标签 + 只读输入框**呈现，而不是裸 JSON：

- 左列是中文标签 + 小字原始键名（如 `表情置信度` / `emotion.conf`），右列是按类型渲染的控件：
  布尔 → `是/否` 药丸；数值/短字符串 → 单行只读输入框；JSON/长文本 → 多行文本域。
- 状态字段额外挂三个小徽标：**来源**（`vision` / `asr` / `dialog` / `state`）、`conf`、**新鲜度**（`49ms 前`，由接口返回的 `now_ms` 与字段 `ts_ms` 相减得出）。
- 每段右侧有「原始 JSON」按钮，一键切回可复制的原文。
- 轮询刷新**只改控件的值、不重建 DOM**（按字段名比对结构），否则每 900ms 重建会打断文本选中、把滚动条拉回顶部。

图顶一行是**总览 + 图例 + 搜索**：

- 总览：采集 FPS、端到端延迟、在途、队列深度、告警节点数（后端口径见 `/api/graph.summary`）。
- 图例：健康色（正常/注意/错误）、队列节点样式、实线=同线程调用、虚线=经队列。
- 搜索：输入关键词把不匹配的节点整体淡出，回车跳转到首个命中节点。
- 边带**箭头**表示流向；点击节点会把无关节点与边一起淡出，只留上下游。

队列节点显示 `已用/容量`（容量取自 `OrchestratorStats`，不硬编码），占用达 75% 时健康色转「注意」。

交互：

- 画布**按住拖动平移**、`Ctrl+滚轮`缩放、标题栏 `− / + / 1:1` 缩放按钮；小屏（≤1100px）详情自动变成右侧浮层，带 `×` 关闭。
- **未选中节点时详情面板自动收起**，宽度全让给画布；选中时才展开并可拖拽调整宽度。
- 所有页面都支持拖拽调整分栏：监控页 4 条分隔条、采集与调参页 1 条（日志列表宽度）、架构图页 1 条（画布/详情宽度）；尺寸存 `localStorage`，标题栏「重置布局」可恢复。架构图页的尺寸回填由 `window.nawaApplyLayout()` 在该页注入后补执行一次。

实现要点：

- 拓扑由 [topology.cpp](../../src/control/topology.cpp) 按配置构建：静态骨架（6 层 / 泳道 / 队列）+ **从 `pipeline.stages` 动态注入**帧图节点，改配置图就跟着变。
- 泳道以**线程**为单位，依赖每个线程入口调用 `setCurrentThreadName("nawa-<lane>")`（[thread_name.h](../../include/nawa/common/thread_name.h)），否则图只能靠约定、容易画错。
- 节点指标：帧图节点由 `PipelineRuntime` 累加（`runs / errors / ms_last / ms_avg`，全原子量，时间戳用单调时钟与状态同域），其余节点复用 `/api/stats`、`OrchestratorStats`、`ThreadPoolStats`、`PerceptionCache`。
- 前端零依赖：拓扑 DOM 由 [console_graph_html.cpp](../../src/control/console_graph_html.cpp) 自注入（IIFE 隔离作用域），`console_html.cpp` 只留一个 `<!--GRAPH-INJECT-->` 占位。

那几个面板是**唯一的观测面**——3D 形象接入前，靠它们判断系统是否正常工作。

#### 10.16.3 上报报文扩展

对话回合结果单独成报文（与 `nawa.result/1` 并列，不混入）：

```jsonc
{
  "schema": "nawa.dialog/1",
  "ts_ns": 8945515043100,
  "turn_id": 12,
  "stream_id": "cam0",
  "state_before": "LISTENING",
  "utterance": {"text": "我今天好累啊", "conf": 0.93, "dur_ms": 1450, "lang": "zh"},
  "person_state": {"emotion": "tired", "emotion_conf": 0.72, "gaze": "screen"},
  "intent": {"act": "answer", "confidence": 0.86},
  "reply": "听起来今天挺熬人的…",
  "plan": [{"op": "speak", "text": "听起来今天挺熬人的…"}],
  "tool_results": [],
  "latency_ms": {"asr": 220, "llm_first": 610, "tts_first": 380, "total": 1210},
  "status": "ok"
}
```

---

### 10.17 错误处理与降级（定稿）

| 故障 | 检测方式 | 降级行为 |
|---|---|---|
| 麦克风被占用 | `IAudioSource::open` 失败 | 重试 3 次（间隔 200 ms）；仍失败则禁用音频轨，视觉/上报照常，`/api/stats` 标 `audio.state=unavailable`；WASAPI 错误码对照见 10.11.11 |
| ASR 模型缺失 | `IAsr::init` 失败 | 交互禁用（只能网页打字输入），日志 `ERROR` 一次 |
| VAD 模型缺失 | 初始化失败 | 退化到能量阈值 VAD（`rms > -35 dBFS` + 静音 500 ms），并告警 |
| LLM 首 token 超时 | `first_token_timeout_ms` | 说降级语"我这边有点慢"，`ERROR` 状态 5 s 后复位；不重试同一请求 |
| LLM 总量超时 | `total_timeout_ms` | 中断流，播报已收到的部分 + 提示 |
| TTS 合成失败 | `speakStream` 返回 false | 文本回退到网页对话面板显示 + `WARN` 日志，不阻塞状态机 |
| 播放设备丢失 | WASAPI `DEVICE_INVALIDATED` | 重建设备（最多 2 次），期间允许"只显示不出声" |
| 状态字段全缺失 | 快照 `missing` 覆盖 L1~L3 | 仍可对话，模板里全为 `unknown`；门控只用 VAD 信号 |
| 工具执行失败 | `ToolResult.m_bOk == false` | 停止剩余 plan，回灌结果给 LLM，由模型决定下一句 |
| 事件队列溢出 | 计数器超阈值 | 丢最旧并计数；`/api/stats` 的 `dropped_events` 可见 |
| 中枢泵卡死 | 心跳 > `orchestrator.watchdog_ms` | 置 `orchestrator.state=stalled`，停止派发并 `ERROR` 一次；主循环继续采集但不再产生回合 |

**原则**：任何子系统失败**都不得让主流水线停摆**——与现有"旁路失败只降级"的约定一致。

---

### 10.18 性能预算与 SLO

| 指标 | 目标 | 说明 |
|---|---|---|
| 端到端首响（说完 → 出声） | P50 ≤ 1500 ms，P95 ≤ 2500 ms | 见下方拆解 |
| ASR final 延迟 | ≤ 300 ms | 10 s 音频，GPU |
| LLM 首 token | ≤ 800 ms | 首句要短 |
| TTS 首包 | ≤ 400 ms | 按句切分 |
| 门控误触发 | ≤ 5 次/分钟（无人说话时） | 以日志统计 |
| 音频线程 CPU | ≤ 8% 单核 | 不得影响 30 fps 视觉链 |
| 状态快照耗时 | ≤ 0.2 ms | 250 token 预算下 |

**首响拆解**：

```
VAD 断句 200~300 + ASR 150~300 + LLM 首 token 400~800
+ 切句/TTS 首包 200~400 + 起播 ~50  = 1000~1850 ms
```

---

### 10.19 实施顺序

| 阶段 | 交付物 | 验收标准 |
|---|---|---|
| **M0** | `MessageRouter`/`IOrchestrator` + `PersonStateStore` + `ContextBuilder` + `PromptBuilder` + `ILlmClient` + `IntentValidator` + `ITts`(SAPI) + 网页对话面板（打字输入） | 打字行为经 `post()` 进入中枢并产出回答；`/api/dialog` 能看到 `act/slots/confidence`；`POST /api/dialog/interrupt` 能立即停止；`/api/person_state` 返回合法 JSON |
| **M1** | `audio/`（WASAPI + VAD + Segmenter）+ `IAsr`(sherpa-onnx) + `turn/` 回合图与状态机 | 对麦克风说话能用语音回答；`/api/dialog` 能看到 partial→final→reply 全过程 |
| **M2** | `face_emotion` 阶段（**YuNet 检测 + ferplus 情绪**，见 11.1）→ 发布 `person.*` / `emotion.*` / `face.*`；情绪进模板 | 问"我现在状态如何"，回答能引用表情；`/api/person_state` 有 `emotion` 且带 `missing` |
| **M3** | `AttentionGate` + `cooldown` + 网页分数分解面板 | 不按键、叫 "nawa" 即可唤起；误触发 ≤ 5 次/分钟 |
| **M4** | `ToolRegistry` + `PlanExecutor` + `TOOL_RESULT` 回灌 | 能执行一个白名单工具并在失败时正确降级 |
| **M5** | AEC3 + 语音打断；表现层 WebSocket 推送 | 可在播放中说话打断；前端能收到状态与口型事件 |

**M0 不依赖任何音频硬件**，是风险最低的验证点，且一次性立起中枢消息路由、状态存储、模板渲染、
LLM/TTS 抽象、取消机制、观测面板全部骨架。

---

### 10.20 测试策略

| 层级 | 覆盖点 |
|---|---|
| 单测 | `MessageRouter`：五类队列的路由、满则丢最旧、`request` 超时、订阅关系；`PersonStateStore`：合并规则 / TTL 过期 / `snapshotBefore` 边界；`AudioRing`：SPSC 覆盖、`seq` 跳变、并发读写；`AudioDsp`：DC 去除收敛、dBFS 计算；`SpeechSegmenter`：预卷 300 ms、最短 250 ms、尾部 500 ms、30 s 强制切分、ONSET 丢弃；`AttentionGate`：权重与滞回；`ContextBuilder`：**golden file 比对**（固定输入 → 固定输出文本）；`PlanValidator`：非法 JSON、未知 op、白名单外工具；`IntentValidator`：act 枚举、槽位必填、参数 schema、plan 步数截断 |
| 集成 | mock `ILlmClient` / `ITts`（脚本化时序）+ 录好的 WAV 回放：跑通 `IDLE→…→SPEAKING→IDLE` 全路径、超时路径、取消路径、半双工静音路径、播放欠载路径 |
| 手工 | 真实麦克风/音箱测端到端延迟；插拔音频设备验证重连（10.11.10）；长时间运行（≥ 2 h）观察内存、`dropped_*`、`underruns` |

**golden file 是硬要求**：`ContextBuilder` 的输出必须逐字节可比，否则 prompt 缓存与行为复现全部失效。

---

### 10.21 已知约束

| 约束 | 后果 | 规避 |
|---|---|---|
| v1 半双工 | 播放时无法语音打断 | 用键盘/网页按钮；M5 上 AEC3 |
| 情绪识别准确率有限（真实光照下 60~75%） | 不适合做严肃判断 | 定位为"氛围感知"，模板里带 `conf`，低于 0.5 不写入融合值 |
| 状态块占 token | 长对话成本上升 | 250 token 预算 + 只渲染有值字段 |
| `emotion.label` 为枚举 | 无法表达复合情绪 | 需要时新增 `emotion.freeform` 字段（不改旧字段） |
| 工具执行在回合图执行器线程 | 长任务会阻塞回合 | 工具实现必须有超时；重活自己起线程并立即返回 |

---

## 11. 模型与算法选型（定稿）

> 本章是第 10 章各处的**具体实现选型**，可据此直接下载模型并接入。
> 所有选型都必须藏在既有接口之后（`IInferBackend` / `IAsr` / `IVad` / `ITts` / `IEmotionClassifier`），
> 允许整块替换而不改动上层。

### 11.0 选型原则

| # | 原则 | 说明 |
|---|---|---|
| 1 | **接口隔离** | 任何模型只能出现在实现类内部；阶段与图节点只认接口 |
| 2 | **小模型上 CPU** | 人脸/情绪/VAD 模型极小，放 CPU EP，避免与 YOLO 争 GPU 队列与显存 |
| 3 | **大模型才上 GPU** | YOLO（已有）、ASR（可选）走 CUDA EP |
| 4 | **模型不入库（>2 MB）** | 由 `scripts/fetch_deps` 下载到本地 `models/`；小模型可入 git 便于复现 |
| 5 | **许可可追溯** | 每个模型在 11.6 登记许可与来源；新增模型必须补登记 |

**关于 AGPL**：本项目**完全开源**，因此 AGPL-3.0 的模型在法务上可用。但 AGPL 具有传染性——
一旦引入，整个项目需以 AGPL 分发。为保留将来双许可（MIT/Apache）或闭源分发的可能，
**默认选型仍避开 AGPL 资产**（典型代表：Ultralytics 派生的各种 YOLO-face）。

### 11.1 视觉侧：表情与情绪

表情/情绪不是单一模型，而是**三级流水**，每级可独立替换：

```
人脸检测(YuNet) → 关键点/头姿(5 点 + solvePnP) → 情绪分类(ferplus / HSEmotion)
```

#### 11.1.1 人脸检测：YuNet

| 项 | 值 |
|---|---|
| 模型文件 | `models/face/yunet.onnx` |
| 输入 | `1×3×H×W`（动态尺寸，推荐 320×320 或 640×640，BGR，均值/尺度归一化） |
| 输出 | 每张人脸的 `[x, y, w, h, 5×(x,y)] + score`（共 15 个数） |
| 体积 | 约 0.2 MB |
| 许可 | **Apache-2.0**（OpenCV Zoo） |
| 运行设备 | **CPU EP** |
| 耗时（估值） | 640×640 约 3~6 ms；320×320 约 1~2 ms |
| 解码 | 输出已是像素坐标（非 anchor），只做 `score > 阈值` 过滤 + NMS（IoU 0.3） |

**为什么选它**：单文件 ONNX、无 anchor 解码、自带 5 个关键点、Apache-2.0、CPU 即可。
**不选**：RetinaFace/SCRFD（模型权重的商用限制需确认）、YOLO-face 系（AGPL）。

#### 11.1.2 头姿与视线：不引入额外模型

| 项 | 做法 |
|---|---|
| `face.head_pose`（yaw/pitch/roll） | 用 YuNet 的 5 个关键点 + 通用 3D 人脸模型做 **`solvePnP`**，输出三轴欧拉角（度） |
| `face.gaze`（camera/screen/away） | 由 yaw/pitch 与阈值判定：`abs(yaw)<10° 且 abs(pitch)<10°` → `camera`；`abs(yaw)<25°` → `screen`；否则 `away` |
| 置信度 | 取人脸检测 score；关键点质量差时降权 |

**好处**：零额外模型、零额外推理耗时，`face.head_pose` / `face.gaze` 两个字段直接可填。
若后续需要真正的眼动方向，再引入 MediaPipe Face Mesh（Apache-2.0，需自行转 ONNX）。

> **M0 实现偏差（已实测可用）**：`solvePnP` 需要相机内参与 3D 人脸点云，M0 先用**关键点几何近似**：
> `yaw ≈ (鼻尖x − 双眼中点x) / 眼距 × 70°`，`pitch ≈ ((鼻尖y − 双眼中点y) / 眼-嘴垂直距 − 0.45) × 100°`。
> 实测静止面对屏幕时 yaw∈[-9°,+4°]、pitch≈2°，`face.gaze` 稳定判为 `camera`。
> 标定内参后把 `estimatePose()` 换成 `solvePnP` 即可，对外字段不变。

#### 11.1.3 情绪分类：两级方案

| 阶段 | 模型 | 输入 | 输出 | 体积 | 运行设备 | 耗时（估值） |
|---|---|---|---|---|---|---|
| **M2 起步** | **emotion-ferplus-8**（ONNX Model Zoo） | 64×64 灰度 | 8 类 logit | 约 1.3 MB | CPU EP | < 1 ms |
| **M2 升级** | **HSEmotion**（EfficientNet-B0） | 224×224 RGB | 8 类 + valence/arousal | 约 16 MB | CPU EP | 2~4 ms |

**8 类标签**（两者一致，便于无缝替换）：
`neutral / happiness / surprise / sadness / anger / disgust / fear / contempt`

**从离散类近似 valence / arousal**（不额外训练，用于起步阶段）：

| 类别 | valence | arousal |
|---|---|---|
| happiness | +0.80 | 0.60 |
| surprise | +0.10 | 0.85 |
| neutral | 0.00 | 0.30 |
| sadness | −0.70 | 0.25 |
| anger | −0.65 | 0.85 |
| disgust | −0.60 | 0.55 |
| fear | −0.55 | 0.80 |
| contempt | −0.40 | 0.45 |

> 映射值在文档中标注为"近似"，`emotion.conf < 0.5` 时不写入融合值（见 10.7.3）。

**实现约束**

| 约束 | 说明 |
|---|---|
| 人脸裁剪 | 以检测框外扩 15% 后裁剪，避免裁掉下巴/额头 |
| 输入归一化 | ferplus：灰度 0~255 → 减均值；HSEmotion：ImageNet 均值方差 |
| 跳帧 | 情绪不需要 30 fps：**每 3 帧（10 Hz）算一次**，复用上次结果 |
| 接口 | 抽象为 `IEmotionClassifier`：`classify(crop) → {label, conf, valence, arousal}` |

#### 11.1.4 备选与禁用清单

| 项 | 状态 | 原因 |
|---|---|---|
| MediaPipe Face Mesh / BlazeFace | ✅ 可作备选 | Apache-2.0，需自行转 ONNX |
| PFLD（关键点） | ✅ 可作备选 | 轻量，需确认权重许可 |
| OpenFace 2.0（AU 强度） | ⚠️ 仅研究 | 面部动作单元最强，但许可多为"非商用研究" |
| LibreFace / py-feat | ⚠️ 仅研究 | 同上 |
| InsightFace SCRFD / 2d106det 权重 | ⚠️ 需确认 | 代码开源，**模型权重限非商用研究** |
| YOLOv8-face / YOLO-face 系 | ❌ 默认禁用 | AGPL-3.0 传染（除非整车项目改为 AGPL） |
| DeepFace（Python） | ❌ 不采用 | 纯 Python + TF，与 C++ 内核不匹配 |

### 11.2 音频侧：VAD 与语音识别

```
Silero VAD（分段） → sherpa-onnx + SenseVoice-Small（final）
                  └→ sherpa-onnx + 流式模型（可选，只为 UI 的 partial）
```

#### 11.2.1 VAD：Silero VAD

| 项 | 值 |
|---|---|
| 模型文件 | `models/vad/silero_vad.onnx` |
| 输入 | 512 采样（32 ms @16 kHz）单声道 float |
| 输出 | 语音概率 `[0,1]` |
| 体积 | 约 1~2 MB |
| 许可 | **MIT** |
| 运行设备 | CPU EP（单核足够） |
| 耗时（估值） | < 0.5 ms / 32 ms 帧 |

参数（阈值、预卷、尾部静音、最短语音、最长单句）见 10.11.2，此处不重复。

#### 11.2.2 ASR：sherpa-onnx + SenseVoice-Small（主选）

| 项 | 值 |
|---|---|
| 库 | **sherpa-onnx**（C++ API，基于 ONNX Runtime） |
| 库许可 | **Apache-2.0** |
| 模型 | **SenseVoice-Small**（int8 ONNX） |
| 模型文件 | `models/sensevoice.int8.onnx` + `models/sensevoice.tokens.txt` |
| 体积 | 约 230 MB（int8） |
| 模式 | **非流式**（整段识别），与 10.11.6 的"断句后 finish"完全对应 |
| 语言 | 中 / 英 / 粤 / 日 / 韩（自动） |
| 运行设备 | CPU（int8，RTF 约 0.05~0.15）或 CUDA EP（RTF 约 0.01~0.03） |
| 耗时（估值） | 10 s 音频：CPU 约 0.5~1.5 s；GPU 约 0.1~0.3 s |

**额外产出（重要）**：SenseVoice 同时输出**情绪标签**与**音频事件**（笑声、掌声、音乐、哭声等）。

| 产出 | 落到设计字段 |
|---|---|
| 文本 | `speech.last_text` / `speech.last_conf` / `speech.language` |
| 情绪标签 | `emotion.voice`（与视频侧 `emotion.video` 并列，触发 10.7.3 的"冲突保留分源"） |
| 音频事件（笑/哭/音乐/掌声） | `env.*`（噪声/环境事件），配合 dBFS 使用 |

> 这是选 SenseVoice 而非 Whisper 的**额外理由**：它直接填上了设计里"语音侧情绪"这个第二信源，
> 让"表情与语气不一致"（在强撑）这类信号可以被 LLM 感知。

#### 11.2.3 流式 partial（可选）

| 项 | 值 |
|---|---|
| 模型 | sherpa-onnx 提供的流式 Zipformer（中文）或流式 Paraformer |
| 用途 | **仅供 UI 显示 partial**，不进 LLM（见 10.6.4） |
| 体积 | 约 70~220 MB |
| 许可 | Apache-2.0 |
| 开关 | `interaction.asr.partial_enabled`（默认 true；关闭则只有 final） |

若首版想简化，可**先只做 final**：`partial_enabled=false`，网页只显示"正在听…"。

#### 11.2.4 备选与不选理由

| 方案 | 结论 | 理由 |
|---|---|---|
| **whisper.cpp** | 备选 | MIT、纯 C++、无 ORT 依赖；但中文标点一般、无原生 partial、延迟偏高 |
| **Vosk** | 不选 | Apache-2.0 但中文准确率对交互场景偏低 |
| **WeNet** | 备选 | Apache-2.0、工业级流式；集成成本高于 sherpa-onnx |
| **FunASR / Paraformer（Python）** | 不选 | Python 服务化，与 C++ 内核边界不清 |

### 11.3 大模型与语音合成

| 件 | 选型 | 许可 / 形态 | 备注 |
|---|---|---|---|
| **LLM** | OpenAI 兼容 `/chat/completions`（`stream=true`） | 商用 API | 密钥只读环境变量；可平替为任意兼容服务或本地模型 |
| **TTS（M0）** | Windows SAPI（COM） | 系统组件 | 零依赖、离线，用于验证链路；`engine=sapi` 时仍可用作回退 |
| **TTS（拟人化）** | sherpa-onnx 离线 TTS：Kokoro int8（主选）/ VITS-Piper zh_CN int8（最轻）/ ZipVoice distill int8（音色克隆） | Apache-2.0（权重许可见 11.6） | 纯 C++ 推理（`tts.engine=sherpa`），播放由本仓 WASAPI 实现 |

**实现要点（`src/dialog/tts_sherpa.cpp`）**

- **引擎**：`SherpaOnnxCreateOfflineTts` + `SherpaOnnxOfflineTtsGenerateWithConfig`；
  模型族由 `tts.family` 分派（`vits` / `kokoro` / `matcha` / `zipvoice`），
  路径只需给 `tts.model_dir`，其余文件按目录内容自动识别。
- **分句**：复用 `splitSpeechSentences`（`src/dialog/sentence_split.cpp`）——
  句末标点必断、逗号类在 16 码点后断、无标点 32 码点强制断；逐句合成再逐句播放。
- **打断**：生成阶段由进度回调返回 0 中止，播放阶段由 `stop()` 置位打断，
  两段都不超过当前这一句，满足「用户插话立刻闭嘴」的要求。
- **播放**：本仓内 `WasapiRender`（共享模式 + `AUTOCONVERTPCM`），
  按模型采样率（Kokoro 24 kHz / Piper 22.05 kHz）直接推给默认播放设备。
- **音色克隆**：`tts.reference_audio` + `tts.reference_text` 走 ZipVoice 零样本克隆，
  参考音限单声道 16bit wav。
- **诊断**：`nawa_demo --tts "<文本>" [--tts-out <file.wav>]`，
  带 `--tts-out` 只出 wav 不播放，用于听感 A/B。
- **已知坑**：sherpa-onnx 2.0.4 的 phrase-matcher 把 UTF-8 字节以负值 `char` 传给
  `isspace`，**Debug CRT 下会触发 `isctype.cpp` 断言直接中止**（Release 不报错）。
  `tts_sherpa.cpp` 在 `_DEBUG` 下装了一个只过滤 `isctype.cpp` 的
  `_CrtSetReportHook2`，其它断言不受影响。
- **zipvoice 需要额外声码器**：模型包只有 `encoder.int8.onnx` + `decoder.int8.onnx`，
  还必须给 `vocos_24khz.onnx`（见 11.4），否则 `SherpaOnnxCreateOfflineTts` 报
  「Errors in config」。

**默认音色：温柔女声（Kokoro `sid=57` = zf_099，`speed=0.95`）**

`config.h` 的 `TtsConfig` 默认值 + `configs/local.json` 都指向这一条：
`family=kokoro` / `model_dir=models/tts/kokoro-int8-multi-lang-v1_1` / `sid=57` / `speed=0.95`。
配合人设追加 `dialog.persona_append="语气温柔、礼貌、简洁，像一位细心的女秘书。"`。

选型不是凭感觉：把 Kokoro 中文女声（`sid 3~57`）用同一句念一遍，
量**基频中位数**（温柔偏低）、**基频标准差**（起伏小=不冲）、**能量标准差**与
**频谱重心**（低=音色暗、柔），再结合语速（慢=稳）打分：

| sid | 说话人 | 基频中位 | 基频 std | 能量 std | 重心 | 时值 | 听感定位 |
|---|---|---|---|---|---|---|---|
| **57** | zf_099 | **182 Hz** | **36.9** | 0.037 | **1068 Hz** | 4.22 s | **默认**：最低音 + 最稳 + 最暗，温柔沉稳，偏知性 |
| 45 | zf_078 | 218 Hz | 47.2 | 0.034 | 1135 Hz | 4.35 s | 备选：同样偏暖，音高更年轻一点 |
| 12 | zf_018 | 240 Hz | **35.3** | 0.029 | 1431 Hz | 4.19 s | 备选：音高最平，清亮型 |
| 9  | zf_007 | 201 Hz | 43.0 | 0.037 | 1083 Hz | 4.24 s | 备选：低沉柔和 |
| 24 | zf_039 | 216 Hz | 43.0 | 0.030 | 1577 Hz | 4.33 s | 备选：节奏最慢，但音色偏亮 |

候选试听：`out\voices\cand_sid{57,45,12,24,9}.wav`（同一句、`speed=0.95`）；
换音色只改 `tts.sid` 即可，`--tts-sid N` 可临时试听。

**实测（RTX 5070 Ti 机器，CPU int8，2 线程，单句 95 字中文）**

| 模型 | 采样率 | 说话人 | 生成耗时 | RTF | 备注 |
|---|---|---|---|---|---|
| Piper zh_CN xiao_ya int8 | 22.05 kHz | 1 | 199 ms | ≈ 0.03 | 最快，朗读腔明显，适合嵌入式保底 |
| Kokoro int8 multi-lang v1_1 | 24 kHz | 103 | 1.2~1.8 s | ≈ 0.22 | 韵律最自然；`sid` 3~57 中文女声、58~102 中文男声 |
| ZipVoice distill int8 | 24 kHz | 1（克隆） | 1.96 s | ≈ 0.8 | 零样本克隆，需要 5~10 s 参考音 + 对应文本 |

**线程数影响（22 字中文，同一台机 24 逻辑核）**

| `tts.num_threads` | Kokoro | ZipVoice |
|---|---|---|
| 2 | 903 ms | 2231 ms |
| 4 | — | 1419 ms |
| 8 | 493 ms | 1172 ms |

默认 4（嵌入式友好），桌面 profile 设 8。

**听感 A/B**（`configs\template.json`，同一句话）：

```powershell
build\nawa_demo.exe --config configs\template.json --tts "<文本>" --tts-out out\ab_piper.wav `
    --tts-family vits --tts-model-dir models\tts\vits-piper-zh_CN-xiao_ya-medium-int8
build\nawa_demo.exe --config configs\template.json --tts "<文本>" --tts-out out\ab_kokoro.wav --tts-sid 3
build\nawa_demo.exe --config configs\template.json --tts "<文本>" --tts-out out\ab_zipvoice.wav `
    --tts-family zipvoice --tts-model-dir models\tts\sherpa-onnx-zipvoice-distill-int8-zh-en-emilia `
    --tts-ref out\ab_kokoro.wav --tts-ref-text "<参考音对应文本>"
```

**音色怎么存、怎么切（三句话讲清）**

- **存**：`clone_voice` 录到的 5 s 参考音去掉首尾静音后写成 `out/voice/voice_reference.wav`
  （16 kHz 单声道 16 bit），同时写 `out/voice/voice_profile.json`：
  `{reference_audio, reference_text, model_dir, created_ms}`。**重新录一次就覆盖这两个文件**。
- **启动用谁**：`interaction.voice_clone.startup` 三档 ——
  `auto`（默认）有档案用档案、没有用配置里的 builtin 音色；
  `clone` 必须有档案（缺档案告警并退回 builtin）；
  `builtin` 永远用 `tts.family / model_dir / sid`，忽略档案。
  本机 `configs/local.json` 现为 `startup=clone`（即「默认音色 = 你刚录的那位」）。
- **不想靠档案**也可以把音色写死在配置里：`tts.family=zipvoice` +
  `tts.model_dir=…zipvoice…` + `tts.reference_audio=<wav>` + `tts.reference_text=<文本>`
  （此时 `startup=builtin`，档案不再参与）。
- **运行中切换**：LLM 工具 `clone_voice`（重录并热替换）/ `reset_voice`（删档案、回到 builtin），
  均无需重启；`nawa_demo --tts-sid N` / `--tts-family …` 是 A/B 用的命令行覆盖。

**每回合延迟分解（实测：24 逻辑核，zipvoice 克隆音色，`num_threads=8`）**

端到端「说完 → 听到第一个字」= VAD 尾静音 + ASR + 门控 + LLM + 首句合成：

| 环节 | 实测 | 说明 / 可调 |
|---|---|---|
| VAD 断句 | +500 ms | `vad.min_silence_ms`，说完还要静 0.5 s 才判句尾 |
| ASR final | 50~180 ms | SenseVoice int8，`threads=2` |
| 门控打分 | < 1 ms | 纯算术 |
| LLM | 450~820 ms | DeepSeek，含网络往返 |
| **TTS 首句合成** | **0.62 s（首句 16 字，参考音 1 s）/ 1.24 s（参考音 3.25 s）** | zipvoice 每句重算参考音，时长随参考音长度与句长走 |
| TTS 模型加载 | kokoro 1.5~3.5 s / zipvoice 3.6~4.1 s | **已挪到启动阶段** + `warmup`，不再压在首句上 |

**参考音长度（`voice_clone.max_reference_seconds`，默认 1.0 s）** 是 zipvoice 最大的性能旋钮：
`sherpa` 每次 `generate` 都会重采样 + 重算参考音的 mel 特征（`Creating a resampler` 那条日志），
且解码器要背 `prompt_feat_len` 的上下文。同一句 16 字：

| 参考音 | 合成耗时 | 1 字探针（每句固定成本） |
|---|---|---|
| 1.0 s | 617 ms | 190 ms |
| 2.0 s | 743 ms | 285 ms |
| 3.25 s | 1255 ms | 390 ms |

代价是音色像度下降；`voice_clone` 录到后先按 20 ms 窗 RMS 找「连续 60 ms 有声」的起音点，
再截到 `max_reference_seconds`，并**对裁剪后的音频重新做 ASR 当 `reference_text`**（保证文本与音频一致）。
覆盖 `voice_reference.wav` 前会留一份 `.bak`。

所以典型值：**说完到出声 ≈ 2.1~3.0 s**，其中首句合成占约一半、LLM 占约 1/4、VAD 尾静音占约 1/5。

**已修掉的两个「隐性放大」**（见下）：

- `WasapiRender::play()` 原来每句播放前把整块 1 s 缓冲灌静音再 `Start()` → 每句白等 ~1 s
  （20 字两句的回复实测 6.7 s，修后 4.3 s）。现在改成「先把音频预填进缓冲再 Start」。
- 逐句「先合成完再播」是串行的，zipvoice RTF≈0.85 时总时长会被拉长近一倍；
  现在生产者在后台线程逐句合成、主线程逐句播放，句间合成时间被播放时间盖住。

三个可动的延迟杠杆：

1. **`tts.num_threads`**：2 线程 → zipvoice 首句 2231 ms，8 线程 → 1172 ms（kokoro 903→493 ms）。
   嵌入式按核数下调；桌面机给 8。默认 4。
2. **参考音长度**（zipvoice 专有）：同一句话，参考音 1.0 / 1.5 / 2.0 / 2.5 / 3.25 s
   → 合成 1.08 / 1.25 / 1.53 / 1.85 / ~2.2 s。**参考音越短越快**，代价是音色更像度下降。
3. **首句切短**：`splitSpeechSentences` 的 `kChunkSoftChars=16 / kChunkHardChars=32` 决定首句最长多长，
   调小可以更快出声（代价是逗号处停顿变多）。
4. `SherpaOnnxGenerationConfig.num_steps`（zipvoice 默认 4）减半可提速，但会掉音色相似度。

**音色克隆（`voice_clone`）：让用户「用自己的声音」说话**

由 LLM 判定用户意图后触发，链路是「意图 → 录参考音 → 识别参考文本 → 存档案 → 热替换 TTS」：

| 环节 | 位置 | 说明 |
|---|---|---|
| 意图判定 | `prompt_builder.cpp` `voiceToolsHintText` | `voice_clone.enabled` 时把 `clone_voice` / `reset_voice` 两个工具写进 system 的「可用工具」段，并附上引导朗读的参考句 |
| 工具执行 | `dialog_engine.cpp` `runTools` | 播报完 reply 与 plan 里的 speak 步骤后，同步调用 `ToolHandler`；回调返回的文本紧接着播报（所以结果是系统说的，不是 LLM 编的） |
| 念参考句 | `IDialogEngine::announce` | 工具回调里**由系统自己念**「请跟着我说：<参考句>」，念完立刻开录；LLM 不再负责念参考句 |
| 录音 | `audio_track.cpp` `m_fnPcm` 旁路 | 采集线程把 16k PCM 直接送 `IVoiceCloneService::acceptPcm`，不干扰 ASR；`scanSpeechLocked` 边录边找起音（20 ms 窗 RMS > 0.005 连续 3 窗），语音够 `max_reference_seconds + 0.4 s` 就提前收工，`record_seconds` 只是兜底上限 |
| 参考文本 | `voice_clone.cpp` `transcribe` | 复用 SenseVoice（与 ASR 同一条链路），首尾静音按**自适应**阈值裁掉（窗 RMS 阈值 = max(0.002, 0.2 × 整段最大窗 RMS)，整段峰值低于 0.004 才算没听到人声） |
| 档案 | `voice_profile.cpp` | `out/voice/voice_profile.json` + `voice_reference.wav`；启动时自动叠加，参考音丢了按无档案处理 |
| 热替换 | `IDialogEngine::updateTtsConfig` | 置脏标志，下一回合开始前在对话线程重建 TTS（切到 `sherpa + zipvoice`） |

配置（`interaction.voice_clone`）：

```json
"voice_clone": {
  "enabled": true,
  "model_dir": "models/tts/sherpa-onnx-zipvoice-distill-int8-zh-en-emilia",
  "profile_dir": "configs/voice",
  "default_profile_dir": "configs/voice_default",
  "legacy_voice_name": "XiaoHongBao",
  "record_seconds": 5,
  "max_reference_seconds": 1.0,
  "startup": "clone",
  "prompt_text": ""
}
```

**音色库（多人多份，都保存）**：`profile_dir` 是库目录，一人一份子目录，切换只改指针：

```
configs/voice/
  index.json                 {"active":"XiaoHongBao"}
  XiaoHongBao/
    voice_profile.json
    voice_reference.wav
  张三/
    voice_profile.json
    voice_reference.wav
```

| 动作 | 入口 | 说明 |
|---|---|---|
| 录新音色 | 对话工具 `clone_voice` | 先问名字，再 `args:{"name":"张三"}`；系统念参考句 → 录音 → 存 `configs/voice/张三/` 并设为生效。同名覆盖（旧 wav 留 `.bak`），不同名互不影响 |
| 列音色 | `list_voices` / `GET /api/voice/list` | 返回库里的名字与生效标记 |
| 切音色 | `use_voice` / `POST /api/voice/select {"name":"张三"}` | 改 `index.json` 的 active + 热替换 TTS |
| 回默认 | `reset_voice` / `POST /api/voice/select {"name":""}` | 清掉生效指针 → 回退 `voice_default` |
| 删音色 | `POST /api/voice/delete {"name":"张三"}` | 删目录；删的是生效者则同时清指针 |
| 旧版迁移 | 启动时 `migrateLegacyVoiceProfile` | 老的 `<库目录>/voice_profile.json` 自动搬进 `configs/voice/<legacy_voice_name>/` 并设为生效 |

要点与坑：

- **「啪/哒」杂音 = zipvoice 内部切块后直接拼接（已修）**：sherpa 的 zipvoice 文本路径会先按标点
  `SplitByAllPunctuation`，再用 `min_words_in_sentence`（默认 5）/`max_words_in_sentence`（默认 20）把一句话切成多个
  chunk，每个 chunk 各自 `GenerateChunk`，最后 `result.samples.insert(...)` **直接首尾拼接**（无淡入淡出、无间隔），
  所以「每说完一小段」就有一下很短的爆音。kokoro 不走这条路径，所以没这个问题；与原参考音、播放链路无关。
  修法：`generate()` 里给 zipvoice 设 `extra = {"min_words_in_sentence":1000,"max_words_in_sentence":1000}`，
  强制整段一次合成（切句交给 `speak()` 的 `splitSpeechSentences`，句间由播放层做淡入淡出 + 60 ms 静音）。
  注意：`extra` 里的 `min/max_words` 单位是「字」（每个 CJK 字算 1 个词）。
- **播放端**：一次回复只开一条 WASAPI 流（`write`/`writeSilence`/`drain`/`stopStream`），句间写 60 ms 静音，
  不再每句 Stop/Reset；每句首尾 10 ms 淡入淡出（`applyFade`，`kFadeMs`）。
- **句首/句尾噪声裁剪**：`trimNoiseEnds()` 按 20 ms 窗 RMS 裁掉 zipvoice 两端几十到几百毫秒的低声噪声
  （句首按「有声块 + 深度安静 → 真正开口」定位，找不到就不裁）。
- **两级档案**：`profile_dir`（`configs/voice`，个人录音库，`gitignore` 不入库）优先；
  库里没有生效音色/指针失效时回退 `default_profile_dir`（`configs/voice_default`，**入库**，仓库自带默认参考音）。
  `reset_voice` 也是回退到这一级，所以「换回原来的声音」= 默认参考音，而不是 kokoro sid=57。
  `startup=builtin` 时两级都不用，只用配置里的 family/model_dir/sid。
- **名字即目录名**：`sanitizeVoiceName` 去首尾空白、去掉 `/\:*?"<>|` 之类的非法字符、限 24 码点，
  中文原样保留；空名/`.`/`..` 判非法（`clone_voice` 拿不到名字就不录，先问名字）。
- **中文路径必须走 `u8path`**：`std::ofstream`/`std::ifstream` 接 `std::string` 时按 ANSI 解析，
  `configs/voice/张三/voice_reference.wav` 会被写成乱码文件名（单测踩过）。
- **录参考音期间必须抑制对话提交**：用户读参考句会被 ASR 识别成一句话，
  `main.cpp` 用 `bVoiceRecording` 把观测回调直接短路，否则克隆完会多出一轮「你好，我是娜娃」的回复。
- **参考句必须由工具自己念**（`IDialogEngine::announce`）：早期版本让 LLM 在 plan 的 speak 步骤里念，
  结果用户听到句子就跟着读完，等 TTS 播完再开录时窗口里只剩静音，每次都是「录音太短或没听到声音」。
  现在 tool 自己 announce → 立刻 beginRecord，用户跟读正好落在窗口里。
- 参考句不能太短：参考音只取前 `max_reference_seconds`（默认 1 s），但裁剪后不足 0.8 s 判失败。
  默认「你好，我是娜娃，很高兴认识你。」（约 2 s 语速；录到 1.4 s 语音就提前收工）。
  早先缩到「你好，我是娜娃。」只有 0.74 s，结果每次都差一点被判太短。
- **上一句的回声会打断下一句**：reply 播完紧接着播参考句时，reply 的 ASR 回声要 0.6~1.5 s 才回来，
  此时 `currentSpeech()` 已经是参考句 → 不相似 → 误判用户插话 → 参考句被 `interrupt()` 掐掉（用户听不到要念什么）。
  两处修：`IDialogEngine::recentSpeech()` 返回最近几句播报文本，回声比对取最相似的那句；
  念参考句 + 录音整段 `bVoiceRecording` 置位，ASR 侧直接丢。
- **跟读那一段会在录音结束后才收尾**：VAD 要等尾静音，用户读的参考句 + 自己的回声会合成一个长段晚到。
  `s64VoiceRecStartMs/s64VoiceRecEndMs` 记下窗口，ASR 段落的时间跨度与窗口有交集就丢（不看到达时刻）。
- 录音失败要在日志里分清原因，`finishRecord` 打 `[voice] record <时长> peak=<峰值> -> trimmed <时长>`：
  peak 接近 0 = 没收到数据/麦克风静音；peak 正常但 trimmed 为 0 = 阈值判成静音；`speech onset/speech enough` 记起音与提前收工点。
- `reset_voice` 用启动时的 TTS 配置基线的副本（`stTtsBase`）恢复，不会残留 zipvoice 的路径。
- 诊断：`nawa_demo --config configs\local.json --clone <16k.wav> --tts "试听文本" --tts-out out\x.wav`
  走「wav → 参考文本 → 档案 → 克隆音色合成」，不经过麦克风；入参必须是 16 kHz 单声道 wav
  （`--tts-out` 导出的是 24 kHz，不能直接喂给 `--clone`）。之后 `--tts "<文本>"` 会自动沿用已有档案。

### 11.4 模型清单与获取方式

| 用途 | 文件 | 体积 | 入 git | 来源 |
|---|---|---|---|---|
| 人脸检测 | `models/face/yunet.onnx` | ~0.2 MB | ✅ 建议入 | OpenCV Zoo |
| 情绪（起步） | `models/emotion/emotion_ferplus.onnx` | ~1.3 MB | ✅ 建议入 | ONNX Model Zoo |
| 情绪（升级） | `models/emotion/hsemotion_b0.onnx` | ~16 MB | ❌ fetch | HSEmotion |
| VAD | `models/vad/silero_vad.onnx` | ~1~2 MB | ✅ 建议入 | Silero |
| ASR | `models/sensevoice.int8.onnx.part1..3` + `sensevoice.tokens.txt` | ~228 MB | ✅ 切片入库（脚本本地拼装并校验 SHA256） | sherpa-onnx 模型库 |
| 流式 ASR（可选） | 另行下载 zipformer 模型 | ~70~220 MB | ❌ fetch | sherpa-onnx 模型库 |
| 目标检测 | `models/yolo26n.onnx`（已有） | 9.4 MB | ✅ 已入 | Ultralytics 导出（见 11.6） |
| TTS（默认音色） | `models/tts/kokoro-int8-multi-lang-v1_1/`（`model.int8.onnx.part1..2` + `voices.bin` + `lexicon-zh.txt` + 3 个 fst + `tokens.txt`） | 162 MB | ✅ 切片入库（`model.int8.onnx` 109 MB 超单文件上限） | sherpa-onnx tts-models release |
| TTS（音色克隆） | `models/tts/sherpa-onnx-zipvoice-distill-int8-zh-en-emilia/`（`decoder.int8.onnx.part1..2` + `encoder.int8.onnx` + `vocos_24khz.onnx` + `lexicon.txt` + `tokens.txt`） | 178 MB | ✅ 切片入库（`decoder.int8.onnx` 119 MB 超上限） | sherpa-onnx tts-models + vocoder-models release |
| TTS（最轻，备选） | `models/tts/vits-piper-zh_CN-xiao_ya-medium-int8/` | 20 MB | ✅ 已入 | sherpa-onnx tts-models release |

**策略（开箱即用：clone 之后不需要联网）**

1. **单文件 ≤ 100 MB 的模型直接入库**；SenseVoice 与两个 TTS 大权重按 80 MB 切成
   `*.part1..N` 入库，拼装产物（`*.onnx`）由 `.gitignore` 排除。
2. **克隆后一条命令还原**：`scripts\fetch_models.ps1` 负责拼装切片（校验大小 + SHA256）
   并补齐缺失项；切片齐全时完全不联网（`-Check` 可只看缺什么）。
3. 下载条目必须记录：URL、sha256、体积。拼装表在 `fetch_models.ps1` 的 `$TtsSlices` / `$SenseVoiceSha256`。
4. **模型文本资产禁止行尾转换**：`.gitattributes` 里 `models/** -text`
   （`lexicon.txt` / `tokens.txt` 被 CRLF 化后 sherpa 解析会失败）。
5. 不入库的附属目录：`models/tts/**/espeak-ng-data/`、`models/tts/**/dict/`、`lexicon-{gb,us}-en.txt`
   —— sherpa-onnx v2 已不用它们（实测不装也能跑，省 ~40 MB）。

### 11.5 运行位置与资源预算

| 模型 | EP | 耗时（估值） | 频率 | 备注 |
|---|---|---|---|---|
| YOLO26n（已有） | CUDA | 5~6 ms | 30 fps | 占用 GPU 队列 |
| YuNet | CPU | 3~6 ms（640）/ 1~2 ms（320） | 30 fps | 可与情绪合并到同一阶段 |
| ferplus | CPU | < 1 ms | **10 fps**（每 3 帧） | 复用上次结果 |
| Silero VAD | CPU | < 0.5 ms / 32 ms | 31.25 次/s | 独立线程 |
| SenseVoice（final） | CPU int8 / CUDA | 0.5~1.5 s / 0.1~0.3 s（10 s 音频） | 每句一次 | 回合图外，音频线程内 |
| LLM | 网络 | 首 token 400~800 ms | 每回合 | — |

**帧图预算**：`face_emotion` 阶段（YuNet + 情绪，CPU）合计 **≤ 8 ms**，
叠加现有 YOLO（GPU，5~6 ms，与 CPU 并行）后，端到端仍应保持 30 fps。

### 11.6 许可矩阵

| 资产 | 许可 | 开源项目可用 | 若将来闭源分发 |
|---|---|---|---|
| YuNet（OpenCV Zoo） | Apache-2.0 | ✅ | ✅ 可用 |
| ONNX Model Zoo 的 ferplus | 多为 MIT ⚠️ 逐文件确认 | ✅ | ✅ 通常可用 |
| HSEmotion 权重 | ⚠️ 需到仓库确认 | 待确认 | 待确认 |
| Silero VAD | MIT | ✅ | ✅ |
| sherpa-onnx（库） | Apache-2.0 | ✅ | ✅ |
| SenseVoice 权重 | ⚠️ 需到仓库确认 | 待确认 | 待确认 |
| Windows SAPI | 系统组件 | ✅ | ✅ |
| Piper zh_CN（xiao_ya 等音色） | 模型卡待复核 ⚠️ | ✅ | 待确认 |
| Kokoro-82M（及 sherpa 转换版） | 公开资料为 Apache-2.0 ⚠️ 入库前复核 | ✅ | 待确认 |
| ZipVoice（distill int8） | 权重许可待复核 ⚠️ | ✅ | 待确认 |
| **yolo26n.onnx（Ultralytics 导出）** | **AGPL-3.0** | ✅（整车随 AGPL） | ❌ 需购买商业许可或换 Apache 模型 |

**当前结论**：项目完全开源的前提下，上述组合**无阻塞**。
唯一需要注意的是 `models/yolo26n.onnx` —— 它让整个项目**事实上**受 AGPL 约束；
若希望保留 MIT/Apache 双许可，需要换用 Apache-2.0 的检测模型（如 YOLOX）。

> ⚠️ 标"需确认"的资产，请在下载前到仓库的 `LICENSE` 与模型卡再核对一次，并把结论回填到本表。

### 11.7 验证顺序

| 步骤 | 做什么 | 通过标准 |
|---|---|---|
| **V1** | 下载 YuNet + ferplus，写独立探针：一张图 → 框 + 8 类概率 | 5 分钟内跑通，单帧 < 10 ms |
| **V2** | 接入 `face_emotion` 阶段，`/api/person_state` 能看到 `emotion.*` | 1080p 稳定 30 fps，阶段 ≤ 8 ms |
| **V3** | 跑 sherpa-onnx 官方 C++ 示例识别一段中文 WAV | 10 s 音频 final < 2 s（CPU int8） |
| **V4** | 实现 `IAsr` 并接入音频轨 | 说一句话 → `speech.last_text` 有值 |

推进顺序：**V1 → V2**（视觉侧，M2 之前可先做）与 **V3 → V4**（音频侧，M1）互不阻塞，可并行。
