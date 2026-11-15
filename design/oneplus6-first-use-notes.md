# OnePlus 6: first-use notes

First hands-on use of ztOS BETA-1 on the OnePlus 6 (enchilada), 2026-11-14.
These are observations, not a plan. Most look like shell (ztMETRO) issues;
a few belong to the phone or the port and are listed separately.

## Shell (ztMETRO), reported by the user

- **No power menu.** Holding the power button does not open a power menu;
  the screen turns off as soon as the button goes down.
- **No double-tap to wake.** Not available. It may be possible on this
  hardware.
- **Settings has no hierarchy.** The same goes for other system screens.
  This may be the reason for the next item.
- **No text scaling setting.** Either there isn't one, or it can't be found.
- **App and shell scaling don't match.** By default the apps and the shell
  are scaled very differently.
- **White bar over the clock** in the notification tray. It turned out to
  be the battery percentage: the gauge reports 65535 (see below), and the
  shell draws "65535%", a label wide enough to cover the clock. The battery
  reader in `ztmetro.c` (around line 4035) accepts any capacity `>= 0`;
  anything above 100 should be treated as unknown (-1).
- **Settings is pinned on Home but missing from the app list.**
- **Can't sort Home by letter.** The letters on Home don't offer sorting.
- **Wi-Fi password entry.** Tapping a network to connect opens the
  keyboard, which covers the Done button, and pressing Enter on the
  keyboard cancels the connection instead of confirming it.
- **Default apps have no clear UX direction.** The user will list them
  later and design better replacements.

## Phone and port, reported by the user

- **Haptics don't work.** See the lead below.
- **Camera doesn't work.** Lower priority for now.
- **Sound works but is very quiet.** OnePlus 6T users report the same on
  their builds. Both PipeWire sinks (speaker, headphones) are at 100%, so
  the loss is lower down (ALSA mixer or UCM levels).
- **Modem not tested yet.**
- **Battery reads "integer limit" (65535).** See the gauge findings below.

## Seen over SSH

- **Clock starts at 1970** until the network is up. Fixed on the third
  build: NTP syncs once Wi-Fi connects. The shell shows the wrong time
  until then.
- **Fuel gauge stuck (kernel driver).** The bq27411 (I2C bus 10, `0x55`)
  reads `0xFFFF` for voltage and state of charge, and 0 for temperature and
  capacities, so `capacity=65535`. Raw reads show its CFGUPMODE flag set:
  it is stuck in config-update mode, and unsealed. The bq27xxx driver
  enters that mode at probe to write the device-tree battery data (3300 mAh,
  3.4–4.4 V; no energy-full-design, hence the `-22` warning) and never
  leaves it; rebinding the driver reproduces it every time. A manual
  `SOFT_RESET` took the gauge out of config mode (it took 3.75 s), but it
  still reported no measurements and design capacity 0. The gauge's config
  lives in RAM until the battery is disconnected, so a reboot doesn't reset
  it. Leads: how the driver exits config mode (and its timeout) on this
  gauge, whether postmarketOS on the same kernel shows the same, and
  whether booting OxygenOS once or a full drain resets the gauge. Charging
  itself goes through the PMIC charger (`pmi8998-charger`, reports online
  and Good) and is not affected.
- **Haptics, likely cause:** the `spmi_haptics` force-feedback device is
  present (`/dev/input/event4`, `root:input`, mode 660), but the session
  user `alarm` is only in `wheel`, not `input`, and ztMETRO does not have
  the device open. The GSI already creates `alarm`, so ztConflo's
  `useradd -G wheel,video,input,audio` never runs and the groups are never
  added. As root, a rumble effect uploads and plays on `event4`, so the
  driver works. Fixed in ztConflo (groups added even when the user exists);
  not yet confirmed on the phone.
- **Bluetooth needs an address.** The WCN3990 controller comes up
  "unconfigured" (`missing options: public-address`), so `bluetoothctl`
  sees no controller. With an address set it powers on and finds devices
  (40 nearby). Fixed in ztConflo with postmarketOS's `bootmac` v0.7.1
  (stable addresses hashed from the serial number, set by udev); ran it by
  hand on the phone and it worked (exit 0).
- **Wi-Fi MAC changes every boot** ("invalid MAC address; choosing
  random"). `bootmac` covers this too.
- **Modem is up, no SIM seen.** The modem (MPSS) runs and ModemManager
  finds it on `qrtr0`, but reports `failed: sim-missing` (slot 1: none).
  This is either no SIM inserted, or SIM detection to look into.
- **Wi-Fi rescan refused outside the UI session.** `nmcli device wifi
  rescan` as `alarm` over SSH failed with "not authorized" (polkit), while
  listing networks worked. Settings would hit the same refusal if the
  ztMETRO session is not registered as an active local logind session.
  This was only checked over SSH, not from Settings.
