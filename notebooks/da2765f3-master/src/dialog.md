# src/dialog

> 状态：演进中 ｜ 源码：`src/dialog/`

> 一句话职责：对话回合执行：状态渲染→提示词→LLM→意图校验→播报
> 关键词：提示词, 人设, prompt, 意图校验, 打断, 回声

## 速览
- 是什么：交互面核心，把人物状态装配成 system prompt，调 LLM，校验 JSON 意图，再交给 SAPI 播报
- 改动常落在：src/dialog/prompt_builder.cpp:buildSystemPrompt 与 dialog_engine.cpp:runTurn
- 最大坑：ASR 对自己播放会幻觉出通顺短句，剥完只剩 2~4 字碎片，误当用户输入会形成自言自语死循环

## 职责与边界
- 负责：system prompt 装配（人设/状态块/工具清单/输出契约）；LLM 请求与历史裁剪；意图 JSON 校验与计划生成；TTS 分句播报与打断；自回声判别（文本域）
- 不负责：状态字段写入（属 state 与中枢）；ASR 与 VAD（属 src/audio）；门控决策（属 attention_gate，仅被调用）

## 何时读它
- 改人设或提示词
- 模型答非所问
- 自言自语或打断失灵
- 新增意图字段

## 关键接口
| 接口 | 位置 | 作用 | 备注 |
|---|---|---|---|
| buildSystemPrompt | src/dialog/prompt_builder.cpp:66 | 拼 system 正文；persona 空用内置，persona_append 追加，contract 空用内置 | — |
| buildChatMessages | src/dialog/prompt_builder.cpp:95 | system→history→user；空内容历史会被跳过 | — |
| previewPrompt | src/dialog/dialog_engine.cpp:222 | 按当前配置+历史装配，不发请求，供 /api/dialog/prompt | — |
| lastRequest | src/dialog/dialog_engine.cpp:246 | 最近一次真正发出的消息，用于对照 preview | — |
| looksLikePureSelfEcho | src/dialog/speech_echo.cpp:238 | 相似≥0.55 且新增占比≤0.25 判为纯回声 | — |
| extractNovelContent | src/dialog/speech_echo.cpp:290 | 码点级 LCS 剥掉回声部分，混合段必须剥完再判长度 | — |
| isBargeCommand | src/dialog/speech_echo.cpp:394 | 打断指令白名单，豁免长度限制，否则喊停无效 | — |

## 关键数据结构
| 类型 | 位置 | 用途 | 备注 |
|---|---|---|---|
| PromptInput | include/nawa/dialog/prompt_builder.h:19 | 一次装配的输入；m_sToolsHint 目前恒空 | — |
| PerceptionCache | include/nawa/control/control_api.h:46 | 打断冷却/去重/熔断状态，跨线程必须持锁 | — |
| DialogTurnResult | include/nawa/dialog/dialog_engine.h:24 | 回合结果，在对话线程回调 | — |

## 数据流
- 入口：中枢 submit（门控放行后）
- 处理链：
  1. runTurn 渲染状态块
  2. buildChatMessages 装配
  3. llm->chat 阻塞在对话线程
  4. validateIntent 校验 JSON
  5. TTS 分句播报并逐句检查打断位
- 出口：TurnHandler 回调 → 中枢 STATE_UPDATE
- 线程/时序：单线程串行；submit 非阻塞，忙碌时排队（上限 2）

## 依赖与影响
- 上游（调用本模块）：pipeline/orchestrator 派发、attention_gate 门控放行、control/control_api 打字输入
- 下游（本模块依赖）：dialog/llm_client、dialog/tts_sapi、state 渲染状态块
- 变更影响面：改 prompt 影响所有回复风格；改契约影响 IntentValidator 的接受率

## 坑点与约束
- ⚠️ 播报时 ASR 产出与本句相似度不高的通顺短句，剥完只剩 2~4 字 → 原因：ASR 对扬声器播放产生幻觉 → 规避：实义字≥5 才放行 + 冷却 1.5s + 去重 5s + 10s 内 3 次触发 8s 静默倾听
- ⚠️ 打断后这一句仍被丢弃 → 原因：interrupt() 只置位，notifyTtsState(false) 要等对话线程 20ms 轮询退出 → 规避：打断时在同一线程立刻清 m_bTtsActive
- ⚠️ stop() 无法中断播报 → 原因：同步 Speak(SPF_DEFAULT) 无法跨线程中断 → 规避：改 SPF_ASYNC + 20ms 轮询 GetStatus

## 常见改动配方
1. 微调人设：configs/local.json 的 dialog.persona_append → GET /api/dialog/prompt 看 system_prompt
2. 整体换角色：dialog.persona（会完全替换内置人设，状态引导语与契约仍拼在后面）
3. 加意图字段：prompt_builder 的 kIntentContract → intent.h 结构 → intent_validator 解析 → 重跑 ctest

## 验证方式
- ctest -R nawa_state_tests（回声/门控用例）
- GET /api/dialog/prompt?text=你好 看 system_prompt 与 effective
- 实跑看 [tts] speaking N sentence(s) 与 barge-in 日志

## 阅读顺序
1. prompt_builder.cpp 全貌
2. dialog_engine.cpp:runTurn
3. speech_echo.cpp
4. tts_sapi.cpp