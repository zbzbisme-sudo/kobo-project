#!/bin/sh
# Kobo N905B Live System & Weather Status CGI API
# GET  /cgi-bin/status.cgi                -> return full Kobo telemetry JSON
# POST /cgi-bin/status.cgi?action=weather -> force refresh weather & return JSON

BASE=/mnt/onboard/.adds/kobo-dashboard-web
WEATHER_TMP=/tmp/kobo-weather.cache
WEATHER_PERSIST="$BASE/weather.cache"
SYNC_SH="$BASE/kobo-sync.sh"
GALLERY_DIR=/mnt/onboard/gallery
SCHED_DB="$BASE/schedule.tsv"

printf 'Content-Type: application/json; charset=utf-8\r\n\r\n'

DECODED_QS=$(busybox httpd -d "$QUERY_STRING" 2>/dev/null || printf '%s' "$QUERY_STRING")
ACTION=$(printf '%s' "$DECODED_QS" | awk -F'&' '{for(i=1;i<=NF;i++) if(index($i,"action=")==1){print substr($i,8); exit}}')

if [ "$ACTION" = "weather" ] && [ -f "$SYNC_SH" ]; then
    /bin/sh "$SYNC_SH" weather force >/dev/null 2>&1 || true
fi

esc() {
    printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g'
}

BAT_CAP=$(cat /sys/class/power_supply/mc13892_bat/capacity 2>/dev/null | tr -d '\r\n')
[ -z "$BAT_CAP" ] && BAT_CAP=-1
BAT_STAT=$(cat /sys/class/power_supply/mc13892_bat/status 2>/dev/null | tr -d '\r\n')

IP=""
IFACE=""
for c in eth0 wlan0 mlan0; do
    if [ -d "/sys/class/net/$c" ]; then
        ADDR=$(/sbin/ifconfig "$c" 2>/dev/null | sed -n 's/.*inet addr:\([0-9.]*\).*/\1/p' | head -n 1)
        if [ -n "$ADDR" ]; then
            IP="$ADDR"
            IFACE="$c"
            break
        fi
    fi
done

SSID=$(iwgetid -r 2>/dev/null || wpa_cli status 2>/dev/null | awk -F= '/^ssid=/{print $2; exit}')
UP_MIN=$(awk '{printf "%d", $1/60}' /proc/uptime 2>/dev/null || echo 0)
GALLERY_CNT=$(ls -1 "$GALLERY_DIR"/*.raw 2>/dev/null | wc -l | tr -d ' ')
RULE_CNT=$(awk -F'\t' 'NF>=4 && ($2=="W" || $2=="M"){c++} END{print c+0}' "$SCHED_DB" 2>/dev/null || echo 0)
KOBO_TIME=$(/bin/date '+%Y-%m-%d %H:%M' 2>/dev/null)
KOBO_ISO_WDAY=$(/bin/date '+%u' 2>/dev/null || echo 1)
KOBO_MDAY=$(/bin/date '+%d' 2>/dev/null | sed 's/^0//')

WFILE="$WEATHER_TMP"
[ -f "$WFILE" ] || WFILE="$WEATHER_PERSIST"
W_VALID="false"
W_CITY=""
W_UPDATED=""
W_CUR_TEMP=0
W_CUR_CODE=0
W_TODAY_MIN=0
W_TODAY_MAX=0
W_TOM_CODE=0
W_TOM_MIN=0
W_TOM_MAX=0

if [ -f "$WFILE" ]; then
    W_CITY=$(awk -F= '/^CITY=/{print $2; exit}' "$WFILE")
    W_UPDATED=$(awk -F= '/^UPDATED_HM=/{print $2; exit}' "$WFILE")
    W_CUR_TEMP=$(awk -F= '/^CUR_TEMP=/{print $2; exit}' "$WFILE")
    W_CUR_CODE=$(awk -F= '/^CUR_CODE=/{print $2; exit}' "$WFILE")
    W_TODAY_MIN=$(awk -F= '/^TODAY_MIN=/{print $2; exit}' "$WFILE")
    W_TODAY_MAX=$(awk -F= '/^TODAY_MAX=/{print $2; exit}' "$WFILE")
    W_TOM_CODE=$(awk -F= '/^TOM_CODE=/{print $2; exit}' "$WFILE")
    W_TOM_MIN=$(awk -F= '/^TOM_MIN=/{print $2; exit}' "$WFILE")
    W_TOM_MAX=$(awk -F= '/^TOM_MAX=/{print $2; exit}' "$WFILE")
    [ -n "$W_CUR_TEMP" ] && W_VALID="true"
fi

UI_RUNNING="false"
if [ -f /tmp/kobo-gallery.pid ] && kill -0 "$(cat /tmp/kobo-gallery.pid)" 2>/dev/null; then
    UI_RUNNING="true"
fi

SSH_RUNNING="false"
if [ -f /tmp/kobo-dropbear.pid ] && kill -0 "$(cat /tmp/kobo-dropbear.pid)" 2>/dev/null; then
    SSH_RUNNING="true"
fi

printf '{"ok":true,"battery":%d,"batteryStatus":"%s","ip":"%s","iface":"%s","ssid":"%s","uptimeMin":%d,"galleryCount":%d,"ruleCount":%d,"time":"%s","isoWday":%d,"mday":%d,"uiRunning":%s,"sshRunning":%s,"weather":{"valid":%s,"city":"%s","updated":"%s","curTemp":%d,"curCode":%d,"todayMin":%d,"todayMax":%d,"tomCode":%d,"tomMin":%d,"tomMax":%d}}\n' \
    "${BAT_CAP:-0}" "$(esc "$BAT_STAT")" "$(esc "$IP")" "$(esc "$IFACE")" "$(esc "$SSID")" \
    "${UP_MIN:-0}" "${GALLERY_CNT:-0}" "${RULE_CNT:-0}" "$(esc "$KOBO_TIME")" \
    "${KOBO_ISO_WDAY:-1}" "${KOBO_MDAY:-1}" "$UI_RUNNING" "$SSH_RUNNING" \
    "$W_VALID" "$(esc "$W_CITY")" "$(esc "$W_UPDATED")" \
    "${W_CUR_TEMP:-0}" "${W_CUR_CODE:-0}" "${W_TODAY_MIN:-0}" "${W_TODAY_MAX:-0}" \
    "${W_TOM_CODE:-0}" "${W_TOM_MIN:-0}" "${W_TOM_MAX:-0}"
