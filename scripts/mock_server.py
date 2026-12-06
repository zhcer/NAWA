# mock_server.py — 假上报服务端：接收并打印 nawa 的结果报文，便于联调
# 创建：2026-12-06

"""Minimal HTTP sink for validating the reporting layer.

    python scripts/mock_server.py --port 8080

Prints the first detection of every envelope it receives and answers 202.
"""

import argparse
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


class Handler(BaseHTTPRequestHandler):
    count = 0

    def do_POST(self):  # noqa: N802
        length = int(self.headers.get("Content-Length", 0))
        raw = self.rfile.read(length)
        Handler.count += 1
        try:
            payload = json.loads(raw)
            items = payload.get("items", [payload])
            first = items[0] if items else {}
            dets = first.get("detections", [])
            summary = ", ".join(f"{d['label']}:{d['score']:.2f}" for d in dets[:5])
            print(f"[{Handler.count}] seq={self.headers.get('X-Nawa-Seq')} "
                  f"frame={first.get('frame_id')} items={len(items)} "
                  f"dets={len(dets)} {summary}")
        except Exception as exc:  # keep the sink alive on malformed input
            print(f"[{Handler.count}] bad payload: {exc}")

        self.send_response(202)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(b'{"ok":true}')

    def log_message(self, *_args):
        pass


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8080)
    args = ap.parse_args()
    server = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    print(f"mock sink listening on http://127.0.0.1:{args.port}/api/v1/results")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
