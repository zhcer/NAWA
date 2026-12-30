# NAWA 神经网络调试说明

## 统一拆解方式

调试任何网络时，按四层查看：

1. **输入契约**：数据来源、形状、数值范围、时间戳和版本。
2. **特征变换**：网络如何把输入转换成更容易区分的表示。
3. **决策输出**：概率、类别、置信度、模型 ID 和 shadow 状态。
4. **训练反馈**：损失、准确率、梯度范数、参数版本和数据集版本。

## addressing-detector 调试链路

```text
PCM
→ speech_activity / acoustic_intent
→ ASR transcript / confidence
→ MultimodalState
→ AddressingCandidate
→ LLM 理解与决策
→ C++ 调度执行
```

C++ 只传递结构化感知结果和执行回执。文本语义由 LLM 或专门的语义模型理解，不能在 C++ 中写关键词规则。

## 实时监控建议

- 音频特征区显示 RMS、speech_activity、时间戳
- ASR 区显示 transcript、语言、延迟和后端
- addressing 区显示 acoustic、semantic、context 三类分量
- 候选事件区显示 candidate、confidence、model_id、shadow
- 训练区显示数据集版本、loss、accuracy、gradient norm

## 训练与推理的区别

训练包含标签、损失、反向传播和参数更新。推理只执行前向路径。shadow 模式记录候选和指标，但不改变实际对话触发行为。
