#!/bin/sh
# Sync Kobo system clock from iPhone browser local wall-clock time
# Query format: /cgi-bin/time.cgi?ts=2026-10-25_18:05:30

PIDFILE=/tmp/kobo-gallery.pid
printf 'Content-Type: application/json\r\n\r\n'

DECODED_QS=$(busybox httpd -d "$QUERY_STRING" 2>/dev/null || printf '%s' "$QUERY_STRING")
TS=$(printf '%s' "$DECODED_QS" | sed -n 's/.*ts=\([0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]_[0-9][0-9]:[0-9][0-9]:[0-9][0-9]\).*/\1/p' | tr '_' ' ')

if [ -z "$TS" ]; then
    printf '{"ok":false,"error":"invalid timestamp"}\n'
    exit 1
fi

/bin/date -s "$TS" >/dev/null 2>&1
/sbin/hwclock -w >/dev/null 2>&1 || true

if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
    kill -USR2 "$(cat "$PIDFILE")" 2>/dev/null
fi

printf '{"ok":true,"synced":"%s"}\n' "$TS"
