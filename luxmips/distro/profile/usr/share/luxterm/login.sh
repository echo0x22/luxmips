# LuxTerm: interactive SSH logins are mirrored on the wall (Apps > System > Terminal).
# Sourced by /etc/profile (one guarded line). Only interactive SSH logins get here with a tty
# and SSH_CONNECTION; `ssh host cmd` does not read the profile and `ssh -T` has no tty, so both
# stay untouched. Anything that goes wrong leaves a plain shell. Off: touch /etc/luxterm.disable
if [ -n "$LUXTERM_RELAY" ]; then
	# inside a mirrored session: no second relay; this detaches it from the wall
	nomirror() { /usr/local/bin/luxterm-relay --detach; }
elif [ -n "$SSH_CONNECTION" ] && [ ! -e /etc/luxterm.disable ] && [ -t 0 ] && [ -t 1 ] \
	&& [ -S /run/luxterm.sock ] && [ -x /usr/local/bin/luxterm-relay ]; then
	case "$-" in
	*i*)
		_lt_stty=$(stty -g 2>/dev/null)
		/usr/local/bin/luxterm-relay
		_lt_rc=$?
		# the mirrored shell ended normally: end this login too
		[ "$_lt_rc" -lt 128 ] && [ "$_lt_rc" -ne 222 ] && exit "$_lt_rc"
		# not mirrored (222), or the relay failed: carry on here as a plain shell
		[ -n "$_lt_stty" ] && stty "$_lt_stty" 2>/dev/null
		[ "$_lt_rc" -ne 222 ] && echo "luxterm: the wall relay stopped ($_lt_rc); this is a plain shell."
		unset _lt_stty _lt_rc
		;;
	esac
fi
