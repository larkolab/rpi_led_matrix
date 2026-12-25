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
| `fire.cc` | Fire effect, with the burning clock, explosions and colour themes. Runs at boot. |
| `snow-clock.cc` | Christmas clock: falling snow that settles on the digits, a small fireplace, a twinkling tree, Santa's sleigh on the hour. Not running at boot. |
| `snow-clock.service` | systemd unit for the snow clock (`/home/USER/` placeholder, as for the others) |
| `rainbow-clock.cc` | Simpler clock with a flowing rainbow gradient. Not running now. |
| `Makefile` | Builds both programs against `../rpi-rgb-led-matrix` |
| `fire-clock.service` | systemd unit, **installed and enabled** on the Pi |
| `rainbow-clock.service` | systemd unit for the rainbow clock (not installed) |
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
