# Myron native DT assembly

Adapted from the local 6.12 device integration reference. The profile describes
the reviewed Myron board and eight base variants. Only native Kbuild `--dtbs`
input is enabled for this port. The DTS commit in the profile records the
source used for the current experiment and is not automatically attested.

After building `dtbs`, run

```sh
python3 scripts/myron/dt-source/source_dt.py \
    --dtbs OUT/arch/arm64/boot/dts/vendor \
    --output DT_OUTPUT \
    --fdtoverlay /path/to/fdtoverlay \
    --fdtoverlaymerge /path/to/fdtoverlaymerge \
    --fdtput /path/to/fdtput \
    --mkdtboimg /path/to/mkdtboimg
```

Android's `fdtoverlaymerge` is required. The report checks structural
properties and reviewed bindings. It does not establish device bootability.
