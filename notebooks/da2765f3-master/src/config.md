# src/config

> 状态：稳定 ｜ 源码：`src/config/`

> 一句话职责：全局配置：JSON 解析、默认值、路径解析与序列化
> 关键词：config, json, 默认值, 路径解析, 热改

## 速览
- 是什么：所有可调参数唯一的收敛点，代码内不留模型路径/密钥/超时硬编码
- 改动常落在：src/config/config.cpp:loadInteraction + include/nawa/config/config.h 对应结构体
- 最大坑：改 config.h 的结构体字段后必须 --clean 全量重建，否则跨编译单元的按值返回/结构体布局不一致，会读出垃圾值

## 职责与边界
- 负责：JSON → 结构体的字段映射与默认值；相对路径解析（从 build/ 启动也能找到 models/）；当前生效配置的序列化（/api/config 读）
- 不负责：热改的运行时落地（属 control/runtime_tunables）；各模块内部参数的语义校验

## 何时读它
- 加一个配置项
- 配置不生效
- 换模型路径
- 字段读出垃圾值

## 关键接口
| 接口 | 位置 | 作用 | 备注 |
|---|---|---|---|
| loadConfig | src/config/config.cpp:150 | 读取 JSON 填 AppConfig，返回 false 表示致命错误 | — |
| readValue | src/config/config.cpp:60 | 分发到模板重载，缺失键保留默认值 | — |
| toJson | src/config/config.cpp:315 | 序列化当前生效配置，供 /api/config | — |
| findModel | include/nawa/config/config.h:286 | 按名查模型配置，阶段构建时用 | — |

## 关键数据结构
| 类型 | 位置 | 用途 | 备注 |
|---|---|---|---|
| AppConfig | include/nawa/config/config.h:250 | 全局配置根，含 source/pipeline/models/preprocess/preview/report/logging/interaction | — |
| InteractionConfig | include/nawa/config/config.h:120 | 交互面总配置：llm/audio/vad/asr/face/tts/dialog/attention | — |
| DialogConfig | include/nawa/config/config.h:187 | 提示词与回合参数：persona/persona_append/intent_contract/budget/plan/confidence | — |
| AttentionConfig | include/nawa/config/config.h:197 | 门控权重与滞回参数 | — |

## 数据流
- 入口：configs/*.json（local.json 被 gitignore）
- 处理链：
  1. loadConfig 解析 JSON
  2. resolveInteractionPaths 把相对模型路径展开
  3. 各模块构造期取用；热改参数落到 RuntimeTunables
- 出口：AppConfig 实例（main 持有，生命周期长于所有线程）
- 线程/时序：启动期一次性加载；运行期只读

## 依赖与影响
- 上游（调用本模块）：apps/nawa_demo/main、control/control_api（读 config 展示）
- 下游（本模块依赖）：pipeline/stages（模型与阈值）、dialog（提示词与 LLM）、audio（VAD/ASR）、preview/report
- 变更影响面：任何 config.h 结构体改动都会波及所有包含它的编译单元

## 坑点与约束
- ⚠️ 新增字段读出来是 0 / 空串 / 1e28 之类的垃圾值 → 原因：结构体布局变了但部分 .obj 未重编（ABI 不一致） → 规避：改公共头后一律 scripts\build.cmd --clean
- ⚠️ 从 build\ 启动找不到 models/ → 原因：相对路径基准不对 → 规避：走 resolveInteractionPaths，按配置文件所在目录展开
- ⚠️ 改了 local.json 但行为没变 → 原因：该键不在热改白名单，或需重启 → 规避：看 DESIGN §10.15 的热改级别表

## 常见改动配方
1. 加配置项：config.h 结构体加字段并给默认值 → config.cpp 的对应 block 加 readValue → 需要热改则同时加进 RuntimeTunables → --clean 重建
2. 换 LLM：改 interaction.llm.base_url/model/api_key（需重启）

## 验证方式
- scripts\build.cmd --clean
- GET /api/config 看生效值
- 启动日志 config: src=... 一行概览

## 阅读顺序
1. config.h 的结构体定义
2. config.cpp:loadConfig 的分块顺序
3. config.cpp:toJson