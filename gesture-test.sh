#!/bin/bash
# Shows live what the camera detects. Stops the app on the panel meanwhile
# (they can't share the camera) and starts it again at the end.
# The log is also kept in ~/gesture-test.log. Options go to gesture-test:
# -p 8090 adds the visual page (open it through an SSH tunnel).
[ "$EUID" = 0 ] || exec sudo "$(realpath "$0")" "$@"
cd "$(dirname "$0")" || exit 1
user=${SUDO_USER:-root}
home=$(getent passwd "$user" | cut -d: -f6)
was=
for s in evil-eyes hand-mirror rps snow-clock; do systemctl is-active -q "$s" && was="$was $s"; done
trap '[ -n "$was" ] && systemctl start $was; echo "Started again:$was"' EXIT
trap : INT
trap 'exit 1' HUP TERM
[ -n "$was" ] && systemctl stop $was
runuser -u "$user" -- env HOME="$home" ./gesture-test "$@" 2>&1 |
  runuser -u "$user" -- tee -i "$home/gesture-test.log"
