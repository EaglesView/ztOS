#!/usr/bin/env bash
# Per-user installation on a ztOS device or Linux workstation.
set -euo pipefail
cd "$(dirname "$0")"
case "$(uname -m)" in
  aarch64) target=aarch64 ;;
  x86_64) target=host ;;
  *) echo 'No runtime for this architecture.' >&2; exit 1 ;;
esac
id=ca.ztos.luma
base="${XDG_DATA_HOME:-$HOME/.local/share}"
model=LFM2.5-1.2B-Instruct-Q4_K_M.gguf
app="$base/ztos/apps/$id"
test -x "dist/zorro-$target"
if test -f "dist/models/$model"; then
  echo "b1b3de114215d9507409a662a501a631095a479a419584e8a2ded6304b19b4f5  dist/models/$model" | sha256sum -c -
  mkdir -p "$base/luma/models"
  stage=$(mktemp "$base/luma/models/.lfm.XXXXXXXX")
  cp "dist/models/$model" "$stage"
  mv -f "$stage" "$base/luma/models/$model"
fi
install -Dm644 LFM-LICENSE "$base/luma/LFM-LICENSE"
install -Dm755 "dist/zorro-$target" "$app"
install -Dm644 icon.svg "$base/icons/hicolor/scalable/apps/$id.svg"
mkdir -p "$base/applications"
cat > "$base/applications/ztos.$id.desktop" <<ENTRY
[Desktop Entry]
Type=Application
Name=Zorro
Comment=Local chat and photo editing
Exec="$app" %f
Icon=$id
Terminal=false
StartupWMClass=ztos.$id
Categories=Utility;Graphics;
MimeType=image/jpeg;image/png;image/webp;image/bmp;
ENTRY
gallery=ca.ztos.gallery
install -Dm644 gallery.svg "$base/icons/hicolor/scalable/apps/$gallery.svg"
# A separate command gives Metro its own window identity. Both share one runtime.
cat > "$base/ztos/apps/$gallery" <<'LAUNCH'
#!/bin/sh
exec "$(dirname "$0")/ca.ztos.luma" --gallery "$@"
LAUNCH
chmod 755 "$base/ztos/apps/$gallery"
cat > "$base/applications/ztos.$gallery.desktop" <<ENTRY
[Desktop Entry]
Type=Application
Name=Gallery
Name[fr]=Galerie
Comment=Browse photos and lift subjects as stickers
Exec="$base/ztos/apps/$gallery" %f
Icon=$gallery
Terminal=false
StartupWMClass=ztos.$gallery
Categories=Graphics;Viewer;Photography;
MimeType=image/jpeg;image/png;image/webp;image/bmp;
ENTRY
ctl="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/ztmetro.ctl"
if test -p "$ctl"; then
  timeout 2 sh -c 'echo apps > "$1"' sh "$ctl" || true
fi
echo "Installed $app"
