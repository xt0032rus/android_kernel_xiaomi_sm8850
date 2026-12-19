#!/usr/bin/env bash
# Build the optional EUD module against an existing, fully built kernel.
set -euo pipefail
if (( $# != 3 )); then
  echo "Usage: $0 KERNEL_SOURCE KERNEL_OUTPUT NEW_REVIEW_DIRECTORY" >&2
  exit 2
fi
kernel=$(realpath "$1")
out=$(realpath "$2")
destination=$(realpath -m "$3")
[[ -f "$kernel/drivers/soc/qcom/eud.c" && -s "$out/Module.symvers" ]] || {
  echo "Kernel source and completed Module.symvers are required" >&2
  exit 1
}
[[ ! -e "$destination" ]] || { echo "Output already exists" >&2; exit 1; }
mkdir -p "$(dirname "$destination")"
work=$(mktemp -d "$(dirname "$destination")/.eud-review-XXXXXX")
trap 'rm -rf "$work"' EXIT
mkdir "$work/build" "$work/result"
cp "$kernel/drivers/soc/qcom/eud.c" "$work/build/eud.c"
printf 'obj-m += eud.o\n' > "$work/build/Makefile"
export LOCALVERSION=
make -C "$kernel" "O=$out" ARCH=arm64 LLVM=1 "M=$work/build" -j"${JOBS:-8}" modules \
  > "$work/result/build.log" 2>&1 || { tail -80 "$work/result/build.log" >&2; exit 1; }
cp "$work/build/eud.ko" "$work/result/eud.ko"
modinfo "$work/result/eud.ko" > "$work/result/modinfo.txt"
python3 - "$work/result" "$out" <<'PY'
import hashlib
import json
from pathlib import Path
import subprocess
import sys

result, out = map(Path, sys.argv[1:])
module = result / 'eud.ko'
release = (out / 'include/config/kernel.release').read_text().strip()
vermagic = subprocess.check_output(['modinfo', '-F', 'vermagic', str(module)], text=True).strip()
if not vermagic or vermagic.split()[0] != release:
    raise SystemExit('Module release differs from kernel release')
(result / 'report.json').write_text(json.dumps({
    'flashable': False,
    'signed': bool(subprocess.check_output(['modinfo', '-F', 'signer', str(module)], text=True).strip()),
    'kernel_release': release,
    'vermagic': vermagic,
    'sha256': hashlib.sha256(module.read_bytes()).hexdigest(),
    'scope': 'External module linked with modpost against supplied kernel exports. Hardware untested.',
}, indent=2) + '\n')
PY
mv -T "$work/result" "$destination"
