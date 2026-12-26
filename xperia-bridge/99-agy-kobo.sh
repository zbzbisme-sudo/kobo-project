#!/system/bin/sh
ROOT=/data/local/alpine-rootfs
AGY_DIR=/data/local/agy
AGY_BIN="$AGY_DIR/antigravity"
SVC_DIR="$ROOT/opt/services/agy-kobo"
RAW_FILE="$SVC_DIR/quota.raw.txt"
TS_FILE="$SVC_DIR/quota.raw.ts"
FORCE_REQ="$SVC_DIR/force.req"
PIDFILE="$ROOT/run/agy-kobo-watchdog.pid"
HTTP_PIDFILE="$ROOT/run/agy-kobo-http.pid"
POLL_SEC=600

if [ "$1" != "--daemon" ]; then
    /system/bin/sh "$0" --daemon >/dev/null 2>&1 &
    exit 0
fi

mkdir -p "$ROOT/run" "$ROOT/var/log" "$SVC_DIR"

if [ -f "$PIDFILE" ]; then
    OLD_PID=$(cat "$PIDFILE" 2>/dev/null)
    if [ -n "$OLD_PID" ] && kill -0 "$OLD_PID" 2>/dev/null; then
        exit 0
    fi
fi
echo $$ > "$PIDFILE"

while [ "$(getprop sys.boot_completed)" != "1" ]; do sleep 2; done

ensure_http_server() {
    grep -q " $ROOT/dev " /proc/mounts || mount /dev "$ROOT/dev"
    grep -q " $ROOT/dev/pts " /proc/mounts || mount /dev/pts "$ROOT/dev/pts"
    grep -q " $ROOT/proc " /proc/mounts || mount -t proc proc "$ROOT/proc"
    grep -q " $ROOT/sys " /proc/mounts || mount -t sysfs sysfs "$ROOT/sys"
    HPID=""
    [ -f "$HTTP_PIDFILE" ] && HPID=$(cat "$HTTP_PIDFILE" 2>/dev/null)
    if [ -z "$HPID" ] || ! kill -0 "$HPID" 2>/dev/null; then
        env -i HOME=/root PATH=/bin:/sbin:/usr/bin:/usr/sbin TZ=Asia/Tokyo             chroot "$ROOT" /usr/bin/python3 /opt/services/agy-kobo/server.py             >>"$ROOT/var/log/agy-kobo.log" 2>&1 &
        HPID=$!
        echo "$HPID" > "$HTTP_PIDFILE"
        sleep 1
    fi
    [ -n "$HPID" ] && echo -500 > "/proc/$HPID/oom_score_adj" 2>/dev/null || true
}

fetch_quota() {
    [ -x "$AGY_BIN" ] || return 1
    TMP="$RAW_FILE.tmp"
    OUT=$(HOME="$AGY_DIR" timeout 20 "$AGY_BIN" usage --json 2>&1)
    if [ -n "$OUT" ]; then
        printf "%s\n" "$OUT" > "$TMP"
        mv -f "$TMP" "$RAW_FILE"
        date +%s > "$TS_FILE"
    fi
}

LAST_POLL=0
TICK=0
ensure_http_server
fetch_quota
LAST_POLL=$(date +%s)

while true; do
    sleep 1
    TICK=$((TICK + 1))
    if [ -f "$FORCE_REQ" ]; then
        rm -f "$FORCE_REQ"
        fetch_quota
        LAST_POLL=$(date +%s)
    fi
    if [ $((TICK % 60)) -eq 0 ]; then
        ensure_http_server
        NOW=$(date +%s)
        if [ $((NOW - LAST_POLL)) -ge "$POLL_SEC" ]; then
            fetch_quota
            LAST_POLL=$NOW
        fi
    fi
done
