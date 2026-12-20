#!/usr/bin/env bash
# Build the Canoe Image with the configured Rust support retained.
set -euo pipefail
if (( $# != 2 )); then
  echo "Usage: $0 KERNEL_SOURCE KERNEL_OUTPUT" >&2
  exit 2
fi
kernel=$(realpath "$1")
out=$(realpath "$2")
common=(-C "$kernel" "O=$out" ARCH=arm64 LLVM=1
        "KCFLAGS=-Wno-error=missing-prototypes -I$kernel")
grep -q '^CONFIG_RUST=y' "$out/.config" || {
  echo "CONFIG_RUST must be enabled in the input configuration" >&2
  exit 1
}
available=$(make "${common[@]}" rustavailable 2>&1)
printf '%s\n' "$available"
grep -q 'Rust is available!' <<< "$available" || {
  echo "Rust toolchain unavailable" >&2
  exit 1
}
make "${common[@]}" -j"${JOBS:-20}" Image
grep -q '^CONFIG_RUST=y' "$out/.config"
grep -q $'\trust_helper_spin_lock\tvmlinux\t' "$out/vmlinux.symvers" || {
  echo "Rust helper missing from the built kernel exports" >&2
  exit 1
}
