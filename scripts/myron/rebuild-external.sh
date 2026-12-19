#!/usr/bin/env bash
# Rebuild the selected Canoe modules against the same kernel output.
# The external tree must contain the matching sm8850-modules changes.
set -euo pipefail
if (( $# < 4 || $# > 5 )); then
  echo "Usage: $0 KERNEL_SOURCE KERNEL_OUTPUT QCOM_OPENSOURCE CNSS_SYMVERS [START_GROUP]" >&2
  exit 2
fi
kernel=$(realpath "$1")
out=$(realpath "$2")
external=$(realpath "$3")
cnss_symvers=$(realpath "$4")
export LOCALVERSION=
common=(-C "$kernel" "O=$out" ARCH=arm64 LLVM=1 KCFLAGS=-Wno-error=missing-prototypes)
# Existing symbol files bootstrap the dependency order. Each build replaces its
# own file before the next consumer is linked.
groups=(
  mmrm-driver mm-drivers/sync_fence mm-drivers/hw_fence synx-kernel
  mm-drivers/hfi_core mm-drivers/msm_ext_display securemsm-kernel
  graphics-kernel display-drivers camera-kernel video-driver eva-kernel
  data-kernel/drivers/smem-mailbox dataipa datarmnet
  datarmnet-ext/mem datarmnet-ext/perf datarmnet-ext/shs dsp-kernel
  audio-kernel bt-kernel
)
build_group() {
  local group=$1
  shift
  local dir="$external/$group" sym
  local -a symbols=()
  while IFS= read -r -d '' sym; do
    [[ "$sym" == "$dir/Module.symvers" ]] || symbols+=("$sym")
  done < <(find "$external" -type f -name Module.symvers -print0)
  symbols+=("$cnss_symvers")
  echo "Building $group"
  make "${common[@]}" "M=$dir" "KBUILD_EXTRA_SYMBOLS=${symbols[*]}" "$@" -j"${JOBS:-24}" modules
}
start=${5:-}
all_groups=("${groups[@]}" wlan/cnss-utils wlan/platform wlan/qcacld-3.0)
started=n
[[ -n "$start" ]] || started=y
for group in "${all_groups[@]}"; do
  [[ "$group" != "$start" ]] || started=y
  [[ "$started" == y ]] || continue
  case "$group" in
    wlan/cnss-utils)
      build_group wlan/platform MYRON_CNSS_UTILS_ONLY=y
      cp "$external/wlan/platform/Module.symvers" "$cnss_symvers"
      ;;
    *) build_group "$group" ;;
  esac
done
[[ "$started" == y ]] || { echo "Unknown start group: $start" >&2; exit 2; }
