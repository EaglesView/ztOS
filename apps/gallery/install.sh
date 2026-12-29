#!/usr/bin/env bash
# Builds the gallery and puts it on the phone, with its search models the first
# time. Set ZTOS_PASSWORD to skip ssh's question (see sdk/README.md).
set -euo pipefail
cd "$(dirname "$0")"
python3 build.py aarch64
python3 build.py models
host="${1:-alarm@172.16.42.1}"
../../sdk/bin/ztos-sdk install
to=.local/share/ztos/data/ca.ztos.gallery/search
have=$(ssh "$host" "mkdir -p $to && cd $to && sha256sum * 2>/dev/null" || true)
(cd build/search && for f in *; do
  grep -q "$(sha256sum "$f" | cut -d' ' -f1)  $f" <<<"$have" || scp "$f" "$host:$to/.$f.new"
done)
ssh "$host" 'sh -s' <<'PHONE'
cd ~/.local/share/ztos/data/ca.ztos.gallery/search
for f in .*.new; do [ -f "$f" ] && n=${f#.} && mv -f "$f" "${n%.new}"; done
cd ~/.local/share/applications
# other apps may open pictures with it
sed -i 's|^\(Exec=.*ca.ztos.gallery\)$|\1 %f|; s|^Categories=.*|Categories=Graphics;Viewer;Photography;|' ca.ztos.gallery.desktop
sed -i '/^MimeType/d' ca.ztos.gallery.desktop
echo 'MimeType=image/jpeg;image/png;image/bmp;image/gif;video/mp4;video/quicktime;video/webm;video/x-matroska;' >> ca.ztos.gallery.desktop
sed -i '/^$/d' ca.ztos.gallery.desktop
# the entry it had while it was a part of Zorro
rm -f ztos.ca.ztos.gallery.desktop
update-desktop-database . 2>/dev/null || true
ctl=/run/user/$(id -u)/ztmetro.ctl
[ ! -p "$ctl" ] || timeout 2 sh -c "echo apps > $ctl" || true
PHONE
