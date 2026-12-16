#!/bin/sh
# Receive iPhone Calendar events from iOS Shortcuts (supports both POST Form events=... and text/plain)
BASE="/mnt/onboard/.adds/kobo-dashboard-web"
OUT="$BASE/iphone_calendar.txt"
TMP="/tmp/kobo-iphone-cal.tmp"

printf "Content-Type: application/json; charset=utf-8\r\n"
printf "Cache-Control: no-store\r\n\r\n"

TODAY="$(/bin/date '+%Y-%m-%d' 2>/dev/null)"

if [ "$REQUEST_METHOD" = "POST" ]; then
    if [ -n "$CONTENT_LENGTH" ] && [ "$CONTENT_LENGTH" -gt 0 ] 2>/dev/null; then
        dd bs=1 count="$CONTENT_LENGTH" 2>/dev/null > "$TMP.raw"
    else
        cat > "$TMP.raw"
    fi

    # If URL-encoded form body (events=...), extract and URL-decode it
    if grep -q '^events=' "$TMP.raw" 2>/dev/null; then
        RAW_VAL="$(sed 's/^events=//' "$TMP.raw" | tr '+' ' ')"
        busybox httpd -d "$RAW_VAL" > "$TMP.txt" 2>/dev/null
    else
        cp "$TMP.raw" "$TMP.txt"
    fi

    printf "#DATE=%s\n" "$TODAY" > "$TMP"
    tr -d '\r' < "$TMP.txt" | sed 's/^[ \t]*//;s/[ \t]*$//' | grep -v '^$' | head -n 24 >> "$TMP"
    rm -f "$TMP.raw" "$TMP.txt"
    mv -f "$TMP" "$OUT"

    if [ -f /tmp/kobo-gallery.pid ]; then
        kill -HUP "$(cat /tmp/kobo-gallery.pid)" 2>/dev/null || true
    fi

    CNT="$(grep -v '^#' "$OUT" 2>/dev/null | wc -l | tr -d ' ')"
    printf '{"ok":true,"date":"%s","count":%s}\n' "$TODAY" "${CNT:-0}"
else
    CNT="$(grep -v '^#' "$OUT" 2>/dev/null | wc -l | tr -d ' ')"
    printf '{"ok":true,"date":"%s","count":%s,"hint":"POST Form events=... or text/plain"}\n' "$TODAY" "${CNT:-0}"
fi
