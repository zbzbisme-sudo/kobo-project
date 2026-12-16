#!/bin/sh
BASE=/mnt/onboard/.adds/kobo-dashboard-web
BIN="$BASE/bin/kobo-gallery"
LAUNCH="$BASE/kobo-gallery-launch.sh"
PIDFILE=/tmp/kobo-gallery.pid

printf 'Content-Type: application/json\r\n\r\n'

if [ ! -f "$BIN" ]; then
    printf '{"ok":false,"error":"kobo-gallery binary not found"}\n'
    exit 0
fi

# If already running, send SIGUSR2 to wake up / return to Clock home screen and repaint
if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
    kill -USR2 "$(cat "$PIDFILE")" 2>/dev/null
    printf '{"ok":true,"alreadyRunning":true,"woke":true}\n'
    exit 0
fi

if pidof kobo-gallery >/dev/null 2>&1; then
    killall -USR2 kobo-gallery 2>/dev/null
    printf '{"ok":true,"alreadyRunning":true,"woke":true}\n'
    exit 0
fi

# Launch via /bin/sh with redirected stdio so busybox httpd CGI does not hang or fail on FAT32 perms
/bin/sh "$LAUNCH" </dev/null >/tmp/kobo-gallery.log 2>&1 &
printf '{"ok":true,"launched":true}\n'
