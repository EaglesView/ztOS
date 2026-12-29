#!/usr/bin/env bash
# Register as an Open With choice for the current user. Keep existing defaults.
set -euo pipefail
cd "$(dirname "$0")"
case "$(uname -m)" in
    aarch64) arch=aarch64 ;;
    x86_64) arch=host ;;
    *) echo "No Bureau package for $(uname -m)" >&2; exit 1;;
esac
id=ca.outilsenligne.office
data="${XDG_DATA_HOME:-$HOME/.local/share}"
binary="$data/ztos/apps/$id"
icon_dir="$data/icons/hicolor/scalable/apps"
desktop="$data/applications/ztos.$id.desktop"
install -Dm755 "dist/ztoffice-$arch" "$binary"
install -Dm644 icon.svg "$icon_dir/$id.svg"
mkdir -p "$data/applications"
cat > "$desktop" <<ENTRY
[Desktop Entry]
Type=Application
Name=Bureau
Comment=Open documents, workbooks and presentations
Exec="$binary" %f
Icon=$id
Terminal=false
StartupWMClass=ztos.$id
Categories=Office;WordProcessor;Spreadsheet;Presentation;
MimeType=application/vnd.openxmlformats-officedocument.wordprocessingml.document;application/vnd.openxmlformats-officedocument.spreadsheetml.sheet;application/vnd.openxmlformats-officedocument.presentationml.presentation;
ENTRY
if command -v update-desktop-database >/dev/null; then
    update-desktop-database "$data/applications"
fi
echo "Installed $desktop"
