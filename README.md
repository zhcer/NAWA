# NAWA · 本地数字伙伴

**我们为什么创造她**　[NAWA 数字生命蓝图](docs/nawa-life.md) 记录了项目的初衷、长期方向和第一个成长实验。做新的产品取舍时，请先读这份蓝图。

娜娃是一个以陪伴为目标的数字伙伴项目。我们希望她能在一次次相处中认识身边的人，记住真实经历，也懂得何时保持安静。当前版本使用 C++17，在 Windows 上运行。

娜娃通过摄像头和麦克风感知环境，结合对话与本地记忆决定是否回应。保留语音表达、音色管理与调试能力，不再接管电脑或代办任务。视听处理在本机完成，配置云端 LLM 时，对话文本、授权记忆及请求的感知摘要可能随请求发出。

**核心能力**

| 维度 | 做什么 | 实现 |
|---|---|---|
| 看 | 检测人物与物体、识别表情 / 8 类情绪 / 头姿 / 视线，量化成 `person.*` `emotion.*` 状态 | 帧图 `det`（YOLO26n，CUDA）+ `face_emotion`（YuNet + ferplus） |
| 听 | 本地采集、断句、按配置检测唤醒和声纹，必要时转写与复核 | WASAPI、Silero VAD、KWS、Paraformer 与 SenseVoice |
| 想 | 根据当前状态、对话历史和授权记忆决定回应、追问、观察或保持安静 | `dialog/` 与 OpenAI 兼容模型接口 |
| 说 | 流式合成并播放，逐句淡入淡出、可被插话打断；默认音色随仓库提供 | sherpa-onnx ZipVoice 零样本克隆 + WASAPI |
| 记 | SQLite 长期记忆：显式保存 / 自动候选，可在调试台增删改与备份 | `memory/`（`data/memory/nawa.db`） |
| 音色 | 使用默认参考音或管理个人音色档案 | ZipVoice、音色选择与录制 |
| 调 | 网页调试台：实时画面、节点指标、对话原文、提示词 A/B、参数热改、长期记忆管理 | `preview/` + `control/`（默认 `http://127.0.0.1:8081/`） |

> [工程设计](docs/DESIGN.md) · [唤醒与按需感知](docs/wake-runtime.md) · [音频处理](docs/audio-processing.md)
> 本页说明安装、运行和调试。当前能力与未来实验的边界见工程设计。

---

## 快速开始（新环境从零跑起来）

面向**一台干净的 Windows 11 x64 + NVIDIA 显卡机器**（没显卡也能跑，只是 `device` 退回 CPU）。按下面 1~6 步顺序执行即可从源码跑到能对话、能在浏览器看实时画面。

### 0. 准备工具链

| 需要 | 怎么装 | 备注 |
|---|---|---|
| MSVC（Visual Studio 2022/2026 或 Build Tools） | VS Installer 勾「使用 C++ 的桌面开发」 | `build.cmd` 用 `vswhere` 自动定位 `vcvars64.bat`，不用手开命令行 |
| CMake + Ninja | `pip install cmake ninja` | 两者都要在 PATH 上 |
| Git、PowerShell 5.1+ | 系统自带 | 脚本都是 `.ps1` / `.cmd` |
| NVIDIA 驱动 + CUDA 12 / CUDA 13 运行库 + cuDNN 9 | **仅 GPU 需要** | 本机已装的会被 `stage_cuda_dlls.ps1` 拷到 exe 同级；缺了就自动回退 CPU |
| Python + `ultralytics`/`onnx` | **仅自己重导 YOLO 模型时需要** | 平时不用装（随仓库已有 `models/yolo26n.onnx`） |

### 1. 克隆仓库

```powershell
git clone https://gitee.com/zhahengchen/nawa.git
cd nawa
```

仓库提供基础模型和默认参考音。超过 100 MB 的权重按 80 MB 切片保存，可离线拼装。严格声学唤醒和中文主识别模型需另外安装，见下文。

### 2. 拉依赖 + 拼模型

```powershell
pwsh scripts\fetch_deps.ps1            # ONNX Runtime GPU（NuGet）→ C:\deps\onnxruntime，另补 third_party\nlohmann\json.hpp
.\scripts\fetch_models.ps1             # 拼装模型切片并校验 size+sha256；顺带装 sherpa-onnx 静态库到 C:\deps
.\scripts\fetch_models.ps1 -Check      # 只检查，缺哪个文件一目了然
```

- 模型拼装是**纯离线**的（切片就在仓库里）；拼完自动删掉切片并置 `skip-worktree`，故 `git status` 不会报删除。
- `sherpa-onnx` 静态库（ASR / TTS 用，Release + Debug 两套）与 `c-api.h` 首次需要联网从 GitHub 拉；只要视觉链路时加 `-SkipSherpa`（或编译时 `-DNAWA_WITH_AUDIO=OFF`）。
- 没有 `pwsh`（PowerShell 7）时用 `powershell -ExecutionPolicy Bypass -File scripts\fetch_deps.ps1` 等价执行。

### 3. 编译 + 自测

```powershell
scripts\build.cmd                 # Debug：配置 → 编译 → 拷 CUDA DLL → 跑 ctest
scripts\build.cmd release         # Release（输出在 build-release\）
scripts\build.cmd debug --clean   # 改过公共头文件后全量重编
```

日志末尾出现 `[build] OK -> build\nawa.exe`、`100% tests passed` 即成功。
（`build.cmd` 已含 CUDA DLL 拷贝；单独执行用 `pwsh scripts\stage_cuda_dlls.ps1 -Dest build`。）

#### 摄像头激活时报 0x80070005

先检查 Windows 相机权限。若桌面应用访问已开启，运行 `icacls .\build\nawa.exe` 检查程序是否继承了低完整性标记（Low Mandatory Level）。清理后重建的文件可能从项目目录继承该标记。在 VS 开发者 PowerShell 中，从仓库根目录使用独立构建目录进行对照。以下命令不修改系统权限。

```powershell
cmake --preset user-local
cmake --build --preset user-local
ctest --preset user-local
pwsh scripts/stage_cuda_dlls.ps1 -Dest "$env:LOCALAPPDATA\NAWA\build"
& "$env:LOCALAPPDATA\NAWA\build\nawa.exe" --config configs/template.json --frames 60
```

日常运行从仓库根目录执行 `& "$env:LOCALAPPDATA\NAWA\build\nawa.exe"`，沿用仓库中的配置、模型和记忆。后续编译继续使用 `user-local` 预设。使用 WebRTC APM 时，首次配置需同时传入 `-DNAWA_WITH_WEBRTC_APM=ON` 和 `-DNAWA_WEBRTC_APM_ROOT=<安装目录>`。

### 4. 写一份本地配置

```powershell
if (-not (Test-Path -LiteralPath configs\local.json)) {
    Copy-Item -LiteralPath configs\template.json -Destination configs\local.json
}
```

打开 `configs\local.json`，至少填 `interaction.llm.api_key`（或设环境变量 `$env:NAWA_LLM_API_KEY="sk-..."`，密钥不入库）：

- 默认 `llm.base_url = https://api.deepseek.com`、`model = deepseek-chat`；换别的 OpenAI 兼容服务改这两项，需要代理填 `llm.proxy`（如 `http://127.0.0.1:7897`）。
- **不填 key 也能跑**：交互层自动关闭，只跑视觉链路（YOLO 检测 + 人脸/情绪 + 预览 + 上报），进程照常启动。
- 摄像头默认使用 `source.index = 0`。若使用视频文件，设置 `source.type = "file"` 和 `source.uri`。`--source` 只覆盖 URI，不会切换类型。
- `configs\nawa.json` 只有一行 `{"config": "local.json"}`，是入口指针：不带参数启动时按它加载。

### 5. 跑起来

```powershell
.\build\nawa.exe            # 自动读 configs\nawa.json → configs\local.json
start http://127.0.0.1:8081/     # 网页调试台：实时画面 / 指标 / 切源 / 参数热改
```

默认参考音在 `configs/voice_default/`，无需先录音。模板采用评分唤醒。需要声学唤醒和中文主模型时，在项目根目录运行 `.\scripts\fetch_wake_models.ps1 -Asr`，再把本机配置的 `interaction.asr.strict_wake` 设为 `true` 并重启。单独喊“娜娃”与连说“娜娃，你能看见我吗？”可分别测试唤醒和转写。

### 6. 分步自检（出问题先跑这几条）

```powershell
.\build\nawa.exe --frames 20                      # 只跑 20 帧就退出，验证采集+推理+上报
.\build\nawa.exe --asr "<16k.wav>"                # 本地断句与识别，跳过唤醒
.\build\nawa.exe --wake-test "<16k.wav>"          # 安装 KWS 后模拟唤醒与连续会话
.\build\nawa.exe --tts "你好，我是娜娃。"           # 离线 TTS 出声
.\build\nawa.exe --tts "你好" --tts-out out\x.wav  # 只出 wav 不播放
.\build\nawa.exe --say "你好 娜娃"                 # 单轮对话（不启动采集）
```

常见症状对照：`onnx: loaded ... (cpu)` 但期望 GPU → 重跑 `pwsh scripts\stage_cuda_dlls.ps1 -Dest build`；
`models\... not found` → `.\scripts\fetch_models.ps1 -Check`；`no frame from source` → 相机被别的程序占用，先关掉。

---

## 自定义对话提示词

编辑 configs/dialog_prompt.json 后重启程序。可调整人设、通用对话规则、JSON 回复协议、记忆操作说明和工具说明。字段支持字符串或逐行的字符串数组。

可在 interaction.dialog.prompt_file 指定另一个 JSON 文件，相对路径以当前配置文件所在目录为准。当前配置中已有的非空字段优先。修改协议时应保留 C++ 解析依赖的字段和取值。实际提示词可在「对话调试」页面查看。

## 本地长期记忆

首次启用对话时，娜娃会在项目目录创建 `data/memory/nawa.db`。数据库及默认备份目录由 Git 忽略。程序重启后会继续读取同一份数据库。

- “记住我叫小陈”“以后叫我小林”“我叫什么名字”“忘掉称呼”由对话模型识别。模型使用已提供的记忆直接回答，在 JSON 的 `memory_op` 中提出写入或删除，娜娃校验后在本机执行。
- 开启自动学习时，模型也可以从本轮明确自述中提出记忆候选。与已有值冲突时保留候选，可在界面确认。长期记忆库保存提取后的条目。
- 通过 `http://127.0.0.1:<调试端口>/` 打开「长期记忆」，可以搜索、修改、删除、备份和恢复。备份保存在数据库旁的 `backups` 目录。清空当前库会保留已有备份。
- `interaction.memory.cloud_context` 默认开启，新记忆默认勾选“允许提供给对话模型”。已授权记忆会按更新时间和固定预算进入提示词，由模型判断是否相关。也可在配置中关闭 `memory.auto_learn` 或整个 `memory.enabled`。
- 启用长期记忆时，涉及对话原文的调试数据、节点详情和日志读取限制为本机地址。项目目录内的数据库与备份使用普通 SQLite 文件。

## 一、整体架构

```
① 图像输入层   io/          FramePool + IFrameSource（Media Foundation；RTSP/GStreamer 待接）
               preprocess/   letterbox 缩放 + 归一化（纯 CPU，不依赖 OpenCV）
② 配置层       config/      单一 schema，默认值 -> 配置文件 -> 环境变量 -> 命令行
③ 调度层       sched/       有界队列线程池，显式背压策略
④ 编排层       pipeline/    帧图：阶段 DAG（fan-out / fan-in），就绪队列派发
               model/       IInferBackend（当前 ONNX Runtime，后续 TensorRT）
               postprocess/ YOLOv8/v11 解码 + NMS
⑤ 结果封装层   result/      ResultEnvelope（稳定 JSON schema，带版本号）
               state/       PersonStateStore：人物状态唯一写者与快照
⑥ 上报层       report/      IReporter -> HTTP（WinHTTP） / stdout

⑦ 交互面       通过事件与状态快照连接感知、对话和表达
   audio/                   麦克风采集、回声处理、VAD、KWS、ASR
   dialog/                  提示词装配、决策校验、按需观察、语音表达和音色管理
   memory/                  SQLite 长期记忆（召回 + 显式写入 + 自动学习）
   vision/                  人脸 / 表情 / 情绪分析（帧图 `face_emotion` 阶段）

① 旁路：预览层 preview/    MJPEG / RTP，无订阅者零开销
② 旁路：控制面 control/    调试台 HTTP API（统计 / 切源 / 参数热改 / 对话与记忆），与数据流解耦
```

依赖方向严格单向：`common` ← 各层。任何层都不反向依赖上层实现（输入层不认识编排层，编排层不认识具体推理后端）；
交互面只经编排层的中枢消息与状态交互，不直接互相调用。

### 四条数据流

| 数据流 | 载体 | 说明 |
|---|---|---|
| 图像流 | `FrameHandle`（帧池槽位 + 引用计数） | 零拷贝：只传句柄，最后一个持有者释放时槽位自动归还帧池 |
| 音频流 | `IAudioCapture` / `ISpeechRecognizer` / `IAudioTrack` | WASAPI 采集 + Silero VAD 断句 + 可选声学唤醒 + 本地 ASR，`NAWA_WITH_AUDIO` 默认开启 |
| 结果流 | `PipelineContext` | 每帧创建，各阶段逐步富化；每个阶段只写自己的槽位，并行分支不争用同一字段 |
| 状态流 | `PersonStateStore` + `STATE_UPDATE` 消息 | 视觉/音频各自量化后投递给中枢，由中枢合并落库，再渲染进 LLM 提示词 |

### 目录结构

```
main.cpp            诊断分派、感知和对话装配、采集循环与有序退出
include/nawa/       分层头文件（common/config/io/preprocess/model/postprocess/sched/pipeline/result/
                    report/preview/control/state/audio/dialog/memory/vision）
src/                与 include 对应的实现
configs/            template.json = 唯一模板（全部默认值，api_key 留空）
                    nawa.json = 入口指针（写用哪份 profile）｜ local.json = 本地 profile（不入库）
                    dialog_prompt.json = 人设 / 对话规则 / 输出契约 ｜ voice_default/ = 随仓库的默认参考音
models/             模型与标签文件（小模型直接入库；超 100MB 的按 80MB 切片入库，克隆后拼装）
scripts/            依赖拉取、CUDA DLL 分阶段拷贝、模型导出、mock 服务端、数值校验、意图评测、一键编译
third_party/        nlohmann/json 单头文件
tests/              无框架单测（letterbox / 解码 / NMS / 帧池 / 线程池 / 控制面 / 状态 / 对话与记忆）
docs/               DESIGN.md：框架 / 数据流 / 控制流 / 关键线程说明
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
| `-DNAWA_WITH_AUDIO=OFF` | ON | 关闭音频链路（WASAPI + VAD + ASR），不需要语音输入时更轻 |
| `-DNAWA_ORT_ROOT=<path>` | `C:/deps/onnxruntime` | ONNX Runtime 根目录 |

---

## 四、模型

框架期望 **anchor-free** 的 YOLO 导出（`1x(4+nc)xN` 或 end-to-end NMS-free 的 `1xNx6`，解码器按输出形状自动识别）。

### 模型：小模型随仓库、超大模型走脚本

仓库里**直接包含以下模型**（合计约 454 MB，克隆 + 拼装后即可跑视觉、ASR 与 TTS 全链路）：

| 文件 | 类别 | 来源 / 许可 |
|---|---|---|
| `models/yolo26n.onnx` | COCO 80 目标检测 | Ultralytics **YOLO26**（**AGPL-3.0**），本地导出 |
| `models/face_detection_yunet_2023mar.onnx` | 人脸检测 | OpenCV Zoo，Apache-2.0 |
| `models/emotion-ferplus-8.onnx` | 8 类情绪 | ONNX Model Zoo，MIT |
| `models/silero_vad.onnx` | 语音端点检测 | Silero VAD，MIT |
| `models/sensevoice.tokens.txt` | ASR 词表 | sherpa-onnx / SenseVoice-Small，Apache-2.0 |
| `models/sensevoice.int8.onnx.part1..3` | ASR 权重（228MB，切片入库） | sherpa-onnx / SenseVoice-Small，Apache-2.0 |
| `models/tts/sherpa-onnx-zipvoice-distill-int8-zh-en-emilia/`（`decoder.int8.onnx.part1..2` + `encoder.int8.onnx` + `vocos_24khz.onnx`） | 音色克隆（零样本）；默认参考音在 `configs/voice_default/` | sherpa-onnx tts-models + vocoder-models |
| `models/coco80.names` | COCO 80 类别名 | — |

**超过 100MB 的权重（`sensevoice.int8.onnx` 228MB、`zipvoice decoder.int8.onnx` 119MB）
按 80MB 切片入库**：Gitee 单文件上限 100MB
（实测 228MB 压缩后 157.7MB 被拒），且 Git LFS 仅对付费/企业版仓库开放。

不入库的附属文件：`models/tts/**/espeak-ng-data/`、`models/tts/**/dict/`、`lexicon-{gb,us}-en.txt`
（sherpa-onnx v2 已不使用，实测不装也能跑）；`.gitattributes` 里 `models/** -text`
防止 Windows 的 `core.autocrlf` 把 `lexicon.txt` / `tokens.txt` 改写成 CRLF 导致解析失败。

克隆后**不需要联网**，跑一次脚本即可在本地拼装并校验：

```powershell
.\scripts\fetch_models.ps1          # 拼装切片 + 补齐其它缺失项（幂等）
.\scripts\fetch_models.ps1 -Check   # 只检查，列出缺哪个文件
```

拼装后会校验 `size` 与 `sha256`（SenseVoice `239233841 / C71F0CE0…CD51`、
ZipVoice decoder `124657100 / 3CC2E08A…251`），不一致直接报错删除产物。
**拼装成功后默认自动删除切片**（避免重复占用磁盘），并对这些入库路径设置 `skip-worktree`，
所以 `git status` 不会显示"删除"；想保留切片用 `-KeepParts`。恢复切片：

```powershell
git update-index --no-skip-worktree models/sensevoice.int8.onnx.part1 models/tts/sherpa-onnx-zipvoice-distill-int8-zh-en-emilia/decoder.int8.onnx.part1 ; git checkout -- models/
```

（`-SkipTts` 跳过的只是 TTS 的**拼装/下载**：切片本身已随仓库提供。）

切片缺失时才回退到从 sherpa-onnx 官方发布包下载。

**脚本永远先看本地**：每一项都先判断目标文件是否存在（大小达标），存在就 `[skip]`，
只有缺失才联网；SenseVoice 优先用本地切片拼装（完全不联网），切片也没有才下载。

脚本也会把整个 `models\` 还原成上表布局（`-ModelsDir <dir>` 可还原到别处做验证）。
常用开关：`-Force` 重下/重导出、`-SkipAsr`、`-SkipSherpa`、`-SkipYolo`、`-KeepParts`。

导出 YOLO 需要 `ultralytics` + `onnx`（依赖 torch，约 2~3GB）；脚本会在**仓库外**自动建 `C:\deps\nawa-export-venv` 安装，不污染工作区，`.pt` 权重也只落在 `C:\deps`。
`sherpa-onnx` 的静态库同样由该脚本下载到 `C:\deps\sherpa-onnx`（Release）与 `C:\deps\sherpa-onnx-debug`（Debug）。



```powershell
# 首次使用：先拉模型（幂等），零参数启动即为 COCO 模型
.\scripts\fetch_models.ps1
.\build\nawa.exe
start http://127.0.0.1:8081/
```

> ⚠️ Ultralytics 的权重与推理代码为 **AGPL-3.0**。商用闭源部署需向 Ultralytics 购买许可，
> 或改用 Apache-2.0 的模型（如 YOLOX）并自行导出。本仓库仅把该 ONNX 作为**演示**用途提供。

### 换成自己的模型

导出后只需改两处配置，无需改代码：

```jsonc
"models": [{
  "name": "yolo26n",
  "path": "models/yolo26n.onnx",        // 模型路径（相对仓库根）
  "label_file": "models/coco80.names",  // 一行一个类别名；缺省则回退内置 COCO 80 名
  "output_layout": "end2end"            // 仅作说明：解码器按输出形状自动识别，实际不读取该字段
}]
```

```powershell
# 标准 anchor-free 导出（输出 [1, 4+nc, N]）
python scripts/export_onnx.py --model yolo11n --imgsz 640 --out models/yolo11n.onnx
```

解码器按输出形状自动分流：`1xNx6` 走 end2end（NMS 已内嵌），`1x(4+nc)xN` 或 `1xNx(4+nc)` 走 anchor-free + 内置 NMS。

模型按「小文件直接入库 / 超 100MB 的切 80MB 切片入库 / 拼装产物与 espeak-ng-data 等冗余目录排除」处理，明细见第四节。

---

## 五、运行

**配置只有三份文件**：`template.json`（唯一模板，全部默认值）、`local.json`（你的 profile，不入库）、
`nawa.json`（入口指针，只有一行 `{"config": "local.json"}`）。

```powershell
# 首次使用：复制模板 → 填 llm.api_key（或设环境变量 NAWA_LLM_API_KEY）
Copy-Item configs\template.json configs\local.json

.\build\nawa.exe            # 自动读 configs\nawa.json → 它指向的 profile
start http://127.0.0.1:8081/     # 网页调试台（指标 / 切源 / 参数热改）
```

- **不带参数**：读 `configs/nawa.json`，按里面的 `config` 字段加载对应的 profile；
  查找顺序为「当前目录 → exe 目录 → exe 上一级（仓库根）」。
- **profile 不存在**：回退到 `configs/template.json` 并打一条告警（此时 `llm.api_key` 为空，
  交互层自动关闭、只跑视觉链路，进程照常启动）。
- **修默认值**：改 `configs/template.json` 一处即可；`local.json` 里只需保留你与默认不同的键
  （例如只写 `llm.api_key` + `llm.proxy`），其余字段会落回 `config.h` 的默认值。
- 想让不同场景用不同 profile：复制一份 `template.json` 为 `local.lan.json`（已 gitignore），
  把 `configs/nawa.json` 的 `config` 改成它即可。

启动日志会打印实际加载的文件与入口：`config: configs\local.json (entry configs\nawa.json)`。

### 命令行参数

| 参数 | 说明 |
|---|---|
| `--config <file>` | 可选。不传则自动加载 `configs/nawa.json`（入口指针）；也可以直接传 profile 或 `template.json` |
| `--source <uri>` | 覆盖文件输入地址。相机编号使用配置项 `source.index` |
| `--backend cpu\|gpu` | 覆盖 YOLO 推理设备 |
| `--report http\|stdout` | 覆盖上报方式 |
| `--seconds N` | 运行 N 秒后自动退出 |
| `--frames N` | 处理 N 帧后自动退出 |
| `--say <text>` | 单轮文字对话，不启动视听采集 |
| `--asr <wav>` / `--wake-test <wav>` | 16 kHz 音频转写 / 唤醒与会话诊断 |
| `--tts <text>` / `--tts-out <wav>` | 合成语音，指定输出文件时不播放 |
| `--clone <wav>` | 根据参考音建立音色档案，会写入本地文件 |
| `--help` | 查看全部参数及临时音色覆盖选项 |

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
| RTP / H.264 | `udp://<ip>:5004` + SDP（`/stream.sdp` 或 `configs/stream.sdp`，VLC / ffplay / GB28181 生态） | ✅ 已实现并验证 |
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
  "rtp_sdp_file": "stream.sdp",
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

叠加框信息：每个检测框左上角显示 **类别名 + 该目标已持续时间**（例如 `DIREN 12.3S`），
类别色做底衬、黑字压在上面，多目标标签重叠时自动下移错开。
持续时间由 `SimpleTracker` 按目标独立计时（IoU 贪心关联、同类阈值 0.3、连续丢失 15 帧后删除），
同时以 `track_id` / `age_ms` 出现在上报报文的 `detections[]` 中。
内置 5x7 点阵字体只覆盖 ASCII，中文类别名会显示为 `?`。

验证命令：

```powershell
start http://127.0.0.1:8081/                                   # MJPEG 页面 / 调试台
curl.exe -o snapshot.jpg http://127.0.0.1:8081/snapshot.jpg     # 单帧（含检测框）
curl.exe http://127.0.0.1:8081/stream.sdp                       # SDP（VLC 直接开这个 URL）
python scripts\rtp_probe.py --port 5004 --seconds 10 --out C:\deps\stream.h264
```

`rtp_sdp_file` 写相对路径时会落到**配置文件所在目录**（默认即 `configs/stream.sdp`，已被 `.gitignore` 忽略）；
局域网用 VLC 收看时把 `rtp_host` 改成观看端 IP（或改多播 `239.255.0.1`）后重启程序。

实测：720p 单帧 JPEG 约 80 KB；RTP 约 0.8 Mbps，含 SPS/PPS/IDR，NAL 结构经探针校验通过。
默认配置（1080p30 + RTP 4 Mbps）整机 ~21 fps、推理 6 ms/帧。

### 调试台（control/）

预览的 HTTP 端口上还挂了一套调试接口，浏览器打开 `http://<ip>:8081/` 即是控制台，分两个分页：

- **实时监控**：点击拓扑节点查看指标、输入和输出，沿上游或下游按钮切换节点。底部轨迹每列对应一次全图采样，默认每秒请求一次，浏览器保留最近 60 次成功采样。蓝色表示活动或变化，灰色表示未观测到活动，橙色表示告警或累计异常，红色表示新增失败或异常状态。点击色块或拖动滑块回看同一时刻各节点的指标，点击「返回实时」恢复实时详情。采样间隔内的短暂状态可能遗漏，轨迹无法关联单帧请求。
- **对话调试**：选中最近 20 个已完成回合之一，可查看请求中的状态摘要、历史、模型原文、校验告警、工具回执与分段耗时。回合记录保存在进程内存，重置对话或退出时清空。调试接口包含对话原文，请限制调试台访问范围。
- **提示词 A/B 对比**：在对话调试页载入当前提示词或某个历史回合，修改 B，确认输入后点击发送。两次独立模型请求使用相同历史和用户输入，按配置计费，不播报、不调用工具、不写入会话。模型采样有随机性，可重复比较。
- **意图评测**：运行 `python scripts/eval_dialog.py` 离线检查 100 条用例。启用音色工具后可用 `python scripts/eval_dialog.py --url http://127.0.0.1:8081 --run --limit 10` 实测前 10 条，端口按实际配置调整。省略 limit 会请求 100 次。评分看校验后的意图、工具和姓名，语气与事实准确性仍需人工试听或审阅。
- **采集与调参**：画面 · 12 项指标 + fps 曲线 · 输入源 · 检测参数 · 预览与日志设置 · 实时日志
- **日志文件**：列出 `logs/` 下的日志文件，支持预览尾部行、下载、删除（当前正在写入的文件禁止删除）

布局可拖拽：画面与面板之间有 4 条分隔条（左列宽度、中列宽度、指标/检测高度、日志高度），
拖到合适位置后自动存入 `localStorage`，刷新页面保持；右上角「重置布局」恢复默认（预览 48%、日志 30%）。

控制面只读统计、只写「原子量 / 命令队列」，**不改 `AppConfig` 本体**。

```
HTTP 线程 ──/api/*──> RuntimeTunables（原子量） ──现读──> 检测阶段 / 预览编码
                    ├> CommandQueue ──主循环取命令──> 重开 Media Foundation 源
                    └> log 环形缓冲 / logs/*.log ──轮询──> 页面实时日志与文件管理
```

| 接口 | 说明 |
|---|---|
| `GET /api/stats` | 采集/提交帧率、端到端与分阶段耗时、检测计数、积压、预览编码、源信息 |
| `GET /api/devices` | 枚举视频采集设备（内部补齐 COM 初始化，可安全在 HTTP 线程调用） |
| `GET·POST /api/source` | 查询/切换输入源；POST 只入队并返回 `200 + {"accepted":true,"seq":n}`，实际执行在主循环线程 |
| `GET /api/config` | 当前生效配置（含热改后的值）+ 可热改/需重启字段清单 |
| `POST /api/config` | JSON Patch，返回 `applied` / `requires_restart` / `rejected` |
| `GET /api/logs?since=<seq>&max=<n>` | 增量拉取日志（`since` 之后），返回 `seq` 作为下次游标；无新日志时 `lines` 为空 |
| `GET /api/logfiles` | 日志目录与文件列表（名称、大小、是否当前文件） |
| `GET /api/logfile?name=<f>&tail=<n>` | 预览尾部 n 行；加 `download=1` 则为附件下载 |
| `DELETE /api/logfile?name=<f>` | 删除历史日志；文件名做路径穿越校验，当前文件拒绝删除 |
| `GET /api/graph` · `GET /api/graph/node?id=` | 架构图实时监控台：6 层泳道拓扑与单节点输入/输出快照 |
| `GET /api/dialog/state` · `GET /api/dialog/prompt` | 对话/门控/人物状态只读视图；提示词预览（`preview` / `system_prompt` / `warnings`） |
| `GET /api/dialog/traces` · `POST /api/dialog/simulate` | 最近回合记录、单次隔离模型测试。POST 提交 JSON 消息数组，按 system、历史轮次、user 排列 |
| `POST /api/dialog/input` · `POST /api/dialog/interrupt` | 注入文本（`explicit=true` 绕过注意力门控）；打断当前播报 |

> ⚠️ 控制面**没有鉴权**，且 HTTP 服务 bind 在 `0.0.0.0`。只应在可信网络内使用。

日志落盘由 `logging` 段控制，默认每个进程一个 `logs/nawa_YYYYMMDD_HHMMSS.log`：

```json
"logging": { "level": "info", "file_enabled": true, "file_dir": "../logs", "buffer_lines": 2000 }
```

`file_dir` 为相对路径时按配置文件所在目录展开（`configs/../logs` → 仓库根 `logs/`，已 gitignore）。
内存中保留最近 2000 行供网页轮询，页面按 `seq` 增量渲染，支持级别过滤 / 暂停 / 自动滚动 / 清空。

热改边界：

| 字段 | 级别 |
|---|---|
| `pipeline.stages[].conf / iou / max_det / every_n_frames` | 🟢 下一帧生效 |
| `preview.overlay / jpeg_quality / fps / width / height` | 🟢 下一个发布周期生效 |
| `logging.level` | 🟢 立即生效 |
| `source.index / width / height / fps / type` | 🟡 切源：同设备同尺寸为 no-op；尺寸变更被拒绝（见下） |
| 流水线拓扑、`models`、`device`、`backend`、`scheduler`、`report`、`preview.http_port`、`preview.rtp_*` | 🔴 需重启进程 |

```powershell
# 实时指标
curl.exe http://127.0.0.1:8081/api/stats

# 抬阈值（det 为配置里的 stage.id），下一帧即可看到检测框减少
curl.exe -X POST -H "Content-Type: application/json" `
  -d '{\"patch\":{\"pipeline\":{\"stages\":[{\"id\":\"det\",\"conf\":0.6}]}}}' `
  http://127.0.0.1:8081/api/config

# 切到第 2 个相机
curl.exe -X POST -H "Content-Type: application/json" `
  -d '{\"index\":1,\"width\":1280,\"height\":720,\"fps\":30}' `
  http://127.0.0.1:8081/api/source
```

采集侧：`configureOutput` 用 `GetNativeMediaType` 枚举设备原生模式，**优先选原生 NV12**（本机提供
NV12/MJPG/YUY2，没有 RGB32）。用原生类型匹配后 `SetCurrentMediaType` 只需 **0 ms**，颜色转换由
`nv12ToBgra`（SSE2，1080p 约 3 ms）在 `readNext` 里完成。早期直接请求 RGB32 会迫使 MF 插入
Video Processor MFT，单次协商要 **4.8 s** 且会把热重开的流弄死，已弃用。

运行时切源规则（本机 USB 相机驱动限制，已实测）：

| 场景 | 行为 |
|---|---|
| 同设备、同分辨率（仅 fps 或颜色字段变化） | 完全不做动作，直接返回 `ok`，流不中断 |
| 同设备、**修改分辨率** | **拒绝**并保持原流：日志 `reject resize ...`，`POST /api/source` 返回失败 + 原因，`state` 保持 `ok` |
| 切换设备索引 | 只能硬重开（`Stop+Shutdown → 等驱动停流 ~4.5 s → 重开`） |

> **为什么不能运行时改分辨率**：本机相机驱动在开始出流之后修改媒体类型（哪怕只是换尺寸）会让
> `ReadSample` 永久阻塞（先回一个 `MF_SOURCE_READERF_STREAMTICK` 再无声），`Flush`、`Stop+Shutdown`、
> 复用读取器、`MFShutdown` 后重进都救不回来。**要改采集分辨率请重启进程**（改 `configs/*.json` 的
> `source.width/height`）；只想让画面变小请用 `preview.width / preview.height`（热改、零等待、零风险）。
配置改动**只作用于内存**，不写回配置文件。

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
.\build\nawa.exe --config configs\template.json --report stdout --backend cpu --frames 2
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
* **关闭音频**：`-DNAWA_WITH_AUDIO=OFF`，不链 sherpa-onnx，也不需要 ASR 模型；
  上下文槽位与 JSON 里的 `audio_events` 字段已就绪。

唤醒词、连续会话、声纹和按需视觉配置见[唤醒与模型调度](docs/wake-runtime.md)。
