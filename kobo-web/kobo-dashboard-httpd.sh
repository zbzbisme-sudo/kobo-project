#!/bin/sh
# Kobo dashboard Web server. Run this on the Kobo as root.

BASE=/mnt/onboard/.adds/kobo-dashboard-web
WEBROOT="$BASE/www"
PIDFILE=/tmp/kobo-dashboard-httpd.pid
LOGFILE=/tmp/kobo-dashboard-httpd.log
PORT=8080

mkdir -p /mnt/onboard/gallery

# Ensure Dropbear SSH & static tools (fbink/curl/scp) are initialized on every boot
if [ -f "$BASE/kobo-ssh.sh" ]; then
    /bin/sh "$BASE/kobo-ssh.sh" >/dev/null 2>&1 &
fi

if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
    exit 0
fi

busybox httpd -f -p "$PORT" -h "$WEBROOT" </dev/null >>"$LOGFILE" 2>&1 &
echo $! > "$PIDFILE"
