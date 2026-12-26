#!/bin/sh
# Kobo N905B Custom Terminal Boot & Supervisor Script
# Delegates service lifecycle to kobo-ctl.sh and keeps RESCUE failsafe intact

BASE=/mnt/onboard/.adds/kobo-dashboard-web
CTL="$BASE/kobo-ctl.sh"
BIN="$BASE/bin/kobo-gallery"
RUN_BIN=/tmp/kobo-gallery-bin
RESCUE_FLAG=/mnt/onboard/RESCUE
LOGFILE=/tmp/kobo-boot.log

log() {
    echo "[$(date +%H:%M:%S)] $1" >> "$LOGFILE"
}

# 1. Ensure telnetd (rescue), Dropbear SSH, and Web Console are up
if ! pidof inetd >/dev/null 2>&1; then
    /usr/sbin/inetd /etc/inetd.conf &
fi
chmod +x "$CTL" "$BIN" "$BASE/kobo-wifi.sh" "$BASE/kobo-sync.sh" "$BASE/kobo-presence.sh" "$BASE/www/cgi-bin/"*.cgi 2>/dev/null
/bin/sh "$CTL" start-ssh
/bin/sh "$CTL" start-web

# 2. Failsafe check: if /mnt/onboard/RESCUE exists, keep stock system & exit
if [ -f "$RESCUE_FLAG" ]; then
    log "RESCUE flag found at $RESCUE_FLAG, skipping custom UI takeover."
    exit 0
fi

# 3. Supervisor loop: wait briefly for WiFi init, terminate stock UI, and supervise kobo-gallery
(
    sleep 4
    killall -TERM sickel fickel strickel hindenburg nickel adobe-fulfillment on-animator.sh kobo-dashboard-listen.sh 2>/dev/null
    sleep 1
    killall -9 sickel fickel strickel hindenburg nickel kobo-dashboard-listen.sh 2>/dev/null
    printf 'V' > /dev/watchdog 2>/dev/null || true
    log "Stock sickel/nickel terminated and watchdog disarmed."

    while [ ! -f "$RESCUE_FLAG" ]; do
        if [ -f "$BIN" ]; then
            cp -f "$BIN" "$RUN_BIN" 2>/dev/null && chmod +x "$RUN_BIN" 2>/dev/null
            log "Starting kobo-gallery unified terminal..."
            if [ -x "$RUN_BIN" ]; then
                "$RUN_BIN" </dev/null >/tmp/kobo-gallery.log 2>&1
            else
                "$BIN" </dev/null >/tmp/kobo-gallery.log 2>&1
            fi
            log "kobo-gallery exited ($?), respawning in 2s..."
        else
            log "ERROR: $BIN not found!"
            sleep 10
        fi
        sleep 2
    done
) &
