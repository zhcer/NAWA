"""Opt-in acceptance test using the configured model, real Edge and temporary Office files."""
import argparse
from contextlib import closing
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import secrets
import sqlite3
import subprocess
import tempfile
from threading import Thread
import time
from zipfile import ZipFile
from xml.etree import ElementTree

ROOT = Path(__file__).resolve().parents[1]
S = "http://schemas.openxmlformats.org/spreadsheetml/2006/main"
W = "http://schemas.openxmlformats.org/wordprocessingml/2006/main"
REL = "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
PKG = "http://schemas.openxmlformats.org/package/2006/relationships"


def office_fixtures(workspace):
    types = "http://schemas.openxmlformats.org/package/2006/content-types"
    spreadsheet = "application/vnd.openxmlformats-officedocument.spreadsheetml"
    word = "application/vnd.openxmlformats-officedocument.wordprocessingml"
    for file, main, content_type, extra in (
        ("report.xlsx", "xl/workbook.xml", spreadsheet + ".sheet.main+xml",
         [("xl/worksheets/sheet1.xml", spreadsheet + ".worksheet+xml")]),
        ("brief.docx", "word/document.xml", word + ".document.main+xml", []),
    ):
        with ZipFile(workspace / file, "w") as z:
            parts = [(main, content_type), *extra]
            overrides = "".join(f'<Override PartName="/{part}" ContentType="{kind}"/>' for part,kind in parts)
            z.writestr("[Content_Types].xml",f'<Types xmlns="{types}"><Default Extension="rels" '
                       f'ContentType="application/vnd.openxmlformats-package.relationships+xml"/>{overrides}</Types>')
            z.writestr("_rels/.rels",f'<Relationships xmlns="{PKG}"><Relationship Id="rId1" '
                       f'Type="{REL}/officeDocument" Target="{main}"/></Relationships>')
            if file.endswith(".xlsx"):
                z.writestr(main,f'<workbook xmlns="{S}" xmlns:r="{REL}"><sheets><sheet name="Report" '
                           'sheetId="1" r:id="rId1"/></sheets></workbook>')
                z.writestr("xl/_rels/workbook.xml.rels",f'<Relationships xmlns="{PKG}"><Relationship Id="rId1" '
                           f'Type="{REL}/worksheet" Target="worksheets/sheet1.xml"/></Relationships>')
                z.writestr("xl/worksheets/sheet1.xml",f'<worksheet xmlns="{S}"><sheetData><row r="1">'
                           '<c r="A1" t="inlineStr"><is><t>Count</t></is></c>'
                           '<c r="B1"><v>0</v></c></row></sheetData></worksheet>')
            else:
                z.writestr(main,f'<w:document xmlns:w="{W}"><w:body><w:p>'
                           '<w:r><w:rPr><w:b/></w:rPr><w:t>PEND</w:t></w:r>'
                           '<w:r><w:t>ING</w:t></w:r></w:p><w:sectPr/></w:body></w:document>')


def run(exe, profile, *args):
    result = subprocess.run([exe,"--config",str(profile),*args],
                            cwd=profile.parent,capture_output=True,timeout=105)
    output = (result.stdout+result.stderr).decode("utf-8",errors="replace")
    lines = [line for line in output.splitlines() if "[dialog] act=" in line or "intent warnings:" in line]
    print("\n".join(lines),flush=True)
    if result.returncode:
        raise RuntimeError(output[-1600:])


def verify_files(workspace, value):
    with ZipFile(workspace / "report.xlsx") as z:
        assert z.testzip() is None
        tree = ElementTree.fromstring(z.read("xl/worksheets/sheet1.xml"))
        assert tree.find(f".//{{{S}}}c[@r='B1']/{{{S}}}v").text == str(value)
    with ZipFile(workspace / "brief.docx") as z:
        assert z.testzip() is None
        tree = ElementTree.fromstring(z.read("word/document.xml"))
        assert "".join(t.text or "" for t in tree.iter(f"{{{W}}}t")) == f"Verified {value}"
        assert tree.find(f".//{{{W}}}b") is not None


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config",type=Path,default=ROOT/"configs/local.json")
    parser.add_argument("--exe",type=Path,default=ROOT/"build/nawa_demo.exe")
    args=parser.parse_args()
    value = 300 + secrets.randbelow(600)
    actions = []

    class Page(BaseHTTPRequestHandler):
        def do_GET(self):
            self.send_response(200)
            self.send_header("Content-Type","text/html; charset=utf-8")
            self.end_headers()
            self.wfile.write(f'''<!doctype html><meta charset="utf-8"><title>Metrics</title>
                <label for="region">Region</label><input type="text" id="region">
                <button id="apply" type="button">Apply</button>
                <div id="result">No result</div><script>
                function apply(){{
                    const region=document.getElementById('region').value.trim();
                    if(region==='East'){{
                        document.getElementById('result').textContent='East count: {value}';
                        fetch('/applied',{{method:'POST'}});
                    }} else {{
                        document.getElementById('result').textContent='Invalid region: '+region;
                    }}
                }}
                document.getElementById('apply').addEventListener('click',apply);
                </script>'''.encode())

        def do_POST(self):
            if self.path == "/applied":
                actions.append(self.path)
            self.send_response(204)
            self.end_headers()

        def log_message(self, *args):
            pass

    with ThreadingHTTPServer(("127.0.0.1",0),Page) as server, tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        Thread(target=server.serve_forever,daemon=True).start()
        base=Path(tmp)
        workspace=base/"workspace"
        workspace.mkdir()
        office_fixtures(workspace)
        cfg=json.loads(args.config.read_text("utf-8-sig"))
        interaction=cfg["interaction"]
        interaction["memory"]={"enabled":False}
        interaction["tts"]["engine"]="none"
        interaction["workspace"]={"enabled":True,"directory":str(workspace),
            "adapter_directory":str(ROOT/"scripts"),"plugins":["browser","office"],"max_steps":24,"schedule_enabled":True}
        interaction["dialog"]["prompt_file"]=str(ROOT/"configs/dialog_prompt.json")
        profile=base/"profile.json"
        profile.write_text(json.dumps(cfg,ensure_ascii=False),"utf-8")
        url=f"http://127.0.0.1:{server.server_port}/"
        try:
            goal=(f"打开 {url}，inspect 后把控件 #region 填为精确字符串 East，点击 #apply，再 inspect 读取 East count 数字。"
                  "调用 office.inspect 看 report.xlsx 的 Report 工作表和 brief.docx。"
                  "用页面数字更新 report.xlsx 的 Report!B1 为数字，并把 brief.docx 的 PENDING 替换为 Verified 加空格和该数字。"
                  "用 office.inspect 复查两份文件后报告。")
            run(str(args.exe.resolve()),profile,"--say","请使用 schedule.create，5 秒后执行以下目标。"
                "现在只创建计划，不提前执行目标。"+goal)
            with closing(sqlite3.connect(workspace/".nawa/workspace-tasks.sqlite")) as db:
                queued=db.execute("select id,state from workspace_schedule").fetchall()
                if len(queued)!=1 or queued[0][1]!="queued":
                    raise AssertionError(f"Expected one queued plan, got {queued}")
                run(str(args.exe.resolve()),profile,"--workspace-worker-once")
                state,task_id=db.execute("select state,task_id from workspace_schedule").fetchone()
                assert state=="reported", (state,db.execute("select goal,state,steps from workspace_tasks").fetchall())
                steps=json.loads(db.execute("select steps from workspace_tasks where id=?",(task_id,)).fetchone()[0])
                assert {"browser.fill","browser.click","office.xlsx_set","office.docx_replace"} <= {
                    step["tool"] for step in steps if step["ok"]},steps
                assert sum(s.get("effect")=="part_verified" and len(s.get("part_sha256",""))==64 for s in steps)==2,steps
            assert len(actions)==1, "The real page did not receive Apply."
            verify_files(workspace,value)
            print("Verified scheduled restart, real Edge form, numeric XLSX cell and formatted DOCX edit.")
        finally:
            subprocess.run(["node",str(ROOT/"scripts/workspace_browser.mjs")],
                input=json.dumps({"tool":"browser.close","args":{},"workspace":str(workspace)}).encode(),
                capture_output=True,timeout=8)
            time.sleep(0.3)
            server.shutdown()


if __name__=="__main__":
    main()
