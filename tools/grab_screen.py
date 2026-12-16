#!/usr/bin/env python3
import socket
import struct
import sys
import time
import zlib
from pathlib import Path

sys.path.insert(0, "/Users/bin/.gemini/antigravity/brain/8120e6ee-9d94-4f60-afdb-6bdf234715c8/scratch")
from kobo_tool import KoboTelnet

SHOT_PNG = Path("/Users/bin/.gemini/antigravity/brain/8120e6ee-9d94-4f60-afdb-6bdf234715c8/scratch/kobo_screen.png")

def write_png_gray(path: Path, width: int, height: int, gray_rows: bytes):
    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 0, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(gray_rows, 6)) + chunk(b"IEND", b"")
    path.write_bytes(png)

def main():
    k = KoboTelnet("192.168.0.223")
    try:
        nbytes = 608 * 800 * 2
        k.run("dd if=/dev/fb0 of=/tmp/fb_snap.raw bs=1216 count=800 2>/dev/null; for p in $(ps | awk '/nc -l -p 5558/ && !/awk/ {print $1}'); do kill -9 \"$p\" 2>/dev/null; done", timeout=8.0)
        k.sock.sendall(b"busybox nc -l -p 5558 < /tmp/fb_snap.raw &\n")
        time.sleep(0.4)
        raw = bytearray()
        with socket.create_connection(("192.168.0.223", 5558), timeout=10.0) as ds:
            while len(raw) < nbytes:
                chunk = ds.recv(65536)
                if not chunk:
                    break
                raw.extend(chunk)
        k.run("rm -f /tmp/fb_snap.raw", timeout=5.0)
        print(f"Captured fb0: {len(raw)} bytes")
        if len(raw) >= nbytes:
            rows = bytearray()
            for y in range(800):
                rows.append(0)
                row_off = y * 1216
                for x in range(600):
                    val = raw[row_off + x * 2] | (raw[row_off + x * 2 + 1] << 8)
                    g = ((val >> 5) & 0x3F) * 255 // 63
                    rows.append(g)
            write_png_gray(SHOT_PNG, 600, 800, bytes(rows))
            print(f"Saved -> {SHOT_PNG}")
    finally:
        k.close()

if __name__ == "__main__":
    main()
