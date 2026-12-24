# NAWA 本地自主学习

首个接入的能力是识别“娜娃”。样本库按技能隔离，调度器管理数据变化、训练、评估、发布与回滚。当前命令入口绑定 wake，新增能力仍需提供它的采集接口、训练器、评价标准和版本加载逻辑。

## 开始使用

在项目根目录用 PowerShell 7 启动。普通启动默认不采集教学样本。使用本机已有的 user-local 构建和 WakeNet Python 环境时运行以下命令。

```powershell
pwsh -NoProfile -File scripts/start_learning.ps1 -Config configs/local.json
```

可用 `-Python` 和 `-NawaExe` 指定解释器和程序。训练环境需安装 NumPy、PyTorch、ONNX 和 ONNX Runtime 等 WakeNet 依赖。启动器按项目默认路径管理模型，使用时保持严格唤醒开启，确认配置中的 kws_dir 指向 models/kws。启动器同时运行本地学习进程，退出时停止它。不要在训练中途关闭。

1. 叫一声“娜娃”。误唤醒后可立即说“刚才我没有叫你”。漏唤醒时先让对话恢复，再明确指出“刚才第一次也在叫你”。候选必须仍在最近 30 秒内，指代不清时应跳过。
2. C++ 在内存中保留最多 10 段短音频，每段最多 2 秒。发给对话模型的候选信息只有最近 4 段的编号、命中标记和时间间隔。模型按提示词理解明确的教学或纠正，输出 learning_event。程序检查回复完成状态、编号、标签和置信度范围 0.9 至 1，再把确认片段写入收件箱。同一编号只接收一次。模型可能理解错误，尤其在连续呼叫时。
3. 后台把样本存入训练集，按音频内容去重。独立验证集需另外准备。日常沉默、模型预测和普通对话都不应直接变成标签。训练集满足条件且发生变化时，后台训练新的 CNN，保存 ONNX 快照并评估。

## 查看数据和管理版本

在项目根目录执行。status 可随时查看。手动导入、删除、单步调度与回滚前需退出学习启动器。下列文件名和版本号为示例。

```powershell
$py = "$env:LOCALAPPDATA\NAWA\dev-agent\wake-env\Scripts\python.exe"
& $py scripts/learning.py status
& $py scripts/learning.py add --file D:\audio\wake.wav --label positive --split test
& $py scripts/learning.py add --file D:\audio\speech.wav --label negative --split test
& $py scripts/learning.py tick
& $py scripts/learning.py forget --digest "替换为样本文件名去掉.wav后的摘要"
& $py scripts/learning.py rollback --version 3
```

输入要求为 16 kHz 单声道 PCM16 WAV。train 用于训练，test 用于独立验证，enroll 用于可选的个人声音注册。验证时应使用不同时间、距离、语速和噪声条件下另外录制的真人音频，避免把同一录音的不同剪辑分到两个集合。负例应包括近音词、日常谈话和环境声。

## 默认策略

首次运行生成 `data/learning/policy.json`，改动后重启后台进程。默认收集至少 20 条正例和 10 条负例。样本集稳定 600 秒后检查训练条件，这段时间按数据变化计算。tick 可立即检查一次。训练失败后冷却 24 小时。

候选等待 24 小时。已有活动模型时，候选仅离线评估，当前模型继续运行。等待期本身没有收集线上对照指标。默认 auto_promote 为 false，候选停在 awaiting_confirmation。准备好独立验证集后，若希望持续自动发布，将 auto_promote 改为 true 并重启。也可以仅在停止后台后临时开启，执行一次 tick 并恢复为 false。

发布至少需要 20 条独立正例和 100 条独立负例，召回率至少 95%，负例误触发数必须为零，且表现不得比正式版差。失败时检查 status 中的 last_error。运行中的学习模式会按音频采样进度检查 active.json 的变更。回滚建议选择此前已发布的版本。

## 数据边界

- 项目内的 `data/learning/` 包含 SQLite 索引 store.db、samples 音频、inbox 收件箱、工作文件和调度状态。无效元数据会标为 .rejected，关联音频可能仍在收件箱。模型快照位于 `models/kws/wakenet/`。两处均已排除出 Git。
- 学习进程不上传音频、样本库或训练模型。对话文本和候选元数据仍由配置的对话模型处理。要求对话也完全离线时需使用本地模型服务。
- forget 删除对应的样本文件和索引。已导入文件的外部原件、旧模型和历史记录不会同步删除。要排除旧样本对当前权重的影响，需要用剩余样本重新训练、验证并替换模型。

## 回归验证

用 `ctest --preset user-local --output-on-failure` 检查 C++ 采集与对话接口，用 `& $py scripts/test_learning_store.py` 检查本地样本隔离与删除。端到端演练时，给 learning.py 同时传入独立的 --root 和 --models，避免替换日常模型。
