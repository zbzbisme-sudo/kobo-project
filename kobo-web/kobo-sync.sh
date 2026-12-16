#!/bin/sh
# Kobo N905B Smart Sync Manager
# - Time sync: once every 24 hours (86400s) via NTP (with HTTPS Date header fallback)
# - Weather sync: once every 3 hours (10800s) via Open-Meteo HTTPS (Today + Tomorrow)
# Usage: kobo-sync.sh [auto|weather|time] [force]

BASE=/mnt/onboard/.adds/kobo-dashboard-web
CURL=/tmp/kobo-bin/curl
[ -x "$CURL" ] || CURL=/usr/bin/curl
[ -x "$CURL" ] || CURL="$BASE/bin/curl"

WEATHER_TMP=/tmp/kobo-weather.cache
WEATHER_PERSIST="$BASE/weather.cache"
LOC_CONF="$BASE/weather.conf"
LOC_CACHE="$BASE/weather.loc"
CAL_CONF="$BASE/calendar.conf"
CAL_OUT="$BASE/iphone_calendar.txt"
CAL_STAMP="$BASE/last_calsync"
TIME_STAMP_FILE="$BASE/last_timesync"
SYNC_LOCK=/tmp/kobo-sync.lock
PIDFILE=/tmp/kobo-gallery.pid

TIME_INTERVAL=86400
WEATHER_INTERVAL=10800
CAL_INTERVAL=60

NOW=$(/bin/date +%s 2>/dev/null || echo 0)

# Strict singleton lock with 45s stale-process watchdog (prevents process/RAM pileup)
acquire_sync_lock() {
    if [ -f "$SYNC_LOCK" ]; then
        OLD_PID=$(awk '{print $1}' "$SYNC_LOCK" 2>/dev/null)
        OLD_TS=$(awk '{print $2}' "$SYNC_LOCK" 2>/dev/null)
        case "$OLD_TS" in ''|*[!0-9]*) OLD_TS=0 ;; esac
        if [ -n "$OLD_PID" ] && kill -0 "$OLD_PID" 2>/dev/null; then
            AGE=$((NOW - OLD_TS))
            if [ "$OLD_TS" -gt 0 ] && [ "$AGE" -ge 45 ]; then
                kill -9 "$OLD_PID" 2>/dev/null || true
                killall -9 curl 2>/dev/null || true
            else
                exit 0
            fi
        fi
    fi
    printf '%s %s\n' "$$" "$NOW" > "$SYNC_LOCK"
    trap 'rm -f "$SYNC_LOCK" /tmp/kobo-cal.ics /tmp/kobo-cal-parsed.txt' EXIT
}

notify_ui() {
    if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
        kill -HUP "$(cat "$PIDFILE")" 2>/dev/null || true
    fi
}

sync_time() {
    FORCE="$1"
    LAST=0
    [ -f "$TIME_STAMP_FILE" ] && LAST=$(cat "$TIME_STAMP_FILE" 2>/dev/null)
    case "$LAST" in
        ''|*[!0-9]*) LAST=0 ;;
    esac

    if [ "$FORCE" != "force" ] && [ "$LAST" -gt 0 ] && [ "$NOW" -ge "$LAST" ]; then
        DIFF=$((NOW - LAST))
        if [ "$DIFF" -lt "$TIME_INTERVAL" ]; then
            return 0
        fi
    fi

    SYNCED=0
    if command -v ntpd >/dev/null 2>&1; then
        if ntpd -q -p pool.ntp.org >/dev/null 2>&1; then
            SYNCED=1
        fi
    fi

    # Fallback: HTTPS Date header (works even if UDP/123 is blocked)
    if [ "$SYNCED" = "0" ] && [ -x "$CURL" ]; then
        HDR_DATE=$("$CURL" -fsSI --connect-timeout 4 --max-time 8 https://api.open-meteo.com/ 2>/dev/null | awk 'tolower($1)=="date:" {sub(/^[^:]+:[ \t]*/,""); sub(/\r$/,""); print; exit}')
        if [ -n "$HDR_DATE" ]; then
            # Parse RFC1123: "Thu, 03 Dec 2026 13:58:10 GMT" -> "2026-12-03 13:58:10"
            UTC_STR=$(printf '%s\n' "$HDR_DATE" | awk '
                BEGIN {
                    m["Jan"]="01"; m["Feb"]="02"; m["Mar"]="03"; m["Apr"]="04";
                    m["May"]="05"; m["Jun"]="06"; m["Jul"]="07"; m["Aug"]="08";
                    m["Sep"]="09"; m["Oct"]="10"; m["Nov"]="11"; m["Dec"]="12";
                }
                {
                    if ($3 in m) printf "%04d-%s-%02d %s\n", $4, m[$3], $2, $5;
                }')
            if [ -n "$UTC_STR" ] && /bin/date -u -s "$UTC_STR" >/dev/null 2>&1; then
                SYNCED=1
            fi
        fi
    fi

    if [ "$SYNCED" = "1" ]; then
        /sbin/hwclock -w >/dev/null 2>&1 || true
        /bin/date +%s > "$TIME_STAMP_FILE" 2>/dev/null
        notify_ui
    fi
}

resolve_location() {
    LAT=""
    LON=""
    CITY=""
    if [ -f "$LOC_CONF" ]; then
        # shellcheck disable=SC1090
        . "$LOC_CONF"
    elif [ -f "$LOC_CACHE" ]; then
        # shellcheck disable=SC1090
        . "$LOC_CACHE"
    fi

    if [ -z "$LAT" ] || [ -z "$LON" ]; then
        if [ ! -x "$CURL" ]; then
            return 1
        fi
        GEO=$("$CURL" -fsS --connect-timeout 4 --max-time 8 https://ipwho.is/ 2>/dev/null)
        [ -z "$GEO" ] && return 1
        LAT=$(printf '%s' "$GEO" | sed -n 's/.*"latitude"[[:space:]]*:[[:space:]]*\([-0-9.]*\).*/\1/p' | head -n 1)
        LON=$(printf '%s' "$GEO" | sed -n 's/.*"longitude"[[:space:]]*:[[:space:]]*\([-0-9.]*\).*/\1/p' | head -n 1)
        CITY=$(printf '%s' "$GEO" | sed -n 's/.*"city"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' | head -n 1)
        [ -z "$CITY" ] && CITY="Local"
        if [ -n "$LAT" ] && [ -n "$LON" ]; then
            {
                printf 'LAT=%s\n' "$LAT"
                printf 'LON=%s\n' "$LON"
                printf 'CITY="%s"\n' "$CITY"
            } > "$LOC_CACHE" 2>/dev/null
        fi
    fi
    [ -n "$LAT" ] && [ -n "$LON" ]
}

sync_weather() {
    FORCE="$1"

    # Restore persistent cache into /tmp on boot if /tmp cache is missing
    if [ ! -f "$WEATHER_TMP" ] && [ -f "$WEATHER_PERSIST" ]; then
        cp "$WEATHER_PERSIST" "$WEATHER_TMP" 2>/dev/null
    fi

    LAST=0
    if [ -f "$WEATHER_TMP" ]; then
        LAST=$(awk -F= '/^UPDATED_TS=/{print $2; exit}' "$WEATHER_TMP" 2>/dev/null)
    fi
    case "$LAST" in
        ''|*[!0-9]*) LAST=0 ;;
    esac

    if [ "$FORCE" != "force" ] && [ "$LAST" -gt 0 ] && [ "$NOW" -ge "$LAST" ]; then
        DIFF=$((NOW - LAST))
        if [ "$DIFF" -lt "$WEATHER_INTERVAL" ]; then
            return 0
        fi
    fi

    [ ! -x "$CURL" ] && return 1
    resolve_location || return 1

    URL="https://api.open-meteo.com/v1/forecast?latitude=${LAT}&longitude=${LON}&current=temperature_2m,weather_code,relative_humidity_2m&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max&hourly=temperature_2m,precipitation_probability,weather_code&timezone=auto&forecast_days=2"
    JSON=$("$CURL" -fsS --connect-timeout 4 --max-time 10 "$URL" 2>/dev/null)
    [ -z "$JSON" ] && return 1

    # Extract current, daily & 48h hourly blocks cleanly via sed/awk
    CUR_BLK=$(printf '%s' "$JSON" | sed -n 's/.*"current":{\([^}]*\)}.*/\1/p')
    DAY_BLK=$(printf '%s' "$JSON" | sed -n 's/.*"daily":{\([^}]*\)}.*/\1/p')
    HR_BLK=$(printf '%s' "$JSON" | sed -n 's/.*"hourly":{\([^}]*\)}.*/\1/p')
    [ -z "$CUR_BLK" ] || [ -z "$DAY_BLK" ] && return 1

    CUR_TEMP=$(printf '%s' "$CUR_BLK" | sed -n 's/.*"temperature_2m":\([-0-9.]*\).*/\1/p' | awk '{printf "%d", ($1>=0 ? $1+0.5 : $1-0.5)}')
    CUR_CODE=$(printf '%s' "$CUR_BLK" | sed -n 's/.*"weather_code":\([0-9]*\).*/\1/p')
    CUR_HUM=$(printf '%s' "$CUR_BLK" | sed -n 's/.*"relative_humidity_2m":\([0-9.]*\).*/\1/p' | awk '{printf "%d", $1+0.5}')

    DCODES=$(printf '%s' "$DAY_BLK" | sed -n 's/.*"weather_code":\[\([^]]*\)\].*/\1/p')
    DMAXS=$(printf '%s' "$DAY_BLK" | sed -n 's/.*"temperature_2m_max":\[\([^]]*\)\].*/\1/p')
    DMINS=$(printf '%s' "$DAY_BLK" | sed -n 's/.*"temperature_2m_min":\[\([^]]*\)\].*/\1/p')
    DPOPS=$(printf '%s' "$DAY_BLK" | sed -n 's/.*"precipitation_probability_max":\[\([^]]*\)\].*/\1/p')

    TODAY_CODE=$(printf '%s' "$DCODES" | awk -F, '{print $1}')
    TOM_CODE=$(printf '%s' "$DCODES" | awk -F, '{print $2}')
    TODAY_MAX=$(printf '%s' "$DMAXS" | awk -F, '{printf "%d", ($1>=0 ? $1+0.5 : $1-0.5)}')
    TOM_MAX=$(printf '%s' "$DMAXS" | awk -F, '{printf "%d", ($2>=0 ? $2+0.5 : $2-0.5)}')
    TODAY_MIN=$(printf '%s' "$DMINS" | awk -F, '{printf "%d", ($1>=0 ? $1+0.5 : $1-0.5)}')
    TOM_MIN=$(printf '%s' "$DMINS" | awk -F, '{printf "%d", ($2>=0 ? $2+0.5 : $2-0.5)}')
    TODAY_POP=$(printf '%s' "$DPOPS" | awk -F, '{printf "%d", $1+0}')
    TOM_POP=$(printf '%s' "$DPOPS" | awk -F, '{printf "%d", $2+0}')

    # Round 48 hourly temperatures to integers; extract 48 hourly precip probs & weather codes
    H_TEMP=""
    H_POP=""
    H_CODE=""
    if [ -n "$HR_BLK" ]; then
        H_TEMP=$(printf '%s' "$HR_BLK" | sed -n 's/.*"temperature_2m":\[\([^]]*\)\].*/\1/p' | awk -F, '{for(i=1;i<=NF&&i<=48;i++){v=($i>=0?$i+0.5:$i-0.5); printf "%s%d",(i>1?",":""),v}}')
        H_POP=$(printf '%s' "$HR_BLK" | sed -n 's/.*"precipitation_probability":\[\([^]]*\)\].*/\1/p' | awk -F, '{for(i=1;i<=NF&&i<=48;i++){printf "%s%d",(i>1?",":""),$i+0}}')
        H_CODE=$(printf '%s' "$HR_BLK" | sed -n 's/.*"weather_code":\[\([^]]*\)\].*/\1/p' | awk -F, '{for(i=1;i<=NF&&i<=48;i++){printf "%s%d",(i>1?",":""),$i+0}}')
    fi

    [ -z "$CUR_TEMP" ] || [ -z "$TOM_MAX" ] && return 1

    NOW_TS=$(/bin/date +%s 2>/dev/null || echo 0)
    NOW_HM=$(/bin/date +%H:%M 2>/dev/null || echo "--:--")

    {
        printf 'CITY=%s\n' "$CITY"
        printf 'UPDATED_TS=%s\n' "$NOW_TS"
        printf 'UPDATED_HM=%s\n' "$NOW_HM"
        printf 'CUR_TEMP=%s\n' "$CUR_TEMP"
        printf 'CUR_CODE=%s\n' "${CUR_CODE:-0}"
        printf 'CUR_HUM=%s\n' "${CUR_HUM:-0}"
        printf 'TODAY_CODE=%s\n' "${TODAY_CODE:-0}"
        printf 'TODAY_MIN=%s\n' "$TODAY_MIN"
        printf 'TODAY_MAX=%s\n' "$TODAY_MAX"
        printf 'TODAY_POP=%s\n' "${TODAY_POP:-0}"
        printf 'TOM_CODE=%s\n' "${TOM_CODE:-0}"
        printf 'TOM_MIN=%s\n' "$TOM_MIN"
        printf 'TOM_MAX=%s\n' "$TOM_MAX"
        printf 'TOM_POP=%s\n' "${TOM_POP:-0}"
        [ -n "$H_TEMP" ] && printf 'H_TEMP=%s\n' "$H_TEMP"
        [ -n "$H_POP" ]  && printf 'H_POP=%s\n' "$H_POP"
        [ -n "$H_CODE" ] && printf 'H_CODE=%s\n' "$H_CODE"
    } > "${WEATHER_TMP}.new"

    mv "${WEATHER_TMP}.new" "$WEATHER_TMP"
    cp "$WEATHER_TMP" "$WEATHER_PERSIST" 2>/dev/null
    notify_ui
    return 0
}

sync_calendar() {
    FORCE="$1"
    [ -f "$CAL_CONF" ] || return 0
    ICS_URL=""
    # shellcheck disable=SC1090
    . "$CAL_CONF"
    [ -z "$ICS_URL" ] && return 0

    LAST=0
    [ -f "$CAL_STAMP" ] && LAST=$(cat "$CAL_STAMP" 2>/dev/null)
    case "$LAST" in
        ''|*[!0-9]*) LAST=0 ;;
    esac
    if [ "$FORCE" != "force" ] && [ "$LAST" -gt 0 ] && [ "$NOW" -ge "$LAST" ]; then
        DIFF=$((NOW - LAST))
        if [ "$DIFF" -lt "$CAL_INTERVAL" ]; then
            return 0
        fi
    fi

    [ ! -x "$CURL" ] && return 1
    ICS_URL=$(printf '%s' "$ICS_URL" | sed 's|^webcal://|https://|')
    ICS_TMP=/tmp/kobo-cal.ics
    "$CURL" -fsSL --connect-timeout 4 --max-time 10 "$ICS_URL" -o "$ICS_TMP.raw" 2>/dev/null || return 1
    # Unfold RFC 5545 folded lines (CRLF/LF followed by space or tab) so long titles/RRULEs never truncate
    awk '{ sub(/\r$/, ""); if (/^[ \t]/) { printf "%s", substr($0, 2) } else { if (NR > 1) printf "\n"; printf "%s", $0 } } END { printf "\n" }' "$ICS_TMP.raw" > "$ICS_TMP"
    rm -f "$ICS_TMP.raw"

    TODAY=$(/bin/date '+%Y-%m-%d' 2>/dev/null)
    TY=$(/bin/date '+%Y' 2>/dev/null)
    TM=$(/bin/date '+%m' 2>/dev/null)
    TD=$(/bin/date '+%d' 2>/dev/null)

    # Two-pass parse of VEVENT blocks (handles WEEKLY/DAILY/BYDAY, RECURRENCE-ID overrides, and EXDATE)
    awk -v ty="$TY" -v tm="$TM" -v td="$TD" '
    function jdn(y, m, d,   a, y2, m2) {
        a = int((14 - m) / 12)
        y2 = y + 4800 - a
        m2 = m + 12 * a - 3
        return d + int((153 * m2 + 2) / 5) + 365 * y2 + int(y2 / 4) - int(y2 / 100) + int(y2 / 400) - 32045
    }
    function jdn_to_ymd(j,   a, b, c, d, e, m, yr, mo, dy) {
        a = j + 32044
        b = int((4 * a + 3) / 146097)
        c = a - int(146097 * b / 4)
        d = int((4 * c + 3) / 1461)
        e = c - int(1461 * d / 4)
        m = int((5 * e + 2) / 153)
        dy = e - int((153 * m + 2) / 5) + 1
        mo = m + 3 - 12 * int(m / 10)
        yr = 100 * b + d - 4800 + int(m / 10)
        return sprintf("%04d-%02d-%02d", yr, mo, dy)
    }
    function parse_dt_jdn(s,   is_u, ey, em, ed, eh, ej) {
        is_u = (substr(s, length(s), 1) == "Z")
        gsub(/[^0-9T]/, "", s)
        if (length(s) < 8) return 0
        ey = substr(s, 1, 4) + 0
        em = substr(s, 5, 2) + 0
        ed = substr(s, 7, 2) + 0
        ej = jdn(ey, em, ed)
        if (is_u && length(s) >= 13) {
            eh = substr(s, 10, 2) + 9
            if (eh >= 24) ej += 1
        }
        return ej
    }
    BEGIN {
        t_jdn = jdn(ty + 0, tm + 0, td + 0)
        start_jdn = t_jdn - 31
        end_jdn = t_jdn + 90
        in_ev = 0
        wmap["MO"] = 0; wmap["TU"] = 1; wmap["WE"] = 2; wmap["TH"] = 3
        wmap["FR"] = 4; wmap["SA"] = 5; wmap["SU"] = 6
    }
    # Pass 1: collect RECURRENCE-ID overrides and EXDATE exclusions keyed by (UID, jdn)
    NR == FNR {
        sub(/\r$/, "")
        if ($0 == "BEGIN:VEVENT") { in_ev = 1; uid = ""; recid = ""; nex = 0; next }
        if ($0 == "END:VEVENT") {
            if (in_ev && uid != "") {
                if (recid != "") {
                    rj = parse_dt_jdn(recid)
                    if (rj > 0) skip_occ[uid SUBSEP rj] = 1
                }
                for (ei = 1; ei <= nex; ei++) {
                    xj = parse_dt_jdn(exlist[ei])
                    if (xj > 0) skip_occ[uid SUBSEP xj] = 1
                }
            }
            in_ev = 0; next
        }
        if (!in_ev) next
        if ($0 ~ /^UID:/) { sub(/^UID:/, ""); uid = $0 }
        else if ($0 ~ /^RECURRENCE-ID/) { sub(/^[^:]*:/, ""); recid = $0 }
        else if ($0 ~ /^EXDATE/) {
            sub(/^[^:]*:/, "")
            n_sp = split($0, sp, ",")
            for (si = 1; si <= n_sp; si++) exlist[++nex] = sp[si]
        }
        next
    }
    # Pass 2: emit events, skipping overridden/excluded occurrences of recurring masters
    {
        sub(/\r$/, "")
        if ($0 == "BEGIN:VEVENT") { in_ev = 1; uid = ""; dt = ""; sum = ""; rr = ""; next }
        if ($0 == "END:VEVENT") {
            if (in_ev && dt != "" && sum != "") {
                is_utc = (substr(dt, length(dt), 1) == "Z")
                gsub(/[^0-9T]/, "", dt)
                if (length(dt) >= 8) {
                    ey = substr(dt, 1, 4) + 0
                    em = substr(dt, 5, 2) + 0
                    ed = substr(dt, 7, 2) + 0
                    eh = 0; emn = 0
                    if (length(dt) >= 13) {
                        eh = substr(dt, 10, 2) + 0
                        emn = substr(dt, 12, 2) + 0
                    }
                    ej = jdn(ey, em, ed)
                    if (is_utc) {
                        eh += 9
                        if (eh >= 24) { eh -= 24; ej += 1 }
                    }
                    until_j = end_jdn
                    if (match(rr, /UNTIL=[0-9]{8}/)) {
                        u = substr(rr, RSTART + 6, 8)
                        uj = jdn(substr(u,1,4)+0, substr(u,5,2)+0, substr(u,7,2)+0)
                        if (uj < until_j) until_j = uj
                    }
                    gsub(/\\,/, ",", sum)
                    gsub(/\\;/, ";", sum)
                    gsub(/\\n/, " ", sum)
                    if (rr ~ /FREQ=WEEKLY/) {
                        if (ej <= until_j) {
                            if (match(rr, /BYDAY=[A-Z,]+/)) {
                                bd = substr(rr, RSTART + 6, RLENGTH - 6)
                                n_bd = split(bd, bda, ",")
                                delete bset
                                for (bi = 1; bi <= n_bd; bi++) {
                                    if (bda[bi] in wmap) bset[wmap[bda[bi]]] = 1
                                }
                                start_k = (ej > start_jdn) ? ej : start_jdn
                                for (k = start_k; k <= until_j; k++) {
                                    if (((k % 7) in bset) && !((uid SUBSEP k) in skip_occ)) {
                                        printf "%s %02d:%02d %s\n", jdn_to_ymd(k), eh, emn, sum
                                    }
                                }
                            } else {
                                step = (ej < start_jdn) ? int((start_jdn - ej + 6) / 7) : 0
                                for (k = ej + step * 7; k <= until_j; k += 7) {
                                    if (k >= start_jdn && k <= end_jdn && !((uid SUBSEP k) in skip_occ)) {
                                        printf "%s %02d:%02d %s\n", jdn_to_ymd(k), eh, emn, sum
                                    }
                                }
                            }
                        }
                    } else if (rr ~ /FREQ=DAILY/) {
                        start_k = (ej > start_jdn) ? ej : start_jdn
                        for (k = start_k; k <= until_j; k++) {
                            if (k >= start_jdn && k <= end_jdn && !((uid SUBSEP k) in skip_occ)) {
                                printf "%s %02d:%02d %s\n", jdn_to_ymd(k), eh, emn, sum
                            }
                        }
                    } else if (ej >= start_jdn && ej <= end_jdn) {
                        printf "%s %02d:%02d %s\n", jdn_to_ymd(ej), eh, emn, sum
                    }
                }
            }
            in_ev = 0; next
        }
        if (!in_ev) next
        if ($0 ~ /^UID:/) { sub(/^UID:/, ""); uid = $0 }
        else if ($0 ~ /^DTSTART/) { sub(/^[^:]*:/, ""); dt = $0 }
        else if ($0 ~ /^SUMMARY/) { sub(/^[^:]*:/, ""); sum = $0 }
        else if ($0 ~ /^RRULE:/) { sub(/^RRULE:/, ""); rr = $0 }
    }' "$ICS_TMP" "$ICS_TMP" | sort | head -n 256 > /tmp/kobo-cal-parsed.txt

    {
        printf "#DATE=%s\n" "$TODAY"
        cat /tmp/kobo-cal-parsed.txt
    } > "${CAL_OUT}.tmp"
    CHANGED=1
    if [ -f "$CAL_OUT" ] && cmp -s "${CAL_OUT}.tmp" "$CAL_OUT"; then
        CHANGED=0
    fi
    mv -f "${CAL_OUT}.tmp" "$CAL_OUT"
    rm -f "$ICS_TMP" /tmp/kobo-cal-parsed.txt
    /bin/date +%s > "$CAL_STAMP" 2>/dev/null
    if [ "$CHANGED" = "1" ] || [ "$FORCE" = "force" ]; then
        notify_ui
    fi
    return 0
}

MODE="${1:-auto}"
FORCE="${2:-}"

acquire_sync_lock

case "$MODE" in
    time)
        sync_time "$FORCE"
        ;;
    weather)
        sync_weather "$FORCE"
        ;;
    calendar)
        sync_calendar "$FORCE"
        ;;
    auto)
        sync_time "$FORCE"
        sync_weather "$FORCE"
        sync_calendar "$FORCE"
        ;;
esac
