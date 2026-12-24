"""Baseline/candidate positive-control check for real Chinese wake WAVs."""
import argparse, json, subprocess, sys, tempfile, wave
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
WAV_DIR = ROOT / "models" / "kws" / "test_wavs"
TIMEOUT = 45

def parse_json(raw):
    text = raw.decode("utf-8", "replace")
    decoder = json.JSONDecoder()
    pos = text.find("{")
    while pos >= 0:
        try:
            obj, _ = decoder.raw_decode(text, pos)
        except json.JSONDecodeError:
            pos = text.find("{", pos + 1)
            continue
        if isinstance(obj, dict):
            return obj
        pos = text.find("{", pos + 1)
    raise ValueError("no JSON object in stdout")

def invoke(exe, profile, wav):
    try:
        proc = subprocess.run(
            [str(exe), "--config", str(profile), "--wake-test", str(wav)],
            cwd=ROOT, capture_output=True, timeout=TIMEOUT,
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        return None, str(exc)
    try:  # 成功退出看 JSON，不以进程返回码判定
        return parse_json(proc.stdout), ""
    except Exception as exc:
        tail = proc.stderr.decode("utf-8", "replace").strip()[-200:]
        return None, f"{exc}; returncode={proc.returncode}; stderr={tail}"

def padded_wav(src, dst):
    with wave.open(str(src), "rb") as wav:
        fmt = (wav.getnchannels(), wav.getsampwidth(), wav.getframerate(), wav.getcomptype())
        if fmt != (1, 2, 16000, "NONE"):
            raise ValueError(f"expected mono 16k PCM16, got {fmt}")
        pcm = wav.readframes(wav.getnframes())
    with wave.open(str(dst), "wb") as wav:
        wav.setparams((1, 2, 16000, 0, "NONE", "NONE"))
        wav.writeframes(pcm + bytes(32000))  # 原样补 1 秒尾静音

def print_row(label, exe, status, hit, stream_hits, asr, lead, rejected=0, error=""):
    if status == "ERROR":
        print(f"  {label} file={exe.name} status=ERROR(异常) hit=NO streamHits=- asr=- streamLeadMs=- error={error}")
    else:
        print(f"  {label} file={exe.name} status={status} hit={'YES' if hit else 'NO'} "
              f"streamHits={stream_hits} asr={asr} streamLeadMs={lead} speaker_rejected={rejected}")

def main(argv=None):
    parser = argparse.ArgumentParser(description="Wake positive control: baseline.exe candidate.exe")
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path)
    args = parser.parse_args(argv)
    exes = (("baseline", args.baseline.expanduser().resolve()),
            ("candidate", args.candidate.expanduser().resolve()))
    wavs = sorted(WAV_DIR.glob("*.wav"))
    if not wavs:
        print(f"ERROR(异常): no WAVs in {WAV_DIR}", file=sys.stderr); return 2
    kw_file = next((p for p in (WAV_DIR / "test_keywords.txt", WAV_DIR.parent / "test_keywords.txt") if p.is_file()), None)
    if kw_file is None: print("ERROR(异常): test_keywords.txt not found", file=sys.stderr); return 2
    try:
        cfg = json.loads((ROOT / "configs/template.json").read_text("utf-8-sig"))
        cfg["interaction"]["dialog"]["prompt_file"] = str(ROOT / "configs/dialog_prompt.json")
        cfg["interaction"]["llm"]["api_key"] = "offline"
        cfg["interaction"]["asr"]["keywords"] = kw_file.read_text("utf-8-sig")  # 原文，仅临时配置
    except (OSError, ValueError, KeyError, TypeError) as exc:
        print(f"ERROR(异常): invalid config/keywords: {exc}", file=sys.stderr); return 2
    print(f"baseline: {exes[0][1].name} ({exes[0][1]}) | candidate: {exes[1][1].name} ({exes[1][1]})")
    stats = {label: {"total": 0, "hit": 0, "miss": 0, "rejected": 0, "error": 0, "streamHits": 0, "asr": 0} for label, _ in exes}
    per_hit = {"baseline": {}, "candidate": {}}
    with tempfile.TemporaryDirectory(prefix="wake-control-") as tmp:
        tmp = Path(tmp); profile = tmp / "temporary_config.json"
        profile.write_text(json.dumps(cfg, ensure_ascii=False), encoding="utf-8")
        for wav in wavs:
            work = tmp / wav.name; print(f"\n[{wav.name}]")
            try:
                padded_wav(wav, work)
            except Exception as exc:
                print(f"  audio ERROR(异常): {exc}")
                for label, exe in exes:
                    stats[label]["total"] += 1; stats[label]["error"] += 1
                    print_row(label, exe, "ERROR", False, 0, 0, -1, error=f"audio: {exc}")
                continue
            for label, exe in exes:
                s = stats[label]; s["total"] += 1
                result, error = invoke(exe, profile, work)
                if error:
                    s["error"] += 1; print_row(label, exe, "ERROR", False, 0, 0, -1, error=error); continue
                try:
                    hit = any(u.get("keyword") for u in result["utterances"])
                    rejected = int(result.get("speaker_rejected", 0) or 0)
                    stream_hits = int(result.get("streamHits", 0) or 0)
                    asr = int(result.get("asr", 0) or 0)
                    lead = result.get("streamLeadMs", -1); lead = -1 if lead is None else lead
                except Exception as exc:
                    s["error"] += 1
                    print_row(label, exe, "ERROR", False, 0, 0, -1, error=f"bad result JSON: {exc}")
                    continue
                status = "REJECTED" if rejected else ("HIT" if hit else "MISS"); per_hit[label][wav.name] = hit
                s["streamHits"] += stream_hits; s["asr"] += asr
                if status == "REJECTED": s["rejected"] += 1
                elif hit: s["hit"] += 1
                else: s["miss"] += 1
                print_row(label, exe, status, hit, stream_hits, asr, lead, rejected)
    print("\n=== 统计 / summary ===")
    for label, exe in exes:
        s = stats[label]; print(f"{label} ({exe.name}): total={s['total']} hit={s['hit']} miss={s['miss']} rejected={s['rejected']} error={s['error']} streamHits_total={s['streamHits']} asr_total={s['asr']}")
    print("status: HIT=命中, MISS=未命中, REJECTED=明确拒绝(speaker_rejected>0), ERROR=异常")
    missing = [w.name for w in wavs if per_hit["baseline"].get(w.name) and per_hit["candidate"].get(w.name) is False]
    print("旧版命中新版漏检列表: " + (", ".join(missing) if missing else "(无)"))
    print(f"旧版命中新版漏检总数: {len(missing)}")
    ok = all(s["error"] == 0 for s in stats.values()) and not missing and stats["candidate"]["streamHits"] > 0
    return 0 if ok else 1

if __name__ == "__main__": sys.exit(main())
