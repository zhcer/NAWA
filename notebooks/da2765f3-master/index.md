# nawa @ master — 编程学校笔记本索引

## 元数据
- 域 ID：da2765f3-master
- 仓库路径：C:\workspace\codeSrc\nawa
- 最后更新：2026-12-13 20:40:00
- 已学模块数：3 / 24
- 自动触发：开
- 整理快照：4d55dbd0a2872d9759b5e40baaf69b2ea465b944

## 项目画像

- 项目类型：Windows 上的实时多模态交互体（视觉+语音+LLM）
- 专业领域：
  - 实时推理
  - 人机交互
- 技术栈：
  - C++17
  - ONNX Runtime CUDA
  - sherpa-onnx
  - MediaFoundation
  - WASAPI

## 快速索引

| 序号 | 模块 | 一句话摘要 | 笔记文件 | 状态 |
|------|------|-----------|---------|------|
| 1 | apps/nawa_demo | 从目录名推断 | — | ⬜ 待学 |
| 2 | configs | 从目录名推断 | — | ⬜ 待学 |
| 3 | docs | 从目录名推断 | — | ⬜ 待学 |
| 4 | logs | 从目录名推断 | — | ⬜ 待学 |
| 5 | models | 从目录名推断 | — | ⬜ 待学 |
| 6 | models/test_wavs | 从目录名推断 | — | ⬜ 待学 |
| 7 | scripts | 从目录名推断 | — | ⬜ 待学 |
| 8 | src/audio | 从目录名推断 | — | ⬜ 待学 |
| 9 | src/common | 从目录名推断 | — | ⬜ 待学 |
| 10 | src/config | 全局配置：JSON 解析、默认值与路径解析 | src/config.md | ✅ 已学 |
| 11 | src/control | 控制面：调试台页面、REST 接口与热改落点 | src/control.md | ✅ 已学 |
| 12 | src/dialog | 对话回合执行：状态渲染→提示词→LLM→意图校验→播报 | src/dialog.md | ✅ 已学 |
| 13 | src/io | 从目录名推断 | — | ⬜ 待学 |
| 14 | src/model | 从目录名推断 | — | ⬜ 待学 |
| 15 | src/pipeline | 从目录名推断 | — | ⬜ 待学 |
| 16 | src/postprocess | 从目录名推断 | — | ⬜ 待学 |
| 17 | src/preprocess | 从目录名推断 | — | ⬜ 待学 |
| 18 | src/preview | 从目录名推断 | — | ⬜ 待学 |
| 19 | src/report | 从目录名推断 | — | ⬜ 待学 |
| 20 | src/result | 从目录名推断 | — | ⬜ 待学 |
| 21 | src/sched | 从目录名推断 | — | ⬜ 待学 |
| 22 | src/state | 从目录名推断 | — | ⬜ 待学 |
| 23 | src/vision | 从目录名推断 | — | ⬜ 待学 |
| 24 | tests | 从目录名推断 | — | ⬜ 待学 |

---


## 架构概览

﻿### 分层架构（六层 + 音频/对话交互面）

| 层 | 目录 | 职责 |
|---|---|---|
| ① 配置层 | `include/nawa/config`、`configs/` | 全部参数收敛到 JSON（含 LLM/ASR/TTS/门控/提示词），代码内不留硬编码 |
| ② 图像输入层 | `src/io`、`src/preprocess` | MediaFoundation 采集（原生 NV12）→ SSE2 转 BGRA → letterbox |
| ③ 调度层 | `src/sched` | 有界队列线程池，背压可配（阻塞/拒绝） |
| ④ 编排层 | `src/pipeline` | 帧图 DAG（Kahn 环检测）+ 中枢 IOrchestrator（6 类有界队列、单泵派发、状态唯一写者） |
| ⑤ 算法/结果封装层 | `src/vision`、`src/model`、`src/postprocess`、`src/state` | YOLO 检测 / YuNet+ferplus 人脸情绪 / 人物状态容器（唯一状态真相） |
| ⑥ 输出/上报层 | `src/report`、`src/preview` | HTTP 上报、MJPEG/RTP 预览 |
| 交互面 | `src/audio`、`src/dialog` | WASAPI 采集 + Silero VAD + SenseVoice ASR；注意力门控 → LLM → 意图校验 → SAPI TTS |
| 调试面 | `src/control` | 控制面 HTTP、架构图监控台、热改参数 |

### 关键数据流

```
相机(NV12) → pre.nv12 → sched.dag → [det, face] → q.state/q.obs
                                                      ↓
麦克风 → asr → q.event ────────────────────────→ orch.pump（唯一状态写者）
                                                      ↓
                                        gate（三态门控）→ dialog.turn
                                                      ↓
                                    state.snapshot → llm → tts → 扬声器
```

### 三条硬约束

1. **状态覆盖写**：`false ≠ unknown`，陈旧必须降级（TTL + missing 列表）
2. **所有模块交互经中枢**：模块之间不互相调用，只投递消息
3. **半双工下的自回声**：TTS 播放会被自己的麦克风收到，必须靠内容判别 + 打断闸门处理

---

