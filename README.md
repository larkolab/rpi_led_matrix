# RGB LED matrix on Raspberry Pi 4: burning clock

A 64×32 LED panel showing a clock that burns in animated fire. The digits explode at every minute change, and the colour theme changes every hour.

## Hardware

- Raspberry Pi 4 Model B running Raspberry Pi OS Lite (64-bit)
- Adafruit RGB Matrix HAT + RTC (DS1307 clock chip on I2C address 0x68)
- Waveshare full-colour RGB panel, 64×32
- Power: 5 V supply (4 A or more) into the HAT's barrel jack **only**. Don't also plug in the Pi's USB-C.

### Panel quirks

These are needed for every program on this panel:

| Option | Why |
|---|---|
| `--led-rows=32 --led-cols=64` | panel size |
| `--led-gpio-mapping=adafruit-hat` | Adafruit HAT wiring |
| `--led-slowdown-gpio=4` | the Pi 4 is too fast for the panel otherwise |
| `--led-pixel-mapper=Rotate:180` | the panel is mounted upside-down |
| `--led-rgb-sequence=RBG` | green and blue are swapped on this panel |
| `--led-brightness=40` | keeps power draw reasonable |

## Software

| File | What it is |
|---|---|
| `fire.cc` | Fire effect, with the burning clock, explosions and colour themes. |
| `snow-clock.cc` | Christmas clock: falling snow that settles on the digits, a small fireplace, a twinkling tree, a snowman, Santa's sleigh every 15 minutes. Hand gestures through the camera: thumb down crashes Santa, a wave raises a gust, thumb up gives the reindeer rainbow gas. Needs `libopencv-dnn-dev` and `./get-models.sh`. Runs at boot. |
| `hand-gestures.h` | Thumb up, thumb down and wave detection (OpenCV dnn) |
| `gesture-test.sh`, `gesture-test.cc`, `gesture-view.h` | Shows live what the camera detects, to tune the gestures. For the visual page: `ssh -t -L 8090:127.0.0.1:8090 USER@<pi-address> rainbow-clock/gesture-test.sh -p 8090`, then open <http://localhost:8090> |
| `get-models.sh` | Downloads the two hand models into `models/` |
| `snow-clock.service` | systemd unit for the snow clock (`/home/USER/` placeholder, as for the others) |
| `evil-eyes.cc` | Two glowing demon eyes with slit pupils that sleep, wake up when the Pi camera sees a face (OpenCV Haar cascade), follow it around and squint when it comes close. Needs `libopencv-objdetect-dev libopencv-imgcodecs-dev opencv-data`. |
| `eyes-view.sh`, `eyes-view.h` | Runs the eyes with a web page showing what the camera sees and why they react: `ssh -t -L 8090:127.0.0.1:8090 USER@<pi-address> rainbow-clock/eyes-view.sh`, then open <http://localhost:8090> |
| `view-server.h` | The small web server shared by both viewers (127.0.0.1 only) |
| `evil-eyes.service` | systemd unit for the eyes (installed, not enabled) |
| `hand-mirror.cc` | Draws the skeleton of one or two hands the camera sees, live: green with an arrow for a thumb up, red for a thumb down, rainbow for a wave, a beating heart for two hands making one, a flower for a middle finger, a headbanging skeleton for the horns. Same needs as the snow clock's gestures. |
| `hand-mirror.service` | systemd unit for the hand mirror (installed by `web/install.sh`) |
| `rps.cc` | Rock, paper, scissors against a skeleton, played with your hand in front of the camera, first to 5 points. Between matches: a clock made of bones |
| `rps.service` | systemd unit for the game (installed by `web/install.sh`) |
| `hand-draw.h` | Drawing hands and skulls, shared by `hand-mirror` and `rps` |
| `rainbow-clock.cc` | Simpler clock with a flowing rainbow gradient. |
| `Makefile` | Builds the programs against `../rpi-rgb-led-matrix` (and OpenCV for those that use the camera) |
| `fire-clock.service` | systemd unit for the fire clock (installed, not enabled) |
| `rainbow-clock.service` | systemd unit for the rainbow clock (installed by `web/install.sh`) |
| `web/` | Web page on port 8080 to choose the boot app, start/stop apps and set their options (see below) |
| `pi-backup/` | Snapshot of everything changed on the Pi, with the same paths (see below) |

Library: [hzeller/rpi-rgb-led-matrix](https://github.com/hzeller/rpi-rgb-led-matrix), cloned to `~/rpi-rgb-led-matrix` on the Pi at commit `6d137a4` (2026-12-13).

### `fire` options

| Option | Effect | Default |
|---|---|---|
| `-t <fmt>` | show the burning clock (strftime format, e.g. `%H:%M`) | off |
| `-P <theme>` | `hourly`, `fire`, `blue`, `green`, `pink`, `white`, `rainbow` | `hourly` |
| `-x 0\|1` | explode the digits when the time changes | `1` |
| `-D <s>` | demo: also explode every N seconds, and move to the next theme each time | off |
| `-C r,g,b` | fixed clock colour instead of the theme's | theme |
| `-y <row>` | top row of the digits, `-1` = centred | `3` |
| `-F <bdf>` | clock font | `9x18B.bdf` |
| `-k <0..1>` | heat given off by the digits | `0.45` |
| `-c <x>` | cooling; higher means shorter flames | `0.075` |
| `-i <x>` | heat of the ember bed at the bottom | `1.0` |
| `-w <-1..1>` | wind | `0` |
| `-s <0..1>` | spark rate | `0.35` |
| `-f <fps>` | frame rate | `30` |

Hourly themes cycle by `hour % 6`:

| Theme | Hours |
|---|---|
| fire | 00, 06, 12, 18 |
| blue | 01, 07, 13, 19 |
| green | 02, 08, 14, 20 |
| pink | 03, 09, 15, 21 |
| white | 04, 10, 16, 22 |
| rainbow | 05, 11, 17, 23 |

## Web page (port 8080)

`web/matrix-web.py` is a small Python server (standard library only) run as root by `matrix-web.service`. Open `http://<pi-address>:8080`. It:

- chooses the app enabled at boot (only one at a time), and starts, stops or switches apps
- has an options form per app, checked against each option's range, plus brightness and free extra arguments; the waterfall apps also get the radio source from `waterfall.conf`
- shows uptime, CPU temperature, power warnings (`vcgencmd get_throttled`) and each app's latest log lines

Options are applied with a systemd drop-in, `/etc/systemd/system/<app>.service.d/matrix-web.conf`, which replaces `ExecStart`. The unit files themselves are never changed, and *Reset to defaults* deletes the drop-in. Saved values are kept in `/etc/matrix-web/config.json`.

Access needs HTTP Basic auth (any user name). The password is stored as a PBKDF2 hash in `/etc/matrix-web/auth`, and every form carries a CSRF token. It is plain HTTP, so keep it on the local network.

Install, from the Pi:

```sh
mkdir -p ~/matrix-web            # copy web/* there, then:
cd ~/matrix-web && sudo ./install.sh
```

The installer puts in the service (replacing `/home/USER`), adds `rainbow-clock.service` if it is missing, and the first time prints a generated password.

## Day-to-day commands (on the Pi)

The Pi has its own guide in its home folder, `~/README.md` (copy in [`pi-backup/home/USER/README.md`](pi-backup/home/USER/README.md)). It explains how to switch the app that starts at boot when several matrix apps are installed.

```sh
sudo systemctl stop fire-clock       # free the panel
sudo systemctl start fire-clock      # bring the clock back
sudo systemctl disable fire-clock    # don't start at boot
journalctl -u fire-clock             # logs
```

Demo (stop the service first):

```sh
cd ~/rainbow-clock && sudo ./fire -t %H:%M -D 8 --led-rows=32 --led-cols=64 \
  --led-gpio-mapping=adafruit-hat --led-slowdown-gpio=4 --led-brightness=40 \
  --led-pixel-mapper=Rotate:180 --led-rgb-sequence=RBG
```

## Rebuilding the Pi from scratch

1. Flash **Raspberry Pi OS Lite (64-bit)** with Raspberry Pi Imager (`~/Applications/imager_*.AppImage`). In the customisation settings, set:
   - a hostname and a user of your choice
   - Wi-Fi
   - SSH with the public key from `~/.ssh/id_ed25519.pub`

In the commands below, replace `USER` with your user on the Pi and `<pi-address>` with its IP address or hostname.

2. Copy and run the setup script. It turns on I2C and the RTC overlay, turns off onboard audio, reserves CPU core 3 for the matrix (`isolcpus=3`, which prevents flashing lines on the panel), installs `git`, `build-essential`, `i2c-tools` and `util-linux-extra`, then reboots:
   ```sh
   scp pi-backup/home/USER/matrix-setup.sh USER@<pi-address>:~
   ssh -t USER@<pi-address> 'sudo bash ~/matrix-setup.sh'
   ```
3. Clone and build the library, then the programs:
   ```sh
   ssh USER@<pi-address> 'git clone https://github.com/hzeller/rpi-rgb-led-matrix.git && mkdir -p rainbow-clock'
   scp fire.cc rainbow-clock.cc Makefile fire-clock.service rainbow-clock.service USER@<pi-address>:~/rainbow-clock/
   ssh USER@<pi-address> 'make -C ~/rainbow-clock'
   ```
4. Install the boot service:
   ```sh
   ssh -t USER@<pi-address> 'sed "s|/home/USER/|$HOME/|g" ~/rainbow-clock/fire-clock.service | sudo tee /etc/systemd/system/fire-clock.service >/dev/null && sudo systemctl daemon-reload && sudo systemctl enable --now fire-clock'
   ```
   The service files in this repo use `/home/USER/` as a placeholder. The `sed` replaces it with your home folder on the Pi.

`pi-backup/` holds the system files as they are on the Pi (with the username replaced by `USER`), for comparison or for copying back by hand:
- `boot/firmware/config.txt`, plus `config.txt.bak-orig`, the stock version from before the changes
- `etc/modules`
- `etc/modprobe.d/blacklist-rgb-matrix.conf`
- `etc/systemd/system/fire-clock.service`

## Lessons learned / to-do

- **Corrupted first SD card:** probably from the Pi losing power without shutting down. Always run `sudo shutdown now` before unplugging.
- **RTC:** there's no coin cell (CR1220) yet. Once one is fitted:
  1. Run `sudo hwclock -w` to set the RTC.
  2. Add a boot service that runs `hwclock --hctosys`, because the kernel doesn't read the RTC by itself. The DS1307 driver loads too late.
- **Colours:** running as root (the service does) gives the matrix library proper timing, so the colours are stable.
