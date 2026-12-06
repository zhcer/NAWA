# export_onnx.py — 从 Ultralytics 导出 ONNX 模型供 nawa 使用
# 创建：2026-12-06
# 约束：产物写入 models/（不入库）

"""Export a YOLO model to ONNX for the nawa pipeline.

Usage:
    uv venv --python 3.12 .venv-export
    .venv-export\\Scripts\\activate
    uv pip install ultralytics onnx onnxsim
    python scripts/export_onnx.py --model yolo11n --imgsz 640 --out models/yolo11n.onnx

默认导出 anchor-free 输出 [1, 4 + nc, anchors]，对应 output_layout = "v8"
（由 src/postprocess/yolo_decode.cpp 解码 + NMS）。

加 --end2end 则导出 NMS 已内嵌的 [1, rows, 6]（x1,y1,x2,y2,score,cls），
对应 output_layout = "end2end"，无需后处理 NMS —— YOLO26 原生支持该模式。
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
    ap.add_argument("--end2end", action="store_true",
                    help="导出 NMS 内嵌的 [1,rows,6] 输出（YOLO26 支持）")
    args = ap.parse_args()

    from ultralytics import YOLO  # imported lazily so --help works without deps

    model = YOLO(args.model if args.model.endswith(".pt") else f"{args.model}.pt")
    kwargs = dict(format="onnx", imgsz=args.imgsz, opset=args.opset, simplify=False,
                  dynamic=False)
    if args.end2end:
        kwargs["end2end"] = True
    exported = model.export(**kwargs)

    src = Path(str(exported))
    dst = Path(args.out)
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.move(str(src), dst)
    print(f"exported {dst} ({dst.stat().st_size / 1024 / 1024:.1f} MB)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
