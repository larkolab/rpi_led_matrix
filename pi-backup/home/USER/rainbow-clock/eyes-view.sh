#!/bin/bash
# Runs the evil eyes on the panel with a web page showing what the camera sees
# and why they react. Uses the options of the evil-eyes service. From a laptop:
#   ssh -t -L 8090:127.0.0.1:8090 USER@<pi> rainbow-clock/eyes-view.sh
# then open http://localhost:8090. Ctrl-C brings back the app that was running.
[ "$EUID" = 0 ] || exec sudo "$(realpath "$0")" "$@"
cd "$(dirname "$0")" || exit 1
was=
for s in evil-eyes hand-mirror rps snow-clock fire-clock rainbow-clock matrix-waterfall-clock matrix-waterfall; do
  systemctl is-active -q "$s" && was="$was $s"
done
trap '[ -n "$was" ] && systemctl start $was; echo "Started again:$was"' EXIT
trap : INT
trap 'exit 1' HUP TERM
[ -n "$was" ] && systemctl stop $was
args=$(systemctl show evil-eyes -p ExecStart --value | sed -n 's/.*argv\[\]=[^ ]* \(.*\) ; ignore_errors.*/\1/p')
[ -n "$args" ] || { echo "Can't read the evil-eyes service's options"; exit 1; }
echo "Viewer: http://localhost:8090 (Ctrl-C to stop)"
./evil-eyes $args -p 8090 "$@"
