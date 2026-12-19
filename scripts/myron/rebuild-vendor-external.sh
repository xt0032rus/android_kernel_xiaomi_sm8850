#!/usr/bin/env bash
# Build additional SM8850 external modules against the same kernel output.
set -euo pipefail
if (( $# < 4 )); then
  echo "Usage: $0 KERNEL_SOURCE KERNEL_OUTPUT QCOM_OPENSOURCE LOG_DIRECTORY [GROUP ...]" >&2
  exit 2
fi
kernel=$(realpath "$1")
out=$(realpath "$2")
external=$(realpath "$3")
mkdir -p "$4"
logs=$(realpath "$4")
shift 4
groups=(spu aps offload perf_tether sch wlan slimbus spi rtc6226 audio secure ipa platform synx)
if (( $# )); then groups=("$@"); fi
for group in "${groups[@]}"; do
  options=()
  extra_flags=
  case "$group" in
    synx) dir="$external/synx-kernel"; options+=(CONFIG_ARCH_CANOE=y) ;;
    ipa) dir="$external/dataipa"; options+=(CONFIG_ARCH_CANOE=y) ;;
    platform) dir="$external/wlan/platform"; options+=(CONFIG_ARCH_CANOE=y) ;;
    audio) dir="$external/audio-kernel"; options+=(CONFIG_ARCH_CANOE=y) ;;
    secure) dir="$external/securemsm-kernel"; options+=(CONFIG_ARCH_CANOE=y) ;;
    spu) dir="$external/spu-kernel"; options+=(CONFIG_ARCH_CANOE=y) ;;
    aps|offload|perf_tether|sch|wlan)
      dir="$external/datarmnet-ext/$group"
      options+=("RMNET_CORE_INC_DIR=$external/datarmnet/core") ;;
    slimbus|spi|rtc6226)
      dir="$external/bt-kernel/$group"
      options+=("BT_ROOT=$external/bt-kernel" CONFIG_SLIM_BTFM_CODEC=m
                CONFIG_SPI_CNSS_PROTO=m CONFIG_I2C_RTC6226_QCA=m) ;;
    *) echo "Unknown group: $group" >&2; exit 2 ;;
  esac
  if [[ "$group" == slimbus ]]; then extra_flags=-DCONFIG_SLIM_BTFM_CODEC=1; fi
  symbols=()
  while IFS= read -r -d '' sym; do
    [[ "$sym" == "$dir/Module.symvers" ]] || symbols+=("$sym")
  done < <(find "$external" -type f -name Module.symvers -print0)
  echo "Building $group"
  make -C "$kernel" "O=$out" ARCH=arm64 LLVM=1 \
    "KCFLAGS=-Wno-error=missing-prototypes $extra_flags -I$kernel -I$dir/include -I$external/datarmnet/include -I$external/datarmnet-ext/include -I$external/bt-kernel/include -I$external/audio-kernel/include" \
    "M=$dir" "KBUILD_EXTRA_SYMBOLS=${symbols[*]}" \
    "${options[@]}" -j"${JOBS:-16}" modules > "$logs/$group.log" 2>&1 || {
      echo "Failed: $group (see $logs/$group.log)" >&2
      exit 1
    }
done
