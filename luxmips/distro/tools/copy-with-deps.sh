#!/usr/bin/env bash
# copy-with-deps.sh DONOR_ROOT REL_BINARY DEST_ROOT [READELF]
# Copies DONOR_ROOT/REL_BINARY into DEST_ROOT/REL_BINARY plus its complete
# DT_NEEDED closure (and the ELF interpreter), preserving donor paths and
# following symlinks (both link and target are copied). mipsel-safe: uses
# cross readelf, never runs the binaries.
set -euo pipefail
DONOR="$1"; REL="$2"; DEST="$3"
READELF="${4:-mipsel-buildroot-linux-gnu-readelf}"
LIBDIRS=(lib/mipsel-linux-gnu usr/lib/mipsel-linux-gnu lib usr/lib)

seen=""
copy_one() { # donor-relative path
	local rel="$1" src dst t
	src="$DONOR/$rel"; dst="$DEST/$rel"
	[ -e "$src" ] || { echo "  MISSING in donor: $rel" >&2; return 1; }
	case " $seen " in *" $rel "*) return 0;; esac
	seen="$seen $rel"
	mkdir -p "$(dirname "$dst")"
	if [ -L "$src" ]; then
		cp -P "$src" "$dst" 2>/dev/null || true
		t="$(readlink "$src")"
		case "$t" in /*) copy_one "${t#/}" ;; *) copy_one "$(dirname "$rel")/$t" ;; esac
		return 0
	fi
	cp "$src" "$dst"
	# interpreter
	local interp
	interp=$("$READELF" -l "$src" 2>/dev/null | sed -n 's/.*interpreter: \(.*\)]/\1/p')
	[ -n "$interp" ] && copy_one "${interp#/}"
	# DT_NEEDED sonames (no pipe-subshell: dedup state must persist)
	local sos so found d
	sos=$("$READELF" -d "$src" 2>/dev/null | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p')
	for so in $sos; do
		found=""
		for d in "${LIBDIRS[@]}"; do
			[ -e "$DONOR/$d/$so" ] && { found="$d/$so"; break; }
		done
		[ -n "$found" ] && copy_one "$found" || echo "  UNRESOLVED: $so (needed by $rel)" >&2
	done
	return 0
}
copy_one "$REL"
