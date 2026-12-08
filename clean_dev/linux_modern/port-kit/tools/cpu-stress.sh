#!/bin/sh
# CPU + memory stress with a self-check: every pass must reproduce the same digests.
f=/root/vf320-updates/modules-drm1.tar.gz; n=${1:-12}; bad=0
ref=$(gzip -dc $f | sha256sum | cut -c1-16); s=$(date +%s)
i=0; while [ $i -lt $n ]; do
	a=$(gzip -dc $f | sha256sum | cut -c1-16); b=$(gzip -dc $f | gzip -1 | gzip -dc | md5sum | cut -c1-16)
	[ "$a" = "$ref" ] || bad=$((bad+1)); [ $i -eq 0 ] && refb=$b; [ "$b" = "$refb" ] || bad=$((bad+1))
	i=$((i+1)); done
echo "stress: $n passes in $(( $(date +%s) - s )) s, mismatches=$bad ref=$ref"
