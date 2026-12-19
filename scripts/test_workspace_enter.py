"""Exercise generic UIA on a disposable installed Edge window."""
import json
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from threading import Thread
from pywinauto import Desktop

hits = []
class Page(BaseHTTPRequestHandler):
    def do_GET(self):
        hits.append(self.path)
        self.send_response(200)
        self.end_headers()
        self.wfile.write(f"<title>Navigation-{server.server_port}</title>".encode())

with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp, ThreadingHTTPServer(("127.0.0.1",0),Page) as server:
    Thread(target=server.serve_forever,daemon=True).start()
    edge = subprocess.Popen([r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
        "--user-data-dir="+tmp,"--no-first-run","--disable-first-run-ui","--force-renderer-accessibility",f"http://127.0.0.1:{server.server_port}/start"])
    win=None
    try:
        for _ in range(40):
            wins=[w for w in Desktop(backend="uia").windows() if f"Navigation-{server.server_port}" in w.window_text() and w.rectangle().width()>500]
            if wins:
                win=wins[0]
                break
            time.sleep(.25)
        assert win
        time.sleep(1)
        def call(tool,**args):
            req=dict(workspace=tmp,tool="desktop."+tool,args=dict(window=win.handle,**args))
            return json.loads(subprocess.check_output([sys.executable,str(Path(__file__).with_name("workspace_general.py"))],
                input=json.dumps(req).encode(),timeout=20,creationflags=subprocess.CREATE_NO_WINDOW))
        def address():
            for offset in range(0,120,30):
                view=call("inspect",offset=offset)
                assert view["ok"],view
                for n in view["nodes"]:
                    if n["role"]=="Edit" and "set_value" in n["ops"]:
                        print(n["role"],n["ops"])
                        return dict(snapshot=view["snapshot"],id=n["id"],offset=offset)
                if offset+30>=view["total"]:
                    break
            raise RuntimeError("Missing editable control")
        url=f"http://127.0.0.1:{server.server_port}/verified"
        a=address()
        result=call("action",op="set_value",value=url,**a)
        assert result["ok"],result
        a=address()
        rejected=call("action",op="invoke",**a)
        assert rejected.get("effect")=="rejected",rejected
        a=address()
        import win32gui
        print("foreground",win32gui.GetForegroundWindow(),win.handle)
        result=call("action",op="enter",**a)
        assert result["ok"],result
        time.sleep(1)
        assert hits.count("/verified")==1,hits
        print("PASS rejected invoke, verified Enter navigation")
    finally:
        if win:
            win.close()
        server.shutdown()
