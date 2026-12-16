#!/bin/sh
# Kobo N905B Custom Terminal Boot & Supervisor Script
# Cleanly terminates stock `sickel` watchdog + `nickel` UI via SIGTERM and supervises custom UI

BASE=/mnt/onboard/.adds/kobo-dashboard-web
BIN="$BASE/bin/kobo-gallery"
RUN_BIN=/tmp/kobo-gallery-bin
WIFI_SH="$BASE/kobo-wifi.sh"
HTTPD_SH="$BASE/kobo-dashboard-httpd.sh"
RESCUE_FLAG=/mnt/onboard/RESCUE
LOGFILE=/tmp/kobo-boot.log

log() {
    echo "[$(date +%H:%M:%S)] $1" >> "$LOGFILE"
}

# 1. Always ensure telnetd (via inetd) & Dropbear SSH + tools (fbink/curl) are available
if ! pidof inetd >/dev/null 2>&1; then
    /usr/sbin/inetd /etc/inetd.conf &
fi
if [ -f "$BASE/kobo-ssh.sh" ]; then
    /bin/sh "$BASE/kobo-ssh.sh" >/dev/null 2>&1 &
fi

# 2. Failsafe check: if /mnt/onboard/RESCUE exists, keep stock system & exit
if [ -f "$RESCUE_FLAG" ]; then
    log "RESCUE flag found at $RESCUE_FLAG, skipping custom UI takeover."
    exit 0
fi

mkdir -p /mnt/onboard/gallery
chmod +x "$BIN" "$WIFI_SH" "$HTTPD_SH" "$BASE/www/cgi-bin/"*.cgi 2>/dev/null

# 3. Ensure Web Cast HTTPD is running on port 8080
/bin/sh "$HTTPD_SH"

# 4. Supervisor loop: wait briefly for WiFi init, then terminate sickel/nickel & launch custom UI
(
    sleep 4
    killall -TERM sickel fickel strickel hindenburg nickel adobe-fulfillment on-animator.sh kobo-dashboard-listen.sh 2>/dev/null
    sleep 1
    killall -9 sickel fickel strickel hindenburg nickel kobo-dashboard-listen.sh 2>/dev/null
    printf 'V' > /dev/watchdog 2>/dev/null || true
    log "Stock sickel/nickel terminated and watchdog disarmed."

    while [ ! -f "$RESCUE_FLAG" ]; do
        if [ -f "$BIN" ]; then
            cp "$BIN" "$RUN_BIN" 2>/dev/null && chmod +x "$RUN_BIN" 2>/dev/null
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
