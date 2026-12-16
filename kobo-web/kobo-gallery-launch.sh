#!/bin/sh
BASE=/mnt/onboard/.adds/kobo-dashboard-web
BIN="$BASE/bin/kobo-gallery"
RUN_BIN=/tmp/kobo-gallery-bin
PIDFILE=/tmp/kobo-gallery.pid

# 1. If kobo-gallery is already running, wake it to Clock page via SIGUSR2
if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
    kill -USR2 "$(cat "$PIDFILE")" 2>/dev/null
    exit 0
fi

# 2. Stop legacy 3-second repaint listener
for PID in $(ps | awk '/kobo-dashboard-listen.sh/ && !/awk/ {print $1}'); do
    kill -9 "$PID" 2>/dev/null
done

# 3. Cleanly terminate stock watchdog (sickel/fickel/strickel) & nickel with SIGTERM first
#    so sickel disarms /dev/watchdog and nickel releases /dev/input/event0 EVIOCGRAB lock!
killall -TERM sickel fickel strickel hindenburg nickel adobe-fulfillment on-animator.sh 2>/dev/null
sleep 1
killall -9 sickel fickel strickel hindenburg nickel 2>/dev/null
printf 'V' > /dev/watchdog 2>/dev/null || true

# 4. Copy binary to /tmp (tmpfs) to guarantee +x execution permission regardless of FAT32 mount flags
cp "$BIN" "$RUN_BIN" 2>/dev/null && chmod +x "$RUN_BIN" 2>/dev/null
chmod +x "$BIN" 2>/dev/null

if [ -x "$RUN_BIN" ]; then
    "$RUN_BIN" </dev/null >>/tmp/kobo-gallery.log 2>&1 &
else
    "$BIN" </dev/null >>/tmp/kobo-gallery.log 2>&1 &
fi
echo $! > "$PIDFILE"
