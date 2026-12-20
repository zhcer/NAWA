"""Offline CER benchmark. Provide a UTF-8 reference (utterance_id text) and WAV directories."""
import json, re, statistics, subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
def norm(s):
    return re.sub(r"[^\w]", "", s.lower())

def distance(a,b):
    row=list(range(len(b)+1))
    for i,x in enumerate(a,1):
        prev,row=row,[i]
        for j,y in enumerate(b,1):
            row.append(min(prev[j]+1,row[-1]+1,prev[j-1]+(x!=y)))
    return row[-1]

def compare(ref, folders):
    labels=dict(line.split(maxsplit=1) for line in ref.read_text("utf-8-sig").splitlines() if line.strip())
    files=[w for d in folders for w in sorted(d.glob("*.wav")) if w.stem in labels][:1000]
    assert files
    for name in ["auto","zh","paraformer-zh-small-2024-03-09","paraformer-zh-int8-2025-10-07"]:
        cfg=json.loads((root/"configs/template.json").read_text("utf-8-sig"))
        interaction=cfg["interaction"]
        interaction["dialog"]["prompt_file"]=str(root/"configs/dialog_prompt.json")
        interaction["llm"]["api_key"]="offline"
        asr=interaction["asr"]
        asr.update(secondary_model="", secondary_tokens="")
        if name.startswith("para"):
            folder=root/"models"/name
            if not folder.exists():
                continue
            asr.update(backend="paraformer",model=str(folder/"model.int8.onnx"),tokens=str(folder/"tokens.txt"))
        else:
            asr.update(backend="sensevoice",language=name,model="models/sensevoice.int8.onnx",tokens="models/sensevoice.tokens.txt")
        times=[]
        errors=chars=miss=0
        with tempfile.TemporaryDirectory() as temp:
            profile=Path(temp)/"cfg.json"
            profile.write_text(json.dumps(cfg),"utf8")
            for w in files:
                p=subprocess.run([root/"build/nawa.exe","--config",profile,"--asr",w.resolve()],cwd=root,capture_output=True,timeout=45)
                log=p.stdout.decode("utf8","replace")
                assert p.returncode in (0,1) and "{" in log,(p.returncode,log[-300:],p.stderr[-300:])
                items=json.JSONDecoder().raw_decode(log[log.index("{"):])[0]["utterances"]
                hyp=norm("".join(u["text"] for u in items))
                truth=norm(labels[w.stem])
                miss+=not hyp
                times.append(sum(u["latency_ms"] for u in items))
                errors+=distance(truth,hyp)
                chars+=len(truth)
        print(name,len(files),errors,chars,round(errors/chars*100,2),"empty",miss,"median_ms",statistics.median(times),"p95_ms",sorted(times)[int(.95*len(times))],flush=True)

if __name__=="__main__":
    compare(Path(sys.argv[1]),list(map(Path,sys.argv[2:])))
