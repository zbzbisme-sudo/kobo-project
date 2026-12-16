#!/bin/sh

EXPECTED=960000
PICKEL=/usr/local/Kobo/pickel
GALLERY=/mnt/onboard/gallery
TMP=/tmp/kobo-web-upload.raw
SAVED_FLAG=/tmp/kobo-cast-saved.flag
LASTFILE=/tmp/kobo_dashboard_last.raw
PIDFILE=/tmp/kobo-gallery.pid

printf 'Content-Type: application/json\r\n\r\n'

# Optional: sync iPhone wall-clock time if passed via ?ts=YYYY-MM-DD_HH:MM:SS (raw or URL-encoded)
DECODED_QS=$(busybox httpd -d "$QUERY_STRING" 2>/dev/null || printf '%s' "$QUERY_STRING")
TS=$(printf '%s' "$DECODED_QS" | sed -n 's/.*ts=\([0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]_[0-9][0-9]:[0-9][0-9]:[0-9][0-9]\).*/\1/p' | tr '_' ' ')
if [ -n "$TS" ]; then
    /bin/date -s "$TS" >/dev/null 2>&1
    /sbin/hwclock -w >/dev/null 2>&1 || true
fi

case "$CONTENT_LENGTH" in
    "$EXPECTED") ;;
    *) printf '{"error":"invalid payload size"}\n'; exit 1 ;;
esac

umask 022
cat > "$TMP"
SIZE=$(wc -c < "$TMP" 2>/dev/null)
if [ "$SIZE" != "$EXPECTED" ]; then
    rm -f "$TMP"
    printf '{"error":"incomplete upload"}\n'
    exit 1
fi

cp "$TMP" "$LASTFILE" 2>/dev/null

SAVED_JSON="false"
NAME=""

case "$QUERY_STRING" in
    *save=1*)
        mkdir -p "$GALLERY"
        NAME=$(/bin/date +%Y%m%d-%H%M%S).raw
        cp "$TMP" "$GALLERY/$NAME"
        echo "$GALLERY/$NAME" > "$SAVED_FLAG"
        SAVED_JSON="true"
        ;;
    *)
        rm -f "$SAVED_FLAG"
        ;;
esac

# Notify the unified UI process via SIGUSR1; fallback to pickel if UI is not running
if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
    kill -USR1 "$(cat "$PIDFILE")" 2>/dev/null
else
    PLATFORM=mx50-ntx "$PICKEL" showpic 1 < "$TMP"
fi

if [ "$SAVED_JSON" = "true" ]; then
    printf '{"ok":true,"saved":true,"name":"%s"}\n' "$NAME"
else
    printf '{"ok":true,"saved":false}\n'
fi
