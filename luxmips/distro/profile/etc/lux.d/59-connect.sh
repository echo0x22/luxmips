#!/bin/sh
# The portless projector URL opens links to the remote and Cast on the same host.
set -eu
dir=/usr/share/luxmips/connect
[ -r "$dir/index.html" ] || exit 0
busybox httpd -p 80 -h "$dir"
