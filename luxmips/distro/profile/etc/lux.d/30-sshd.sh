#!/bin/sh
# LuxMIPS SSH: dropbear (ours, static). Host keys generated on first boot,
# persisted on the rootfs.
mkdir -p /etc/dropbear
for t in rsa ed25519; do
	k=/etc/dropbear/dropbear_${t}_host_key
	[ -f "$k" ] || dropbearkey -t $t -f "$k" >/dev/null 2>&1
done
dropbear -R -p 22 && echo "dropbear sshd on :22"
