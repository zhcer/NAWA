"""Offline real ZipVoice -> VAD -> KWS -> optional speaker -> local ASR."""
import array
import json
import os
import subprocess
import tempfile
import wave
from pathlib import Path

root=Path(__file__).resolve().parents[1]
exe=Path(os.environ.get("NAWA_EXE") or root/"build/nawa.exe").expanduser().resolve()
fixtures=Path(os.environ["NAWA_WAKE_FIXTURES"]).expanduser().resolve() if os.environ.get("NAWA_WAKE_FIXTURES") else None
with tempfile.TemporaryDirectory() as tmp:
    cfg=json.loads((root/"configs/template.json").read_text("utf-8-sig"))
    cfg["interaction"]["dialog"]["prompt_file"]=str(root/"configs/dialog_prompt.json")
    cfg["interaction"]["llm"]["api_key"]="offline"
    profile=Path(tmp)/"cfg.json"
    def invoke(*args):
        profile.write_text(json.dumps(cfg),"utf8")
        p=subprocess.run([exe,"--config",profile,*args],cwd=root,capture_output=True,timeout=45)
        log=p.stdout.decode("utf8","replace")
        assert p.returncode in (0,1) and "{" in log, (p.returncode,log[-300:])
        return json.loads(log[log.index("{"):])
    def generate(name,text):
        path=Path(tmp)/(name+".wav")
        invoke("--tts",text,"--tts-out",path)
        with wave.open(str(path)) as wav:
            pcm=array.array("h",wav.readframes(wav.getnframes()))
            rate=wav.getframerate()
        with wave.open(str(path),"wb") as wav:
            wav.setparams((1,2,16000,0,"NONE","NONE"))
            wav.writeframes(array.array("h",(pcm[i*rate//16000] for i in range(len(pcm)*16000//rate))).tobytes()+bytes(32000))
        return path
    def fixture(name,text):
        if fixtures:
            path=fixtures/(name+".wav")
            if path.is_file():
                print("fixture",path)
                return path
        return generate(name,text)
    positive=fixture("positive","娜娃，帮我整理今天的工作。")
    negative=fixture("negative","今天下午要开会，请准备好相关资料。")
    def check(wav,asr,rejected=0):
        result=invoke("--wake-test",wav)
        print(wav.name,result["kws"],result["asr"],result["speaker_rejected"])
        assert result["kws"]>0 and result["asr"]==asr and result["speaker_rejected"]==rejected
    check(positive,1)
    check(negative,0)
    single=fixture("name","娜娃")
    repeat=Path(tmp)/"repeat.wav"
    with wave.open(str(single)) as a,wave.open(str(repeat),"wb") as out:
        out.setparams(a.getparams())
        out.writeframes(a.readframes(a.getnframes())*2)
    result=invoke("--wake-test",repeat)
    assert len(result["utterances"])==2 and result["asr"]==0 and all(
        u["wake_only"] and u["voice_event"]["transcript"] is None and u["last_token_ms"]>=0 for u in result["utterances"]),result
    stream_hits=result.get("streamHits")
    print(repeat.name,"streamHits",stream_hits,result)
    assert isinstance(stream_hits,int) and stream_hits>=1, (
        "streamHits>=1 expected for two identical wake words 1s apart",repeat.name,stream_hits,result)
    brief=fixture("brief","娜娃，停")
    result=invoke("--wake-test",brief)
    assert result["utterances"] and not result["utterances"][0]["wake_only"],result
    if (root/cfg["interaction"]["asr"]["model"]).exists():
        assert result["asr"]==2 and result["utterances"][0]["alternate_ms"]>=0,result
        cfg["interaction"]["asr"]["capture_sample"]=True
        replay=invoke("--wake-test",single)
        assert {r["backend"] for r in replay["sample_comparison"]}=={"paraformer","sensevoice"}
        cfg["interaction"]["asr"]["capture_sample"]=False
        model=cfg["interaction"]["asr"]["model"]
        cfg["interaction"]["asr"]["model"]="missing.onnx"
        check(positive,1)
        cfg["interaction"]["asr"]["model"]=model
    combined=Path(tmp)/"conversation.wav"
    with wave.open(str(positive)) as a,wave.open(str(negative)) as b,wave.open(str(combined),"wb") as out:
        out.setparams(a.getparams())
        out.writeframes(a.readframes(a.getnframes())+b.readframes(b.getnframes()))
    check(combined,2)
    cfg["interaction"]["attention"]["conversation_window_ms"]=300
    check(combined,1)
    if (root/"models/speaker.onnx").exists():
        cfg["interaction"]["asr"]["speaker_reference"]=str(positive)
        check(positive,1)
        cfg["interaction"]["asr"]["speaker_reference"]=str(root/"models/kws/test_wavs/0.wav")
        check(positive,0,1)
