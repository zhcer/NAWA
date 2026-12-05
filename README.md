# nawa

Windows + NVIDIA GPU 上的**实时 YOLO 推理框架**，使用 C++17 编写，并按"可移植到嵌入式（Jetson / TensorRT）"的约束设计分层。

---

## 一、整体架构

```
① 图像输入层   io/          FramePool + IFrameSource（Media Foundation；RTSP/GStreamer 待接）
               preprocess/   letterbox 缩放 + 归一化（纯 CPU，不依赖 OpenCV）
② 配置层       config/      单一 schema，默认值 -> 配置文件 -> 环境变量 -> 命令行
③ 调度层       sched/       有界队列线程池，显式背压策略
④ 编排层       pipeline/    阶段 DAG（fan-out / fan-in），就绪队列派发
               model/       IInferBackend（当前 ONNX Runtime，后续 TensorRT）
               postprocess/ YOLOv8/v11 解码 + NMS
⑤ 结果封装层   result/      ResultEnvelope（稳定 JSON schema，带版本号）
⑥ 上报层       report/      IReporter -> HTTP（WinHTTP） / stdout
```

依赖方向严格单向：`common` ← 各层。任何层都不反向依赖上层实现（输入层不认识编排层，编排层不认识具体推理后端）。

### 三条数据流

| 数据流 | 载体 | 说明 |
|---|---|---|
| 图像流 | `FrameHandle`（帧池槽位 + 引用计数） | 零拷贝：只传句柄，最后一个持有者释放时槽位自动归还帧池 |
| 音频流 | `AudioChunk` / `IAudioSource` | **TODO：暂未实现**，仅预留结构与接口，`NAWA_WITH_AUDIO` 编译期关闭，运行期零开销 |
| 结果流 | `PipelineContext` | 每帧创建，各阶段逐步富化；每个阶段只写自己的槽位，并行分支不争用同一字段 |

### 目录结构

```
apps/nawa_demo/     命令行示例：装配六层组件、主循环、退出流程
include/nawa/       分层头文件（common/config/io/preprocess/model/postprocess/sched/pipeline/result/report）
src/                与 include 对应的实现
configs/            配置样例（default.json = GPU + HTTP，stdout.json = CPU + JSONL）
models/             模型与标签文件（不入库）
scripts/            依赖拉取、CUDA DLL 分阶段拷贝、模型导出、mock 服务端、数值校验、一键编译
third_party/        nlohmann/json 单头文件
tests/              无框架单测（letterbox / 解码 / NMS / 帧池 / 线程池）
```

---

## 二、依赖

| 依赖 | 来源 | 说明 |
|---|---|---|
| ONNX Runtime GPU（C++） | NuGet `Microsoft.ML.OnnxRuntime.Gpu.Windows` | 落在 `C:\deps\onnxruntime`（`include/ lib/ bin/`） |
| nlohmann/json | NuGet `nlohmann.json` | 已内置在 `third_party/nlohmann/json.hpp` |
| Media Foundation | Windows SDK | 相机 / 视频文件采集，无第三方依赖 |
| CMake + Ninja | `pip install cmake ninja` | 构建工具 |
| CUDA 13 运行时 DLL | CUDA 13 toolkit / redist / Ollama `cuda_v13` | **仅 GPU**：ORT CUDA 插件需要 |
| CUDA 12 运行时 DLL | CUDA 12 toolkit / pip `nvidia-*-cu12` | **仅 GPU**：cuDNN 9（CUDA 12 构建）需要 |
| cuDNN 9 DLL | CUDA 12 toolkit 的 `bin` | **仅 GPU** |

一条命令拉取依赖：

```powershell
pwsh scripts/fetch_deps.ps1          # ONNX Runtime + nlohmann/json
pwsh scripts/stage_cuda_dlls.ps1     # CUDA 13 + CUDA 12 + cuDNN 9 拷到 exe 同级
```

### GPU 说明（sm_120 / RTX 50 系列）

* ONNX Runtime 1.32 起 CUDA 是**插件形式**：`onnxruntime_providers_cuda.dll` 必须与 exe 同级，并在运行期通过
  `Ort::Env::RegisterExecutionProviderLibrary("CUDA", path)` 注册（见 `src/model/onnx_backend.cpp`）。
* 该插件基于 **CUDA 13** 构建，需要 `cudart64_13`、`cublas64_13`、`cublasLt64_13`、`nvrtc`、`nvJitLink` 与 cuDNN 9。
  而 CUDA 12 toolkit 自带的 cuDNN 9 是 **CUDA 12 构建**，因此还需要 CUDA 12 的 `cublas` / `cudart` 同时存在
  ——`scripts/stage_cuda_dlls.ps1` 会把两套都拷齐。
* 注册插件前后端会**预加载并校验**这些 DLL；缺任何一个只打印告警并回退 CPU，不会在 cuDNN 内部硬崩。
  若日志出现 `onnx: loaded ... (cpu)` 但期望 GPU，重跑 `pwsh scripts/stage_cuda_dlls.ps1 -Dest build`。
* 会话创建后首次推理包含 cuDNN 引擎构建（本机约 1.4 s）。后端在 `init` 阶段用哑输入**预热**，
  所以第一帧真实图像就已经是稳态速度（640x640 nano 级模型约 **6 ms/帧**）。

---

## 三、编译

一条命令（自动定位 MSVC、配置、编译、拷 CUDA DLL、跑测试）：

```powershell
scripts\build.cmd                 # Debug
scripts\build.cmd release         # Release（build-release\）
scripts\build.cmd debug --clean   # 先删 build\ 再全量编
scripts\build.cmd --no-test       # 跳过 ctest
scripts\build.cmd --no-cuda       # 跳过 CUDA DLL 拷贝
```

PowerShell 下等价的开关形式：

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build.ps1 -Release -Clean
```

手工编译（必须用 **x64 Native Tools Command Prompt**，保证 `vcvars64` 与编译在同一进程）：

```powershell
cmake --preset default
cmake --build --preset default
ctest --preset default
```

`NAWA_ORT_ROOT`（默认 `C:/deps/onnxruntime`）指向 ONNX Runtime 的 `include/ lib/ bin/` 布局。
未提供时仍可编译，但推理后端不可用。

### 编译开关

| 开关 | 默认 | 说明 |
|---|---|---|
| `-DNAWA_WITH_ORT=OFF` | ON | 关闭推理后端，只留采集 + 上报骨架 |
| `-DNAWA_WITH_AUDIO=ON` | OFF | 打开音频流编译开关（TODO，暂无实现） |
| `-DNAWA_ORT_ROOT=<path>` | `C:/deps/onnxruntime` | ONNX Runtime 根目录 |

---

## 四、模型

框架期望 **anchor-free** 的 YOLO 导出（`1x(4+nc)xN` 或 end-to-end NMS-free 的 `1xNx6`，解码器按输出形状自动识别）。

```powershell
# 导出一个标准 Ultralytics 模型
uv venv --python 3.12 .venv-export
.venv-export\Scripts\activate
uv pip install ultralytics onnx
python scripts/export_onnx.py --model yolo11n --imgsz 640 --out models/yolo11n.onnx
```

`configs/*.json` 当前指向 `models/best_yolo26.onnx` 及其标签文件 `models/best_yolo26.names`（3 类）。
换模型只需改 `models[].path` / `models[].label_file`；模型与标签均已在 `.gitignore` 中。

---

## 五、运行

```powershell
# GPU + HTTP 上报：先起一个假服务端
python scripts/mock_server.py --port 8080
.\build\nawa_demo.exe --config configs\default.json

# 本地调试：JSON Lines 输出到 stdout、CPU 后端
.\build\nawa_demo.exe --config configs\stdout.json --backend cpu --seconds 10
```

> 由于下文"相对路径解析"机制，`build\nawa_demo.exe` 不带参数也能找到配置与模型。

### 命令行参数

| 参数 | 说明 |
|---|---|
| `--config <file>` | 配置文件（`default.json` = GPU + HTTP，`stdout.json` = CPU + JSONL） |
| `--source <uri\|index>` | 覆盖数据源，如 `0` 或 `D:\video.mp4`（配合配置里 `"type":"file"`） |
| `--backend cpu\|gpu` | 覆盖推理设备 |
| `--report http\|stdout` | 覆盖上报方式 |
| `--seconds N` | 运行 N 秒后自动退出 |
| `--frames N` | 处理 N 帧后自动退出 |

### 环境变量

| 变量 | 作用 |
|---|---|
| `NAWA_ORT_ROOT` | ONNX Runtime 目录（编译 + 运行期插件查找） |
| `NAWA_ORT_VERBOSE=1` | 打开 ORT 详细日志（排查执行提供者 / 插件问题） |
| `NAWA_DUMP_DIR=<dir>` | 首帧落盘 `raw_bgra.bin` / `pre_nchw.bin` / `out.bin`，供数值校验 |
| `NAWA_HTTP_URL` / `NAWA_SOURCE_URI` / `NAWA_LOG_LEVEL` | 覆盖对应配置项 |

---

## 六、预览/推流（preview/）

预览是**旁路层**：只读订阅帧，不参与推理链路，无观看者时零开销。

| 协议 | 出口 | 状态 |
|---|---|---|
| MJPEG over HTTP | `http://<ip>:8081/`（内嵌页面）、`/stream`、`/snapshot.jpg` | ✅ 已实现并验证 |
| RTP / H.264 | `udp://<ip>:5004` + SDP 文件（VLC / ffplay / GB28181 生态） | ✅ 已实现并验证 |
| WebRTC | 需引入 libdatachannel + TLS 后端 | ⏸ 暂缓（依赖见下方说明） |

```json
"preview": {
  "enabled": true,
  "width": 1280, "height": 720,
  "fps": 20,
  "overlay": true,
  "jpeg_quality": 70,
  "http_port": 8081,
  "rtp_enabled": true,
  "rtp_host": "127.0.0.1",
  "rtp_port": 5004,
  "rtp_sdp_file": "C:\\deps\\stream.sdp",
  "rtp_bitrate_kbps": 2500,
  "rtp_gop_frames": 20
}
```

流水线加一个 `preview` 阶段即可把「原始帧 + 本帧检测结果」送去预览：

```json
{ "id": "pv", "type": "preview", "inputs": ["det"] }
```

线程模型：

```
采集线程 → 编排层（推理/上报）
        └→ PreviewHub.publish()        有订阅者才缩放+叠加+拷贝，否则立即返回
                 ├→ MjpegSink 编码线程 → HTTP 客户端（每连接独立）
                 └→ RtpSink  编码线程 → MF H.264 → RTP 打包 → UDP
```

验证命令：

```powershell
start http://127.0.0.1:8081/                                   # MJPEG 页面
curl.exe -o snapshot.jpg http://127.0.0.1:8081/snapshot.jpg     # 单帧（含检测框）
python scripts\rtp_probe.py --port 5004 --seconds 10 --out C:\deps\stream.h264
```

实测：720p 单帧 JPEG 约 80 KB；RTP 约 0.8 Mbps，含 SPS/PPS/IDR，NAL 结构经探针校验通过。

### WebRTC（暂缓）

浏览器低延迟预览需要完整协议栈（ICE/DTLS/SRTP + 信令）。C++ 侧现实方案是 libdatachannel，
但它依赖 OpenSSL/mbedTLS 且首次构建耗时较长。接入时计划：

1. `MfH264Encoder` 输出的 H.264 直接喂给 libdatachannel 的 video track（复用现有编码）
2. 复用 HTTP 服务提供 `POST /webrtc/offer` 信令与 `webrtc.html` 演示页
3. CMake 增加 `NAWA_WITH_WEBRTC` 开关，不引入时 MJPEG/RTP 不受影响

---

## 七、工程要点（踩过的坑）

* **相对路径会被自动解析，不绑死 CWD。** 配置路径与模型 / 标签路径按
  「原样 → exe 目录 → exe 上一级（仓库根）」依次查找，命中后打印
  `config resolved: ...` / `model resolved: ...`。所以在 `build\` 里直接运行也能工作。
* **关闭顺序有讲究。** 必须**先停调度线程池，再关 Media Foundation 采集源**（见 `main.cpp`）。
  若先拆 MF 再 join 工作线程，线程会卡在退出路径。
* **示例程序用 `ExitProcess` 收尾。** 各组件显式释放后跳过 CRT `atexit`：
  第三方运行时的静态析构在部分环境下会死锁。库代码不受影响，嵌入方可自行控制进程生命周期。
* **任务句柄必须是循环内局部变量。** `ThreadPool::workerLoop` 每轮重新声明 `fnTask`；
  若挂在 worker 上，最后一个任务会一直持有 `PipelineContext`（进而持有帧），导致帧池枯竭、只跑满 N 帧就停。
* **阶段实例会被多帧并发调用。** 同一 `IStage` 在多个 worker 上并行执行，内部状态必须加锁
  （`YoloDetectStage` 已用 `m_muStage` 串行化）。
* **背压是显式的。** `scheduler.drop_policy` 在"阻塞生产者"与"丢弃"之间二选一；
  示例程序在在途帧超过上限时丢弃新帧并计数。
* **诊断手段。** `NAWA_ORT_VERBOSE=1` 看 ORT 日志；`logging.level=debug` 看帧池饱和提示；
  每秒打印 `capture/submit/done/inflight/drop/queue/fps` 统计。

---

## 八、与 Python 参考实现做数值校验

`scripts/verify_parity.py` 会用落盘的原始帧重新做 letterbox 并重跑 ONNX 模型，从而校验前处理与推理：

```powershell
New-Item -ItemType Directory -Force C:\deps\parity | Out-Null
$env:NAWA_DUMP_DIR = 'C:\deps\parity'
.\build\nawa_demo.exe --config configs\stdout.json --backend cpu --frames 2
Remove-Item Env:NAWA_DUMP_DIR
python scripts\verify_parity.py --dir C:\deps\parity
```

本机实测（1920x1080 BGRA 相机，640x640 输入）：

| 校验项 | 结果 |
|---|---|
| letterbox 张量 vs 参考实现 | 最大绝对误差 `0.000000`（逐位一致） |
| top-20 置信度分数 | 最大绝对误差 `0.000000` |
| 超过 `conf` 阈值的检测数 | 一致 |

置信度**阈值以下**的候选行在不同 ORT 版本间可能不同：end-to-end 导出内嵌了 NMS/TopK，
其 tie-break 由实现定义。这些行永远过不了阈值过滤，因此不影响行为。

性能参考（RTX 5070 Ti，CUDA 13 插件）：预处理 16 ms、推理 6 ms、单帧合计约 23 ms（1080p）；
受相机采集限制，整条流水线约 20 FPS。

---

## 九、扩展方式

* **新增推理后端**（如 TensorRT）：实现 `IInferBackend`，在 `createStage()` 的后端映射里注册；
  `src/model/onnx_backend.cpp` 是参考实现。
* **多模型协作**：在配置里加 `inputs: ["det"]` 的阶段即可形成 fan-out；分支在多个 worker 上并行，
  在 `fuse` 阶段汇合。
* **新增上报通道**：实现 `IHttpClient`（换传输）或 `IReporter`（换语义）。
* **启用音频**：实现 `IAudioSource`（`src/io/`），打开 `NAWA_WITH_AUDIO`；
  上下文槽位与 JSON 里的 `audio_events` 字段已就绪。
