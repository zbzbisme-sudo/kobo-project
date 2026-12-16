#!/bin/sh
set -e
SCRATCH=/Users/bin/.gemini/antigravity/brain/8120e6ee-9d94-4f60-afdb-6bdf234715c8/scratch
TC="$SCRATCH/tc"
export PATH="$TC:$PATH"

cd "$SCRATCH/src/dropbear"
make distclean >/dev/null 2>&1 || true

# Configure Dropbear multi-call static binary for ARMv7 Linux 2.6.35 + musl
cat > localoptions.h <<'EOF'
#define DROPBEAR_SVR_PASSWORD_AUTH 1
#define DROPBEAR_SVR_PUBKEY_AUTH 1
#define DROPBEAR_SVR_PAM_AUTH 0
#define DROPBEAR_X11FWD 0
#define DROPBEAR_SFTPSERVER 0
#define DO_MOTD 0
#define DEFAULT_PATH "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin:/mnt/onboard/.adds/kobo-dashboard-web/bin"
EOF

CC="$TC/arm-kobo-cc" \
AR="$TC/arm-kobo-ar" \
RANLIB="$TC/arm-kobo-ranlib" \
STRIP="$TC/arm-kobo-strip" \
CFLAGS="-Os -pipe" \
LDFLAGS="-static" \
./configure \
    --host=arm-linux-musleabihf \
    --enable-static \
    --disable-zlib \
    --disable-utmp \
    --disable-utmpx \
    --disable-wtmp \
    --disable-wtmpx \
    --disable-lastlog \
    --disable-harden

make PROGRAMS="dropbear dbclient dropbearkey scp" MULTI=1 STATIC=1 STRIP="$TC/arm-kobo-strip" -j4
"$TC/arm-kobo-strip" --strip-unneeded dropbearmulti
file dropbearmulti
ls -lh dropbearmulti
