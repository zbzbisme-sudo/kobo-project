#!/bin/sh
set -e
SCRATCH=/Users/bin/.gemini/antigravity/brain/8120e6ee-9d94-4f60-afdb-6bdf234715c8/scratch
TC="$SCRATCH/tc"
mkdir -p "$TC"

cat > "$TC/arm-kobo-cc" <<'EOF'
#!/bin/sh
exec zig cc -target arm-linux-musleabihf -mcpu=cortex_a8 "$@"
EOF

cat > "$TC/arm-kobo-ar" <<'EOF'
#!/bin/sh
exec zig ar "$@"
EOF

cat > "$TC/arm-kobo-ranlib" <<'EOF'
#!/bin/sh
exec zig ranlib "$@"
EOF

cat > "$TC/arm-kobo-strip" <<'EOF'
#!/bin/sh
exec /opt/homebrew/opt/llvm@22/bin/llvm-strip "$@"
EOF

chmod +x "$TC"/arm-kobo-*

export PATH="$TC:$PATH"
cd "$SCRATCH/src/FBInk"

# Build static libi2c, static libfbink.a (full Kobo features: DRAW, BITMAP, FONTS, IMAGE, OPENTYPE), and static fbink CLI
rm -rf Release libi2c-staged libi2c.built
make KOBO=1 \
    CC="$TC/arm-kobo-cc" \
    AR="$TC/arm-kobo-ar" \
    RANLIB="$TC/arm-kobo-ranlib" \
    STRIP="$TC/arm-kobo-strip" \
    CFLAGS="-O2 -fomit-frame-pointer -pipe" \
    LDFLAGS="-static -Wl,--as-needed" \
    staticlib -j4

make KOBO=1 \
    CC="$TC/arm-kobo-cc" \
    AR="$TC/arm-kobo-ar" \
    RANLIB="$TC/arm-kobo-ranlib" \
    STRIP="$TC/arm-kobo-strip" \
    CFLAGS="-O2 -fomit-frame-pointer -pipe" \
    LDFLAGS="-static -Wl,--as-needed" \
    staticbin

"$TC/arm-kobo-strip" --strip-unneeded Release/fbink

file Release/fbink
ls -lh Release/fbink Release/libfbink.a
