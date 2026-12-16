#!/usr/bin/env python3
"""Reusable Telnet helper for Kobo N905B: upload files & run commands safely."""
import base64
import hashlib
import socket
import sys
import time
from pathlib import Path

DEFAULT_HOST = "192.168.0.223"

def strip_iac(data: bytes) -> bytes:
    out = bytearray()
    i = 0
    n = len(data)
    while i < n:
        if data[i] == 255 and i + 1 < n:
            cmd = data[i + 1]
            if cmd in (251, 252, 253, 254) and i + 2 < n:
                i += 3
                continue
            elif cmd == 250:
                i += 2
                while i + 1 < n and not (data[i] == 255 and data[i + 1] == 240):
                    i += 1
                i += 2
                continue
            else:
                i += 2
                continue
        out.append(data[i])
        i += 1
    return bytes(out)

class KoboTelnet:
    def __init__(self, host=DEFAULT_HOST, port=23, timeout=5.0):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        banner = self._recv_until([b"login:", b"# ", b"$ "], timeout=4.0)
        if b"login:" in banner.lower():
            self.sock.sendall(b"root\n")
            out = self._recv_until([b"password:", b"# ", b"$ "], timeout=4.0)
            if b"password:" in out.lower():
                self.sock.sendall(b"root\n")
                self._recv_until([b"# ", b"$ "], timeout=4.0)

    def _recv_until(self, markers, timeout=10.0) -> bytes:
        self.sock.settimeout(0.3)
        buf = bytearray()
        deadline = time.time() + timeout
        while time.time() < deadline:
            try:
                chunk = self.sock.recv(8192)
                if not chunk:
                    break
                resp = bytearray()
                i = 0
                while i < len(chunk):
                    if chunk[i] == 255 and i + 2 < len(chunk):
                        cmd, opt = chunk[i + 1], chunk[i + 2]
                        if cmd == 253:
                            resp.extend([255, 252, opt])
                        elif cmd == 251:
                            resp.extend([255, 254, opt])
                        i += 3
                    else:
                        i += 1
                if resp:
                    self.sock.sendall(resp)
                buf.extend(strip_iac(chunk))
                low = bytes(buf).lower()
                if any(m in low for m in markers):
                    break
            except socket.timeout:
                continue
        return bytes(buf)

    def run(self, cmd: str, timeout: float = 15.0) -> str:
        marker = f"__KOBO_END_{int(time.time()*1000)%100000}__"
        self.sock.sendall(f"{cmd}\necho {marker}\n".encode("utf-8"))
        out = self._recv_until([marker.lower().encode("utf-8")], timeout=timeout)
        return out.decode("utf-8", "replace")

    def upload_file(self, local_path: str, remote_path: str, mode: str = "+x"):
        data = Path(local_path).read_bytes()
        expected_md5 = hashlib.md5(data).hexdigest()
        # Skip if remote already matches exact MD5
        chk = self.run(f"[ -f '{remote_path}' ] && md5sum '{remote_path}' || true", timeout=10.0)
        if expected_md5 in chk:
            self.run(f"chmod {mode} '{remote_path}' 2>/dev/null || true", timeout=5.0)
            return expected_md5
        # Use raw TCP port 5557 nc transfer for speed on larger binaries, or base64 for small files
        if len(data) <= 32768:
            b64 = base64.b64encode(data).decode("ascii")
            lines = "\n".join(b64[i:i+64] for i in range(0, len(b64), 64))
            cmd = (
                f"mkdir -p \"$(dirname '{remote_path}')\" && "
                f"cat <<'EOF_B64' | busybox base64 -d > '{remote_path}.tmp'\n{lines}\nEOF_B64\n"
                f"mv '{remote_path}.tmp' '{remote_path}' && chmod {mode} '{remote_path}' && md5sum '{remote_path}'"
            )
            out = self.run(cmd, timeout=20.0)
            if expected_md5 not in out:
                raise RuntimeError(f"MD5 mismatch uploading {local_path}: expected {expected_md5}, got:\n{out}")
            return expected_md5
        else:
            # Start temporary busybox nc listener on Kobo port 5557 with stdin redirected from /dev/null
            self.run(
                f"mkdir -p \"$(dirname '{remote_path}')\"; rm -f '{remote_path}.tmp'; "
                f"for p in $(ps | awk '/nc -l -p 5557/ && !/awk/ {{print $1}}'); do kill -9 \"$p\" 2>/dev/null; done",
                timeout=8.0,
            )
            self.sock.sendall(f"busybox nc -l -p 5557 </dev/null > '{remote_path}.tmp' & NCPID=$!\n".encode("utf-8"))
            time.sleep(0.5)
            host = self.sock.getpeername()[0]
            with socket.create_connection((host, 5557), timeout=20.0) as ds:
                ds.sendall(data)
                ds.shutdown(socket.SHUT_WR)
            out = self.run(
                f"wait $NCPID 2>/dev/null; sync; mv '{remote_path}.tmp' '{remote_path}' && chmod {mode} '{remote_path}' && md5sum '{remote_path}'",
                timeout=45.0,
            )
            if expected_md5 not in out:
                raise RuntimeError(f"MD5 mismatch uploading {local_path}: expected {expected_md5}, got:\n{out}")
            return expected_md5

    def close(self):
        self.sock.close()

if __name__ == "__main__":
    action = sys.argv[1]
    k = KoboTelnet(DEFAULT_HOST)
    try:
        if action == "run":
            print(k.run(sys.argv[2], timeout=float(sys.argv[3]) if len(sys.argv) > 3 else 15.0))
        elif action == "upload":
            md5 = k.upload_file(sys.argv[2], sys.argv[3], sys.argv[4] if len(sys.argv) > 4 else "+x")
            print(f"UPLOAD_OK {md5} -> {sys.argv[3]}")
    finally:
        k.close()
