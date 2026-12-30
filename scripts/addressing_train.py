#!/usr/bin/env python3
"""Train a tiny local addressing detector from structured features."""
import json, math, random
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "data" / "neural" / "addressing"
DATA = OUT / "dataset.jsonl"
MODEL = OUT / "model.json"
REPORT = OUT / "validation.json"
rng = random.Random(20261230)

def sample(label, split):
    if label:
        x = [rng.uniform(.62, 1.0), rng.uniform(.58, 1.0), rng.uniform(.45, 1.0), rng.uniform(.35, 1.0)]
    else:
        x = [rng.uniform(0.0, .42), rng.uniform(0.0, .38), rng.uniform(0.0, .45), rng.uniform(0.0, .5)]
    return {"features": [round(v, 6) for v in x], "label": label, "split": split,
            "source": "synthetic_local_v1", "feature_names": ["speech_activity", "acoustic_intent", "semantic_confidence", "context"]}

rows = [sample(y, "train") for y in (1, 0) for _ in range(80)]
rows += [sample(y, "validation") for y in (1, 0) for _ in range(40)]
OUT.mkdir(parents=True, exist_ok=True)
DATA.write_text("\n".join(json.dumps(r, ensure_ascii=False) for r in rows) + "\n", encoding="utf-8")

def sigmoid(z):
    return 1.0 / (1.0 + math.exp(-max(-30.0, min(30.0, z))))

def run(rows, w, b):
    loss = 0.0; correct = 0; grad = [0.0] * len(w); gb = 0.0
    for row in rows:
        x, y = row["features"], row["label"]
        p = sigmoid(sum(a * v for a, v in zip(w, x)) + b)
        loss += -(y * math.log(max(p, 1e-9)) + (1-y) * math.log(max(1-p, 1e-9)))
        correct += int((p >= .5) == bool(y))
        g = p - y
        grad = [a + g * v for a, v in zip(grad, x)]
        gb += g
    n = len(rows)
    return loss/n, correct/n, [v/n for v in grad], gb/n

train = [r for r in rows if r["split"] == "train"]
valid = [r for r in rows if r["split"] == "validation"]
w = [0.0] * 4; b = 0.0; rate = .35; history = []
for epoch in range(80):
    loss, acc, grad, gb = run(train, w, b)
    w = [a - rate*g for a, g in zip(w, grad)]; b -= rate * gb
    history.append({"epoch": epoch + 1, "loss": loss, "accuracy": acc, "gradient_norm": math.sqrt(sum(g*g for g in grad) + gb*gb)})

vl, va, vg, vgb = run(valid, w, b)
by_label = {}
for label in (0, 1):
    subset = [r for r in valid if r["label"] == label]
    loss, acc, _, _ = run(subset, w, b)
    by_label[str(label)] = {"samples": len(subset), "loss": loss, "accuracy": acc}
MODEL.write_text(json.dumps({"id":"addressing-detector", "version":"0.1-local", "feature_names": rows[0]["feature_names"], "weights":w, "bias":b, "learning_rate":rate, "epochs":80, "history":history}, indent=2), encoding="utf-8")
REPORT.write_text(json.dumps({"dataset":str(DATA.relative_to(ROOT)), "model":str(MODEL.relative_to(ROOT)), "forward_validation":{"samples":len(valid),"loss":vl,"accuracy":va,"by_label":by_label}, "backward_validation":{"final_gradient_norm":history[-1]["gradient_norm"],"initial_loss":history[0]["loss"],"final_loss":history[-1]["loss"],"loss_decreased":history[-1]["loss"] < history[0]["loss"]}}, indent=2), encoding="utf-8")
print(json.dumps({"train_samples":len(train),"validation_samples":len(valid),"accuracy":va,"initial_loss":history[0]["loss"],"final_loss":history[-1]["loss"],"loss_decreased":history[-1]["loss"] < history[0]["loss"]}, ensure_ascii=False))
