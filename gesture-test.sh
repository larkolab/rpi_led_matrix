#!/bin/bash
# Shows live what the camera detects. Stops the snow clock meanwhile (they
# can't share the camera) and always starts it again at the end.
# The log is also kept in ~/gesture-test.log. Options go to gesture-test:
# -p 8090 adds the visual page (open it through an SSH tunnel).
[ "$EUID" = 0 ] || exec sudo "$(realpath "$0")" "$@"
cd "$(dirname "$0")" || exit 1
user=${SUDO_USER:-root}
home=$(getent passwd "$user" | cut -d: -f6)
trap 'systemctl start snow-clock; echo "Snow clock started again."' EXIT
trap : INT
trap 'exit 1' HUP TERM
systemctl stop snow-clock
runuser -u "$user" -- env HOME="$home" ./gesture-test "$@" 2>&1 |
  runuser -u "$user" -- tee -i "$home/gesture-test.log"
