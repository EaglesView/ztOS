#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
./prepare.sh
case "${1:-host}" in
  aarch64)
    target=aarch64-unknown-linux-musl
    export PATH="$HOME/.cargo/bin:$PATH"
    export CARGO_TARGET_AARCH64_UNKNOWN_LINUX_MUSL_LINKER=rust-lld
    cargo build --release --locked --target "$target"
    worker="target/$target/release/ztoffice-worker"
    ;;
  host)
    cargo build --release --locked
    worker=target/release/ztoffice-worker
    ;;
  *) echo "usage: $0 [host|aarch64]" >&2; exit 2;;
esac
cp "$worker" worker-native
"../../sdk/bin/ztos-sdk" build --target "${1:-host}"
cp dist/ca.outilsenligne.office "dist/ztoffice-${1:-host}"
