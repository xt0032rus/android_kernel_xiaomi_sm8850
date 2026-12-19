#!/usr/bin/env bash
# Build the two additional WLAN variants from the prepared Qualcomm source.
set -euo pipefail
if (( $# != 4 )); then
  echo "Usage: $0 KERNEL_SOURCE KERNEL_OUTPUT QCOM_OPENSOURCE VARIANT_DIRECTORY" >&2
  exit 2
fi
kernel=$(realpath "$1")
out=$(realpath "$2")
external=$(realpath "$3")
mkdir -p "$4"
variants=$(realpath "$4")
for chip in kiwi-v2 wcn7750; do
  wlan="$variants/$chip/wlan"
  mkdir -p "$wlan"
  if [[ ! -d "$wlan/qcacld-3.0" ]]; then
    for source in qcacld-3.0 qca-wifi-host-cmn; do
      rsync -a --exclude='*.o' --exclude='*.ko' --exclude='*.cmd' \
        --exclude='*.mod' --exclude='*.mod.c' --exclude=Module.symvers \
        --exclude=modules.order "$external/wlan/$source/" "$wlan/$source/"
    done
    ln -s "$external/wlan/fw-api" "$wlan/fw-api"
    ln -s "$external/wlan/platform" "$wlan/platform"
  fi
  python3 "$kernel/scripts/myron/generate-wlan-variant.py" "$wlan/qcacld-3.0" "$chip"
  symbols=()
  while IFS= read -r -d '' sym; do symbols+=("$sym"); done < <(
    find "$external" -type f -name Module.symvers -print0)
  make -C "$kernel" "O=$out" ARCH=arm64 LLVM=1 \
    "KCFLAGS=-Wno-error=missing-prototypes -I$kernel" \
    "M=$wlan/qcacld-3.0" "KBUILD_EXTRA_SYMBOLS=${symbols[*]}" \
    CONFIG_ARCH_CANOE=y -j"${JOBS:-16}" modules
done
