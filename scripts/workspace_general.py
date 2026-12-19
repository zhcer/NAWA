"""One JSON request per process. No application-specific selectors."""
import base64
import csv
import hashlib
import io
import json
import sqlite3
import sys
from decimal import Decimal
from pathlib import Path


def require(condition, message):
    if not condition:
        raise ValueError(message)


def routine(root, tool, a):
    folder = root / ".nawa"
    folder.mkdir(exist_ok=True)
    with sqlite3.connect(folder / "workspace-tasks.sqlite") as db:
        db.execute("CREATE TABLE IF NOT EXISTS routines(version INTEGER PRIMARY KEY,name TEXT,steps TEXT)")
        if tool == "routine.list":
            return dict(items=db.execute("SELECT name,max(version) FROM routines GROUP BY name ORDER BY 2 DESC LIMIT 50").fetchall())
        name = a["name"]
        require(isinstance(name, str) and 0 < len(name) <= 100, "invalid_name")
        if tool == "routine.save":
            steps = a["steps"]
            require(isinstance(steps, str) and 0 < len(steps) <= 4000, "invalid_steps")
            return dict(version=db.execute("INSERT INTO routines(name,steps) VALUES(?,?)", (name, steps)).lastrowid)
        row = db.execute("SELECT version,steps FROM routines WHERE name=? AND version=coalesce(?,version) ORDER BY version DESC LIMIT 1",
                         (name, a.get("version"))).fetchone()
        require(row, "missing_version")
        return dict(version=row[0], steps=row[1])


def group(root, a):
    path = (root / a["name"]).resolve()
    require(path.parent == root and path.suffix.lower() == ".csv" and path.stat().st_size <= 8000000, "invalid_csv")
    totals = {}
    with path.open(encoding="utf-8-sig", newline="") as stream:
        rows = csv.DictReader(stream, strict=True)
        require(rows.fieldnames and len(set(rows.fieldnames)) == len(rows.fieldnames), "invalid_headers")
        count = 0
        for row in rows:
            key, value = row[a["group"]], Decimal(row[a["sum"]])
            require(key is not None and value.is_finite(), "invalid_row")
            totals[key] = totals.get(key, 0) + value
            count += 1
    return dict(rows=count, totals={k:str(v) for k,v in totals.items()})


def digest(obj):
    return hashlib.sha256(json.dumps(obj, sort_keys=True).encode()).hexdigest()


def desktop(tool, a):
    import ctypes
    import contextlib
    import win32gui
    import win32event
    ctypes.windll.user32.SetProcessDpiAwarenessContext(-4)
    from pywinauto import Desktop, keyboard, mouse
    lock = win32event.CreateMutex(None, False, "Local\\NawaDesktop")
    require(win32event.WaitForSingleObject(lock, 0) in (0,128), "desktop_busy")
    import os
    ui = Desktop(backend="uia")
    # Optional process boundary for isolated desktop sessions.
    scope = os.environ.get("NAWA_DESKTOP_PIDS")
    allowed = set(map(int,scope.split(","))) if scope is not None else None
    def permitted(w):
        return allowed is None or w.process_id() in allowed
    if tool == "desktop.windows":
        windows = [dict(window=w.handle,title=w.window_text()[:120],pid=w.process_id())
                   for w in ui.windows() if w.handle and permitted(w)]
        return dict(windows=windows[:60],total=len(windows))
    hwnd = int(a["window"])
    win = ui.window(handle=hwnd).wrapper_object()
    require(permitted(win), "outside_session")
    rect = win.rectangle()
    identity = [hwnd,win.process_id(),win.window_text(),str(rect)]
    def foreground():
        require(win32gui.GetForegroundWindow() == hwnd, "window_not_foreground")
        require(str(win.rectangle()) == str(rect), "stale_target")
    if tool in ("desktop.capture","desktop.input"):
        from PIL import ImageGrab
        foreground()
        x,y,w,h = (int(a[k]) for k in ("x","y","w","h"))
        require(0 <= x < x+w <= rect.width() and 0 <= y < y+h <= rect.height()
                and w <= 640 and h <= 480, "invalid_region")
        left,top = rect.left+x,rect.top+y
        image = ImageGrab.grab((left,top,left+w,top+h), all_screens=True)
        frame = digest([identity,x,y,w,h,hashlib.sha256(image.tobytes()).hexdigest()])
        foreground()
        if tool == "desktop.capture":
            buf = io.BytesIO()
            image.convert("RGB").save(buf,"JPEG",quality=65)
            return dict(frame=frame,image="data:image/jpeg;base64,"+base64.b64encode(buf.getvalue()).decode())
        require(frame == a["frame"], "stale_frame")
        def point(prefix):
            px,py = int(a[prefix+"x"]),int(a[prefix+"y"])
            require(0 <= px < w and 0 <= py < h, "invalid_point")
            pt = (left+px,top+py)
            target = win32gui.WindowFromPoint(pt)
            require(target == hwnd or win32gui.IsChild(hwnd,target), "obscured")
            return pt
        op = a["op"]
        if op == "click":
            mouse.click(coords=point("p"))
        elif op == "drag":
            start,end = point("p"),point("t")
            mouse.press(coords=start)
            try:
                mouse.move(coords=end)
            finally:
                mouse.release(coords=end)
        elif op == "wheel":
            mouse.scroll(coords=point("p"),wheel_dist=int(a["value"]))
        elif op == "type":
            focus = ctypes.windll.user32.GetForegroundWindow()
            require(focus == hwnd, "stale_target")
            for char in a["value"]:
                foreground()
                keyboard.send_keys("{"+char+"}" if char in "{}+^%~()" else char, with_spaces=True)
        elif op == "key":
            keyboard.send_keys(a["value"])
        else:
            raise ValueError("invalid_operation")
        return dict(effect="dispatched")
    offset = int(a.get("offset",0))
    require(offset >= 0,"invalid_offset")
    controls = [win]+win.descendants()
    roles = os.environ.get("NAWA_DESKTOP_ROLES")
    if roles:
        controls = [win]+[c for c in controls[1:] if c.element_info.control_type in roles.split(",")]
    nodes = []
    for index,c in enumerate(controls[offset:offset+30],offset):
        hidden = c.element_info.element.CurrentIsPassword
        node = dict(id=index,role=c.element_info.control_type,enabled=c.is_enabled(),
                    label="" if hidden else c.window_text()[:100],bounds=str(c.rectangle()),
                    automation_id=c.element_info.automation_id[:80],password=bool(hidden))
        ops = []
        if not hidden and node["enabled"]:
            if c.element_info.element.CurrentIsKeyboardFocusable:
                ops.extend(["focus","enter"])
            for op,attr in (("invoke","iface_invoke"),("toggle","iface_toggle"),("select","iface_selection_item")):
                with contextlib.suppress(Exception):
                    if getattr(c,attr):
                        ops.append(op)
            with contextlib.suppress(Exception):
                value = c.iface_value
                node["value"] = value.CurrentValue[:180]
                if not value.CurrentIsReadOnly:
                    ops.append("set_value")
        node["ops"] = ops
        nodes.append(node)
    snapshot = digest([identity,nodes])
    if tool == "desktop.inspect":
        return dict(nodes=nodes,snapshot=snapshot,total=len(controls),offset=offset,
                    action_help="desktop.action op must be in node.ops. set_value edits only. enter focuses and presses Enter. Inspect again to verify the effect.")
    require(tool == "desktop.action" and a.get("op") in
            ("invoke","toggle","select","set_value","focus","enter"),"expected_op_invoke_toggle_select_set_value_focus_enter")
    require("id" in a and "snapshot" in a, "required_id_and_snapshot_from_inspect")
    require(a["op"] != "set_value" or isinstance(a.get("value"),str),"required_string_value")
    index = int(a["id"])
    require(snapshot == a["snapshot"] and offset <= index < offset+len(nodes),"stale_target")
    target = controls[index]
    require(not nodes[index-offset]["password"] and target.is_enabled(),"unavailable_node")
    ops = nodes[index-offset]["ops"]
    if a["op"] not in ops:
        return dict(ok=False,effect="rejected",error="unsupported_operation",available_ops=ops)
    if a["op"] == "enter":
        foreground()
        if not target.element_info.element.CurrentHasKeyboardFocus:
            target.set_focus()
        foreground()
        require(target.element_info.element.CurrentHasKeyboardFocus, "focus_not_confirmed")
        keyboard.send_keys("{ENTER}",pause=0.02)
    elif a["op"] == "focus":
        win.set_focus()
        target.set_focus()
        foreground()
    else:
        if a["op"] == "set_value":
            target.iface_value.SetValue(a["value"])
            actual = target.iface_value.CurrentValue
            expected = a["value"]
            if target.element_info.control_type == "Document":
                actual = actual.replace("\r\n","\n").replace("\r","\n")
                expected = expected.replace("\r\n","\n").replace("\r","\n")
            require(actual == expected,"readback_mismatch")
            return dict(effect="value_verified")
        foreground()
        {"invoke":lambda:target.iface_invoke.Invoke(),
         "toggle":lambda:target.iface_toggle.Toggle(),
         "select":lambda:target.iface_selection_item.Select()}[a["op"]]()
    return dict(effect="dispatched")


def execute(req):
    root,tool,a = Path(req["workspace"]).resolve(),req["tool"],req["args"]
    if tool.startswith("routine."):
        return routine(root,tool,a)
    if tool == "dataset.group":
        return group(root,a)
    return desktop(tool,a)


if __name__ == "__main__":
    try:
        result = json.dumps({"ok":True,**execute(json.load(sys.stdin.buffer))})
        require(len(result)<65535,"reduce_region_or_page")
        print(result)
    except Exception as error:
        reason = str(error)[:200] if isinstance(error,ValueError) else type(error).__name__
        rejected = reason in {"window_not_foreground","focus_not_confirmed","stale_target","outside_session","unavailable_node","required_string_value",
                              "expected_op_invoke_toggle_select_set_value_focus_enter","required_id_and_snapshot_from_inspect"}
        print(json.dumps(dict(ok=False,error=reason,effect="rejected" if rejected else "unknown")))
