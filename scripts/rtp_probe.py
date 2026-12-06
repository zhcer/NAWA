# rtp_probe.py — RTP 收流探针：统计包数/关键帧并落盘 .h264 供校验
# 创建：2026-12-06

"""Minimal RTP/H.264 receiver used to validate the RtpSink output.

    python scripts/rtp_probe.py --port 5004 --seconds 10 --out C:\\deps\\stream.h264

Prints per-second packet/frame statistics and writes the reassembled
Annex-B elementary stream (playable with VLC / MPC).
"""

import argparse
import socket
import struct
import time
from pathlib import Path

PT_H264 = 96


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=5004)
    ap.add_argument("--bind", default="0.0.0.0")
    ap.add_argument("--seconds", type=float, default=10.0)
    ap.add_argument("--out", default=r"C:\deps\stream.h264")
    args = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind((args.bind, args.port))
    sock.settimeout(1.0)

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    fh = out.open("wb")

    packets = 0
    frames = 0
    keyframes = 0
    bytes_total = 0
    fu_buf = bytearray()
    fu_active = False
    last_ts = None
    nals = {"sps": 0, "pps": 0, "idr": 0, "slice": 0}
    start = time.time()
    window_start = start
    window_packets = 0

    print(f"listening udp://{args.bind}:{args.port} for {args.seconds}s -> {out}")
    while time.time() - start < args.seconds:
        try:
            data, _addr = sock.recvfrom(65536)
        except socket.timeout:
            continue
        if len(data) < 13:
            continue
        b0, b1, seq = data[0], data[1], struct.unpack("!H", data[2:4])[0]
        ts = struct.unpack("!I", data[4:8])[0]
        marker = bool(b1 & 0x80)
        pt = b1 & 0x7F
        if pt != PT_H264:
            continue
        packets += 1
        window_packets += 1
        bytes_total += len(data)

        payload = data[12:]
        nal_type = payload[0] & 0x1F

        if 1 <= nal_type <= 23:  # single NAL
            if nal_type == 7:
                nals["sps"] += 1
            elif nal_type == 8:
                nals["pps"] += 1
            elif nal_type == 5:
                nals["idr"] += 1
                keyframes += 1
            else:
                nals["slice"] += 1
            fh.write(b"\x00\x00\x00\x01" + payload)
        elif nal_type == 28:  # FU-A
            fu_header = payload[1]
            start_bit = bool(fu_header & 0x80)
            end_bit = bool(fu_header & 0x40)
            orig_type = fu_header & 0x1F
            if start_bit:
                fu_buf = bytearray()
                fu_active = True
            if fu_active:
                fu_buf.append((payload[0] & 0xE0) | orig_type)
                fu_buf.extend(payload[2:])
                if end_bit:
                    if orig_type == 5:
                        nals["idr"] += 1
                        keyframes += 1
                    else:
                        nals["slice"] += 1
                    fh.write(b"\x00\x00\x00\x01" + bytes(fu_buf))
                    fu_buf = bytearray()
                    fu_active = False

        if marker and ts != last_ts:
            frames += 1
            last_ts = ts

        now = time.time()
        if now - window_start >= 1.0:
            kbps = window_packets * 1400 * 8 / 1000.0
            print(f"  fps={frames} pkts/s={window_packets} ~{kbps:.0f}kbps "
                  f"sps={nals['sps']} pps={nals['pps']} idr={nals['idr']} slices={nals['slice']}")
            window_packets = 0
            window_start = now

    fh.close()
    sock.close()

    print(f"\nsummary: packets={packets} frames={frames} keyframes={keyframes} "
          f"bytes={bytes_total} sps={nals['sps']} pps={nals['pps']} out={out}")
    ok = packets > 0 and frames > 0 and nals["sps"] > 0 and nals["pps"] > 0
    print("RESULT:", "OK" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
