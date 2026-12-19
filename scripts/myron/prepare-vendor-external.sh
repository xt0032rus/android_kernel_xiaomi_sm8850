#!/usr/bin/env bash
# Apply Linux 6.18 compatibility and additional module build rules.
set -euo pipefail
if (( $# != 1 )); then echo "Usage: $0 QCOM_OPENSOURCE" >&2; exit 2; fi
external=$(realpath "$1")
patch_dir=$(dirname "$(realpath "$0")")
for patch_file in "$patch_dir/rmnet-aps-618.patch" "$patch_dir/audio-secure-618.patch" "$patch_dir/ipa-wlan-618.patch" "$patch_dir/icnss2-618.patch" "$patch_dir/synx-test-618.patch" "$patch_dir/tmecom-618.patch"; do
  if patch -d "$external" -p1 --dry-run --forward --batch < "$patch_file" >/dev/null 2>&1; then
    patch -d "$external" -p1 --forward --batch < "$patch_file"
  elif patch -d "$external" -p1 --dry-run --reverse --batch < "$patch_file" >/dev/null 2>&1; then
    echo "$(basename "$patch_file") already applied"
  else
    echo "External tree does not match $(basename "$patch_file")" >&2
    exit 1
  fi
done
