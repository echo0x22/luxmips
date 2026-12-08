# 2048 — terminal 2048 by Maurits van der Schee (single ANSI-terminal C file).
# Pinned to upstream master commit 90808b19 (2026-04-02).
NAME=2048
VERSION=1.0.90808b1
SRC_URL=https://raw.githubusercontent.com/mevdschee/2048.c/90808b196a3b057aa55ed88dfe4b18b1ba7a650c/2048.c
SRC_FILE=2048-90808b1.c
SRC_SHA256=8a463605c1455ed439eedcfcafe2d549b4ed315403f2b434e04562aec19b2766

build() {
	$CC $CFLAGS $LDFLAGS -o 2048 "$SRC_FILE"
	$STRIP 2048
}

package() {
	install -D -m755 2048 "$DEST/usr/local/bin/2048"
	install -d "$DEST/usr/bin"
	ln -sf ../local/bin/2048 "$DEST/usr/bin/2048"
}
