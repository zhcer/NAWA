#!/usr/bin/env python3
"""Synthesize labeled 16 kHz wake-word training wavs with offline --tts."""
import array, json, subprocess, sys, tempfile, wave
from pathlib import Path

POS = ["娜娃", "娜娃！", "娜娃？", "娜娃呀", "娜娃啊", "娜瓦", "娜 娃", "娜，娃", "娜娃。", "娜娃啦"]
NEG = ["那我", "好啊", "拿来", "那位", "小娃", "你呀", "那话", "娃娃", "娜娜", "你好", "谢谢", "好的"]
PAD, THR = 800, 300

def synth(exe, root, cfg, text, raw):
    profile = raw.with_suffix(".json")
    profile.write_text(json.dumps(cfg), "utf8")
    p = subprocess.run([str(exe), "--config", str(profile), "--tts", text, "--tts-out", str(raw)], cwd=root, capture_output=True, timeout=60)
    log = (p.stdout + p.stderr).decode("utf8", "replace")
    if p.returncode not in (0, 1) or not raw.is_file() or raw.stat().st_size <= 44:
        raise RuntimeError(f"TTS failed for {text!r}: rc={p.returncode} {log[-300:]}")
    with wave.open(str(raw), "rb") as w:
        pcm = array.array("h", w.readframes(w.getnframes()))
        rate = w.getframerate()
    pcm = array.array("h", (pcm[i * rate // 16000] for i in range(len(pcm) * 16000 // rate)))
    first = next((i for i, v in enumerate(pcm) if abs(v) > THR), None)
    last = next((i for i in range(len(pcm) - 1, -1, -1) if abs(pcm[i]) > THR), None)
    if first is None:
        raise RuntimeError(f"No audible speech from TTS for {text!r}")
    return pcm[max(0, first - PAD):min(len(pcm), last + 1 + PAD)]

def main():
    if len(sys.argv) != 3:
        sys.exit("usage: wake_synth.py <exe> <outdir>")
    exe, out = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    root = next((p for p in [*exe.parents, Path(__file__).resolve().parents[1], Path.cwd()]
                 if (p / "configs/template.json").is_file()), None)
    if root is None:
        sys.exit("configs/template.json not found")
    cfg = json.loads((root / "configs/template.json").read_text("utf-8-sig"))
    cfg["interaction"]["dialog"]["prompt_file"] = str(root / "configs/dialog_prompt.json")
    cfg["interaction"]["llm"]["api_key"] = "offline"
    rows = ["file\tlabel\ttext\tsource"]
    with tempfile.TemporaryDirectory() as tmp:
        for label, prefix, texts in (("positive", "pos", POS), ("negative", "neg", NEG)):
            d = out / label
            d.mkdir(parents=True, exist_ok=True)
            for i, text in enumerate(texts, 1):
                dst, raw = d / f"synth_{prefix}_{i:02d}.wav", Path(tmp) / f"{prefix}_{i:02d}.wav"
                pcm = synth(exe, root, cfg, text, raw)
                with wave.open(str(dst), "wb") as w:
                    w.setparams((1, 2, 16000, 0, "NONE", "NONE"))
                    w.writeframes(pcm.tobytes())
                rows.append(f"{dst.relative_to(out).as_posix()}\t{label}\t{text}\tsynthetic")
    (out / "manifest.tsv").write_text("\n".join(rows) + "\n", encoding="utf-8")

if __name__ == "__main__":
    main()
