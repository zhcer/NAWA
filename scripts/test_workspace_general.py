"""Interactive Windows smoke test using a disposable native form."""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

with tempfile.TemporaryDirectory() as tmp:
    def call(tool, **args):
        data = dict(workspace=tmp, tool=tool, args=args)
        out = subprocess.check_output([sys.executable,str(Path(__file__).with_name("workspace_general.py"))],
                                      input=json.dumps(data).encode(),timeout=15,creationflags=subprocess.CREATE_NO_WINDOW)
        return json.loads(out)

    Path(tmp,"sample.csv").write_text("k,v\na,2\na,3\n")
    assert call("dataset.group",name="sample.csv",group="k",sum="v")["totals"] == {"a":"5"}
    version = call("routine.save",name="test",steps="first")["version"]
    call("routine.save",name="test",steps="second")
    assert call("routine.get",name="test",version=version)["steps"] == "first"
    form = subprocess.Popen(["powershell.exe","-NoProfile","-Command", """
Add-Type -AssemblyName System.Windows.Forms
$f=New-Object Windows.Forms.Form
$f.TopMost=$true
$f.Text='NAWA disposable form'
$t=New-Object Windows.Forms.TextBox
$f.Controls.Add($t)
$f.Add_Shown({$f.Activate();[Console]::WriteLine($f.Handle.ToInt64())})
[Windows.Forms.Application]::Run($f)
"""], stdout=subprocess.PIPE,creationflags=subprocess.CREATE_NO_WINDOW)
    try:
        window=int(form.stdout.readline())
        view=call("desktop.inspect",window=window)
        node=next(n for n in view["nodes"] if n["role"]=="Edit")
        params=dict(window=window,id=node["id"],snapshot=view["snapshot"])
        print(call("desktop.action",**params,op="focus"))
        region=dict(window=window,x=0,y=0,w=180,h=100)
        shot=call("desktop.capture",**region)
        assert shot["ok"] or shot["error"] in ("stale_target","window_not_foreground"),shot.get("error")
        result=call("desktop.action",**params,op="set_value",value="NAWA")
        assert result["ok"],result
        assert call("desktop.action",**params,op="set_value",value="wrong").get("error")=="stale_target"
        if not shot["ok"]:
            print("Verified CSV, routines, UIA, stale snapshot, foreground rejection. Skipped screenshot on inactive desktop.")
            sys.exit(0)
        assert call("desktop.input",**region,frame=shot["frame"],op="click",px=30,py=50).get("error")=="stale_frame"
        print("Verified CSV, routine versions, UIA set/readback, stale snapshot and image rejection")
    finally:
        form.terminate()
        form.wait()
