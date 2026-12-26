#!/bin/bash
# Installs the matrix-web page as a boot service. Run from this folder: sudo ./install.sh
set -e
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
USER_NAME=${SUDO_USER:?run with sudo from your normal account}
USER_HOME=$(getent passwd "$USER_NAME" | cut -d: -f6)
DIR=$(cd "$(dirname "$0")" && pwd)

# Units not installed by default: add them so the page can offer them
for s in rainbow-clock hand-mirror rps; do
  if [ ! -f /etc/systemd/system/$s.service ] && [ -f "$USER_HOME/rainbow-clock/$s.service" ]; then
    sed "s|/home/USER|$USER_HOME|g" "$USER_HOME/rainbow-clock/$s.service" \
      > /etc/systemd/system/$s.service
    echo "installed $s.service (not enabled)"
  fi
done

sed "s|/home/USER|$USER_HOME|g" "$DIR/matrix-web.service" > /etc/systemd/system/matrix-web.service

if [ ! -f /etc/matrix-web/auth ]; then
  PW=$(python3 -c 'import secrets; print(secrets.token_urlsafe(9))')
  echo "$PW" | python3 "$DIR/matrix-web.py" --set-password
  echo
  echo "Password for the web page (user name: anything): $PW"
  echo "Change it from the page once logged in."
  echo
fi

systemctl daemon-reload
systemctl enable matrix-web.service
systemctl restart matrix-web.service
echo "Open http://$(hostname).local:8080"
