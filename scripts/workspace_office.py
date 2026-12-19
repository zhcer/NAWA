"""Read and edit existing Open XML files in the NAWA workspace."""
import json
import math
import os
import posixpath
import re
import sys
import tempfile
from pathlib import Path
from xml.dom import Node, minidom
from zipfile import ZipFile

S = "http://schemas.openxmlformats.org/spreadsheetml/2006/main"
W = "http://schemas.openxmlformats.org/wordprocessingml/2006/main"
REL = "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
PKG = "http://schemas.openxmlformats.org/package/2006/relationships"
XML = "http://www.w3.org/XML/1998/namespace"
CELL = re.compile(r"[A-Z]{1,3}[1-9][0-9]{0,6}\Z")
LIMIT = 64 * 1024 * 1024


def children(node, ns, name):
    return [c for c in node.childNodes if c.nodeType == Node.ELEMENT_NODE
            and c.namespaceURI == ns and c.localName == name]


def text(node):
    return "".join(c.data for c in node.childNodes
                   if c.nodeType in (Node.TEXT_NODE, Node.CDATA_SECTION_NODE))


def part(z, name):
    if z.getinfo(name).file_size > 8 * 1024 * 1024:
        raise ValueError("office_part_too_large")
    data = z.read(name)
    if b"<!DOCTYPE" in data.upper() or b"\x00" in data:
        raise ValueError("unsupported_office_xml")
    return minidom.parseString(data)


def element(parent, name):
    qualified = f"{parent.prefix}:{name}" if parent.prefix else name
    return parent.ownerDocument.createElementNS(parent.namespaceURI, qualified)


def insert_text(node, value):
    if any(ord(ch) < 32 and ch not in "\t\n\r" or
           0xd800 <= ord(ch) <= 0xdfff or ord(ch) in (0xfffe, 0xffff) for ch in value):
        raise ValueError("invalid_xml_text")
    node.setAttributeNS(XML, "xml:space", "preserve")
    node.appendChild(node.ownerDocument.createTextNode(value))


def sheets(z):
    book = part(z, "xl/workbook.xml")
    rel = part(z, "xl/_rels/workbook.xml.rels")
    paths = {}
    for node in rel.getElementsByTagNameNS(PKG, "Relationship"):
        target = node.getAttribute("Target")
        path = posixpath.normpath(target.lstrip("/") if target.startswith("/") else "xl/" + target)
        if path.startswith("xl/") and node.getAttribute("TargetMode") != "External":
            paths[node.getAttribute("Id")] = path
    return {n.getAttribute("name"): paths[n.getAttributeNS(REL, "id")]
            for n in book.getElementsByTagNameNS(S, "sheet") if n.getAttributeNS(REL, "id") in paths}


def offset(args):
    value = args.get("offset", 0)
    if type(value) is not int or value < 0:
        raise ValueError("invalid_offset")
    return value


def inspect(z, ext, args):
    start = offset(args)
    if ext == ".docx":
        doc = part(z, "word/document.xml")
        paragraphs = doc.getElementsByTagNameNS(W, "body")[0].getElementsByTagNameNS(W, "p")
        values = ["".join(map(text, p.getElementsByTagNameNS(W,"t")))[:350] for p in paragraphs[start:start+30]]
        return {"paragraphs":values, "next_offset":start+30 if start+30<len(paragraphs) else None}
    mapping = sheets(z)
    name = args.get("sheet")
    if name is None:
        return {"sheets":list(mapping)}
    doc = part(z, mapping[name])
    table = []
    if "xl/sharedStrings.xml" in z.namelist():
        shared = part(z, "xl/sharedStrings.xml")
        table = ["".join(map(text,n.getElementsByTagNameNS(S,"t"))) for n in shared.getElementsByTagNameNS(S,"si")]
    cells = doc.getElementsByTagNameNS(S, "c")
    values = []
    for cell in cells[start:start+35]:
        v = children(cell,S,"v")
        value = text(v[0]) if v else ""
        kind = cell.getAttribute("t")
        if kind == "s" and value:
            value = table[int(value)]
        elif kind == "inlineStr":
            value = "".join(map(text,cell.getElementsByTagNameNS(S,"t")))
        values.append({"cell":cell.getAttribute("r"),"value":value[:250],
                       "has_formula":bool(children(cell,S,"f"))})
    return {"sheet":name,"cells":values,"next_offset":start+35 if start+35<len(cells) else None}


def coordinate(address):
    if not isinstance(address,str) or not CELL.fullmatch(address):
        raise ValueError("invalid_cell")
    column, row = re.fullmatch(r"([A-Z]+)([0-9]+)", address).groups()
    col = 0
    for letter in column:
        col = col*26 + ord(letter)-64
    if col>16384 or int(row)>1048576:
        raise ValueError("invalid_cell")
    return col, int(row)


def set_cell(z, args):
    name, address, value = args["sheet"],args["cell"],args["value"]
    col_no,row_no = coordinate(address)
    if type(value) not in (str,bool,int,float) or isinstance(value,str) and len(value)>4000 or (
            type(value) is float and not math.isfinite(value)):
        raise ValueError("invalid_value")
    path=sheets(z)[name]
    doc=part(z,path)
    if doc.getElementsByTagNameNS(S,"sheetProtection"):
        raise ValueError("sheet_protected")
    sheet=doc.documentElement
    for region in doc.getElementsByTagNameNS(S,"mergeCell"):
        bounds=region.getAttribute("ref").split(":")
        if len(bounds)==2:
            left,top=coordinate(bounds[0])
            right,bottom=coordinate(bounds[1])
            if left<=col_no<=right and top<=row_no<=bottom and (col_no,row_no)!=(left,top):
                raise ValueError("merged_cell_requires_top_left")
    data=children(sheet,S,"sheetData")[0]
    rows=children(data,S,"row")
    row=next((r for r in rows if int(r.getAttribute("r"))==row_no),None)
    if row is None:
        row=element(data,"row")
        row.setAttribute("r",str(row_no))
        data.insertBefore(row,next((r for r in rows if int(r.getAttribute("r"))>row_no),None))
    cells=children(row,S,"c")
    cell=next((n for n in cells if n.getAttribute("r")==address),None)
    if cell is None:
        cell=element(row,"c")
        cell.setAttribute("r",address)
        row.insertBefore(cell,next((c for c in cells if coordinate(c.getAttribute("r"))[0]>col_no),None))
        dimensions=children(sheet,S,"dimension")
        if dimensions:
            bounds=dimensions[0].getAttribute("ref").split(":")
            left,top=coordinate(bounds[0])
            right,bottom=coordinate(bounds[-1])
            if not (left<=col_no<=right and top<=row_no<=bottom):
                sheet.removeChild(dimensions[0])
    if children(cell,S,"f"):
        raise ValueError("formula_cell")
    for child in children(cell,S,"v")+children(cell,S,"is"):
        cell.removeChild(child)
    extra=next(iter(children(cell,S,"extLst")),None)
    if isinstance(value,str):
        cell.setAttribute("t","inlineStr")
        inline=element(cell,"is")
        node=element(inline,"t")
        insert_text(node,value)
        inline.appendChild(node)
        cell.insertBefore(inline,extra)
    else:
        cell.setAttribute("t","b" if type(value) is bool else "n")
        node=element(cell,"v")
        node.appendChild(doc.createTextNode(str(int(value)) if type(value) is bool else str(value)))
        cell.insertBefore(node,extra)
    return path,doc.toxml(encoding="utf-8"),{"sheet":name,"cell":address,"value":value}


def replace_word(z,args):
    path="word/document.xml"
    doc=part(z,path)
    find, replacement=args["find"],args["replace"]
    if not isinstance(find,str) or not find or not isinstance(replacement,str) or len(replacement)>4000:
        raise ValueError("invalid_replacement")
    hits=[]
    for p in doc.getElementsByTagNameNS(W,"body")[0].getElementsByTagNameNS(W,"p"):
        nodes=p.getElementsByTagNameNS(W,"t")
        combined="".join(map(text,nodes))
        start=combined.find(find)
        if start < 0:
            continue
        if combined.find(find,start+1)>=0 or hits:
            raise ValueError("ambiguous_text")
        for node in p.childNodes:
            if node.nodeType!=Node.ELEMENT_NODE:
                continue
            if node.namespaceURI!=W or node.localName not in ("pPr","r"):
                raise ValueError("complex_paragraph")
            if node.localName=="r" and any(c.nodeType==Node.ELEMENT_NODE and
                    (c.namespaceURI!=W or c.localName not in ("rPr","t")) for c in node.childNodes):
                raise ValueError("complex_paragraph")
        hits.append((nodes,start))
    if not hits:
        raise ValueError("text_not_found")
    nodes,start=hits[0]
    end=start+len(find)
    pos=0
    inserted=False
    for node in nodes:
        original=text(node)
        end_node=pos+len(original)
        if pos<end and end_node>start:
            new=original[:max(0,start-pos)]+("" if inserted else replacement)+original[max(0,end-pos):]
            for child in list(node.childNodes):
                node.removeChild(child)
            insert_text(node,new)
            inserted=True
        pos=end_node
    return path,doc.toxml(encoding="utf-8"),{"replacements":1}


def stamp(path):
    stat=path.stat()
    return stat.st_size,stat.st_mtime_ns,stat.st_ino


def execute(request):
    tool,args=request["tool"],request["args"]
    root=Path(request["workspace"]).resolve()
    name=args["name"]
    if not isinstance(name,str) or not re.fullmatch(r"[^/\\:*?\"<>|\x00-\x1f]+\.(?:xlsx|docx)",name,re.I):
        raise ValueError("invalid_office_name")
    path=root/name
    if path.resolve()!=path or not path.is_file():
        raise ValueError("office_file_unavailable")
    ext=path.suffix.lower()
    original=stamp(path)
    if original[0]>LIMIT:
        raise ValueError("office_file_too_large")
    tmp=None
    try:
        with ZipFile(path) as source:
            entries=source.infolist()
            if len({info.filename for info in entries})!=len(entries) or sum(x.file_size for x in entries)>LIMIT:
                raise ValueError("unsupported_office_package")
            if tool=="office.inspect":
                return inspect(source,ext,args)
            if any(info.filename.startswith("_xmlsignatures/") for info in entries):
                raise ValueError("signed_office_package")
            if tool=="office.xlsx_set" and ext==".xlsx":
                member,new_data,summary=set_cell(source,args)
            elif tool=="office.docx_replace" and ext==".docx":
                member,new_data,summary=replace_word(source,args)
            else:
                raise ValueError("unsupported_office_operation")
            handle,tmp=tempfile.mkstemp(dir=root,prefix=".nawa-office-",suffix=".tmp")
            os.close(handle)
            with ZipFile(tmp,"w") as target:
                for info in entries:
                    target.writestr(info,new_data if info.filename==member else source.read(info))
        if stamp(path)!=original:
            raise ValueError("office_file_changed")
        os.replace(tmp,path)
        tmp=None
        import hashlib
        with ZipFile(path) as saved:
            actual=saved.read(member)
            if actual != new_data:
                return {"ok":False,"effect":"unknown","error":"readback_mismatch"}
        return {"name":name,"effect":"part_verified","part_sha256":hashlib.sha256(actual).hexdigest(),**summary}
    finally:
        if tmp is not None:
            Path(tmp).unlink(missing_ok=True)


if __name__=="__main__":
    try:
        result={"ok":True,**execute(json.load(sys.stdin.buffer))}
    except (ValueError,KeyError,TypeError,IndexError,OSError) as error:
        result={"ok":False,"error":str(error)}
    except Exception as error:
        result={"ok":False,"error":"office_package_error","detail":type(error).__name__}
    print(json.dumps(result,ensure_ascii=True))
