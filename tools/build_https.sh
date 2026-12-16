#!/bin/sh
set -e
SCRATCH=/Users/bin/.gemini/antigravity/brain/8120e6ee-9d94-4f60-afdb-6bdf234715c8/scratch
TC="$SCRATCH/tc"
STAGE="$SCRATCH/stage-arm"
mkdir -p "$STAGE"
export PATH="$TC:$PATH"

# 1. Build mbedTLS 3.6.2 static libraries
cd "$SCRATCH/src/mbedtls"
make -C library clean >/dev/null 2>&1 || true
make -C library \
    CC="$TC/arm-kobo-cc" \
    AR="$TC/arm-kobo-ar" \
    CFLAGS="-Os -pipe -I../include" \
    -j4
mkdir -p "$STAGE/lib" "$STAGE/include"
cp -a include/* "$STAGE/include/"
cp library/libmbedtls.a library/libmbedx509.a library/libmbedcrypto.a "$STAGE/lib/"

# 2. Build curl 8.11.1 static HTTPS client linked with mbedTLS
cd "$SCRATCH/src/curl"
make distclean >/dev/null 2>&1 || true

CC="$TC/arm-kobo-cc" \
AR="$TC/arm-kobo-ar" \
RANLIB="$TC/arm-kobo-ranlib" \
STRIP="$TC/arm-kobo-strip" \
CFLAGS="-Os -pipe" \
CPPFLAGS="-I$STAGE/include" \
LDFLAGS="-L$STAGE/lib -static" \
LIBS="-lmbedtls -lmbedx509 -lmbedcrypto" \
./configure \
    --host=arm-linux-musleabihf \
    --prefix="$STAGE" \
    --disable-shared \
    --enable-static \
    --with-mbedtls="$STAGE" \
    --without-zlib \
    --without-libpsl \
    --without-nghttp2 \
    --without-brotli \
    --without-zstd \
    --without-libidn2 \
    --disable-ldap \
    --disable-ldaps \
    --disable-rtsp \
    --disable-dict \
    --disable-telnet \
    --disable-tftp \
    --disable-pop3 \
    --disable-imap \
    --disable-smb \
    --disable-smtp \
    --disable-gopher \
    --disable-mqtt \
    --disable-manual \
    --disable-docs \
    --enable-ipv6 \
    --with-ca-bundle=/mnt/onboard/.adds/kobo-dashboard-web/etc/cacert.pem

make -C lib -j4
make -C src LDFLAGS="-L$STAGE/lib -static -all-static" -j4
"$TC/arm-kobo-strip" --strip-unneeded src/curl
file src/curl
ls -lh src/curl
