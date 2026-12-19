#!/usr/bin/env bash
# Apply the small Linux 6.18 compatibility patch to the external source tree.
set -euo pipefail
if (( $# != 1 )); then echo "Usage: $0 QCOM_OPENSOURCE" >&2; exit 2; fi
external=$(realpath "$1")
patch_file=$(dirname "$(realpath "$0")")/rmnet-aps-618.patch
if patch -d "$external" -p1 --dry-run --forward --batch < "$patch_file" >/dev/null 2>&1; then
  patch -d "$external" -p1 --forward --batch < "$patch_file"
elif patch -d "$external" -p1 --dry-run --reverse --batch < "$patch_file" >/dev/null 2>&1; then
  echo "External compatibility patch already applied"
else
  echo "External tree does not match the patch" >&2
  exit 1
fi
