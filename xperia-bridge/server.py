#!/usr/bin/env python3
"""Lightweight Antigravity quota HTTP bridge for Kobo N905B (port 8095)."""
import datetime
import http.server
import json
import os
import re
import time
import urllib.parse

BASE = "/opt/services/agy-kobo"
RAW_FILE = os.path.join(BASE, "quota.raw.txt")
TS_FILE = os.path.join(BASE, "quota.raw.ts")
CACHE_FILE = os.path.join(BASE, "quota.cache")
FORCE_REQ = os.path.join(BASE, "force.req")

CACHE_TTL = 540        # 9 min TTL for Kobo 10-min sync
FORCE_COOLDOWN = 60    # 1 min cooldown for manual tap refresh
LAST_FORCE_TS = 0.0


def clamp_pct(val):
    try:
        n = float(val)
        if 0.0 < n <= 1.0:
            n *= 100.0
        return max(0, min(100, int(round(n))))
    except Exception:
        return None


def parse_iso_ts(val):
    if not val or not isinstance(val, str):
        return 0
    try:
        s = val.strip()
        if s.endswith("Z"):
            s = s[:-1] + "+00:00"
        return int(datetime.datetime.fromisoformat(s).timestamp())
    except Exception:
        return 0


def extract_from_json(raw):
    # Strip any leading/trailing non-JSON log lines (e.g. Android timezone init log)
    start = raw.find("{")
    end = raw.rfind("}")
    if start == -1 or end <= start:
        return None, None, 0, 0
    try:
        data = json.loads(raw[start : end + 1])
    except Exception:
        return None, None, 0, 0

    groups = data.get("command", {}).get("data", {}).get("groups", [])
    if isinstance(groups, list) and groups:
        chosen = None
        for g in groups:
            if isinstance(g, dict) and "gemini" in str(g.get("name", "")).lower():
                chosen = g
                break
        if chosen is None:
            chosen = groups[0] if isinstance(groups[0], dict) else None
        if chosen:
            h5 = None
            wk = None
            h5_rts = 0
            wk_rts = 0
            for b in chosen.get("buckets", []):
                if not isinstance(b, dict):
                    continue
                frac = b.get("remaining_fraction")
                if not isinstance(frac, (int, float)):
                    continue
                pct = max(0, min(100, int(round(frac * 100.0))))
                rts = parse_iso_ts(b.get("reset_time"))
                win = str(b.get("window", "")).lower()
                bid = str(b.get("id", "")).lower()
                if win == "5h" or "5h" in bid:
                    h5 = pct
                    h5_rts = rts
                elif win == "weekly" or "weekly" in bid:
                    wk = pct
                    wk_rts = rts
            if h5 is not None or wk is not None:
                return h5, wk, h5_rts, wk_rts

    return None, None, 0, 0


def extract_from_text(raw):
    # Fallback parser for human-readable rows like "Gemini ... 5-hour ... 82%"
    h5_vals = []
    wk_vals = []
    for line in raw.splitlines():
        lo = line.lower()
        m = re.search(r"(\d{1,3}(?:\.\d+)?)\s*%", line)
        if not m:
            continue
        pct = max(0, min(100, int(round(float(m.group(1))))))
        if any(w in lo for w in ("5h", "5-hour", "5 hour", "five")):
            h5_vals.append((lo, pct))
        elif any(w in lo for w in ("week", "weekly", "7d")):
            wk_vals.append((lo, pct))

    def pick(vals):
        if not vals:
            return None
        gemini = [v for c, v in vals if "gemini" in c]
        pool = gemini if gemini else [v for _, v in vals]
        return min(pool)

    return pick(h5_vals), pick(wk_vals)


def parse_raw(raw):
    if not raw or not raw.strip():
        return {"valid": 0, "reason": "empty"}
    lo = raw.lower()
    if "please sign in" in lo or "not signed in" in lo or "unauthenticated" in lo:
        return {"valid": 0, "reason": "not_signed_in"}
    h5, wk, h5_rts, wk_rts = extract_from_json(raw)
    if h5 is None and wk is None:
        h5, wk = extract_from_text(raw)
        h5_rts, wk_rts = 0, 0
    if h5 is None and wk is None:
        return {"valid": 0, "reason": "parse_error"}
    parts = []
    if h5 is not None:
        parts.append(f"5h {h5}%")
    if wk is not None:
        parts.append(f"周 {wk}%")
    return {
        "valid": 1,
        "h5": -1 if h5 is None else h5,
        "wk": -1 if wk is None else wk,
        "h5_reset_ts": h5_rts,
        "wk_reset_ts": wk_rts,
        "label": "AGY " + " · ".join(parts),
    }


def read_raw_ts():
    try:
        return int(open(TS_FILE, "r", encoding="utf-8").read().strip())
    except Exception:
        return 0


def format_kv(res, ts):
    if res.get("valid") == 1:
        return (
            f"VALID=1\n"
            f"UPDATED_TS={ts}\n"
            f"H5_PCT={res['h5']}\n"
            f"WK_PCT={res['wk']}\n"
            f"H5_RESET_TS={res.get('h5_reset_ts', 0)}\n"
            f"WK_RESET_TS={res.get('wk_reset_ts', 0)}\n"
            f"LABEL={res['label']}\n"
        )
    reason = res.get("reason", "unknown")
    label = "AGY 未登录" if reason == "not_signed_in" else ""
    return (
        f"VALID=0\n"
        f"UPDATED_TS={ts}\n"
        f"H5_PCT=-1\n"
        f"WK_PCT=-1\n"
        f"H5_RESET_TS=0\n"
        f"WK_RESET_TS=0\n"
        f"LABEL={label}\n"
        f"ERROR={reason}\n"
    )


def load_quota(force=False):
    global LAST_FORCE_TS
    now = time.time()
    raw_ts = read_raw_ts()

    need_refresh = (raw_ts == 0) or (now - raw_ts >= CACHE_TTL)
    if force and (now - LAST_FORCE_TS >= FORCE_COOLDOWN):
        need_refresh = True

    if need_refresh:
        LAST_FORCE_TS = now
        prev_ts = raw_ts
        try:
            open(FORCE_REQ, "w", encoding="utf-8").write(str(int(now)))
        except Exception:
            pass
        # Wait up to 15s for Android L1 poller to write updated quota.raw.ts
        deadline = time.time() + 15.0
        while time.time() < deadline:
            cur_ts = read_raw_ts()
            if cur_ts > prev_ts:
                raw_ts = cur_ts
                break
            time.sleep(0.4)

    try:
        raw = open(RAW_FILE, "r", encoding="utf-8", errors="replace").read()
    except Exception:
        raw = ""
    res = parse_raw(raw)
    ts = raw_ts if raw_ts > 0 else int(now)

    # If live fetch failed but previous valid cache is < 6h old, keep serving it
    if res.get("valid") != 1 and res.get("reason") != "not_signed_in" and os.path.exists(CACHE_FILE):
        try:
            old = open(CACHE_FILE, "r", encoding="utf-8").read()
            m_ts = re.search(r"^UPDATED_TS=(\d+)", old, re.M)
            if "VALID=1\n" in old and m_ts and (now - int(m_ts.group(1)) < 21600):
                return old
        except Exception:
            pass

    out = format_kv(res, ts)
    try:
        tmp = CACHE_FILE + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            f.write(out)
        os.replace(tmp, CACHE_FILE)
    except Exception:
        pass
    return out


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        if parsed.path not in ("/quota", "/"):
            self.send_response(404)
            self.end_headers()
            return
        qs = urllib.parse.parse_qs(parsed.query)
        force = qs.get("force", ["0"])[0] in ("1", "true", "yes")
        body = load_quota(force=force).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, fmt, *args):
        pass


if __name__ == "__main__":
    srv = http.server.ThreadingHTTPServer(("0.0.0.0", 8095), Handler)
    srv.serve_forever()
