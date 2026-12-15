# verify_parity.py — 与 Python 参考实现做数值一致性校验（letterbox 与模型输出）
# 创建：2026-12-06

"""Cross-check the C++ preprocessing and inference against a Python reference.

Usage:
    mkdir C:\\deps\\parity
    $env:NAWA_DUMP_DIR = 'C:\\deps\\parity'
    .\\build\\nawa_demo.exe --config configs/template.json --report stdout --backend cpu --frames 2
    python scripts/verify_parity.py --dir C:\\deps\\parity

The demo dumps, for the first processed frame:
    raw_bgra.bin  raw camera frame (BGRA, width*4 stride, height rows)
    pre_nchw.bin  int64[4] shape header + float NCHW tensor
    out.bin       int64[4] shape header + float model output

This script rebuilds the letterboxed tensor from the raw frame and re-runs the
model, then reports max absolute differences.
"""

import argparse
import json
from pathlib import Path

import numpy as np


def read_dump(path: Path):
    raw = np.fromfile(path, dtype=np.int64, count=4)
    shape = tuple(int(v) for v in raw if int(v) > 0)
    data = np.fromfile(path, dtype=np.float32, offset=32)
    return shape, data


def letterbox_bgra(frame_bgra: np.ndarray, size: int = 640, pad: int = 114):
    h, w = frame_bgra.shape[:2]
    r = min(size / w, size / h)
    nw, nh = int(round(w * r)), int(round(h * r))
    px, py = (size - nw) // 2, (size - nh) // 2

    canvas = np.full((size, size, 3), pad, np.uint8)
    if (nw, nh) != (w, h):
        import cv2

        resized = cv2.resize(frame_bgra[:, :, :3], (nw, nh), interpolation=cv2.INTER_LINEAR)
    else:
        resized = frame_bgra[:, :, :3]
    canvas[py:py + nh, px:px + nw] = resized[:, :, ::-1]  # BGRA -> RGB

    blob = canvas.astype(np.float32) / 255.0
    return np.transpose(blob, (2, 0, 1))[None], r, px, py


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", default=r"C:\deps\parity")
    ap.add_argument("--model", default=r"models\yolo26n.onnx")
    ap.add_argument("--conf", type=float, default=0.25)
    args = ap.parse_args()

    dump_dir = Path(args.dir)
    raw_header = np.fromfile(dump_dir / "raw_bgra.bin", dtype=np.int64, count=4)
    width, height, stride = int(raw_header[0]), int(raw_header[1]), int(raw_header[2])
    pixels = np.fromfile(dump_dir / "raw_bgra.bin", dtype=np.uint8, offset=32)
    print(f"raw {width}x{height} stride={stride} bytes={pixels.size}")
    if stride * height != pixels.size:
        raise SystemExit("raw dump size mismatch")

    frame = pixels.reshape(height, stride // 4, 4)[:, :width, :]
    ref_pre, r, px, py = letterbox_bgra(frame)

    pre_shape, pre_data = read_dump(dump_dir / "pre_nchw.bin")
    pre_cpp = pre_data.reshape(pre_shape)
    print(f"pre  shape cpp={pre_shape}")
    print(f"pre  max|diff| = {np.abs(pre_cpp - ref_pre).max():.6f}")

    import onnxruntime as ort

    session = ort.InferenceSession(args.model, providers=["CPUExecutionProvider"])
    onnx_out = session.run(None, {session.get_inputs()[0].name: ref_pre})[0]

    out_shape, out_data = read_dump(dump_dir / "out.bin")
    out_cpp = out_data.reshape(out_shape)
    print(f"out  shape cpp={out_shape} ref={onnx_out.shape}")

    # 端到端模型内嵌 NMS/TopK：低于阈值的候选行在不同 ORT 版本间顺序与取值可能不同，
    # 因此按"功能口径"比较——置信度排序后的 top 分数、以及超过阈值的目标。
    conf = args.conf
    cpp_rows = out_cpp.reshape(-1, onnx_out.shape[-1])
    ref_rows = onnx_out.reshape(-1, onnx_out.shape[-1])
    score_col = 4
    top = min(20, cpp_rows.shape[0])

    cpp_top = np.sort(cpp_rows[:, score_col])[::-1][:top]
    ref_top = np.sort(ref_rows[:, score_col])[::-1][:top]
    print(f"top{top} score max|diff| = {np.abs(cpp_top - ref_top).max():.6f}")

    cpp_det = int((cpp_rows[:, score_col] > conf).sum())
    ref_det = int((ref_rows[:, score_col] > conf).sum())
    print(f"detections above conf={conf}: cpp={cpp_det} ref={ref_det}")

    ok = bool(np.abs(cpp_top - ref_top).max() < 1e-3) and cpp_det == ref_det
    print("PARITY:", "OK" if ok else "MISMATCH")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
