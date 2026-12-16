# Kobo N905B Unified E-Ink Terminal Makefile (musl static + libfbink)
# Builds natively on macOS/Linux using `zig cc` (default) or any arm-linux-musleabihf-gcc
ifeq ($(origin CC),default)
CC = zig cc -target arm-linux-musleabihf -mcpu=cortex_a8
endif
CFLAGS = -Os -Wall -Wextra -static -s -DFBINK_FOR_KOBO -Ithird_party/fbink
LDFLAGS = -static -s
LIBS = third_party/fbink/libfbink.a -lm

kobo-gallery: kobo-gallery.c third_party/fbink/fbink.h third_party/fbink/libfbink.a
	$(CC) $(CFLAGS) -o $@ $< $(LIBS)

clean:
	rm -f kobo-gallery
