"""E2E wakenet checks: missing/corrupt fallback, shadow netReady/netFrames, enabled wake."""
import argparse, json, shutil, subprocess, tempfile, wave
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
KWS_TEXT = "x iǎo ài t óng x ué @control"
def pad_wav(src, dst):
    with wave.open(str(src)) as a, wave.open(str(dst), "wb") as b:
        b.setparams(a.getparams())
        quiet = b"\x80" if a.getsampwidth() == 1 else b"\x00"
        b.writeframes(a.readframes(a.getnframes()) + quiet * a.getsampwidth() * a.getnchannels() * a.getframerate())
    return dst
def replace_key(node, key, value):
    hits = 0
    if isinstance(node, dict):
        for k, v in list(node.items()):
            if k == key:
                node[k] = [value] if isinstance(v, list) else value; hits += 1
            else:
                hits += replace_key(v, key, value)
    elif isinstance(node, list):
        for v in node: hits += replace_key(v, key, value)
    return hits
def set_strict(node):
    hit = False
    if isinstance(node, dict):
        for k, v in node.items():
            if k == "strict_wake": node[k] = True; hit = True
            elif set_strict(v): hit = True
    elif isinstance(node, list):
        hit = any([set_strict(v) for v in node])
    return hit
def pick(obj, *paths):
    for path in paths:
        cur = obj
        for key in path.split("."):
            if not isinstance(cur, dict) or key not in cur: break
            cur = cur[key]
        else:
            if isinstance(cur, (bool, int, float)) or cur is None: return cur
    return None
def woke(result):
    return any(bool(u.get("keyword")) for u in (result.get("utterances") or []) if isinstance(u, dict))
def run(exe, cfg_path, wav):
    try:
        p = subprocess.run([str(exe), "--config", str(cfg_path), "--wake-test", str(wav)], cwd=ROOT, capture_output=True, timeout=60)
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise AssertionError(f"failed to run exe: {exc}")
    log = p.stdout.decode("utf8", "replace")
    if p.returncode not in (0, 1): raise AssertionError(f"unexpected exit {p.returncode}: {log[-500:]}")
    try:
        result, _ = json.JSONDecoder().raw_decode(log, log.index("{"))
    except ValueError:
        raise AssertionError(f"missing JSON result: {log[-500:]}")
    if not isinstance(result, dict): raise AssertionError("wake-test result is not a JSON object")
    return result
def copy_kws_files(src, dst):
    for token in ("encoder", "decoder", "joiner", "tokens"):
        matches = sorted(p for p in src.rglob("*") if p.is_file() and token in p.name.lower())
        if not matches: raise AssertionError(f"missing {token} file under {src}")
        shutil.copy2(matches[0], dst / matches[0].name)
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("exe"); ap.add_argument("model"); ap.add_argument("positive")
    args = ap.parse_args()
    exe, model, positive = Path(args.exe).resolve(), Path(args.model).resolve(), Path(args.positive).resolve()
    cfg = json.loads((ROOT / "configs/template.json").read_text("utf-8-sig"))
    cfg["interaction"]["dialog"]["prompt_file"] = str(ROOT / "configs/dialog_prompt.json")
    cfg["interaction"]["llm"]["api_key"] = "offline"
    if not set_strict(cfg): cfg.setdefault("interaction", {}).setdefault("attention", {})["strict_wake"] = True
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        kws_dir = tmp / "kws"; kws_dir.mkdir()
        copy_kws_files(ROOT / "models/kws", kws_dir)
        wake_dir = kws_dir / "wakenet"; wake_dir.mkdir()
        active, v1 = wake_dir / "active.json", wake_dir / "v1.onnx"
        shutil.copy2(model, v1)
        if not replace_key(cfg, "keywords", KWS_TEXT):
            cfg.setdefault("interaction", {}).setdefault("attention", {})["keywords"] = KWS_TEXT
        if not replace_key(cfg, "kws_dir", str(kws_dir)):
            cfg.setdefault("interaction", {}).setdefault("attention", {})["kws_dir"] = str(kws_dir)
        cfg_path = tmp / "config.json"
        cfg_path.write_text(json.dumps(cfg, ensure_ascii=False), "utf8")
        wav = pad_wav(positive, tmp / "positive_padded.wav")
        def set_active(enabled):
            active.write_text(json.dumps({"model": "v1.onnx", "threshold": 0.98, "enabled": enabled, "similarity": 0.8, "version": 1}), "utf8")
        def hits(r): return pick(r, "netHits", "net_hits", "net.hits") or 0
        # 1. missing active.json -> safe fallback
        r = run(exe, cfg_path, wav)
        assert not woke(r) and hits(r) == 0, r
        # 2. corrupted model -> safe fallback
        set_active(True); v1.write_bytes(b"not-a-valid-onnx-model")
        r = run(exe, cfg_path, wav)
        assert not woke(r) and hits(r) == 0, r
        # 3. shadow mode -> net runs but no wake
        shutil.copy2(model, v1); set_active(False)
        r = run(exe, cfg_path, wav)
        assert bool(pick(r, "netReady", "net_ready", "net.ready")) and (pick(r, "netFrames", "net_frames", "net.frames") or 0) > 0 and not woke(r), r
        # 4. enabled -> neural wake fires and utterance carries keyword
        set_active(True)
        r = run(exe, cfg_path, wav)
        assert hits(r) > 0 and woke(r), r
        print("PASS: missing/corrupt fallback, shadow netReady/netFrames, enabled wake")
if __name__ == "__main__":
    main()
