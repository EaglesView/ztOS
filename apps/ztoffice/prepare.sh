#!/usr/bin/env bash
# Export a pinned copy without changing the developer's OEL checkout.
set -euo pipefail
cd "$(dirname "$0")"
rev=4d766babc2b9ad7b35e8dcc063abd478ffb75fd4
source_dir=${OEL_DIR:-../../../../AllTheOnlineTools/oel-studio}
if [[ ! -f .oel/$rev ]]; then
    if ! git -C "$source_dir" cat-file -e "$rev^{commit}" 2>/dev/null; then
        source_dir=build/upstream
        git init -q --bare "$source_dir"
        git -C "$source_dir" fetch --depth=1 https://github.com/EaglesView/oel-studio.git "$rev"
    fi
    mkdir -p .oel
    git -C "$source_dir" archive "$rev" Cargo.toml crates/{oel-chart,oel-opc,oel-xlsx,oel-docx,oel-pptx} LICENSE | tar -x -C .oel
    touch ".oel/$rev"
fi
cp .oel/LICENSE OEL-LICENSE
