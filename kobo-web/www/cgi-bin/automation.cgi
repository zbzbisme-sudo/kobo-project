#!/bin/sh
# Kobo N905B Automation Settings CGI API (iPhone presence unlock + Scheduled lock/unlock)
# Endpoints:
#   GET  /cgi-bin/automation.cgi                 -> read current settings JSON
#   POST /cgi-bin/automation.cgi?action=save&... -> validate, save automation.conf, send SIGHUP
#   POST /cgi-bin/automation.cgi?action=test&iphone_ip=... -> probe IP right now

BASE=/mnt/onboard/.adds/kobo-dashboard-web
CONF="$BASE/automation.conf"
PRESENCE_SH="$BASE/kobo-presence.sh"
PIDFILE=/tmp/kobo-gallery.pid

printf 'Content-Type: application/json; charset=utf-8\r\n\r\n'

mkdir -p "$BASE" 2>/dev/null

# Defaults (presence interval locked to 1 min)
IPHONE_ENABLED=1
IPHONE_IP="192.168.0.209"
IPHONE_INTERVAL_MIN=1
SCHED_LOCK_ENABLED=1
LOCK_TIME="00:00"
UNLOCK_TIME="06:30"

load_conf() {
    if [ -f "$CONF" ]; then
        v=$(awk -F= '/^IPHONE_ENABLED=/{print $2; exit}' "$CONF" | tr -d '\r\n" ')
        [ -n "$v" ] && IPHONE_ENABLED="$v"
        v=$(awk -F= '/^IPHONE_IP=/{print $2; exit}' "$CONF" | tr -d '\r\n" ')
        [ -n "$v" ] && IPHONE_IP="$v"
        v=$(awk -F= '/^IPHONE_INTERVAL_MIN=/{print $2; exit}' "$CONF" | tr -d '\r\n" ')
        [ -n "$v" ] && IPHONE_INTERVAL_MIN="$v"
        v=$(awk -F= '/^SCHED_LOCK_ENABLED=/{print $2; exit}' "$CONF" | tr -d '\r\n" ')
        [ -n "$v" ] && SCHED_LOCK_ENABLED="$v"
        v=$(awk -F= '/^LOCK_TIME=/{print $2; exit}' "$CONF" | tr -d '\r\n" ')
        [ -n "$v" ] && LOCK_TIME="$v"
        v=$(awk -F= '/^UNLOCK_TIME=/{print $2; exit}' "$CONF" | tr -d '\r\n" ')
        [ -n "$v" ] && UNLOCK_TIME="$v"
    fi
}

DECODED_QS=$(busybox httpd -d "$QUERY_STRING" 2>/dev/null || printf '%s' "$QUERY_STRING")

get_param() {
    printf '%s' "$DECODED_QS" | awk -v key="$1" -F'&' '
        {
            for (i = 1; i <= NF; i++) {
                if (index($i, key "=") == 1) {
                    print substr($i, length(key) + 2)
                    exit
                }
            }
        }'
}

valid_hhmm() {
    printf '%s\n' "$1" | awk -F: '
        NF == 2 && $1 ~ /^[0-9][0-9]$/ && $2 ~ /^[0-9][0-9]$/ {
            h = $1 + 0; m = $2 + 0;
            if (h >= 0 && h <= 23 && m >= 0 && m <= 59) exit 0
        }
        { exit 1 }
    '
}

valid_ip() {
    printf '%s\n' "$1" | awk -F. '
        NF == 4 {
            for (i = 1; i <= 4; i++) {
                if ($i !~ /^[0-9]+$/ || ($i + 0) < 0 || ($i + 0) > 255) exit 1
            }
            exit 0
        }
        { exit 1 }
    '
}

output_json() {
    printf '{"ok":true,"iphoneEnabled":%s,"iphoneIp":"%s","iphoneIntervalMin":%d,"schedLockEnabled":%s,"lockTime":"%s","unlockTime":"%s"}\n' \
        "$([ "$IPHONE_ENABLED" = "1" ] && echo true || echo false)" \
        "$IPHONE_IP" \
        "$IPHONE_INTERVAL_MIN" \
        "$([ "$SCHED_LOCK_ENABLED" = "1" ] && echo true || echo false)" \
        "$LOCK_TIME" \
        "$UNLOCK_TIME"
}

load_conf
ACTION=$(get_param action)
[ -z "$ACTION" ] && ACTION="get"

case "$ACTION" in
    get)
        output_json
        ;;

    save)
        P_IE=$(get_param iphone_enabled)
        P_IP=$(get_param iphone_ip)
        P_IV=$(get_param iphone_interval)
        P_SE=$(get_param sched_lock_enabled)
        P_LT=$(get_param lock_time)
        P_UT=$(get_param unlock_time)

        [ "$P_IE" = "1" ] || [ "$P_IE" = "true" ] && IPHONE_ENABLED=1 || IPHONE_ENABLED=0
        [ "$P_SE" = "1" ] || [ "$P_SE" = "true" ] && SCHED_LOCK_ENABLED=1 || SCHED_LOCK_ENABLED=0

        if [ -n "$P_IP" ]; then
            if ! valid_ip "$P_IP"; then
                printf '{"ok":false,"error":"无效的 IPv4 地址"}\n'
                exit 0
            fi
            IPHONE_IP="$P_IP"
        fi

        # Presence detection interval is locked to 1 minute
        IPHONE_INTERVAL_MIN=1

        if [ -n "$P_LT" ]; then
            if ! valid_hhmm "$P_LT"; then
                printf '{"ok":false,"error":"锁屏时间格式无效 (HH:MM)"}\n'
                exit 0
            fi
            LOCK_TIME="$P_LT"
        fi

        if [ -n "$P_UT" ]; then
            if ! valid_hhmm "$P_UT"; then
                printf '{"ok":false,"error":"解锁时间格式无效 (HH:MM)"}\n'
                exit 0
            fi
            UNLOCK_TIME="$P_UT"
        fi

        {
            printf 'IPHONE_ENABLED=%s\n' "$IPHONE_ENABLED"
            printf 'IPHONE_IP=%s\n' "$IPHONE_IP"
            printf 'IPHONE_INTERVAL_MIN=%s\n' "$IPHONE_INTERVAL_MIN"
            printf 'SCHED_LOCK_ENABLED=%s\n' "$SCHED_LOCK_ENABLED"
            printf 'LOCK_TIME=%s\n' "$LOCK_TIME"
            printf 'UNLOCK_TIME=%s\n' "$UNLOCK_TIME"
        } > "${CONF}.tmp" && mv "${CONF}.tmp" "$CONF"

        if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
            kill -HUP "$(cat "$PIDFILE")" 2>/dev/null || true
        fi

        output_json
        ;;

    test)
        P_IP=$(get_param iphone_ip)
        TARGET="$IPHONE_IP"
        if [ -n "$P_IP" ]; then
            if ! valid_ip "$P_IP"; then
                printf '{"ok":false,"error":"无效的 IPv4 地址"}\n'
                exit 0
            fi
            TARGET="$P_IP"
        fi
        if /bin/sh "$PRESENCE_SH" check "$TARGET" >/dev/null 2>&1; then
            printf '{"ok":true,"online":true,"ip":"%s"}\n' "$TARGET"
        else
            printf '{"ok":true,"online":false,"ip":"%s"}\n' "$TARGET"
        fi
        ;;

    *)
        printf '{"ok":false,"error":"unknown action"}\n'
        ;;
esac
