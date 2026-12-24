"""Local hardware smoke test. Uses a loopback model stub, no cloud credentials."""
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
from threading import Thread
import time
import urllib.request
import urllib.error
import tempfile

root=Path(__file__).resolve().parents[1]
exe=Path(os.environ.get("NAWA_EXE") or root/"build/nawa.exe").expanduser().resolve()
observed=[]
class Model(BaseHTTPRequestHandler):
    def do_POST(self):
        body=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        result=json.loads(body["messages"][-1]["content"]) if body["messages"][-1]["content"].startswith("{") else {}
        if "observation" in result:
            observed.append(result["observation"]["ok"])
        intent=dict(act="answer",reply="检查结束",confidence=.98,slots={},plan=[])
        if len(observed)<2:
            tool=["perception.objects","perception.face"][len(observed)]
            intent.update(act="request_action",slots=dict(action=tool),plan=[dict(op="tool",name=tool,args={})])
        self.send_response(200)
        self.end_headers()
        self.wfile.write(json.dumps(dict(choices=[dict(message=dict(content=json.dumps(intent)),finish_reason="stop")])).encode())

with tempfile.TemporaryDirectory() as tmp,ThreadingHTTPServer(("127.0.0.1",0),Model) as server:
    Thread(target=server.serve_forever,daemon=True).start()
    cfg=json.loads((root/"configs/template.json").read_text("utf-8-sig"))
    cfg["preview"]["http_port"]=18891
    c=cfg["interaction"]
    c["llm"].update(api_key="local",base_url=f"http://127.0.0.1:{server.server_port}",proxy="")
    c["memory"]={"enabled":False}
    c["dialog"]["prompt_file"]=str(root/"configs/dialog_prompt.json")
    c["asr"].update(strict_wake=True,adaptive_vision=True)
    c["voice_clone"]["startup_voice"]="builtin"
    path=Path(tmp)/"test.json"
    path.write_text(json.dumps(cfg),"utf8")
    def api(route,data=None):
        req=urllib.request.Request("http://127.0.0.1:18891/api/"+route,data=data,headers={"Content-Type":"application/json"})
        with urllib.request.build_opener(urllib.request.ProxyHandler({})).open(req,timeout=1) as r:
            return json.load(r)
    def status(state):
        return dict(ready=(state.get("kws_ready"),state.get("audio_ready")),calls=state.get("calls"),
                    **{key:state.get(key) for key in ("streamHits","streamLeadMs","netReady","netProfile","netVersion","netScore","netFrames","netEnabled","netHits") if key in state})
    import socket
    with socket.socket() as check:
        check.bind(("127.0.0.1",18891))
    with (root/"build/runtime-test.log").open("wb") as log:
        proc=subprocess.Popen([exe,"--config",path,"--backend","cpu","--seconds","15"],cwd=root,
                              stdout=log,stderr=subprocess.STDOUT)
        try:
            for i in range(60):
                if proc.poll() is not None: raise RuntimeError("See build/runtime-test.log")
                try:
                    before=api("runtime/models")
                    if before["kws_ready"] and before["calls"]["VAD"]>0: break
                except OSError: pass
                time.sleep(.25)
            time.sleep(2)
            before=api("runtime/models")
            for route,data in [("workspace/tasks",None),("workspace/schedules",None),("workspace/resume",b"{}")]:
                try:
                    api(route,data)
                except urllib.error.HTTPError as error:
                    assert error.code==404,error
                else:
                    raise AssertionError("Retired route still active: "+route)
            print("idle",status(before),flush=True)
            dialog=api("dialog/input",b'{"text":"runtime test"}')
            print("dialog",sorted(dialog) if isinstance(dialog,dict) else type(dialog).__name__,flush=True)
            time.sleep(5)
            after=api("runtime/models")
            print("active",status(after),"observed",observed,flush=True)
            stream_keys=("streamHits","streamLeadMs","netReady","netProfile","netVersion","netScore","netFrames","netEnabled","netHits")
            missing={label:[key for key in stream_keys if key not in snapshot]
                     for label,snapshot in (("idle",before),("active",after))}
            assert not any(missing.values()),("runtime/models missing fields",missing,"idle",status(before),"active",status(after))
            assert before["calls"]["YOLO"]==0 and before["kws_ready"] and before["audio_ready"]
            assert before["calls"]["VAD"]>0 and before["calls"]["表情"]==0
            assert after["calls"]["LLM"]==3
            assert observed==[True,True] and after["calls"]["YOLO"]==1
        finally:
            proc.wait(timeout=40)
            server.shutdown()
        assert proc.returncode==0
log_path=root/"build/runtime-test.log"
log_text=log_path.read_text("utf8","replace")
resets=log_text.count("recognizer reset: input discontinuity")
overflows=log_text.count("recognition queue overflow")
print("runtime-log","input_resets",resets,"queue_overflows",overflows,flush=True)
assert resets<=5 and overflows==0,("runtime-log health check failed",str(log_path),resets,overflows)
