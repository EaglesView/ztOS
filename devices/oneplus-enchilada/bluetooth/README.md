# OnePlus 6 Bluetooth

**The chip that goes silent.** On 7.1-rc1 the serial driver stops receiving after an
interrupt without data (`serial engine reports 0 RX bytes in!`). Commands then time out,
the chip's own reset fails, and Bluetooth is gone. Seen on 2026-12-29, 54 s after
earbuds connected, while Settings was searching.

* The fix: `0001-qcom-geni-re-arm-RX-DMA.patch` (posted upstream, context adapted).
  Built with `Containerfile` and `kbuild.sh` from the `sdm845-7.1-rc1-r0` source with
  pmaports' config and patches, as release `7.1.0-rc1-sdm845-ztos1`, so its modules
  live beside the old ones. **Not yet run on a phone.** The driver is built in and the
  kernel's lockdown refuses unsigned modules, so it takes a new boot image.
* Until then: `ztos-bt-recover.service` waits for the driver's last failed retry in the
  kernel's log, holds bluetoothd back (masked, or D-Bus starts it again at once), takes the
  chip down, unbinds and binds the driver, and has `bootmac` set the address again (the
  chip has none of its own, and bluetoothd does not see it without). Tested on 2026-12-29
  with a simulated message on a healthy chip, three times: earbuds back in 22 to 24 s.
  It has not met a real hang yet.
* **Never unbind `hci_uart_qca` while the chip is on.** The first version of the script did
  (2026-12-29): `qca_close` -> `qca_power_off` uses the serial port `hci_uart_close` has
  just closed, the kernel oopses, and Bluetooth is gone until a restart. After a clean
  "down" `QCA_BT_OFF` is set and that path is skipped.

**Pairing.** BlueZ keeps the key only while an agent is registered. `ztos-bt-state` is
one for the whole session; Settings pairs through it.

**Earbuds.** `ztos-bt-state` reads each side, the case and the noise control of the
soundcore Liberty 4 NC over RFCOMM. Another model needs its service and two offsets in
`SC_MODELS`. Test: `python3 ztmetro/tests/bluetooth-state.py`.
