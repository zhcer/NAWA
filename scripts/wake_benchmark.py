"""Compare baseline/candidate --wake-test metrics on padded 16k wav files."""
import argparse, json, subprocess, tempfile, wave
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FIELDS = ("keyword", "asr", "streamHits", "streamLeadMs", "netReady", "netFrames", "netHits")

def wavs(directory):
    out = []
    if not directory: return out
    for p in sorted(Path(directory).resolve().rglob("*")):
        if p.suffix.lower() != ".wav" or not p.is_file(): continue
        try:
            with wave.open(str(p)) as w: rate = w.getframerate()
        except (OSError, EOFError, wave.Error):
            continue
        if rate == 16000: out.append(p)
    return out

def pad(src, dst):
    with wave.open(str(src)) as a, wave.open(str(dst), "wb") as b:
        b.setparams(a.getparams())
        quiet = b"\x80" if a.getsampwidth() == 1 else b"\x00"
        b.writeframes(a.readframes(a.getnframes()) + quiet * a.getsampwidth() * a.getnchannels() * a.getframerate())
    return dst

def pick(obj, *paths):
    for path in paths:
        cur = obj
        for key in path.split("."):
            if not isinstance(cur, dict) or key not in cur: break
            cur = cur[key]
        else:
            if isinstance(cur, (bool, int, float)) or cur is None: return cur
    return None
def metrics(r):
    lead = pick(r, "streamLeadMs", "stream_lead_ms", "stream.leadMs")
    return {
        "keyword": any(u.get("keyword", False) for u in (r.get("utterances") or [])),
        "asr": pick(r, "asr", "asr_count"),
        "streamHits": pick(r, "streamHits", "stream_hits", "stream.hits"),
        "streamLeadMs": -1 if lead is None else lead,
        "netReady": pick(r, "netReady", "net_ready", "net.ready"),
        "netFrames": pick(r, "netFrames", "net_frames", "net.frames"),
        "netHits": pick(r, "netHits", "net_hits", "net.hits"),
    }

def set_strict(node):
    hit = False
    if isinstance(node, dict):
        for k, v in node.items():
            if k == "strict_wake": node[k] = True; hit = True
            elif set_strict(v): hit = True
    elif isinstance(node, list): hit = any([set_strict(v) for v in node])
    return hit

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--baseline", required=True); ap.add_argument("--candidate", required=True)
    ap.add_argument("--positive"); ap.add_argument("--negative", required=True); ap.add_argument("--out", required=True)
    args = ap.parse_args()
    cfg = json.loads((ROOT / "configs/template.json").read_text("utf-8-sig"))
    cfg["interaction"]["dialog"]["prompt_file"] = str(ROOT / "configs/dialog_prompt.json")
    cfg["interaction"]["llm"]["api_key"] = "offline"
    if not set_strict(cfg): cfg.setdefault("interaction", {}).setdefault("attention", {})["strict_wake"] = True
    cases = [("positive", p) for p in wavs(args.positive)] + [("negative", p) for p in wavs(args.negative)]
    with tempfile.TemporaryDirectory() as tmp:
        profile = Path(tmp) / "cfg.json"
        def invoke(exe, wav):
            profile.write_text(json.dumps(cfg), "utf8")
            try: p = subprocess.run([str(Path(exe).resolve()), "--config", str(profile), "--wake-test", str(wav)], cwd=ROOT, capture_output=True, timeout=45)
            except subprocess.TimeoutExpired: return None, "timeout"
            except OSError: return None, "exec_error"
            log = p.stdout.decode("utf8", "replace")
            if p.returncode not in (0, 1): return None, f"exit_{p.returncode}"
            try: result, _ = json.JSONDecoder().raw_decode(log, log.index("{"))
            except ValueError: return None, "bad_json"
            return (metrics(result), None) if isinstance(result, dict) else (None, "bad_json")
        rows = []
        for i, (kind, wav) in enumerate(cases):
            b, be = invoke(args.baseline, pad(wav, Path(tmp) / f"{i}.wav"))
            c, ce = invoke(args.candidate, Path(tmp) / f"{i}.wav")
            errors = {k: e for k, e in (("baseline", be), ("candidate", ce)) if e}
            diffs = [k for k in FIELDS if b[k] != c[k]] if b and c else []
            status = "both_error" if len(errors) == 2 else "baseline_error" if be else "candidate_error" if ce else "diff" if diffs else "ok"
            row = {"kind": kind, "file": str(wav), "status": status, "baseline": b, "candidate": c, "diffs": diffs}
            if errors: row["errors"] = errors
            rows.append(row)
    def vs(name, k):
        sub = [r for r in rows if r["kind"] == k]
        return {"samples": len(sub), "hits": sum(bool(r[name]["keyword"]) for r in sub if r[name]),
                "errors": sum(r[name] is None for r in sub)}
    summary = {v: {k: vs(v, k) for k in ("positive", "negative")} for v in ("baseline", "candidate")}
    Path(args.out).parent.mkdir(parents=True, exist_ok=True)
    Path(args.out).write_text(json.dumps({"summary": summary, "cases": rows}, ensure_ascii=False, indent=2), "utf8")
    for v in ("baseline", "candidate"):
        print(v, " ".join(f"{k}: samples={x['samples']} hits={x['hits']} errors={x['errors']}" for k, x in summary[v].items()))
if __name__ == "__main__":
    main()
