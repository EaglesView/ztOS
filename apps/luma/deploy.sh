#!/usr/bin/env bash
# Run from the development machine. No root privileges required.
set -euo pipefail
cd "$(dirname "$0")"
files=(install.sh LFM-LICENSE icon.svg gallery.svg dist/zorro-aarch64)
model=dist/models/LFM2.5-1.2B-Instruct-Q4_K_M.gguf
if test -f "$model" && test "${ZORRO_APP_ONLY:-0}" != 1; then files+=("$model"); fi
tar -cf - "${files[@]}" | ssh -o ConnectTimeout=8 "${1:-alarm@172.16.42.1}" 'python3 -c '"'"'
import platform, subprocess, sys, tarfile, tempfile
from pathlib import Path
if platform.machine() != "aarch64":
    sys.exit("This package requires aarch64 Linux.")
with tempfile.TemporaryDirectory(dir=Path.home(), prefix=".luma-") as temp:
    with tarfile.open(fileobj=sys.stdin.buffer, mode="r|") as bundle:
        bundle.extractall(temp, filter="data")
    subprocess.run(["bash", "install.sh"], cwd=temp, check=True)
'"'"''
