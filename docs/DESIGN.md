# nawa 设计文档

> Windows 平台实时 YOLO 推理框架（C++17），面向未来嵌入式（Jetson / TensorRT）移植。
> 本文档描述**软件框架、数据流、控制流、关键线程**以及由此推导出的硬性约束。

| 项目 | 内容 |
|---|---|
| 版本 | 0.1.0 |
| 更新日期 | 2026-12-06 |
| 运行平台 | Windows 10/11 + NVIDIA GPU（本机 RTX 5070 Ti / sm_120） |
| 语言与标准 | C++17，MSVC 19.5x，`/utf-8 /W3 /EHsc` |
| 主要依赖 | ONNX Runtime 1.32（CUDA 插件）/ Media Foundation / WinHTTP / WIC / cpp-httplib / nlohmann-json |

---

## 1. 目标与设计原则

**目标**：相机进、结果出。一条可配置、可观测、可远程调试的实时多阶段推理流水线，并能平滑替换推理后端（ORT → TensorRT）。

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
                       ┌──────────────────────────────────────────────┐
                       │              应用层 apps/nawa_demo            │
                       │        装配组件 · 主循环 · 切源 · 退出         │
                       └───────────────┬──────────────────────────────┘
                                       │
   ┌───────────────────────────────────┼───────────────────────────────────────┐
   │                                   ▼                                       │
   │  ┌──────────────┐   ┌──────────────────────┐   ┌──────────────────────┐   │
   │  │ ② 配置层      │   │ ④ 编排层              │   │ ⑥ 上报层              │   │
   │  │ config/      │   │ pipeline/            │   │ report/              │   │
   │  │ 单一 schema  │   │ 阶段 DAG 构建与派发    │   │ IReporter            │   │
   │  └──────┬───────┘   │ model/  后端口        │   │ HTTP / stdout        │   │
   │         │           │ postprocess/ 解码+NMS │   └──────────┬───────────┘   │
   │         │           └───────┬──────────────┘              │               │
   │         │                   │                             │               │
   │  ┌──────▼───────┐   ┌───────▼──────────────┐   ┌──────────▼───────────┐   │
   │  │ ① 图像输入层  │   │ ③ 调度层              │   │ ⑤ 结果封装层          │   │
   │  │ io/ 帧池+采集 │   │ sched/ 线程池         │   │ result/ Envelope     │   │
   │  │ preprocess/   │   │ 有界队列+背压         │   │ 稳定 JSON schema     │   │
   │  │ letterbox     │   └──────────────────────┘   └──────────────────────┘   │
   │  └──────────────┘                                                          │
   │                                                                            │
   │  旁路 A：preview/   MJPEG / RTP-H.264 推流（无订阅者零开销）                  │
   │  旁路 B：control/   调试台 HTTP API（统计 / 切源 / 参数热改 / 日志）           │
   └────────────────────────────────────────────────────────────────────────────┘
```

### 2.2 分层职责与边界

| 层 | 目录 | 职责 | 明确不负责 |
|---|---|---|---|
| ① 图像输入层 | `io/`、`preprocess/` | 设备/文件采集、原生 NV12 协商与 YUV→BGRA 转换、帧池槽位管理、letterbox 预处理 | 不认识推理与上报 |
| ② 配置层 | `config/` | 单一 `AppConfig` schema；默认值→文件→环境变量→命令行；校验与快照序列化 | 不改运行期状态 |
| ③ 调度层 | `sched/` | 有界任务队列 + 固定工作线程池；显式背压（`block` / `drop_oldest`）；统计 | 不认识阶段语义 |
| ④ 编排层 | `pipeline/`、`model/`、`postprocess/` | 阶段 DAG 构建（含环检测）、就绪派发、fan-out/fan-in、阶段实现 | 不直接操作线程或 IO |
| ⑤ 结果封装层 | `result/` | `PipelineContext` → `ResultEnvelope`（带 schema 版本） | 不发送 |
| ⑥ 上报层 | `report/` | `IReporter`：HTTP 批量异步 / stdout JSONL；重试、退避、兜底 | 不组装报文 |
| 旁路 A | `preview/` | 快照发布中枢、MJPEG、RTP/H.264、SDP | 不阻塞主流水线 |
| 旁路 B | `control/` | 统计聚合、热改校验、切源命令、日志面板与文件管理、页面 | 不改 `AppConfig` 本体 |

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
  pipeline/  runtime / stage / stages
  result/    envelope
  report/    reporter / http_reporter / stdout_reporter / http_client / winhttp_client
  preview/   preview_hub / jpeg_encoder / mjpeg_sink / h264_encoder / rtp_sink / text_draw（5x7 点阵字体）
  control/   runtime_stats / runtime_tunables / command_queue / control_api / console_html
tests/       test_core / test_thread_pool / test_control（无框架最小单测）
scripts/     build.cmd|ps1 / fetch_deps / stage_cuda_dlls / export_onnx / mock_server / rtp_probe / verify_parity
configs/     default.json（全功能 + COCO 80 类）/ stdout.json（CPU + JSONL）/ lan_preview.json（局域网预览）
models/      yolo26n.onnx（COCO 80，默认，官方 YOLO26 导出）/ best_yolo26.onnx（3 类，自训练）+ 对应 .names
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
| `m_vecAudio` | 预留（TODO） | 音频数据流 |
| `m_vecTrace` | 各阶段 | `{stage, ms, startNs}` 阶段耗时 |
| `m_enStatus` / `m_sError` | 任意阶段失败时 | 错误传播 |

上报层把上下文压平为 `ResultEnvelope`（`schema: nawa.result/1`），字段固定、带版本号，供外部模块对接。

### 3.3 音频数据流（暂缓）

结构已预留（`AudioChunk`、`AudioEvent`），`NAWA_WITH_AUDIO` 默认关闭，运行期零开销。规划：独立音频采集线程 → 音频阶段 → 写入 `ctx.m_vecAudioEvents`，与图像流在编排层 fan-in 后一起上报。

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
 ├─ parseArgs：--config 可选（缺省自动找 configs/default.json）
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
   GET/POST /api/source       → CommandQueue.pushSource（只入队）
   GET /api/logs?since&max    → 日志环形缓冲增量
   GET /api/logfiles|logfile  → logs/ 目录列举、尾部预览、下载
   DELETE /api/logfile        → 删除历史日志（当前文件拒绝）
```

**热改双通道**：

| 类型 | 通道 | 生效时机 |
|---|---|---|
| 检测阈值 / 预览编码参数 / 日志级别 | `RuntimeTunables` 的原子量，消费方逐帧现读 | 下一帧 / 下一发布周期 |
| 输入源切换 | `CommandQueue` 入队，主循环线程执行 | 主循环下一轮 |
| 会话属性（分辨率、RTP、线程池、拓扑…） | 直接返回 `requires_restart` | 重启进程 |

**两段式提交**：先全量校验（含范围与未知字段），任一字段非法则整包拒绝，绝不出现「一半生效」。

### 4.5 切源控制流（唯一的跨线程命令）

```
HTTP 线程: POST /api/source → CommandQueue.pushSource(seq)
主循环:   takeSource(cmd)
            ├─ 目标配置与当前一致 → 直接回 ok（不做任何动作）
            ├─ 同设备但只改尺寸 → 拒绝并保持原流（驱动缺陷，见第 7 章）
            └─ 否则：
                 stats.state = opening
                 runtime->waitIdle()   // 在途帧全部落地
                 reporter->flush()
                 source->close()       // 旧帧池释放；在途 Frame 仍持 shared_ptr<Buffer>，安全
                 source->open(新配置)
                    ├─ 失败 → 回滚 open(旧配置)；回滚也失败 → 标记 error 并进入收尾
                    └─ 成功 → 更新 activeSource / 重置统计基准
```

### 4.6 退出流程（顺序是硬约束）

```
g_bStop（Ctrl+C / --seconds N / --frames N）
  → runtime->waitIdle()          在途帧处理完
  → reporter->flush()            收尾上报（此期间不重试，上限 2 s）
  → pool->shutdown()             ★ 必须先于关闭 MF：否则 worker 卡在退出路径
  → rtp->stop() → mjpeg->stop() → hub->stop()    旁路线程先停，再释放 hub
  → source->close()
  → 释放 runtime / pool / sinks / hub / reporter / source
  → backends.clear()             ★ 释放 Ort::Env / Session，必须早于 COM 反初始化
  → closeLogFile()
  → CoUninitialize()
  → ExitProcess()                ★ 跳过 CRT atexit：第三方运行时退出处理会死锁
```

---

## 5. 关键线程说明

| # | 线程 | 创建者 | 数量 | 主要工作 | 阻塞点 | 关闭方式 |
|---|---|---|---|---|---|---|
| 1 | 主线程（采集循环） | 进程 | 1 | 读相机、背压、提交上下文、执行切源命令、1 Hz 打点 | `IMFSourceReader::ReadSample` | `g_bStop` 后走退出流程 |
| 2 | 工作线程（调度层） | `ThreadPool` 构造 | `scheduler.cpu_threads`（默认 4） | 执行阶段：预处理 → 推理 → 后处理 / 预览发布 / 上报入队 | 队列条件变量；推理后端串行段 | `ThreadPool::shutdown()` join |
| 3 | 上报发送线程 | `HttpReporter` 构造 | 1 | 聚合批次、WinHTTP POST、重试退避、兜底落盘 | 队列条件变量；网络超时 | 析构：`m_bStop` + `join` |
| 4 | HTTP 服务线程池 | `MjpegSink::start`（httplib） | 由 httplib 决定 | 处理 `/`、`/api/*`、`/stream`、`/snapshot.jpg` | socket 读写 | `Server::stop()` |
| 5 | MJPEG 编码线程 | `MjpegSink::start` | 1 | 取最新快照 → WIC JPEG → 供各连接推送 | 快照条件变量（200 ms 超时轮询） | `stop()`：置位 + notify + join |
| 6 | RTP 编码/发送线程 | `RtpSink::start` | 1 | 取快照 → NV12 → MF H.264（事件驱动）→ RTP 打包发送 | 快照条件变量；MFT 事件 | `stop()`：置位 + join + 释放 MFT |
| 7 | 相机/设备回调线程 | Media Foundation 内部 | 由驱动决定 | 填充相机缓冲 | — | 随 `source->close()` 释放 |

**跨线程共享与同步**

| 共享对象 | 保护方式 | 说明 |
|---|---|---|
| `FramePool` 空闲表 | `std::mutex` | 采集线程 acquire，worker 释放归还 |
| `ThreadPool` 队列 | `mutex` + 2 个 `condition_variable` | 满时 `block` 或直接拒绝 |
| `PreviewHub` 最新快照 | `mutex` + `condition_variable` | 单槽覆盖式信箱，`seq` 单调递增；消费者「只要新帧」 |
| `MjpegSink` 最新 JPEG | `mutex` + `condition_variable` + `seq` | 编码线程产、连接线程消 |
| `RuntimeStats` | `mutex` | 数据流线程写、HTTP 线程读 |
| `RuntimeTunables::StageTune` | `std::atomic` | HTTP 写、阶段每帧读 |
| `CommandQueue` | `mutex` | HTTP 入队、主循环出队，`reportResult` 只认最新序号 |
| 日志环形缓冲 / 文件 | `mutex` | 所有线程写，`seq` 支持增量拉取 |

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

---

## 8. 扩展点

| 方向 | 接入方式 |
|---|---|
| 换推理后端（TensorRT / OpenVINO） | 实现 `IInferBackend` 并在 `createOnnxRuntimeBackend` 同级添加工厂；阶段与流水线不改 |
| 多模型协作 | 在 `pipeline.stages[]` 里声明多个 `yolo_detect` 阶段并连边，fan-out/fan-in 由 DAG 表达 |
| 音频数据流 | 补 `IAudioSource` + 音频阶段，写入 `ctx.m_vecAudioEvents`；`NAWA_WITH_AUDIO` 打开 |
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
