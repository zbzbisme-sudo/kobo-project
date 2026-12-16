#!/bin/sh
# Kobo N905B Bidirectional LAN iPhone Presence Detector
# Detects iPhone on local LAN via arping (works even when iPhone screen is off) + ping fallback.
# Usage:
#   kobo-presence.sh check [IP]       -> exit 0 if online, 1 if offline (assumes Wi-Fi is up)
#   kobo-presence.sh away_probe [IP]  -> run while unlocked: if IP offline (confirmed after 5s retry),
#                                        request kobo-gallery to enter lock mode via /tmp/kobo-req-lock + SIGHUP
#   kobo-presence.sh wake_probe [IP]  -> run while locked: briefly wake Wi-Fi, probe IP:
#                                        if online -> send SIGUSR2 to unlock kobo-gallery
#                                        if offline & still locked -> turn Wi-Fi back down

BASE=/mnt/onboard/.adds/kobo-dashboard-web
CONF="$BASE/automation.conf"
WIFI_SH="$BASE/kobo-wifi.sh"
PIDFILE=/tmp/kobo-gallery.pid
LOCK_FLAG=/tmp/kobo-locked
REQ_LOCK_FLAG=/tmp/kobo-req-lock
PROBE_LOCK=/tmp/kobo-presence.lock
LAST_STATUS_FILE=/tmp/kobo-presence.last

IPHONE_IP="192.168.0.209"
if [ -f "$CONF" ]; then
    CFG_IP=$(awk -F= '/^IPHONE_IP=/{print $2; exit}' "$CONF" 2>/dev/null | tr -d '\r\n" ')
    [ -n "$CFG_IP" ] && IPHONE_IP="$CFG_IP"
fi

ACTION="${1:-check}"
[ -n "$2" ] && IPHONE_IP="$2"

detect_iface() {
    for c in eth0 wlan0 mlan0; do
        if [ -d "/sys/class/net/$c" ]; then
            echo "$c"
            return
        fi
    done
    echo "eth0"
}

check_host_once() {
    TARGET="$1"
    IFACE=$(detect_iface)

    # 1. ARP probe (most reliable for sleeping iPhones on same LAN)
    if command -v arping >/dev/null 2>&1; then
        if arping -c 2 -w 2 -I "$IFACE" "$TARGET" >/dev/null 2>&1; then
            return 0
        fi
    fi

    # 2. ICMP ping fallback
    if ping -c 2 -W 1 "$TARGET" >/dev/null 2>&1; then
        return 0
    fi

    return 1
}

record_result() {
    NOW_HM=$(/bin/date '+%H:%M' 2>/dev/null || echo "--:--")
    printf '%s %s %s\n' "$NOW_HM" "$1" "$2" > "$LAST_STATUS_FILE" 2>/dev/null
}

acquire_lock() {
    NOW_S=$(/bin/date +%s 2>/dev/null || echo 0)
    if [ -f "$PROBE_LOCK" ]; then
        OLD_PID=$(awk '{print $1}' "$PROBE_LOCK" 2>/dev/null)
        OLD_TS=$(awk '{print $2}' "$PROBE_LOCK" 2>/dev/null)
        case "$OLD_TS" in ''|*[!0-9]*) OLD_TS=0 ;; esac
        if [ -n "$OLD_PID" ] && kill -0 "$OLD_PID" 2>/dev/null; then
            AGE=$((NOW_S - OLD_TS))
            if [ "$OLD_TS" -gt 0 ] && [ "$AGE" -ge 45 ]; then
                kill -9 "$OLD_PID" 2>/dev/null || true
            else
                exit 0
            fi
        fi
    fi
    printf '%s %s\n' "$$" "$NOW_S" > "$PROBE_LOCK"
    trap 'rm -f "$PROBE_LOCK"' EXIT
}

case "$ACTION" in
    check)
        if check_host_once "$IPHONE_IP"; then
            record_result "ONLINE" "$IPHONE_IP"
            exit 0
        else
            record_result "OFFLINE" "$IPHONE_IP"
            exit 1
        fi
        ;;

    away_probe)
        acquire_lock
        # Only run if currently unlocked
        [ -f "$LOCK_FLAG" ] && exit 0

        IFACE=$(detect_iface)
        # If Kobo itself lost Wi-Fi IP, do not falsely assume iPhone left
        if ! /sbin/ifconfig "$IFACE" 2>/dev/null | grep -q "inet addr:"; then
            exit 0
        fi

        if check_host_once "$IPHONE_IP"; then
            record_result "ONLINE" "$IPHONE_IP"
            exit 0
        fi

        # Double-check after 5s to avoid single-packet jitter
        sleep 5
        [ -f "$LOCK_FLAG" ] && exit 0
        if check_host_once "$IPHONE_IP"; then
            record_result "ONLINE" "$IPHONE_IP"
            exit 0
        fi

        # Confirmed offline -> request kobo-gallery to lock
        record_result "OFFLINE_LOCK" "$IPHONE_IP"
        touch "$REQ_LOCK_FLAG"
        if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
            kill -HUP "$(cat "$PIDFILE")" 2>/dev/null || true
        fi
        exit 1
        ;;

    wake_probe)
        acquire_lock
        # Only run if still locked
        [ -f "$LOCK_FLAG" ] || exit 0

        IFACE=$(detect_iface)
        WAS_DOWN=0
        if ! /sbin/ifconfig "$IFACE" 2>/dev/null | grep -q "inet addr:"; then
            WAS_DOWN=1
            /bin/sh "$WIFI_SH" probe >/dev/null 2>&1
            TRIES=0
            while [ "$TRIES" -lt 4 ]; do
                if /sbin/ifconfig "$IFACE" 2>/dev/null | grep -q "inet addr:"; then
                    break
                fi
                sleep 1
                TRIES=$((TRIES + 1))
            done
        fi

        if check_host_once "$IPHONE_IP"; then
            record_result "ONLINE_UNLOCK" "$IPHONE_IP"
            if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
                kill -USR2 "$(cat "$PIDFILE")" 2>/dev/null || true
            fi
            exit 0
        fi

        record_result "OFFLINE" "$IPHONE_IP"
        if [ "$WAS_DOWN" = "1" ] && [ -f "$LOCK_FLAG" ]; then
            /bin/sh "$WIFI_SH" down >/dev/null 2>&1
        fi
        exit 1
        ;;
esac
