# Porting plan: from one phone to many

Written 2026-10-26. A sequence of small pull requests that finish what
`design/ztOSIAL.md` started, so that a second phone (the OnePlus 6,
`oneplus-enchilada`) and the shell on x86 work without a large rewrite.
Each step leaves the Galaxy S9 working and is reviewable on its own.

## Where things stand

ztOSIAL's split (GSI, device layer, 13 interfaces, generic backends,
`qemu-virt`) exists. The shell already takes its backlight and battery from
`Display1` and `Power1`, and zrnperfd its topology from `Perf1`. What still
ties the GSI to the S9:

| Where | What | Effect on another phone |
|---|---|---|
| `ztmetro/ztmetro.c` `boot_check_sensorhub` | waits on `/sys/class/sec/sensorhub/ready` | "SensorHub failed" screen, or a 45 s wait |
| `ztmetro/csf/components` | lists `zrn_led`, `zrn_haptic`, `zrn_hotplug`, `ztoscirrusaudio`, the S9 modem units | reported as failed |
| `ztmetro/csf/ztoscsf.c` | `max170xx_battery`, the sensor hub, its units by name | wrong battery, false failures |
| `ztmetro/ztmetro.c` | S9 battery names, the s9p-panel fallback | harmless with ztOSIAL, dead code without |
| `ztmetro/sensord`, `modemd`, Phone, Messaging | talk to the S9 daemons, not `Sensors1` / `Modem1` | no sensors, no calls |
| `installer/ztos_installer/build.py`, `targets.py` | aarch64 only | no x86 image |

## Steps

### 1. The shell in a window (in progress)

`scripts/dev/run-nested.sh` builds wlroots 0.20 into `build/`, the shell and
a few apps, and runs them in a window on the desktop, from a throwaway HOME
(`build/nested/home`). In `ztmetro.c`, `g_nested` (a Wayland or X11 display
to join) turns off what would act on the host: backlight, haptics, every
`run_detached` command except `ztapps` (nmcli, wpctl, bluetoothctl,
`systemctl reboot`, pacman), and the boot wait for the sensor hub and
Waydroid. A window with no modes opens at `ZTMETRO_SIZE` (540x1110 by
default) and keeps that size.

Done when: the shell builds and runs on x86-64 Fedora and Arch, Start, the
app list, the action centre, the lock screen and Settings work with the
mouse, and the S9 build is unchanged (`g_nested` false there).

Later, in the same direction: unset `DISPLAY` for apps so that X11-only
programs do not open on the host, and redo the layout when the window is
resized instead of keeping the first size.

### 2. Boot wait from capabilities

The boot transition waits for the sensor hub only when `Device1.Capabilities`
names it (a `sensorhub` capability from the S9's backend), and for Waydroid
only when `[android] binder` is not `none`. Without ztOSIAL (no
`HAVE_ZTOS_IAL`), today's behaviour. The "SensorHub failed" screen and
dialog move behind the same check.

Size: tens of lines in `ztmetro.c`, one capability in `starlte.py`.

### 3. ztoscoru's component list from the device layer

(ztoscsf became ztoscoru upstream in 0.2.3.) ztoscoru and ztdevices read
`/vendor/ztos/coru-components` where the device layer has one, and otherwise
upstream's `/etc/ztoscoru/components`, which is the Galaxy S9's list. The
OnePlus 6's is in `devices/oneplus-enchilada/overlay/vendor/ztos/`.

### 4. ztoscsf's battery and sensor hub through ztOSIAL

The battery from `Power1` (as the shell does), the sensor hub check only
with the capability from step 2, unit names from the component list
instead of hard-coded.

### 5. Optional interfaces, one area per pull request

In this order, each with the S9 daemon kept behind its vendor backend:

1. Sensors: `ztoscsf-sensord` clients (shell auto-rotate and brightness,
   ZrnDevTest) read `Sensors1`; the generic backend is iio-sensor-proxy.
2. Haptics and Lights: the shell's `haptics_init` and the LED users through
   `Haptics1` / `Lights1` (evdev force feedback and the `leds` class
   generically).
3. Modem and call audio: Phone, Messaging and the shell's signal and SIM
   status through `Modem1` / `CallAudio1` (ModemManager and the UCM
   `Voice Call` verb generically). Largest and riskiest for the S9: test
   calls and SMS on the S9 before merging.

Apps hide what the device lacks from `Device1.Capabilities` instead of
probing module names.

### 6. A check in CI

A GitHub Actions job that builds the shell on x86-64 (step 1's build path),
and greps the GSI directories (`ztmetro/`, `os/`, `sdk/`, `apps/`, `ial/`)
for S9 names (`s9p`, `starlte`, `max170`, `/sys/class/sec`, `umts_ipc`,
`zrn_haptic`…) outside comments, with an allowlist that shrinks as steps
2–5 land. Later: boot the GSI on `qemu-virt` and run `ztos-ial check`.

### 7. OnePlus 6 device layer

`devices/oneplus-enchilada/`: a manifest with generic backends, the
postmarketOS kernel and firmware (`linux-postmarketos-qcom-sdm845`,
`firmware-oneplus-sdm845`), `qrtr`/`rmtfs`/`pd-mapper` as device units for
the modem, a `Display1` curve if linear looks wrong. First try ztConflo's
generated layer from the registry entry; write files only for what it
gets wrong. Promote `untested` → `boots` → `tested` with `ztos-ial test`.

Expected size: a few dozen small files, no shell code, if steps 2–5 are in.

### 8. x86-64 as a target (only if still wanted)

An architecture parameter in the installer (`TARBALL_URL`, the qemu-user
binfmt, `linux-aarch64` vs `linux`, `systemd-bootx64.efi`), the GSI tarball
named by arch, and an `x86_64-virt` device layer next to `qemu-virt`.
Android: ATL and Waydroid need x86-64 images and the `arm64-v8a` check in
`os/overlay/usr/local/bin/ztos-android` made per arch. Tablets and
convertibles would then need rotation and a larger `scale`, from
`Device1`.

## How to send them

- One step per pull request, in order; steps 2–4 can be one if small.
- Each pull request says which row of the table above it removes, and
  links to `design/ztOSIAL.md`'s migration table.
- Before the first one, an issue proposing this plan to the maintainer, so
  the direction is agreed before code.
