#!/usr/bin/env bash
# Build the small vendor drivers that are outside the target Kconfig selection.
set -euo pipefail
if (( $# != 3 )); then
  echo "Usage: $0 KERNEL_SOURCE KERNEL_OUTPUT STAGING_DIRECTORY" >&2
  exit 2
fi
kernel=$(realpath "$1")
out=$(realpath "$2")
mkdir -p "$3"
stage=$(realpath "$3")
drivers=(
  drivers/hwtracing/coresight/coresight-tpda
  drivers/hwtracing/coresight/coresight-tpdm
  drivers/gpio/gpio-mi-t1
  drivers/irqchip/msm_show_resume_irq
  drivers/soc/qcom/slc_perfmon
  drivers/soc/qcom/eud
)
for driver in "${drivers[@]}"; do
  name=${driver##*/}
  dir="$stage/$name"
  mkdir -p "$dir"
  cmp -s "$kernel/$driver.c" "$dir/$name.c" || cp "$kernel/$driver.c" "$dir/$name.c"
  flags="-I$kernel/${driver%/*}"
  case "$name" in
    coresight-tpda) flags+=" -DCONFIG_CORESIGHT_STATIC_TPDM=1" ;;
    coresight-tpdm) flags+=" -DCONFIG_CORESIGHT_STATIC_TPDM=1 -DCONFIG_CORESIGHT_CSR_MODULE=1" ;;
  esac
  printf 'obj-m += %s.o\nccflags-y += %s\n' "$name" "$flags" > "$dir/Makefile.tmp"
  cmp -s "$dir/Makefile.tmp" "$dir/Makefile" || cp "$dir/Makefile.tmp" "$dir/Makefile"
  rm "$dir/Makefile.tmp"
  echo "Building $name"
  make -C "$kernel" "O=$out" ARCH=arm64 LLVM=1 \
    "KCFLAGS=-Wno-error=missing-prototypes -I$kernel" "M=$dir" -j"${JOBS:-16}" modules
done
