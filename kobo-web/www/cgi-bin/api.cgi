#!/bin/sh
# Kobo N905B Unified JSON API Entrypoint
# Consolidates status, time, wake, schedule, and tracker behind a single CGI script.
# Routing: /cgi-bin/api.cgi?m=<status|time|wake|schedule|tracker>&action=<...>

BASE=/mnt/onboard/.adds/kobo-dashboard-web
CTL="$BASE/kobo-ctl.sh"
SYNC_SH="$BASE/kobo-sync.sh"
SCHED_DB="$BASE/schedule.tsv"
TASKS_DB="$BASE/tasks.tsv"
SUBS_DB="$BASE/subtasks.tsv"
WEATHER_TMP=/tmp/kobo-weather.cache
WEATHER_PERSIST="$BASE/weather.cache"
GALLERY_DIR=/mnt/onboard/gallery
PIDFILE=/tmp/kobo-gallery.pid

printf 'Content-Type: application/json; charset=utf-8\r\n'
printf 'Cache-Control: no-store\r\n\r\n'

mkdir -p "$BASE" 2>/dev/null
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

notify_ui() {
    if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE" 2>/dev/null)" 2>/dev/null; then
        kill -HUP "$(cat "$PIDFILE")" 2>/dev/null || true
    fi
}

read_body() {
    if [ -n "$CONTENT_LENGTH" ] && [ "$CONTENT_LENGTH" -gt 0 ] 2>/dev/null; then
        dd bs=1 count="$CONTENT_LENGTH" 2>/dev/null
    else
        cat
    fi
}

esc() {
    printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g'
}

normalize_values() {
    printf '%s\n' "$1" | awk -v lo="$2" -v hi="$3" -F',' '
        {
            for (i = 1; i <= NF; i++) {
                v = $i
                gsub(/^[ \t]+|[ \t]+$/, "", v)
                if (v == "" || v !~ /^[0-9]+$/) continue
                n = v + 0
                if (n >= lo && n <= hi) seen[n] = 1
            }
        }
        END {
            out = ""
            for (n = lo; n <= hi; n++) {
                if (n in seen) out = (out == "" ? n : out "," n)
            }
            print out
        }
    '
}

clamp_weight() {
    case "$1" in
        1|2|3) echo "$1" ;;
        *) echo "1" ;;
    esac
}

sched_list_json() {
    [ -f "$SCHED_DB" ] || : > "$SCHED_DB"
    awk -F'\t' '
        function esc(s) {
            gsub(/\\/, "\\\\", s)
            gsub(/"/, "\\\"", s)
            return s
        }
        BEGIN { printf "{\"ok\":true,\"rules\":["; first = 1 }
        NF >= 4 && ($2 == "W" || $2 == "M") {
            n = split($3, arr, ",")
            vals = ""
            for (i = 1; i <= n; i++) {
                if (arr[i] ~ /^[0-9]+$/) {
                    vals = (vals == "" ? (arr[i] + 0) : vals "," (arr[i] + 0))
                }
            }
            if (vals == "") next
            if (!first) printf ","
            first = 0
            printf "{\"id\":\"%s\",\"type\":\"%s\",\"value\":\"%s\",\"values\":[%s],\"title\":\"%s\"}", esc($1), $2, esc($3), vals, esc($4)
        }
        END { printf "]}\n" }
    ' "$SCHED_DB"
}

tracker_list_json() {
    [ -f "$TASKS_DB" ] || : > "$TASKS_DB"
    [ -f "$SUBS_DB" ] || : > "$SUBS_DB"
    awk -F'\t' '
        function esc(s) {
            gsub(/\\/, "\\\\", s)
            gsub(/"/, "\\\"", s)
            gsub(/\r/, "", s)
            gsub(/\n/, " ", s)
            return s
        }
        NR == FNR {
            if (NF >= 2 && $1 != "" && $2 != "") {
                tcount++
                tids[tcount] = $1
                tnames[$1] = $2
            }
            next
        }
        {
            if (NF >= 5 && $1 != "" && $2 != "" && $5 != "") {
                d = ($3 == "1") ? 1 : 0
                w = $4 + 0
                if (w < 1) w = 1
                if (w > 3) w = 3
                sc = ++sub_cnt[$2]
                s_id[$2, sc] = $1
                s_done[$2, sc] = d
                s_w[$2, sc] = w
                s_title[$2, sc] = $5
            }
        }
        END {
            printf "{\"ok\":true,\"tasks\":["
            for (i = 1; i <= tcount; i++) {
                tid = tids[i]
                if (i > 1) printf ","
                printf "{\"id\":\"%s\",\"name\":\"%s\",\"subtasks\":[", esc(tid), esc(tnames[tid])
                n = sub_cnt[tid] + 0
                for (j = 1; j <= n; j++) {
                    if (j > 1) printf ","
                    printf "{\"id\":\"%s\",\"done\":%d,\"weight\":%d,\"title\":\"%s\"}",
                        esc(s_id[tid, j]), s_done[tid, j], s_w[tid, j], esc(s_title[tid, j])
                }
                printf "]}"
            }
            printf "]}\n"
        }
    ' "$TASKS_DB" "$SUBS_DB"
}

MOD=$(get_param m)
ACTION=$(get_param action)
[ -z "$MOD" ] && MOD="status"

case "$MOD" in
    status)
        if [ "$ACTION" = "weather" ] && [ -f "$SYNC_SH" ]; then
            /bin/sh "$SYNC_SH" weather force >/dev/null 2>&1 || true
        fi

        # Single date call instead of 3 separate forks
        set -- $(/bin/date '+%Y-%m-%d %H:%M %u %d' 2>/dev/null || echo "2026-01-01 00:00 1 1")
        KOBO_TIME="$1 $2"
        KOBO_ISO_WDAY="${3:-1}"
        KOBO_MDAY=$(printf '%s' "${4:-1}" | sed 's/^0//')

        BAT_CAP=$(cat /sys/class/power_supply/mc13892_bat/capacity 2>/dev/null | tr -d '\r\n')
        [ -z "$BAT_CAP" ] && BAT_CAP=-1
        BAT_STAT=$(cat /sys/class/power_supply/mc13892_bat/status 2>/dev/null | tr -d '\r\n')

        IP=""
        IFACE=""
        for c in eth0 wlan0 mlan0; do
            if [ -d "/sys/class/net/$c" ]; then
                ADDR=$(/sbin/ifconfig "$c" 2>/dev/null | sed -n 's/.*inet addr:\([0-9.]*\).*/\1/p' | head -n 1)
                if [ -n "$ADDR" ]; then
                    IP="$ADDR"; IFACE="$c"; break
                fi
            fi
        done
        SSID=$(iwgetid -r 2>/dev/null || wpa_cli status 2>/dev/null | awk -F= '/^ssid=/{print $2; exit}')
        UP_MIN=$(awk '{printf "%d", $1/60}' /proc/uptime 2>/dev/null || echo 0)
        GALLERY_CNT=$(ls -1 "$GALLERY_DIR"/*.raw 2>/dev/null | wc -l | tr -d ' ')
        RULE_CNT=0
        [ -f "$SCHED_DB" ] && RULE_CNT=$(awk -F'\t' 'NF>=4 && ($2=="W" || $2=="M"){c++} END{print c+0}' "$SCHED_DB" 2>/dev/null || echo 0)

        UI_RUNNING="false"
        [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE" 2>/dev/null)" 2>/dev/null && UI_RUNNING="true"
        SSH_RUNNING="false"
        [ -f /tmp/kobo-dropbear.pid ] && kill -0 "$(cat /tmp/kobo-dropbear.pid 2>/dev/null)" 2>/dev/null && SSH_RUNNING="true"

        WFILE="$WEATHER_TMP"
        [ -f "$WFILE" ] || WFILE="$WEATHER_PERSIST"
        if [ -f "$WFILE" ]; then
            W_JSON=$(awk -F= '
                function esc(s) { gsub(/\\/, "\\\\", s); gsub(/"/, "\\\"", s); gsub(/\r/, "", s); return s }
                $1=="CITY"       { city=substr($0,6) }
                $1=="UPDATED_HM" { upd=substr($0,12) }
                $1=="CUR_TEMP"   { ct=$2+0; valid=1 }
                $1=="CUR_CODE"   { cc=$2+0 }
                $1=="TODAY_MIN"  { tmin=$2+0 }
                $1=="TODAY_MAX"  { tmax=$2+0 }
                $1=="TOM_CODE"   { mc=$2+0 }
                $1=="TOM_MIN"    { mmin=$2+0 }
                $1=="TOM_MAX"    { mmax=$2+0 }
                END {
                    printf "{\"valid\":%s,\"city\":\"%s\",\"updated\":\"%s\",\"curTemp\":%d,\"curCode\":%d,\"todayMin\":%d,\"todayMax\":%d,\"tomCode\":%d,\"tomMin\":%d,\"tomMax\":%d}",
                        (valid?"true":"false"), esc(city), esc(upd), ct+0, cc+0, tmin+0, tmax+0, mc+0, mmin+0, mmax+0
                }
            ' "$WFILE")
        else
            W_JSON='{"valid":false,"city":"","updated":"","curTemp":0,"curCode":0,"todayMin":0,"todayMax":0,"tomCode":0,"tomMin":0,"tomMax":0}'
        fi

        printf '{"ok":true,"battery":%d,"batteryStatus":"%s","ip":"%s","iface":"%s","ssid":"%s","uptimeMin":%d,"galleryCount":%d,"ruleCount":%d,"time":"%s","isoWday":%d,"mday":%d,"uiRunning":%s,"sshRunning":%s,"weather":%s}\n' \
            "${BAT_CAP:-0}" "$(esc "$BAT_STAT")" "$(esc "$IP")" "$(esc "$IFACE")" "$(esc "$SSID")" \
            "${UP_MIN:-0}" "${GALLERY_CNT:-0}" "${RULE_CNT:-0}" "$(esc "$KOBO_TIME")" \
            "${KOBO_ISO_WDAY:-1}" "${KOBO_MDAY:-1}" "$UI_RUNNING" "$SSH_RUNNING" "$W_JSON"
        ;;

    time)
        TS=$(printf '%s' "$DECODED_QS" | sed -n 's/.*ts=\([0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]_[0-9][0-9]:[0-9][0-9]:[0-9][0-9]\).*/\1/p' | tr '_' ' ')
        if [ -z "$TS" ]; then
            printf '{"ok":false,"error":"invalid timestamp"}\n'
            exit 1
        fi
        /bin/date -s "$TS" >/dev/null 2>&1
        /sbin/hwclock -w >/dev/null 2>&1 || true
        if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE" 2>/dev/null)" 2>/dev/null; then
            kill -USR2 "$(cat "$PIDFILE")" 2>/dev/null || true
        fi
        printf '{"ok":true,"synced":"%s"}\n' "$TS"
        ;;

    wake)
        if [ -x "$CTL" ]; then
            /bin/sh "$CTL" wake-ui </dev/null >/dev/null 2>&1 &
            printf '{"ok":true,"woke":true}\n'
        else
            printf '{"ok":false,"error":"kobo-ctl.sh not found"}\n'
        fi
        ;;

    schedule)
        [ -f "$SCHED_DB" ] || : > "$SCHED_DB"
        [ -z "$ACTION" ] && ACTION="list"
        case "$ACTION" in
            list)
                sched_list_json
                ;;
            add)
                TYPE=$(get_param type)
                RAW_VAL=$(get_param value)
                TITLE=$(read_body | tr '\r\n\t' '   ' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')
                [ -z "$TITLE" ] && TITLE=$(get_param title | tr '\r\n\t' '   ' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')
                case "$TYPE" in
                    W) NORM_VAL=$(normalize_values "$RAW_VAL" 1 7) ;;
                    M) NORM_VAL=$(normalize_values "$RAW_VAL" 1 31) ;;
                    *) printf '{"ok":false,"error":"invalid type (W or M)"}\n'; exit 0 ;;
                esac
                [ -z "$NORM_VAL" ] && { printf '{"ok":false,"error":"please select at least one valid day"}\n'; exit 0; }
                [ -z "$TITLE" ] && { printf '{"ok":false,"error":"empty title"}\n'; exit 0; }
                ID="$(/bin/date +%s)_$$"
                printf '%s\t%s\t%s\t%s\n' "$ID" "$TYPE" "$NORM_VAL" "$TITLE" >> "$SCHED_DB"
                notify_ui
                sched_list_json
                ;;
            delete)
                DEL_ID=$(get_param id)
                [ -z "$DEL_ID" ] && { printf '{"ok":false,"error":"missing id"}\n'; exit 0; }
                awk -F'\t' -v id="$DEL_ID" '$1 != id' "$SCHED_DB" > "${SCHED_DB}.tmp" && mv -f "${SCHED_DB}.tmp" "$SCHED_DB"
                notify_ui
                sched_list_json
                ;;
            *)
                printf '{"ok":false,"error":"unknown action"}\n'
                ;;
        esac
        ;;

    tracker)
        [ -f "$TASKS_DB" ] || : > "$TASKS_DB"
        [ -f "$SUBS_DB" ] || : > "$SUBS_DB"
        [ -z "$ACTION" ] && ACTION="list"
        case "$ACTION" in
            list)
                tracker_list_json
                ;;
            add_task)
                NAME=$(read_body | tr '\r\n\t' '   ' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')
                [ -z "$NAME" ] && NAME=$(get_param name | tr '\r\n\t' '   ' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')
                [ -z "$NAME" ] && { printf '{"ok":false,"error":"任务名称不能为空"}\n'; exit 0; }
                TID="t_$(/bin/date +%s)_$$"
                printf '%s\t%s\n' "$TID" "$NAME" >> "$TASKS_DB"
                notify_ui
                tracker_list_json
                ;;
            del_task)
                TID=$(get_param id)
                [ -z "$TID" ] && { printf '{"ok":false,"error":"missing id"}\n'; exit 0; }
                awk -F'\t' -v id="$TID" '$1 != id' "$TASKS_DB" > "${TASKS_DB}.tmp" && mv -f "${TASKS_DB}.tmp" "$TASKS_DB"
                awk -F'\t' -v id="$TID" '$2 != id' "$SUBS_DB" > "${SUBS_DB}.tmp" && mv -f "${SUBS_DB}.tmp" "$SUBS_DB"
                notify_ui
                tracker_list_json
                ;;
            add_sub)
                TID=$(get_param task_id)
                WEIGHT=$(clamp_weight "$(get_param weight)")
                [ -z "$TID" ] && { printf '{"ok":false,"error":"missing task_id"}\n'; exit 0; }
                if ! awk -F'\t' -v id="$TID" '$1 == id { found=1 } END { exit (found ? 0 : 1) }' "$TASKS_DB"; then
                    printf '{"ok":false,"error":"task not found"}\n'; exit 0
                fi
                TMP_LINES=/tmp/kobo-sub-add.$$
                read_body | tr -d '\r' | sed 's/\t/ /g; s/^[[:space:]]*//; s/[[:space:]]*$//' | grep -v '^$' > "$TMP_LINES"
                if [ ! -s "$TMP_LINES" ]; then
                    rm -f "$TMP_LINES"
                    printf '{"ok":false,"error":"子任务内容不能为空"}\n'; exit 0
                fi
                TS=$(/bin/date +%s)
                IDX=0
                cp "$SUBS_DB" "${SUBS_DB}.tmp"
                while IFS= read -r LINE; do
                    IDX=$((IDX + 1))
                    printf 's_%s_%s_%s\t%s\t0\t%s\t%s\n' "$TS" "$$" "$IDX" "$TID" "$WEIGHT" "$LINE" >> "${SUBS_DB}.tmp"
                done < "$TMP_LINES"
                rm -f "$TMP_LINES"
                mv -f "${SUBS_DB}.tmp" "$SUBS_DB"
                notify_ui
                tracker_list_json
                ;;
            toggle_sub)
                SID=$(get_param id)
                [ -z "$SID" ] && { printf '{"ok":false,"error":"missing id"}\n'; exit 0; }
                awk -F'\t' -v OFS='\t' -v id="$SID" '$1 == id { $3 = ($3 == "1" ? "0" : "1") } { print }' "$SUBS_DB" > "${SUBS_DB}.tmp" && mv -f "${SUBS_DB}.tmp" "$SUBS_DB"
                notify_ui
                tracker_list_json
                ;;
            set_weight)
                SID=$(get_param id)
                WEIGHT=$(clamp_weight "$(get_param weight)")
                [ -z "$SID" ] && { printf '{"ok":false,"error":"missing id"}\n'; exit 0; }
                awk -F'\t' -v OFS='\t' -v id="$SID" -v w="$WEIGHT" '$1 == id { $4 = w } { print }' "$SUBS_DB" > "${SUBS_DB}.tmp" && mv -f "${SUBS_DB}.tmp" "$SUBS_DB"
                notify_ui
                tracker_list_json
                ;;
            del_sub)
                SID=$(get_param id)
                [ -z "$SID" ] && { printf '{"ok":false,"error":"missing id"}\n'; exit 0; }
                awk -F'\t' -v id="$SID" '$1 != id' "$SUBS_DB" > "${SUBS_DB}.tmp" && mv -f "${SUBS_DB}.tmp" "$SUBS_DB"
                notify_ui
                tracker_list_json
                ;;
            *)
                printf '{"ok":false,"error":"unknown action"}\n'
                ;;
        esac
        ;;

    *)
        printf '{"ok":false,"error":"unknown module"}\n'
        ;;
esac
