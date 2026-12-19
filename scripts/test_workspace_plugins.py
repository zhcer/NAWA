"""Live LLM + two independent desktop apps. Requires interactive Windows."""
import json
import secrets
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path
from test_workspace_cross_app import ROOT, run

source = """
Add-Type -AssemblyName System.Windows.Forms
$f=New-Object Windows.Forms.Form
$f.Text='Dispatch'
$t=New-Object Windows.Forms.TextBox
$t.Text='TOKEN'
$t.ReadOnly=$true
$f.Controls.Add($t)
$f.Add_Shown({[Console]::WriteLine($f.Handle.ToInt64())})
[Windows.Forms.Application]::Run($f)
"""
target = """
Add-Type -AssemblyName PresentationFramework
$f=New-Object Windows.Window
$f.Title='Receipt'
$f.Width=350
$f.Height=150
$t=New-Object Windows.Controls.TextBox
$f.Content=$t
$t.Add_TextChanged({[IO.File]::WriteAllText('OUTPUT',$t.Text)})
$f.Add_ContentRendered({[Console]::WriteLine((New-Object Windows.Interop.WindowInteropHelper($f)).Handle.ToInt64())})
$f.ShowDialog()
"""
if __name__ == "__main__":
    token = secrets.token_hex(5)
    with tempfile.TemporaryDirectory() as tmp:
        home=Path(tmp)/"work"
        home.mkdir()
        output=home/"receipt.out"
        config=json.loads((ROOT/"configs/local.json").read_text("utf-8-sig"))
        c=config["interaction"]
        c["workspace"]=dict(enabled=True,plugins=[],desktop_enabled=True,vision_enabled=False,
                            directory=str(home),adapter_directory=str(ROOT/"scripts"),max_steps=24)
        c["memory"]={"enabled":False}
        c["tts"]["engine"]="none"
        c["dialog"]["prompt_file"]=str(ROOT/"configs/dialog_prompt.json")
        profile=Path(tmp)/"profile.json"
        profile.write_text(json.dumps(config),"utf8")
        apps=[]
        try:
            handles=[]
            for code in [source.replace("TOKEN",token),target.replace("OUTPUT",str(output).replace("'","''"))]:
                app=subprocess.Popen(["powershell.exe","-STA","-NoProfile","-Command",code],
                    stdout=subprocess.PIPE,creationflags=subprocess.CREATE_NO_WINDOW)
                apps.append(app)
                handles.append(int(app.stdout.readline()))
            goal=(f"先查询能力目录并展开桌面和工作区能力。从 Dispatch 窗口 {handles[0]} 读取文本框的发货编号，"
                  f"原样填写到 Receipt 窗口 {handles[1]} 的文本框，重新观察确认，再在工作区创建 receipt.txt "
                  "仅写该编号并回读。只操作这两个指定窗口。")
            run(str(Path(sys.argv[1]).resolve()),profile,"--say",goal)
            db=sqlite3.connect(home/".nawa/workspace-tasks.sqlite")
            state,steps=db.execute("select state,steps from workspace_tasks order by rowid desc limit 1").fetchone()
            db.close()
            steps=json.loads(steps)
            names=[s["tool"] for s in steps]
            print(state,names)
            assert state=="reported" and set(names)<=set(["capability.list","capability.describe","desktop.inspect",
                "desktop.action","workspace.create","workspace.read","workspace.list"]),steps
            assert "capability.describe" in names and names.count("desktop.inspect")>=3
            assert names.count("desktop.action")==1 and "workspace.read" in names
            assert output.read_text("utf8")==token==(home/"receipt.txt").read_text("utf8").strip()
            print("Verified WinForms -> WPF -> file",token)
        finally:
            for app in apps:
                app.terminate()
                app.wait()
