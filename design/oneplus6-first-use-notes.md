# OnePlus 6: first-use notes

First hands-on use of ztOS BETA-1 on the OnePlus 6 (enchilada), 2026-11-14.
The priority list comes first; the detailed observations it refers to are
below it. Most issues are in the shell (ztMETRO); a few belong to the phone
or the port.

## Priorities

The phone is a development device for testing apps, so what gets in the way
of running and judging apps comes first. **Shell** = ztMETRO or its apps;
**Port** = kernel, device layer or ztConflo. Order set by the user on
2026-11-14.

### P0

Done 2026-11-15, tested on the phone: the battery shows as unknown instead
of 65535%; holding power opens restart / power off; ztOS draws at its
design size (panel width / 360, 3.0 here) and Settings > display has "ztOS
size" and "Size of other apps" (Qt and GTK apps, 115% by default).

1. ✅ **Battery shows 65535% over the clock** (Shell). Treat capacity above
   100 as unknown in `ztmetro.c`. A two-line fix that removes the visual
   corruption, whatever the gauge does.
2. ✅ **No power menu; the power button blanks the screen on press** (Shell).
   There is no way to power off or restart from the UI.
3. ✅ **App and shell scaling don't match by default** (Shell). Affects every
   app under test.
4. ✅ **No text scaling setting** (Shell). Goes with item 3.

### P1

5. ✅ **Can't confirm a Wi-Fi password** (Shell). The keyboard covers Done, and
   Enter cancels the connection.
6. **Real battery level unknown** (Port). The bq27411 fuel gauge is stuck in
   config-update mode, so the phone can't warn before it runs flat. Kernel
   driver investigation.
7. ✅ **Sound very quiet** (Port). It was playing on the earpiece: the top
   and headset mics fail to open, PipeWire dropped the whole HiFi profile
   with them, and Voice Call (earpiece only) was all that was left. The
   two mics are out of the device overlay's HiFi.conf for now; HiFi is back
   with the speaker as the default output. The amp's levels are now set
   (0 dB digital, 21 dB gain). Still very faint until 2026-12-26: the kernel
   offers S24_LE, which the DSP plays far too quietly; the overlay's
   51-ztos-oneplus6-s16.conf keeps PipeWire to 16 bits, confirmed louder and
   clean by ear. The 21 dB was set to make up for this and could go back to
   the driver's 18 dB: there is no speaker protection here. Old note: PipeWire is at 100%; look at the ALSA mixer
   and the UCM files in the device overlay. 6T builds report the same.
8. ✅ **Settings missing from the app list** (Shell). Probably cheap: it is
   pinned, so it exists.
9. **Pivot breaks on fast swipes** (Shell). Not yet placed by the user;
   added here pending that. See the shell notes.
10. **Modem: SIM not detected** (Port). Check with a SIM inserted; then calls
    and data. Kept from the first list.
11. **Haptics: confirm the fix** (Port). The input group fix is built in and
    the driver works; check that ztMETRO vibrates after the next flash. Kept
    from the first list.

### P2

12. **Settings has no hierarchy** (Shell). Design work, likely tied to
    items 4 and 8.
13. **Home: can't sort by letter** (Shell).
14. **Wi-Fi rescan refused by polkit** (Shell or session setup). Seen over
    SSH only; check from Settings.
15. **Clock wrong until the network is up** (Port). NTP fixes it once
    Wi-Fi connects.

### P3

16. **Double-tap to wake** (Port and Shell). Touch controller support first.
17. **Camera** (Port).
18. **Default apps' UX** (Shell). The user is listing them separately and
    will design replacements.
19. **Settings shows S9 hardware names** (Shell). Found while testing P0;
    not placed by the user yet.
22. **Sound app pins streams to an unplugged output** (Shell). Tapping
    "Headphones" in the Sound app's outputs with nothing plugged in sent
    every stream there (PipeWire target.object) and the phone went silent.
    It should not offer, or should grey out, outputs PipeWire marks not
    available.
21. **Volume keys: choose which volume, or see them all** (Shell). Not
    placed by the user yet.
20. **"Slide down to power off" like Windows Phone** (Shell). The hold menu
    (a dialog with restart and power off) works for now; the user wants the
    Windows Phone curtain eventually.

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
- **Pivot (category swipe) breaks on fast swipes.** Slow swipes between
  categories are smooth. A fast swipe shows the next category for about a
  second, then it disappears, and the order of the categories glitches.
  Seen in three apps, so it is the shared pivot in
  `ztmetro/core/zrnmetrocore.c` (`pivot_snapshot`, `pivot_go`,
  `pivot_done`, around lines 950–1160), not any one app.
- **Wi-Fi password entry.** Tapping a network to connect opens the
  keyboard, which covers the Done button, and pressing Enter on the
  keyboard cancels the connection instead of confirming it.
- **Settings shows the S9's hardware.** "processor: Exynos 9810 (8 cores)",
  "virtual memory: 3.5 GB RAM", "graphics: Mali-G72 MP18", "about: Samsung
  Galaxy S9", and "Maxim MAX17055" on the battery page are hardcoded in
  `settings/ztsettings.c`; ztOSIAL's Device1 already has the name.
- **Can't choose which volume the buttons change.** The volume keys change
  the media volume while something plays and another one otherwise; there is
  no way to pick. Possibly a view with every volume (ringer, media, alarm,
  calls) to set each one.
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
