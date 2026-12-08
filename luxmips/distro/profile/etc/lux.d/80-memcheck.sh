#!/bin/sh
# DDR watch: a light pattern test every 5 min, plus a count of kernel oopses since boot, so a
# DDR clock that is not stable shows up in the log. Log /var/log/memcheck.log.
[ -x /usr/local/bin/memcheck ] || exit 0
pidof memcheck >/dev/null || (setsid /usr/local/bin/memcheck 4 300 </dev/null >/dev/null 2>&1 &)
(setsid sh -c 'while sleep 300; do n=$(dmesg | grep -c "\[#[0-9]*\]"); [ "$n" != "${last:-0}" ] && echo "$(date "+%F %T") kernel oopses since boot: $n" >> /var/log/memcheck.log; last=$n; done' </dev/null >/dev/null 2>&1 &)
echo "memcheck started"
