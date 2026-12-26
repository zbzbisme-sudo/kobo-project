#!/bin/sh
# Kobo N905B Unified Service Controller
# Usage: kobo-ctl.sh {start-web|start-ssh|start-ui|restart-ui|wake-ui|status}

export PATH="/sbin:/usr/sbin:/bin:/usr/bin:$PATH"
BASE=/mnt/onboard/.adds/kobo-dashboard-web
WEBROOT="$BASE/www"
BIN="$BASE/bin/kobo-gallery"
RUN_BIN=/tmp/kobo-gallery-bin
HTTPD_PID=/tmp/kobo-dashboard-httpd.pid
UI_PID=/tmp/kobo-gallery.pid
SSH_PID=/tmp/kobo-dropbear.pid
PORT=8080

pid_alive() {
    [ -f "$1" ] && kill -0 "$(cat "$1" 2>/dev/null)" 2>/dev/null
}

stop_stock_ui() {
    killall -TERM sickel fickel strickel hindenburg nickel adobe-fulfillment on-animator.sh kobo-dashboard-listen.sh 2>/dev/null
    sleep 1
    killall -9 sickel fickel strickel hindenburg nickel kobo-dashboard-listen.sh 2>/dev/null
    printf 'V' > /dev/watchdog 2>/dev/null || true
}

start_ui_proc() {
    chmod +x "$BIN" 2>/dev/null
    cp -f "$BIN" "$RUN_BIN" 2>/dev/null && chmod +x "$RUN_BIN" 2>/dev/null
    if [ -x "$RUN_BIN" ]; then
        "$RUN_BIN" </dev/null >/tmp/kobo-gallery.log 2>&1 &
    else
        "$BIN" </dev/null >/tmp/kobo-gallery.log 2>&1 &
    fi
    echo $! > "$UI_PID"
}

case "${1:-status}" in
    start-ssh)
        [ -f "$BASE/kobo-ssh.sh" ] && /bin/sh "$BASE/kobo-ssh.sh" >/dev/null 2>&1 &
        ;;

    start-web)
        mkdir -p /mnt/onboard/gallery
        if pid_alive "$HTTPD_PID"; then
            exit 0
        fi
        busybox httpd -f -p "$PORT" -h "$WEBROOT" </dev/null >>/tmp/kobo-dashboard-httpd.log 2>&1 &
        echo $! > "$HTTPD_PID"
        ;;

    start-ui)
        if pid_alive "$UI_PID"; then
            exit 0
        fi
        stop_stock_ui
        start_ui_proc
        ;;

    wake-ui)
        if pid_alive "$UI_PID"; then
            kill -USR2 "$(cat "$UI_PID")" 2>/dev/null
            exit 0
        fi
        stop_stock_ui
        start_ui_proc
        ;;

    restart-ui)
        if pid_alive "$UI_PID"; then
            OLD=$(cat "$UI_PID")
            kill -TERM "$OLD" 2>/dev/null
            sleep 1
            kill -0 "$OLD" 2>/dev/null && kill -9 "$OLD" 2>/dev/null
            sleep 1
        fi
        start_ui_proc
        ;;

    status)
        printf 'UI:    %s\n' "$(pid_alive "$UI_PID" && echo "running (pid $(cat "$UI_PID"))" || echo "stopped")"
        printf 'HTTPD: %s\n' "$(pid_alive "$HTTPD_PID" && echo "running (pid $(cat "$HTTPD_PID"))" || echo "stopped")"
        printf 'SSH:   %s\n' "$(pid_alive "$SSH_PID" && echo "running (pid $(cat "$SSH_PID"))" || echo "stopped")"
        ps | awk '/kobo-gallery-bin|busybox httpd|dropbear|wpa_supplicant/ && !/awk/'
        ;;

    *)
        echo "Usage: $0 {start-web|start-ssh|start-ui|restart-ui|wake-ui|status}"
        exit 1
        ;;
esac
