"""Offline real ZipVoice -> VAD -> KWS -> optional speaker -> SenseVoice."""
import array
import json
import subprocess
import tempfile
import wave
from pathlib import Path

root=Path(__file__).resolve().parents[1]
exe=root/"build/nawa_demo.exe"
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
    positive=generate("positive","娜娃，帮我整理今天的工作。")
    negative=generate("negative","今天下午要开会，请准备好相关资料。")
    def check(wav,asr,rejected=0):
        result=invoke("--wake-test",wav)
        print(wav.name,result["kws"],result["asr"],result["speaker_rejected"])
        assert result["kws"]>0 and result["asr"]==asr and result["speaker_rejected"]==rejected
    check(positive,1)
    check(negative,0)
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
