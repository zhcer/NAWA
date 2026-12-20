"""Local hardware smoke test. Uses a loopback model stub, no cloud credentials."""
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
import json
from pathlib import Path
import subprocess
from threading import Thread
import time
import urllib.request
import urllib.error
import tempfile

root=Path(__file__).resolve().parents[1]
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
    import socket
    with socket.socket() as check:
        check.bind(("127.0.0.1",18891))
    with (root/"build/runtime-test.log").open("wb") as log:
        proc=subprocess.Popen([root/"build/nawa.exe","--config",path,"--seconds","15"],cwd=root,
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
            print("idle",before,flush=True)
            print(api("dialog/input",b'{"text":"runtime test"}'),flush=True)
            time.sleep(5)
            after=api("runtime/models")
            print("active",after,observed,flush=True)
            assert before["calls"]["YOLO"]==0 and before["kws_ready"] and before["audio_ready"]
            assert before["calls"]["VAD"]>0 and before["calls"]["表情"]==0
            assert after["calls"]["LLM"]==3
            assert observed==[True,True] and after["calls"]["YOLO"]==1
        finally:
            proc.wait(timeout=40)
            server.shutdown()
        assert proc.returncode==0
