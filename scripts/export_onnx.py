# export_onnx.py — 从 Ultralytics 导出 ONNX 模型供 nawa 使用
# 创建：2026-12-06
# 约束：产物写入 models/（不入库）

"""Export a YOLO model to ONNX for the nawa pipeline.

Usage:
    uv venv --python 3.12 .venv-export
    .venv-export\\Scripts\\activate
    uv pip install ultralytics onnx onnxsim
    python scripts/export_onnx.py --model yolo11n --imgsz 640 --out models/yolo11n.onnx

The export produces an anchor-free output of shape [1, 4 + nc, anchors] which is
what src/postprocess/yolo_decode.cpp expects (output_layout = "v8").
"""

import argparse
import shutil
from pathlib import Path


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", default="yolo11n", help="ultralytics model name or .pt path")
    ap.add_argument("--imgsz", type=int, default=640)
    ap.add_argument("--out", default="models/yolo11n.onnx")
    ap.add_argument("--opset", type=int, default=12)
    args = ap.parse_args()

    from ultralytics import YOLO  # imported lazily so --help works without deps

    model = YOLO(args.model if args.model.endswith(".pt") else f"{args.model}.pt")
    exported = model.export(format="onnx", imgsz=args.imgsz, opset=args.opset,
                            simplify=True, dynamic=False)

    src = Path(str(exported))
    dst = Path(args.out)
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.move(str(src), dst)
    print(f"exported {dst} ({dst.stat().st_size / 1024 / 1024:.1f} MB)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
