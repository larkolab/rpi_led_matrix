#!/bin/bash
# One-time setup for Adafruit RGB Matrix HAT + RTC on Raspberry Pi 4
set -e
CFG=/boot/firmware/config.txt
cp -n $CFG $CFG.bak-orig
sed -i 's/^dtparam=audio=on/dtparam=audio=off/' $CFG
grep -q '^dtparam=i2c_arm=on' $CFG || sed -i '0,/^\[all\]/s//[all]\ndtparam=i2c_arm=on/' $CFG
grep -q 'i2c-rtc' $CFG || echo 'dtoverlay=i2c-rtc,ds1307' >> $CFG
# Keep CPU core 3 for the matrix refresh thread only (avoids flashing lines)
grep -q isolcpus /boot/firmware/cmdline.txt || sed -i '1 s/$/ isolcpus=3/' /boot/firmware/cmdline.txt
echo 'blacklist snd_bcm2835' > /etc/modprobe.d/blacklist-rgb-matrix.conf
grep -q '^i2c-dev' /etc/modules || echo i2c-dev >> /etc/modules
apt-get update -qq
DEBIAN_FRONTEND=noninteractive apt-get install -y -qq git build-essential i2c-tools util-linux-extra
echo "---- config.txt now:"; grep -vE '^\s*#|^\s*$' $CFG
echo "---- setup OK, rebooting in 5s"; sleep 5; reboot
