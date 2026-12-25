# LED matrix apps on this Pi

The 64×32 LED panel can only be driven by **one app at a time**. Each app is a systemd service. The one that is *enabled* starts at boot.

## Easiest: the web page

Open **http://<this-pi>.local:8080** from a phone or computer on the same network. Any user name works; the password was shown when the page was installed, and can be changed at the bottom of the page.

- **App at boot:** choose the app (or *None*); keep *Also switch to it now* ticked to switch straight away.
- **Start now / Stop:** try an app without changing the boot choice. Starting an app stops the others.
- **Turn the panel off now:** stops every app.
- **Options:** each app's settings (time format, font, colours, snow, crash chance, camera, brightness…) plus free *Extra arguments*. *Save options* restarts the app if it is running; *Reset to defaults* goes back to the service's own command line.
- **Log:** the app's latest messages.

The page is the `matrix-web` service (files in `~/matrix-web/`). Saved options are written to `/etc/systemd/system/<app>.service.d/matrix-web.conf`; the original service files are never changed. Settings and the password hash are in `/etc/matrix-web/`. The page uses plain HTTP: keep it on the home network.

The commands below do the same from a terminal.

## The apps

| Service | Shows | Needs |
|---|---|---|
| `fire-clock` | Burning clock: fire, minute-change explosion, colour theme that changes every hour | nothing extra |
| `snow-clock` | Christmas clock: snow, fireplace, tree, a snowman built every 10 minutes, Santa's sleigh every 15 minutes (see [Snow clock](#snow-clock)) | nothing extra |
| `matrix-waterfall-clock` | Clock over a 863–870 MHz spectrum waterfall | the radio set in `~/matrix-waterfall/waterfall.conf` (HackRF or Corecell) plugged into USB |
| `matrix-waterfall` | The same waterfall, without the clock | same as above |
| `rainbow-clock` | Simple rainbow-gradient clock with the date | nothing extra |
| `evil-eyes` | Glowing demon eyes that wake up and follow your face (see [Evil eyes](#evil-eyes)) | the Pi camera |

## What is running now?

```sh
for s in fire-clock snow-clock rainbow-clock evil-eyes matrix-waterfall-clock matrix-waterfall; do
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

## Snow clock

A Christmas night scene around the clock (`~/rainbow-clock/snow-clock`, service `snow-clock`).

**Always on screen**
- **Snow** falls in three layers. Far flakes are small and dim and pass behind the clock. Near flakes settle on the digits (up to 2 pixels deep), on the tree and on the snowman, and build a snowbank along the bottom that slowly grows.
- **Fireplace** (bottom left): flames on two logs, with glowing embers. It casts a flickering orange glow on the sky and the snow, and flakes that fall into it melt in a puff of steam.
- **Christmas tree** (bottom right): a twinkling gold star and lights in red, gold, blue, magenta and white.
- **Stars** twinkle in the sky, and a gentle wind changes direction every few seconds.

**What happens when**

| When | What |
|---|---|
| Every minute | A gust of about 3 s blows the snow off the digits; the new time fades in and starts collecting snow again |
| :00 → :08½, :10 → :18½ … | A snowman is built in the middle, pixel by pixel from the bottom |
| last 1½ min of each 10 | The snowman's details appear: buttons, arms, scarf, eyes, carrot, then the top hat |
| :00, :10, :20, :30, :40, :50 | The gust blows the snowman apart (the carrot and hat fly too) and a new one starts |
| :00, :15, :30, :45 | Santa's sleigh crosses the sky behind the clock, with Rudolph's glowing nose and a trail of gold sparkles |
| 1 sleigh in 4, at random | The sleigh dives into the fireplace instead and explodes, the fire flares up, and a tiny Santa on fire runs off to the right along the snowbank |
| When you wave at the camera | Santa comes right away and crashes into the fire (a sleigh already flying dives from where it is). At most once every 10 s |

**Options** (`~/rainbow-clock/snow-clock -h` for the full list)

| Option | Effect | Default |
|---|---|---|
| `-K <0..1>` | chance that a sleigh crashes into the fire | `0.25` |
| `-M` | wave detection with the Pi camera (on in the service) | off |
| `-T <fraction>` | part of the picture that must move to count as a wave; raise it if people walking by set it off | `0.08` |
| `-v` | print the motion level every second, to tune `-T`: see it with `journalctl -u snow-clock -f` | off |
| `-S <seconds>` | snowman build time before it is blown away | `600` |
| `-n <0.2..3>` | amount of snow | `1` |
| `-w <0..2>` | wind strength | `1` |
| `-C r,g,b` | clock colour | `190,220,255` (icy white) |
| `-t <fmt>` | time format | `%H:%M` |
| `-D <seconds>` | demo: a gust and a sleigh every N seconds | off |

To change an option for good, edit the `ExecStart` line in `/etc/systemd/system/snow-clock.service`, then run `sudo systemctl daemon-reload && sudo systemctl restart snow-clock`.

Wave detection reacts to movement, not to the waving shape itself: bringing a hand close to the camera is enough. It runs the camera through `rpicam-vid` at 320×240. If the camera is unplugged, the clock just runs without it.

The service also uses `--led-pwm-bits=9`. Keep it: the dim night sky otherwise shows faint lines flashing on the panel.

**Demos**: to see everything quickly, stop the service and run one of these; Ctrl-C stops it.

```sh
sudo systemctl stop snow-clock
cd ~/rainbow-clock
F="--led-rows=32 --led-cols=64 --led-gpio-mapping=adafruit-hat --led-slowdown-gpio=4 --led-brightness=40 --led-pixel-mapper=Rotate:180 --led-rgb-sequence=RBG --led-pwm-bits=9"
sudo ./snow-clock -D 10 -K 1 $F    # a sleigh crash every 10 s
sudo ./snow-clock -S 40 $F         # a snowman built and blown away every 40 s
sudo ./snow-clock -D 15 $F         # a gust and a sleigh every 15 s
sudo systemctl start snow-clock    # back to normal
```

## Evil eyes

Two red eyes with slit pupils, a bloodshot eyeball and a halo, best in a dark room (`~/rainbow-clock/evil-eyes`, service `evil-eyes`). The camera looks for faces (OpenCV) and for movement.

| What happens | Eyes |
|---|---|
| Nobody there | Shut; every 15–45 s a crack opens and they slide from side to side |
| A face appears | Snap wide open with a flare and a shudder, then follow the face |
| The face comes close | Squint, glow brighter, turn inwards, tremble |
| Movement but no face (dark room) | Suspicious half-open stare towards the movement |
| Everyone left | Search the room for 20 s (`-S`), then close slowly |

Options (`~/rainbow-clock/evil-eyes -h`, or the web page): `-P red|amber|green|violet`, `-S` search seconds, `-X` swap left/right if the eyes look away from you, `-m` smallest face in pixels, `-r` camera fps (lower sees better in the dark), `-D` demo without camera, `-v` log what the camera sees.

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
| `~/rainbow-clock/` | Fire, snow and rainbow clocks and the evil eyes: sources (`fire.cc`, `snow-clock.cc`, `rainbow-clock.cc`, `evil-eyes.cc`), `Makefile`, binaries |
| `~/matrix-waterfall/` | Waterfall app: `run.sh`, `waterfall.conf`, `matrix_waterfall` |
| `~/matrix-web/` | The web page: `matrix-web.py`, `matrix-web.service`, `install.sh` |
| `/etc/matrix-web/` | Web page settings (`config.json`) and password hash (`auth`) |
| `~/rpi-rgb-led-matrix/` | LED matrix library (hzeller/rpi-rgb-led-matrix) |
| `/etc/systemd/system/*.service` | The installed services |

Every app uses the same panel settings, needed for this panel: `--led-rows=32 --led-cols=64 --led-gpio-mapping=adafruit-hat --led-slowdown-gpio=4 --led-pixel-mapper=Rotate:180 --led-rgb-sequence=RBG`. The panel is mounted upside down and has green and blue swapped.

The `fire` options (themes, explosion, colours…): `~/rainbow-clock/fire -h`. The snow clock's options (amount of snow, wind, clock colour, demo mode): `~/rainbow-clock/snow-clock -h`. Full project notes: https://github.com/larkolab/rpi_led_matrix

### Reinstalling the web page

```sh
cd ~/matrix-web && sudo ./install.sh
```

It also installs `rainbow-clock.service` if it is missing. A new password is generated only if `/etc/matrix-web/auth` doesn't exist: to reset a forgotten password, run `sudo rm /etc/matrix-web/auth` first.
