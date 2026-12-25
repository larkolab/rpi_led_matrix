# LED matrix apps on this Pi

The 64×32 LED panel can only be driven by **one app at a time**. Each app is a systemd service. The one that is *enabled* starts at boot.

## The apps

| Service | Shows | Needs |
|---|---|---|
| `fire-clock` | Burning clock: fire, minute-change explosion, colour theme that changes every hour | nothing extra |
| `snow-clock` | Christmas clock: falling snow that settles, small fireplace, twinkling tree, Santa's sleigh on the hour | nothing extra |
| `matrix-waterfall-clock` | Clock over a 863–870 MHz spectrum waterfall | the radio set in `~/matrix-waterfall/waterfall.conf` (HackRF or Corecell) plugged into USB |
| `matrix-waterfall` | The same waterfall, without the clock | same as above |
| `rainbow-clock` | Simple rainbow-gradient clock | not installed (see the end of this file) |

## What is running now?

```sh
for s in fire-clock snow-clock matrix-waterfall-clock matrix-waterfall; do
  echo "$s: $(systemctl is-enabled $s) / $(systemctl is-active $s)"
done
```

The first word says whether the app starts at boot (`enabled` or `disabled`). The second says whether it is running now (`active` or `inactive`).

## Change the app that starts at boot

Turn the current app off, then turn the new one on. `--now` also stops or starts it immediately, so there's no need to reboot.

```sh
sudo systemctl disable --now <current-app>
sudo systemctl enable --now <new-app>
```

Examples:

```sh
# Fire clock -> waterfall clock (plug the radio in first)
sudo systemctl disable --now fire-clock
sudo systemctl enable --now matrix-waterfall-clock

# Fire clock -> Christmas snow clock
sudo systemctl disable --now fire-clock
sudo systemctl enable --now snow-clock

# Waterfall clock -> fire clock (e.g. the radio is unplugged)
sudo systemctl disable --now matrix-waterfall-clock
sudo systemctl enable --now fire-clock
```

Keep **only one** app enabled. If two are enabled, they fight over the panel at boot.

## Try an app without changing the boot choice

```sh
sudo systemctl start matrix-waterfall   # the waterfall units stop the other apps
sudo systemctl stop  matrix-waterfall   # done: the panel goes dark
sudo systemctl start fire-clock         # back to the clock
```

The boot choice is untouched: after a reboot, the enabled app comes back.

## Waterfall: choose the radio

Edit `~/matrix-waterfall/waterfall.conf`:

```sh
WATERFALL_SOURCE=hackrf     # or: corecell
WATERFALL_ARGS="-r 500"     # extra options, see: ~/matrix-waterfall/matrix_waterfall -h
```

Then restart the running app, e.g. `sudo systemctl restart matrix-waterfall-clock`.

## Panel is dark or wrong?

```sh
systemctl status <app>                  # running, or failing and restarting?
journalctl -u <app> -n 30               # its latest messages
vcgencmd get_throttled                  # 0x0 = power OK since boot
```

- **`HackRF not found` or `Corecell USB not found`:** the radio is unplugged. Plug it in, or switch the boot app back to `fire-clock` (see above).
- **`throttled` is not `0x0`:** the power supply sagged at some point since boot. The panel and USB radios draw a lot of current, so use a 5 V 4 A or larger supply on the HAT's barrel jack.
- **Before unplugging the Pi:** run `sudo shutdown now`, to protect the SD card.

## Files

| Path | What |
|---|---|
| `~/rainbow-clock/` | Fire, snow and rainbow clocks: sources (`fire.cc`, `snow-clock.cc`, `rainbow-clock.cc`), `Makefile`, binaries |
| `~/matrix-waterfall/` | Waterfall app: `run.sh`, `waterfall.conf`, `matrix_waterfall` |
| `~/rpi-rgb-led-matrix/` | LED matrix library (hzeller/rpi-rgb-led-matrix) |
| `/etc/systemd/system/*.service` | The installed services |

Every app uses the same panel settings, needed for this panel: `--led-rows=32 --led-cols=64 --led-gpio-mapping=adafruit-hat --led-slowdown-gpio=4 --led-pixel-mapper=Rotate:180 --led-rgb-sequence=RBG`. The panel is mounted upside down and has green and blue swapped.

The `fire` options (themes, explosion, colours…): `~/rainbow-clock/fire -h`. The snow clock's options (amount of snow, wind, clock colour, demo mode): `~/rainbow-clock/snow-clock -h`. Full project notes: https://github.com/larkolab/rpi_led_matrix

### Installing the rainbow clock as an app

```sh
sudo cp ~/rainbow-clock/rainbow-clock.service /etc/systemd/system/
sudo systemctl daemon-reload
# then switch to it as above, e.g.:
sudo systemctl disable --now fire-clock
sudo systemctl enable --now rainbow-clock
```
