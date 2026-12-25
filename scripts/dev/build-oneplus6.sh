#!/usr/bin/env bash
# Build OnePlus 6 boot and root filesystem images on the Fedora host.
# This script never invokes fastboot or writes to the phone.
set -euo pipefail

repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
# The GSI of this checkout's release (installer/ztos build --target gsi makes it):
# an older one would lack the packages and services this shell expects
version=$(cut -d- -f1 "$repo/VERSION")
gsi="$repo/build/ztos/gsi/ztos-gsi-$version-aarch64.tar.zst"
registry="$repo/build/ztos-devices"
pmaports="$repo/build/pmaports"
out="$repo/build/ztconflo-out"
log="$repo/build/oneplus6-build.log"

for path in "$gsi" "$gsi.sha256" "$registry/.git" "$pmaports/.git"; do
	if [[ ! -e "$path" ]]; then
		printf 'Missing build input: %s\n' "$path" >&2
		exit 1
	fi
done
(cd "$(dirname "$gsi")" && sha256sum -c "$(basename "$gsi").sha256")

# Keep the OnePlus-only UCM files in the registry device layer. ztConflo
# copies that overlay into the assembled root after extracting the GSI.
entry="$registry/devices/oneplus-enchilada"
if [[ ! -f "$entry/device.toml" ]]; then
	printf 'Missing OnePlus 6 registry entry: %s/device.toml\n' "$entry" >&2
	exit 1
fi
mkdir -p "$entry/overlay"
cp -a "$repo/devices/oneplus-enchilada/overlay/." "$entry/overlay/"
# BlueZ and ModemManager, which the GSI does not carry
cp "$repo/devices/oneplus-enchilada/packages.txt" "$entry/packages.txt"

# pmbootstrap and ztConflo need chroot and device-node operations. Run this
# script from the user's terminal so sudo can ask there when its ticket expires.
sudo -v
# A failed build must not leave the previous images behind for flash.sh,
# and a build that fails a check below must not leave a flash.sh at all
rm -f "$out/oneplus-enchilada/"{boot.img,rootfs.img,kernel-dtb,flash.sh,build.json}
trap 'status=$?; if (( status != 0 )); then rm -f "$out/oneplus-enchilada/flash.sh"; printf "Build failed: flash.sh removed\n" >&2; fi' EXIT
export XDG_CACHE_HOME="$repo/build"
# pmbootstrap 3.11 cannot read Alpine edge's index as it is now: see the wrapper
export PATH="$repo/scripts/dev/pmb:$PATH"
cd "$repo/devices/ztconflo"
python3 -m ztconflo build oneplus-enchilada \
	--registry "$registry" \
	--pmaports "$pmaports" \
	--ztos-src "$repo" \
	--gsi "$gsi" \
	--shell-from-source \
	--out "$out" 2>&1 | tee "$log"

python3 - "$out/oneplus-enchilada/build.json" <<'PY'
import json
import sys

with open(sys.argv[1], encoding="utf-8") as stream:
    build = json.load(stream)
contract = build["contract"]
if not contract["config"] or contract["hard_failures"]:
    raise SystemExit("Kernel contract is unverified or has hard failures; inspect the build log")
if build["manifest"]["android"]["binder"] != "none":
    raise SystemExit("Expected binderfs to be disabled for this kernel")
display = build["manifest"]["ial"]["Display1"]
haptics = build["manifest"]["ial"].get("Haptics1", {})
if display.get("node") == "auto" or haptics.get("device") == "auto":
    raise SystemExit("Literal auto in a hardware path would prevent device detection")
if "pmos.stowaway" not in build["boot"]["cmdline"].split():
    raise SystemExit("boot.img lacks pmos.stowaway: the initramfs would wait forever for pmOS_boot")
if build.get("shell") != "source":
    raise SystemExit("ztMETRO came from the GSI, not this checkout: shell changes would be missing")
print("Kernel contract checked; binderfs disabled as expected; ztMETRO built from this checkout")
PY

ucm="$repo/build/ztconflo/work/oneplus-enchilada/root/usr/share/alsa/ucm2"
if [[ ! -f "$ucm/conf.d/sdm845/OnePlus 6.conf" ]]; then
	printf 'OnePlus 6 audio configuration was not copied into the root\n' >&2
	exit 1
fi

root="$repo/build/ztconflo/work/oneplus-enchilada/root"
for path in usr/bin/rmtfs usr/bin/tqftpserv usr/lib/systemd/system/rmtfs.service \
	usr/lib/systemd/system/tqftpserv.service usr/bin/bluetoothctl usr/bin/mmcli \
	etc/systemd/system/multi-user.target.wants/rmtfs.service \
	etc/systemd/system/zboot-usb-gadget.service.d/10-release-initramfs-gadget.conf \
	usr/local/sbin/ztoscoru etc/systemd/system/ztoscoru.service vendor/ztos/coru-components \
	usr/bin/bootmac usr/bin/hciconfig usr/lib/systemd/system/bootmac@.service; do
	# -L too: enable links are absolute, and would resolve against the host
	if [[ ! -e "$root/$path" && ! -L "$root/$path" ]]; then
		printf 'Missing from the root: /%s (Wi-Fi, modem, Bluetooth or USB networking would not work)\n' "$path" >&2
		exit 1
	fi
done

if ! grep -qE '^input:[^:]*:[^:]*:(.*,)?alarm(,|$)' "$root/etc/group"; then
	printf 'alarm is not in the input group: ztMETRO could not open the haptics device\n' >&2
	exit 1
fi

printf '\nImages and build metadata: %s/oneplus-enchilada/\n' "$out"
printf 'Build log: %s\n' "$log"
printf 'Do not flash yet: flash.sh replaces postmarketOS on userdata.\n'
