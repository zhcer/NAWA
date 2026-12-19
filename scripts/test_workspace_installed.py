"""Opt-in Windows acceptance with real 7-Zip File Manager and Notepad."""
import json
import os
import secrets
import sqlite3
import subprocess
import tempfile
import time
from contextlib import closing
from pathlib import Path

from pywinauto import Desktop
from test_workspace_cross_app import ROOT, run


def find_window(title):
    for _ in range(40):
        wins = [w for w in Desktop(backend="uia").windows() if title in w.window_text()]
        if len(wins) == 1:
            return wins[0]
        time.sleep(.25)
    raise RuntimeError("Expected a unique visible test document")


def main():
    cfg = json.loads((ROOT/"configs/local.json").read_text("utf-8-sig"))
    c = cfg["interaction"]
    assert c["workspace"]["plugins"] == []
    receipt = ROOT/"build/NAWA-receipt.txt"
    if not receipt.exists():
        receipt.write_text("PENDING","utf8")
    if not any(receipt.name in w.window_text() for w in Desktop(backend="uia").windows()):
        subprocess.Popen(["notepad.exe",str(receipt)])
    dest = find_window(receipt.name)
    doc, = dest.descendants(control_type="Document")
    before = doc.iface_value.CurrentValue
    assert before.strip()=="PENDING", "Use a clean test document"
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        work = base/"workspace"
        work.mkdir()
        source = base/"NAWA-orders"
        source.mkdir()
        token = secrets.token_hex(4)
        (source/f"Invoice-{secrets.token_hex(4)}.txt").write_text("sample","utf8")
        (source/f"Shipping-{secrets.token_hex(4)}.txt").write_text("sample","utf8")
        (source/f"Order-{token}.txt").write_text("sample","utf8")
        subprocess.Popen([r"C:\Program Files\7-Zip\7zFM.exe",str(source)])
        src = find_window(str(source))
        try:
            os.environ["NAWA_DESKTOP_PIDS"] = f"{src.process_id()},{dest.process_id()}"
            os.environ["NAWA_DESKTOP_ROLES"] = "ListItem,Document,DataItem,Edit"
            c["workspace"].update(directory=str(work),adapter_directory=str(ROOT/"scripts"),
                                  applications=[],schedule_enabled=False,vision_enabled=False)
            c["memory"]={"enabled":False}
            c["tts"]["engine"]="none"
            c["dialog"]["prompt_file"]=str(ROOT/"configs/dialog_prompt.json")
            profile=base/"profile.json"
            profile.write_text(json.dumps(cfg),"utf8")
            goal="请把 7-Zip 的 NAWA-orders 里 Order 订单文件名中的唯一编号（不含发票和物流编号）填到记事本 NAWA-receipt.txt 的正文。正文只保留编号，不含前缀和扩展名，不用保存。"
            run(str(ROOT/"build/nawa_demo.exe"),profile,"--say",goal)
            with closing(sqlite3.connect(work/".nawa/workspace-tasks.sqlite")) as db:
                state,steps=db.execute("select state,steps from workspace_tasks order by rowid desc limit 1").fetchone()
            steps=json.loads(steps)
            names=[s["tool"] for s in steps]
            print(state, [(s["tool"],s.get("error",s.get("effect",""))) for s in steps])
            assert doc.iface_value.CurrentValue.rstrip("\r\n")==token, steps
            assert all(s.get("effect")!="unknown" for s in steps)
            assert state=="reported" and "desktop.windows" in names and names.count("desktop.inspect")>=2
            assert set(names)<= {"workspace.list","capability.list","capability.describe","desktop.windows","desktop.inspect","desktop.action"}
            assert sum(s.get("effect")=="value_verified" for s in steps)==1
            print("Verified 7-Zip -> Notepad",token)
        finally:
            if str(source) in src.window_text():
                src.close()
            if receipt.name in dest.window_text() and doc.iface_value.CurrentValue.strip()==token:
                doc.iface_value.SetValue(before)


if __name__=="__main__":
    main()
