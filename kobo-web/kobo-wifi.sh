#!/bin/sh
# Kobo N905B WiFi & Hotspot power/connection manager
# Supports Kobo N905B native /drivers/mx50-ntx/wifi/ modules & synchronous retry
# Usage: kobo-wifi.sh [up|retry|down|status]

export PATH="/sbin:/usr/sbin:/bin:/usr/bin:$PATH"
BASE=/mnt/onboard/.adds/kobo-dashboard-web
WPA_CONF=/etc/wpa_supplicant/wpa_supplicant.conf
CUSTOM_WPA="$BASE/wpa_supplicant.conf"
PLATFORM_NAME="${PLATFORM:-mx50-ntx}"

detect_iface() {
    for candidate in eth0 wlan0 mlan0; do
        if [ -d "/sys/class/net/$candidate" ]; then
            echo "$candidate"
            return
        fi
    done
    echo "eth0"
}

load_wifi_modules() {
    IFACE=$(detect_iface)
    if [ -d "/sys/class/net/$IFACE" ]; then
        return 0
    fi
    # Load Kobo N905B native SDIO WiFi power & driver modules
    for dir in "/drivers/$PLATFORM_NAME/wifi" "/drivers/ntx/wifi"; do
        if [ -d "$dir" ]; then
            [ -f "$dir/sdio_wifi_pwr.ko" ] && /sbin/insmod "$dir/sdio_wifi_pwr.ko" 2>/dev/null
            sleep 1
            for ko in dhd.ko bcm4329.ko ar6000.ko; do
                [ -f "$dir/$ko" ] && /sbin/insmod "$dir/$ko" 2>/dev/null
            done
        fi
    done
    for mod in sdio_wifi_pwr dhd ar6000; do
        /sbin/modprobe "$mod" 2>/dev/null || true
    done
    sleep 1
}

Action="${1:-up}"

case "$Action" in
    up|retry|probe)
        load_wifi_modules
        IFACE=$(detect_iface)
        /sbin/ifconfig "$IFACE" up 2>/dev/null

        CONF="$WPA_CONF"
        if [ -f "$CUSTOM_WPA" ]; then
            CONF="$CUSTOM_WPA"
        fi

        if [ "$Action" = "retry" ]; then
            # Force fresh wpa_supplicant & DHCP handshake on manual retry
            killall -9 udhcpc wpa_supplicant 2>/dev/null
            sleep 1
        fi

        if ! pidof wpa_supplicant >/dev/null 2>&1; then
            rm -rf /var/run/wpa_supplicant 2>/dev/null
            wpa_supplicant -B -D wext -i "$IFACE" -c "$CONF" >/dev/null 2>&1 || \
            wpa_supplicant -B -i "$IFACE" -c "$CONF" >/dev/null 2>&1
            # Wait up to 15s for real WPA2 COMPLETED state (iwgetid alone can false-trigger before 4-way handshake)
            W_TRY=0
            while [ "$W_TRY" -lt 15 ]; do
                sleep 1
                if wpa_cli -i "$IFACE" status 2>/dev/null | grep -q "wpa_state=COMPLETED"; then
                    break
                fi
                W_TRY=$((W_TRY + 1))
            done
        elif [ "$Action" != "probe" ]; then
            wpa_cli -i "$IFACE" reconfigure >/dev/null 2>&1
            wpa_cli -i "$IFACE" reconnect >/dev/null 2>&1
            sleep 1
        fi

        # Run udhcpc strictly synchronously with Kobo's real script path /etc/udhcpc.d/default.script
        if [ "$Action" = "retry" ] || ! /sbin/ifconfig "$IFACE" 2>/dev/null | grep -q "inet addr:"; then
            killall -9 udhcpc 2>/dev/null
            DHCP_SCRIPT=""
            [ -x /etc/udhcpc.d/default.script ] && DHCP_SCRIPT="-s /etc/udhcpc.d/default.script"
            /sbin/udhcpc -i "$IFACE" $DHCP_SCRIPT -n -q -t 8 -T 2 >/dev/null 2>&1 || true
        fi

        # In lightweight probe mode, skip background sync & httpd until unlock is confirmed
        if [ "$Action" = "probe" ]; then
            exit 0
        fi

        # Run scheduled sync (time every 24h, weather every 3h) in background
        if [ -f "$BASE/kobo-sync.sh" ]; then
            (/bin/sh "$BASE/kobo-sync.sh" auto >/dev/null 2>&1) &
        fi

        # Ensure Web Cast HTTP server is running
        if [ -f "$BASE/kobo-dashboard-httpd.sh" ]; then
            /bin/sh "$BASE/kobo-dashboard-httpd.sh"
        fi
        ;;

    down)
        if [ -f /tmp/kobo-dashboard-httpd.pid ]; then
            kill "$(cat /tmp/kobo-dashboard-httpd.pid)" 2>/dev/null
            rm -f /tmp/kobo-dashboard-httpd.pid
        fi
        killall -TERM udhcpc wpa_supplicant 2>/dev/null
        sleep 1
        killall -9 udhcpc wpa_supplicant 2>/dev/null
        rm -rf /var/run/wpa_supplicant 2>/dev/null
        IFACE=$(detect_iface)
        /sbin/ifconfig "$IFACE" 0.0.0.0 down 2>/dev/null
        ;;

    status)
        IFACE=$(detect_iface)
        /sbin/ifconfig "$IFACE" 2>/dev/null
        ;;
esac
