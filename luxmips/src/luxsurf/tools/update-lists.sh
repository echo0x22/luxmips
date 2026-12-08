#!/bin/bash
# Renew the filter lists: pin the current commits of uAssetsCDN, uAssets and RUAdListCDN, download
# the lists, write their sha256 into lists.lock (the old file is kept as lists.lock.old).
# Then: ./build.sh adblock && tests/run-adb-tests.sh && ./build.sh dist (and install adblock.idx).
set -euo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
L=$HERE/../../../scratchpad/third_party/dl-luxsurf/lists
mkdir -p "$L"
latest() { curl -sSf "https://api.github.com/repos/$1/commits?per_page=1" | sed -n 's/^    "sha": "\([0-9a-f]*\)".*/\1/p' | sed -n 1p; }
CDN=$(latest uBlockOrigin/uAssetsCDN) AS=$(latest uBlockOrigin/uAssets) RU=$(latest dimisa-RUAdList/RUAdListCDN)
[ -n "$CDN" ] && [ -n "$AS" ] && [ -n "$RU" ] || { echo "could not read the current commits"; exit 1; }
cp "$HERE/lists.lock" "$HERE/lists.lock.old"
{
	sed -n '1,/^# tools\/update-lists.sh/p' "$HERE/lists.lock.old" | grep -v '^# Pinned:'
	echo "# Pinned: uAssetsCDN ${CDN:0:8}, uAssets ${AS:0:8}, RUAdListCDN ${RU:0:8} ($(date -u +%F))."
	grep -v '^#' "$HERE/lists.lock.old" | while read -r file _ url lic; do
		[ -n "$file" ] || continue
		url=$(sed -e "s#uAssetsCDN/[0-9a-f]\{40\}#uAssetsCDN/$CDN#" -e "s#uAssets/[0-9a-f]\{40\}#uAssets/$AS#" \
			-e "s#RUAdListCDN/[0-9a-f]\{40\}#RUAdListCDN/$RU#" <<<"$url")
		curl -sSfL --retry 2 -o "$L/$file" "$url"
		echo "$file  $(sha256sum "$L/$file" | cut -d' ' -f1)  $url  $lic"
	done
} >"$HERE/lists.lock.new"
mv "$HERE/lists.lock.new" "$HERE/lists.lock"
diff <(grep -v '^#' "$HERE/lists.lock.old" | awk '{print $1, $2}') <(grep -v '^#' "$HERE/lists.lock" | awk '{print $1, $2}') || true
echo "lists.lock renewed"
