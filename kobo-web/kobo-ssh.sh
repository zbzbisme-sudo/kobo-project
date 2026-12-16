#!/bin/sh
# Kobo N905B Dropbear SSH server & runtime tool symlink initializer
# Uses musl-static dropbearmulti so it works cleanly on Linux 2.6.35 (no getrandom() crash)

BASE=/mnt/onboard/.adds/kobo-dashboard-web
BIN_DIR="$BASE/bin"
KEY_DIR="$BASE/etc/dropbear"
RUN_BIN=/tmp/kobo-bin
RUN_KEYS=/tmp/dropbear
PIDFILE=/tmp/kobo-dropbear.pid
PORT=22

mkdir -p "$RUN_BIN" "$RUN_KEYS" "$KEY_DIR" /usr/local/bin 2>/dev/null

# Stage static binaries to /tmp (tmpfs) and link into /usr/bin + /usr/local/bin
for tool in fbink curl dropbearmulti; do
    if [ -f "$BIN_DIR/$tool" ] && [ ! -x "$RUN_BIN/$tool" ]; then
        cp "$BIN_DIR/$tool" "$RUN_BIN/$tool" 2>/dev/null && chmod +x "$RUN_BIN/$tool" 2>/dev/null
    fi
done

if [ -x "$RUN_BIN/fbink" ]; then
    ln -sf "$RUN_BIN/fbink" /usr/local/bin/fbink 2>/dev/null
    ln -sf "$RUN_BIN/fbink" /usr/bin/fbink 2>/dev/null
fi
if [ -x "$RUN_BIN/curl" ]; then
    ln -sf "$RUN_BIN/curl" /usr/local/bin/curl 2>/dev/null
    ln -sf "$RUN_BIN/curl" /usr/bin/curl 2>/dev/null
fi

if [ ! -x "$RUN_BIN/dropbearmulti" ]; then
    exit 1
fi

for name in dropbear dropbearkey dbclient scp; do
    ln -sf "$RUN_BIN/dropbearmulti" "$RUN_BIN/$name" 2>/dev/null
    ln -sf "$RUN_BIN/dropbearmulti" "/usr/local/bin/$name" 2>/dev/null
    ln -sf "$RUN_BIN/dropbearmulti" "/usr/bin/$name" 2>/dev/null
done
ln -sf "$RUN_BIN/dropbearmulti" /usr/local/bin/ssh 2>/dev/null
ln -sf "$RUN_BIN/dropbearmulti" /usr/bin/ssh 2>/dev/null

# Ensure persistent Ed25519 host key exists on onboard storage
if [ ! -f "$KEY_DIR/dropbear_ed25519_host_key" ]; then
    "$RUN_BIN/dropbearkey" -t ed25519 -f "$KEY_DIR/dropbear_ed25519_host_key" >/dev/null 2>&1
fi

# Copy host keys to tmpfs with strict 0600 permissions
for k in dropbear_ed25519_host_key dropbear_rsa_host_key; do
    if [ -f "$KEY_DIR/$k" ]; then
        cp "$KEY_DIR/$k" "$RUN_KEYS/$k" 2>/dev/null && chmod 600 "$RUN_KEYS/$k" 2>/dev/null
    fi
done

# Already running?
if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
    exit 0
fi

# Build key args
KEY_ARGS=""
[ -f "$RUN_KEYS/dropbear_ed25519_host_key" ] && KEY_ARGS="$KEY_ARGS -r $RUN_KEYS/dropbear_ed25519_host_key"
[ -f "$RUN_KEYS/dropbear_rsa_host_key" ] && KEY_ARGS="$KEY_ARGS -r $RUN_KEYS/dropbear_rsa_host_key"

# Start Dropbear on port 22 (-B allows blank password login matching stock Kobo root account;
# once you set a root password with `passwd` or add /.ssh/authorized_keys, you can remove -B)
# shellcheck disable=SC2086
"$RUN_BIN/dropbear" -B -p "$PORT" $KEY_ARGS -P "$PIDFILE" </dev/null >/tmp/kobo-dropbear.log 2>&1
