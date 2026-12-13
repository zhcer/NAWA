# src/control

> 状态：演进中 ｜ 源码：`src/control/`

> 一句话职责：控制面：调试台页面、REST 接口与热改落点
> 关键词：调试台, 控制面, rest, httplib, 架构图, 热改

## 速览
- 是什么：挂在预览 HTTP 服务器同一端口上的调试面，提供指标/配置/日志/架构图/提示词查询
- 改动常落在：src/control/control_api.cpp:registerControlRoutes 与 console_graph_html.cpp
- 最大坑：/api/graph 的响应里绝不能塞 payload，只能回数字，否则 1s 轮询会把数据面拖慢

## 职责与边界
- 负责：调试台单页（采集与调参 / 日志文件）与架构图页（实时监控主页面）；GET /api/stats|config|devices|source|logs|logfiles|graph|graph/node|dialog/state|dialog/prompt；POST /api/config|source|dialog/input；架构图拓扑构建（topology.cpp）
- 不负责：被观测模块的内部逻辑（只读与投递命令）；热改参数的运行时容器（属 runtime_tunables）；MJPEG 推流本身（属 preview，只是共用端口）

## 何时读它
- 加一个调试接口
- 改架构图节点/边
- 调试台显示不对
- 要看点开某个模块的输入输出

## 关键接口
| 接口 | 位置 | 作用 | 备注 |
|---|---|---|---|
| registerControlRoutes | src/control/control_api.cpp:1531 | 注册全部路由 | — |
| handleGraph | src/control/control_api.cpp:922 | 架构图数据：layers/lanes/nodes/edges/summary/now_ms，只回数字 | — |
| handleGraphNode | src/control/control_api.cpp:1055 | 单节点 in/out/metrics，点开抽屉才拉 | — |
| handleDialogPrompt | src/control/control_api.cpp:1387 | preview/last_request/system_prompt/effective/warnings | — |
| buildTopology | src/control/topology.cpp:150 | 6 层骨架 + 泳道 + 队列 + 按配置动态注入帧图节点 | — |
| getConsoleHtml | src/control/console_html.cpp:604 | 单页 HTML，运行时把架构图脚本注入 <!--GRAPH-INJECT--> | — |

## 关键数据结构
| 类型 | 位置 | 用途 | 备注 |
|---|---|---|---|
| ControlContext | include/nawa/control/control_api.h:66 | 控制面持有的运行期对象集合，全部裸指针，生命周期靠 main 保证 | — |
| PerceptionCache | include/nawa/control/control_api.h:46 | 门控结果与打断状态缓存，跨线程持锁 | — |
| TopoGraph | include/nawa/control/topology.h:52 | 层/泳道/节点/边，每次请求重建 | — |
| RuntimeStats | include/nawa/control/runtime_stats.h:20 | 采集/推理/预览计数聚合 | — |

## 数据流
- 入口：浏览器 HTTP / 主循环每秒 setBacklog/setFps
- 处理链：
  1. handleXxx 读取各组件快照
  2. 序列化为 JSON
  3. 前端 1s 轮询 /api/graph，点节点后 900ms 轮询 /api/graph/node
- 出口：HTTP 响应；写操作落 CommandQueue 或 RuntimeTunables
- 线程/时序：控制面在 HTTP 线程；数据面只读，禁止阻塞

## 依赖与影响
- 上游（调用本模块）：浏览器、apps/nawa_demo/main（装配 ControlContext）
- 下游（本模块依赖）：runtime_stats/runtime_tunables/command_queue、pipeline（OrchestratorStats、PipelineRuntime 节点指标）、state/dialog（只看快照）
- 变更影响面：改响应结构会影响前端；加节点要同步 topology.cpp 与前端 KEY_LABEL

## 坑点与约束
- ⚠️ 1s 轮询让帧率下降 → 原因：响应里带了 payload 或在 HTTP 线程做重活 → 规避：只回数字；payload 只在点开节点时拉
- ⚠️ 详情面板里选中的文字一直丢 → 原因：每次刷新 innerHTML='' 重建 DOM → 规避：按字段名比对结构，一致时只改控件的值
- ⚠️ 架构图页拖好的宽度刷新后还原 → 原因：applyLayout() 在该页注入前执行 → 规避：注入后补调 window.nawaApplyLayout()
- ⚠️ 改结构体后接口返回值错乱 → 原因：跨编译单元 ABI 不一致 → 规避：改公共头后 --clean

## 常见改动配方
1. 加一个节点：topology.cpp addNode + addEdge → control_api 的 makeGraphNodeMetrics/handleGraphNode 加分支 → 前端 KEY_LABEL 补标签
2. 加一个只读接口：handleXxx + registerControlRoutes 注册 + 文档 §10.16 补一行
3. 看某模块输入输出：点架构图节点，抽屉里读 输入/输出/节点指标，可切原始 JSON

## 验证方式
- GET /api/graph 看 nodes/edges/summary
- GET /api/graph/node?id=state.snapshot
- 浏览器打开 / 切 tab 点节点看抽屉
- ctest -R nawa_control_tests

## 阅读顺序
1. control_api.h 的 ControlContext
2. control_api.cpp:registerControlRoutes 路由表
3. topology.cpp
4. console_graph_html.cpp