#!/bin/sh
# Kobo N905B Recurring Schedule Rules CGI API (supports multi-select weekly & monthly days)
# Storage format in schedule.tsv:
#   ID<TAB>TYPE<TAB>VALUES<TAB>TITLE
# Examples:
#   1796308556_101  W  1,3,5  健身
#   1796308556_102  M  10,25  发工资
# Endpoints:
#   GET  /cgi-bin/schedule.cgi
#   POST /cgi-bin/schedule.cgi?action=add&type=W&value=1,3,5   (UTF-8 title in POST body)
#   POST /cgi-bin/schedule.cgi?action=delete&id=<ID>

BASE=/mnt/onboard/.adds/kobo-dashboard-web
DB="$BASE/schedule.tsv"
PIDFILE=/tmp/kobo-gallery.pid

printf 'Content-Type: application/json; charset=utf-8\r\n\r\n'

mkdir -p "$BASE" 2>/dev/null
[ -f "$DB" ] || : > "$DB"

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
    if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
        kill -HUP "$(cat "$PIDFILE")" 2>/dev/null || true
    fi
}

# Validate, deduplicate, and sort comma-separated integers in [min, max]
normalize_values() {
    RAW="$1"
    MIN_V="$2"
    MAX_V="$3"
    printf '%s\n' "$RAW" | awk -v lo="$MIN_V" -v hi="$MAX_V" -F',' '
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
                if (n in seen) {
                    out = (out == "" ? n : out "," n)
                }
            }
            print out
        }
    '
}

output_list_json() {
    awk -F'\t' '
        function esc(s) {
            gsub(/\\/, "\\\\", s)
            gsub(/"/, "\\\"", s)
            return s
        }
        BEGIN { printf "{\"ok\":true,\"rules\":[" ; first = 1 }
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
    ' "$DB"
}

ACTION=$(get_param action)
[ -z "$ACTION" ] && ACTION="list"

case "$ACTION" in
    list)
        output_list_json
        ;;

    add)
        TYPE=$(get_param type)
        RAW_VAL=$(get_param value)
        TITLE=$(cat | tr '\r\n\t' '   ' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')
        if [ -z "$TITLE" ]; then
            TITLE=$(get_param title | tr '\r\n\t' '   ' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')
        fi

        case "$TYPE" in
            W)
                NORM_VAL=$(normalize_values "$RAW_VAL" 1 7)
                ;;
            M)
                NORM_VAL=$(normalize_values "$RAW_VAL" 1 31)
                ;;
            *)
                printf '{"ok":false,"error":"invalid type (W or M)"}\n'
                exit 0
                ;;
        esac

        if [ -z "$NORM_VAL" ]; then
            printf '{"ok":false,"error":"please select at least one valid day"}\n'
            exit 0
        fi
        if [ -z "$TITLE" ]; then
            printf '{"ok":false,"error":"empty title"}\n'
            exit 0
        fi

        ID="$(/bin/date +%s)_$$"
        printf '%s\t%s\t%s\t%s\n' "$ID" "$TYPE" "$NORM_VAL" "$TITLE" >> "$DB"
        notify_ui
        output_list_json
        ;;

    delete)
        DEL_ID=$(get_param id)
        if [ -z "$DEL_ID" ]; then
            printf '{"ok":false,"error":"missing id"}\n'
            exit 0
        fi
        awk -F'\t' -v id="$DEL_ID" '$1 != id' "$DB" > "${DB}.tmp" && mv "${DB}.tmp" "$DB"
        notify_ui
        output_list_json
        ;;

    *)
        printf '{"ok":false,"error":"unknown action"}\n'
        ;;
esac
