# vitetris — terminal Tetris (VT100/ANSI escapes, no curses/terminfo needed).
# Menu + 2-player on one keyboard; playable over SSH, without the projector's display.
NAME=vitetris
VERSION=0.59.1
SRC_URL=https://github.com/vicgeralds/vitetris/archive/refs/tags/v0.59.1.tar.gz
SRC_SHA256=699443df03c8d4bf2051838c1015da72039bbbdd0ab0eede891c59c840bdf58d

build() {
	# hand-rolled configure: honors CC/CFLAGS/LDFLAGS from env, no exec of
	# target binaries (cross-safe). X/joystick off → pure ANSI backend.
	# Hiscores fall back to ~/.vitetris (no /var/games on LuxMIPS).
	# gnu89: 2009-era C (implicit int/decl) vs GCC14 defaults.
	export CFLAGS="$CFLAGS -std=gnu89"
	./configure --prefix=/usr/local --without-xlib --without-joystick
	make -j"$JOBS" tetris
	$STRIP tetris
}

package() {
	install -D -m755 tetris "$DEST/usr/local/bin/tetris"
	install -D -m644 licence.txt "$DEST/usr/local/share/doc/vitetris/licence.txt"
	# dropbear's non-interactive PATH lacks /usr/local — ship a /usr/bin shim
	install -d "$DEST/usr/bin"
	ln -sf ../local/bin/tetris "$DEST/usr/bin/tetris"
}
