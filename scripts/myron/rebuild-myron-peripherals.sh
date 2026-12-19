#!/usr/bin/env bash
# Build the Myron-specific touch, NFC and amplifier modules after the
# Qualcomm groups. BUILD_ROOT contains qcom/opensource and nxp/opensource.
set -euo pipefail
if (( $# != 3 )); then
  echo "Usage: $0 KERNEL_SOURCE KERNEL_OUTPUT BUILD_ROOT" >&2
  exit 2
fi
kernel=$(realpath "$1")
out=$(realpath "$2")
root=$(realpath "$3")
qcom="$root/qcom/opensource"
export LOCALVERSION=
build() {
  local dir=$1 sym
  shift
  local -a symbols=()
  while IFS= read -r -d '' sym; do
    [[ "$sym" == "$dir/Module.symvers" ]] || symbols+=("$sym")
  done < <(find "$qcom" "$root/nxp/opensource" -type f -name Module.symvers -print0)
  echo "Building $dir"
  make -C "$kernel" "O=$out" ARCH=arm64 LLVM=1 KCFLAGS=-Wno-error=missing-prototypes \
    "M=$dir" "KBUILD_EXTRA_SYMBOLS=${symbols[*]}" "$@" -j"${JOBS:-24}" modules
}
build "$qcom/touch-drivers/qts"
build "$qcom/touch-drivers/xiaomi"
build "$qcom/touch-drivers/focaltech_touch_3683"
build "$root/nxp/opensource/driver" CONFIG_ARCH_CANOE=y
build "$qcom/audio-kernel/asoc/codecs/tfa986x" MYRON_TFA_MODULE=y
