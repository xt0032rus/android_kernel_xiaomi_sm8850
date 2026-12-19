# myron recovery UFS test

The recovery kernel builds the Canoe UFS host, PHY, clocks, regulators, interconnects, SMMU and inline crypto engine into the arm64 Image. The storage test runs before the original Evolution X recovery init. It is intended for the Redmi K90 Pro Max (myron).

## Run Evolution X recovery after the storage test

The v3 physical test enumerated six LUNs and 162 partitions through the
Canoe UFS controller. It read 65536 bytes from `sda33` (super), verified both
LP geometry copies and reported a translated DMA domain on SID `0x60/0`.
The v4 handset reached the same storage result and reported an absent UDC,
a deferred M31 PHY waiting for the PMIC repeater, and RECOVERY_RAMDISK.
Android libufdt also rejected a board-local target in v4 fragment 308.
The v5 recovery profile folds the USB properties into the fragment that
creates the repeater, and includes the paired recovery userspace inside
the kernel. The external ramdisks can still augment the built-in root.
The private PID 1 executes the original /system/bin/init after a successful
UFS read. An explicit androidboot.force_normal_boot=1 holds the diagnostic
at NORMAL_BOOT. This boot image is intended for the recovery test slot.

Starting from the screen-handoff kernel configuration and the paired v3
images, unpack vendor_boot and recovery using AOSP unpack_bootimg.
Set `paired` to the directory containing the unpacked recovery and
vendor_boot directories, `dt_src` to the sm8850 device-tree checkout on
branch `myron-6.18`, and `ufdt_apply` to the Android host executable
ufdt_apply_overlay. The hashes below select the prepared Evolution X
ramdisks used for this test. The commands use the kernel root as the
current working directory.

```sh
src="$PWD"
probe="$src/tools/testing/myron-ufs"
out="$src/../out-myron-ufs-recovery"
"${PROBE_CC:-aarch64-linux-musl-gcc}" -Os -static -s "$probe/probe.c" -o "$out/myron-recovery-init"
"${HOSTCC:-cc}" -O2 usr/gen_init_cpio.c -o "$out/gen-myron-init-cpio"
(
    cd "$out" && ./gen-myron-init-cpio -t 0 "$probe/recovery-init.list" > myron-recovery-probe.cpio
)
python3 "$probe/build-recovery-root.py" --probe "$out/myron-recovery-probe.cpio" \
    --recovery "$paired/recovery/ramdisk" --vendor "$paired/vendor_boot/vendor_ramdisk00" \
    --recovery-sha256 a9bc92fabf449982aba3c4f1d06212559eb30881d34a57eb658da9e0f34e82ed \
    --vendor-sha256 c12a1c643254a14042a9c6301cb79edf0376ab4e28dfaf944e2aa58e5a0411b5 \
    --output "$out/myron-recovery-root.cpio"
scripts/kconfig/merge_config.sh -m -O "$out" "$out/.config" arch/arm64/configs/vendor/myron-recovery-usb2.config
make O="$out" ARCH=arm64 LLVM=1 olddefconfig
make O="$out" ARCH=arm64 LLVM=1 Image
cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -I include \
    "$dt_src/qcom/myron-recovery-usb2.dtso" -o "$out/myron-recovery-usb2.dts"
dtc -@ -I dts -O dtb -o "$out/myron-recovery-usb2.dtbo" "$out/myron-recovery-usb2.dts"
python3 "$probe/build-recovery-dtbo.py" --bases "$paired/vendor_boot/dtb" \
    --table v3/dtbo.img --usb "$out/myron-recovery-usb2.dtbo" \
    --android-apply "$ufdt_apply" --out "$out/recovery-dtbo.raw"
```

The table builder checks the complete resolved tree on all eight bases
against applying the two overlays in sequence. With --android-apply it also
compares the USB path, supplies, UFS, SMMU and firmware scanout properties
resolved by Android libufdt. Package the raw result
using the paired DTBO hash footer and its original partition padding.
The flat DWC3 node supplies USB SID `0x40/0`. Its name preserves
`androidboot.usbcontroller=a600000.dwc3`. This profile selects USB2 high
speed and peripheral mode. The board's device-mode tuning values come
from its shipping `qcom,param-override-seq`.

On the phone, `USB_CORE` shows driver binding, DMA domain and UDC state
before Android init. `USB_PHY` reports the M31 PHY and PMIC repeater
separately. USB_SPMI reports the live DT compatible and the SID 7 PMIC
parent binding. RAMDISK reports the executable checks for init, recovery
and adbd. If the UDC is absent, PID 1 repeats the USB status and
retained kernel errors for one minute before handing off. A failed UFS
check keeps its error on screen. After `MYRON RECOVERY stage=EXEC_INIT`,
check the active slot, kernel release and recovery service over ADB.

USB references are Qualcomm Linux tag `qcom-6.18.y-20261202` and the
myron community kernel at `679f77a89f548c738e6856ed8e2dff8c436f5d12`.

## Build the payload

On Linux with the Android kernel build dependencies, put Clang r584948c on PATH. Run the following commands from the kernel root.

```sh
export ARCH=arm64 LLVM=1 LOCALVERSION=
out="$PWD/../out-myron-ufs-recovery"
mkdir -p "$out"
make O="$out" gki_defconfig
scripts/kconfig/merge_config.sh -m -O "$out" "$out/.config" \
    arch/arm64/configs/vendor/myron-early.config arch/arm64/configs/vendor/myron-ufs-recovery.config
make O="$out" olddefconfig
make -j"$(nproc)" O="$out" Image
make -s O="$out" kernelrelease
mkdir -p payload
cp "$out/arch/arm64/boot/Image" payload/
aarch64-linux-gnu-gcc -Os -static -o payload/myron-ufs-probe tools/testing/myron-ufs/probe.c
```

A static arm64 musl toolchain also works with the arm64 Linux UAPI headers. The tested release is `6.18.32-myron-ufsrec`. Copy the ROM-generated `dtb.img` and `dtbo.img` from the device revisions in the [board README](../../../README.myron.md). Use `payload/manifest.json` containing `release` and `sha256`, a mapping from the four payload filenames to their SHA-256 digests. Generate it in the directory containing `payload/`.

```sh
python3 - "$out/include/config/kernel.release" <<'PY'
import hashlib, json, sys
from pathlib import Path
p = Path("payload")
names = ("Image", "dtb.img", "dtbo.img", "myron-ufs-probe")
sums = {n: hashlib.sha256((p/n).read_bytes()).hexdigest() for n in names}
(p/"manifest.json").write_text(json.dumps({"release": Path(sys.argv[1]).read_text().strip(),
                                         "sha256": sums}, indent=2) + "\n")
PY
```

## Print boot messages on the myron panel

For the screen diagnostic, merge
`arch/arm64/configs/vendor/myron-screen-log.config` after both recovery
fragments before running `make olddefconfig`. Build the arm64 Image as above.
The early console renders the printk backlog, then writes new records to
the firmware scanout. The DRM console takes over once simpledrm registers.
After the DRM handover the panic handler can write the tail of the kernel
log directly to the same scanout. The diagnostic sets the compiled-in
panic timeout and `panic=0` to zero. An independent reset by the firmware
or watchdog can still clear the display.

Build the diagnostic Android DT table from the paired raw UFS payload
inputs in a separate directory. This command requires `dtc`, `fdtget`,
`fdtput` and `fdtoverlay` from the Device Tree Compiler package.

```sh
python3 tools/testing/myron-ufs/build-screen-dtbo.py \
    --base ufs-payload/dtb.img --table ufs-payload/dtbo.img --out payload/dtbo.img
```

Use the original UFS `dtb.img` and probe with the diagnostic Image and
new DT table. Regenerate the payload hashes and prepare the four slot
images with the ordinary probe so a successful read can stay on screen.
The board overlay uses a 1200 × 2608 linear buffer at 0xfc800000 with
4800 bytes per row. Two independent myron firmware boots reported those
values both at entry and through GOP. Each Android boot still depends on
the loader leaving that layout and the display active. Once the kernel
reaches the probe, look for `MYRON_UFS_V1` and its `result=` line.

If the phone shows text and then goes black, merge
`arch/arm64/configs/vendor/myron-screen-direct.config` as the last
fragment, after `myron-screen-log.config`. Use the same diagnostic DTBO,
vendor_boot and recovery. This profile keeps the firmware framebuffer
boot console as the sole screen writer and skips the simpledrm driver.
The recovery probe writes to `/dev/kmsg` and can report UFS results
through this console. This profile is for reading the boot log on the
panel, so a graphical recovery interface is not expected.

On the first matching APSS SMMU probe, look for `MYRON display SID`.
The driver reads the inherited stream routes for display IDs 0x800 and
0x802 before changing the controller. A shared slot appears on one line.
`S2CR=TRANS` includes the context bank selected by the stream route.
`UNKNOWN` means that this diagnostic could not establish the route.

Start timing at `MYRON SMMU: before reset, pausing 90 seconds`. After the
pause, the driver runs its usual reserved-region setup (including the
global CLIENTPD write) and controller reset. If the screen goes dark about
60 seconds into this pause, that probe has not started these operations.
If the blackout moves to about 90 seconds, it coincides with the handoff.
A visible `MYRON SMMU: reset returned` confirms that the reset routine
returned. Loss of the display can hide that message. Other devices can
initialize during the pause. Look for the recovery probe's
`MYRON_UFS_V1` result to assess storage separately.

### Testing the firmware display handoff

On the myron handset, the pre-reset diagnostic reported
`SID 800/802 slot=2 S2CR=TRANS CB=2 raw=0x2 CLIENTPD=0`. The paired
device tree reserves a display IOVA window and a physical splash pool
with the same base (0xfc800000) and length (0x02b00000). The chosen
framebuffer occupies the first 0xbf0400 bytes of that pool.

To test a Linux-owned mapping, merge
`arch/arm64/configs/vendor/myron-screen-handoff.config` after the direct
screen fragment. Use the same vendor_boot, dtbo and recovery images as the
90-second test. The handoff profile retains the pause for comparison.
It prepares a stage-1 table for the observed display stream and maps
3057 pages (0xbf1000 bytes) for read-only, non-executable scanout. The last
page contains 3072 bytes of alignment padding. The UFS controller uses a
separate stream, 0x60.

Read the pre-reset table status first. `CB2 scanout table ready` means
that the kernel built and checked the table in memory. If the diagnostic
prints `handoff stopped`, the APSS probe has stopped before the reset.
`MYRON SMMU: reset returned` confirms that the reset routine completed.
The following `post-reset S2CR` and `CB2.M` are register readbacks.
The later display DMA attach message reports the stream register after
attaching the display device. A UFS read requires the recovery probe's
own result.

### Keep the UFS result on the panel

The ordinary recovery starts Android init after the probe exits. On myron
the panel continued showing recovery messages past 185 seconds, including
repeated USB gadget retries and failures to find `misc` by name. Those
messages do not identify which raw partitions Linux enumerated.

The standalone profile embeds the probe at `/myron-ufs-screen-init` and
selects it as PID 1 with `rdinit=`. Use the same A-slot vendor_boot, dtbo
and recovery images as the display handoff test. Only the boot kernel
changes. After the existing 90-second SMMU pause, look for
`MYRON UFS SCREEN: read-only PID1 active`. This mode holds the result
until a hardware reboot. It does not launch Android recovery or ADB.

Starting from the handoff profile's output configuration, run the following
from the kernel source root. Set `out` to the absolute path of that output
directory. `PROBE_CC` can select a static AArch64 Linux compiler with musl
and Linux UAPI headers.

```sh
(
  set -eu
  export ARCH=arm64 LLVM=1 LOCALVERSION=
  src=$PWD
  probe=tools/testing/myron-ufs
  "${PROBE_CC:-aarch64-linux-musl-gcc}" -Os -static -s "$probe/probe.c" -o "$out/myron-ufs-screen-init"
  "${HOSTCC:-cc}" -O2 usr/gen_init_cpio.c -o "$out/gen-myron-init-cpio"
  (
    cd "$out"
    ./gen-myron-init-cpio -t 0 "$src/$probe/screen-init.list" > myron-screen-init.cpio.tmp
    mv myron-screen-init.cpio.tmp myron-screen-init.cpio
  )
  scripts/kconfig/merge_config.sh -m -O "$out" "$out/.config" arch/arm64/configs/vendor/myron-screen-ufs-init.config
  make O="$out" olddefconfig
  make -j"$(nproc)" O="$out" Image
)
```

The Canoe host acquires its lane sync clocks by name. On the two-lane myron DT the lane group is RX0, TX0 and RX1. TX1 is used only when described. The host core continues to manage the clocks in its operating-points table.

The 100 and 403 MHz operating points select fixed GPLL outputs through the
AXI, ICE and UniPro root clock generators. Canoe GCC compares readback
rates with voltage limits at the nearest kHz, as the native driver does.

The screen repeats the last result and recent stages every 12 seconds.
`stage=BLOCKS` lists disks and partitions found under the physical UFS
controller through sysfs, independently of Android's by-name links.
`misc=-` means the scan did not observe a misc label at that point.
`result=PHONE_PASS` requires the expected host, stream and translated
domain plus a verified 64 KiB read from the super partition. On a timeout,
the waiting stage and any reported deferred-probe reason locate the next
dependency to inspect. A physical `BIND` timeout also reports whether
the expected host and PHY drivers are bound. The two `RAILS` rows list
the eight distinct regulator supplies in the myron test DTs. A `yes`
means the exact regulator name was registered in sysfs, a `no` means
a complete class scan did not find it, and `?` means the scan was
incomplete. On a physical BIND timeout the screen also reports:

* `GATE` shows driver registration, the host's firmware supplier wait flag and the observed IOMMU group type. `SUPPLIER` lists up to three dormant or unbinding direct dependencies. `LINKS` counts these links and unread entries. Dependencies used only for sync_state are excluded.
* `DEFERRED_SCAN` reports whether the kernel deferred-probe list was readable and how many target devices it contained.
* `PROBE` reports whether the in-kernel trace switch is enabled and counts Canoe host probe entries in the retained kernel log and reports the last platform return code and the most recent recorded failing substep in that attempt. `return=unknown` means no matching return was retained. Read it together with `KMSG`, which reports the first readable sequence, record loss and read errors. `entries=0` alone cannot prove the driver never ran if records were lost.
* `KERR` replays up to four distinct kernel warning/error messages naming the physical UFS host or PHY. The screen profile enables `ufs_qcom.trace_canoe_probe=1` and a 4 MiB printk buffer. No driver is rebound by the probe.

On a timeout with a physical host present, the `core-clk v3` screen also
reads the current clock rates, parents and protection counts from read-only
debugfs into `CLOCK` rows. These are snapshots after probe. A `CLKERR` row
preserves a GCC voltage-limit or rail error logged during the host probe
interval. A failed UFS clock setup is identified as `step=init_clocks`.
Clock and kernel records also remain visible when the host binds but no LUN
or `super` partition appears.

Actual rail voltage and UFS link state require further checks.
Restore the display handoff boot to resume the
ordinary recovery test.

### Isolate the panel supplies after a loss of screen output

With the stand-alone UFS probe and the previously tested screen DTBO, the
RPMh proxy fix also registers L11B, L12B and L13B. The board wires them to
the primary DSI display's VDD, VDDIO and VCI. The diagnostic uses the
bootloader's running display and has no native DSI panel driver.

To test whether Linux taking over these three resources affects the
screen, build the diagnostic table with `--firmware-panel`:

```sh
python3 tools/testing/myron-ufs/build-screen-dtbo.py \
    --base ufs-payload/dtb.img --table ufs-payload/dtbo.img \
    --out dtbo-panel-control.img --firmware-panel
```

The option reserves the three RPMh regulator nodes for firmware on this
boot. The UFS PHY keeps its real L1D and L3D supplies. The board and
framebuffer layout are checked on all eight bases. Package the raw table
using the existing A-slot AVB recipe. Start with the same stand-alone
boot image and replace only the diagnostic DTBO. Restore the ordinary
screen DTBO before testing native DSI. A visible `PHONE_PASS` confirms
the physical storage read.

## Observing a boot without pstore

The recovery configuration enables the DRM log console. A registered KMS
driver or a firmware-provided display buffer is required for physical output.
The shipping myron Android DT has a splash reservation and supplies no
simple-framebuffer node in the observed recovery boot.

For the USB test, add `--return-to-bootloader` to the normal image preparation
command. In recovery, the probe requests the bootloader after it has verified
the physical UFS host, DMA domain, LUNs and a successful 64 KiB read with
valid Android super geometry. It opens the block device read-only. The PMIC
reboot-reason consumer must bind before the probe requests a reboot.

For a separate entry control, prepare a second directory with
`--bootloader-entry-control` instead. This recovery requests the same reboot
after checking the platform and kernel release, before beginning UFS checks.
On the handset only the recovery image differs between the two tests. The
flags are mutually exclusive and each is opt-in. The ordinary recovery
configuration, a manual `--probe` and QEMU do not request this reboot.

From another terminal, run
`python3 watch.py --serial SERIAL --out ufs-usb.jsonl` before leaving the
bootloader. A return after disconnection is an observation of fastboot.
Same-boot probe records are needed to confirm the storage result. Use a
different output file for the control. Save the current working slot before
testing and use that same backup to restore the phone.

## Prepare the four slot images

Use Linux or WSL, Python 3.9+, OpenSSL and LZ4. The host tools directory contains `mkbootimg/mkbootimg.py`, `mkbootimg/unpack_bootimg.py`, `mkbootimg/gki/generate_gki_certificate.py` and `avb/avbtool.py`. The tested LineageOS revisions are [android_system_tools_mkbootimg](https://github.com/LineageOS/android_system_tools_mkbootimg/tree/808ecd09666ffe0ff5800f02af693abce56eb395) and [android_external_avb](https://github.com/LineageOS/android_external_avb/tree/01ecfc9c3df4fbe3e785185742f3313252e70a18).

Run the following from the distribution directory containing the scripts and payload. In a source checkout, supply the paths to the scripts, `--tools` and `--payload` as needed. Existing local images named `boot.img`, `vendor_boot.img`, `dtbo.img` and `recovery.img` can be used directly. To get verified originals from a rooted phone or root ADB recovery, run the snapshot command before preparing the images.

```sh
python3 device.py snapshot --out originals
python3 prepare.py --images originals --out test-images --avb-key /path/to/the/rom-build-key.pem
python3 device.py check --images originals --candidate test-images
```

The snapshot reads the four partitions of the running slot and compares each transfer against a second SHA-256 read on the phone. It records the slot and boot ID. The image preparer checks the myron build fingerprints, partition sizes, boot layout, board and overlay selection IDs, vendor ramdisk table and original signer. It replaces the boot kernel and both DT inputs, removes 6.12 modules from the early ramdisks and inserts the test in the dedicated recovery ramdisk. Each image is unpacked or parsed and its AVB footer verified. Top-level vbmeta and bootloader policy require separate evidence. Preserve the original four images for the same slot. Test this as a recovery boot on an unlocked development device with a known route back to bootloader fastboot.

Both normal ADB and recovery ADB can run the snapshot. It measures each slot partition first and saves the entire device extent. The reference DTBO image is 22 MiB. A myron recovery has reported a 32 MiB DTBO partition. When the backup is longer than the candidate, the comparison reports the prefix hash result, the remaining bytes and the footer magic at both ends. Preserve the full backup and the four comparison results. If the DTBO footer is at the end of the 22 MiB image inside a larger partition, the preparer verifies the image and its zero suffix. The output retains the original footer location and full partition size. The build report records both lengths.

For a kernel-only v4 boot previously repacked with a smaller custom kernel, the signed AVB metadata can still describe the larger ROM kernel. With a verified full-slot snapshot and the matching ROM development key, `prepare.py --rebuild-kernel-only-boot` authenticates the old metadata, checks its signer against the verified recovery and reproduces the installed header and kernel byte for byte. It then replaces the kernel, regenerates the hash descriptor, and signs and verifies the resulting boot image. The report records the original footer and descriptor lengths.

## What is measured

The probe has a 70-second discovery window and a 90-second parent watchdog. Its child mounts devtmpfs, proc and sysfs in a private namespace. It resolves the UFS controller at 0x1d84000, checks the APSS MMU-500 phandle and the exact 0x60/0 stream tuple, requires a translated DMA domain and finds the SCSI LUNs and GPT partition named `super` under that same controller. It opens the block device read-only, verifies its major/minor, hashes its first 64 KiB and validates both Android logical partition geometry copies. One valid geometry is sufficient and both individual results are logged. No filesystem mount is needed for this read. The parent hands control to the original `/system/bin/init` when the probe finishes or times out. Subsequent Android recovery behavior follows the ROM.

A missing dependency is reported as `WAIT` with the last discovery stage. On timeout the probe also records available deferred-probe reasons for the UFS host, PHY, SMMU and RPMh controller. Records use tag `MYRON_UFS_V1` in kmsg and pmsg. The board allocates 2 MiB each for the ramoops console and pmsg. If ADB is unavailable in the test boot, preserve RAM through a warm reboot, restore the four originals through fastboot, boot the matching original recovery and collect immediately. Firmware or further reboots can discard the previous records.

```sh
python3 device.py collect --out myron-ufs-log.zip
```

`PHONE_READ_CONFIRMED` requires an ordered trace from a single boot UUID, the matching release, Qualcomm host/stream/domain, SCSI LUN count, 65536-byte read, a valid geometry and a kernel log from startup with no observed storage/SMMU errors. A pmsg-only trace can establish the read while leaving the fault check open. The collector identifies live and previous boots separately. The operator records whether power was removed before the test and whether the recovery UI/ADB appeared. The read does not exercise encrypted userdata, full recovery or Android boot.

## Graphical recovery on the firmware framebuffer

The myron USB2 screen-log build keeps its firmware boot console active. To
hand the P11U firmware framebuffer to minui, apply
`arch/arm64/configs/vendor/myron-recovery-ui.config` after the USB2 fragment.
Use `qcom/myron-recovery-ui.dtso` from the matching devicetrees branch to
give simpledrm a reference to the panel's digital supply. Compile that
overlay with `dtc -@` and fold it into the working USB2 table using
`build-recovery-dtbo.py` with the compiled overlay as the `--usb` input.

Before assembling either ramdisk path, run
`python3 prepare-recovery-ui.py --input recovery.lz4 --output recovery-ui.lz4`.
Use the same resulting archive for the recovery image and for the
`--recovery` input of `build-recovery-root.py`. The myron recovery build maps
`BGRX_8888` to the firmware buffer's DRM XRGB8888 format. On the phone,
verify that `/dev/dri/card0` appears, that the connector reports
`1200x2608`, and that the recovery menu is visible.

The UI fragment builds in the Qualcomm PON parent and its Gen3 key driver.
On a myron running recovery v8, `adb shell getevent -l` captured both press
and release events for all three physical keys. The PON driver reported
`KEY_POWER` from `pmic_pwrkey` and `KEY_VOLUMEDOWN` from `pmic_resin`.
`gpio-keys` reported `KEY_VOLUMEUP`.

## Boot the installed Android system

Starting from the myron graphical recovery configuration, apply the
Android fragment last. Set `recovery_out` to the existing v8 kernel
output directory and `android_out` to a separate build directory.

```sh
mkdir -p "$android_out"
scripts/kconfig/merge_config.sh -m -O "$android_out" "$recovery_out/.config" \
    arch/arm64/configs/vendor/myron-android.config
make O="$android_out" ARCH=arm64 LLVM=1 olddefconfig Image
```

The Android profile honors the bootloader's ramdisk selection. On a
normal boot the installed `init_boot` supplies `/init`. The vendor
ramdisk supplies `first_stage_ramdisk/fstab.qcom`. The myron framebuffer
mapping stays active across the SMMU reset. The 90-second diagnostic
pause is controlled independently by `arm_smmu.myron_screen_pause`.

On a slot already running the matched v8 image set, replace the kernel
in its v4 `boot.img` and reboot normally. Record `uname -r`, the slot
suffix and `sys.boot_completed` for the same boot. The expected kernel
release is `6.18.32-myron-android`. To return to the tested recovery,
restore the v8 boot image to the same slot and request a recovery boot.

For a normal boot with no working ADB transport, append
`arch/arm64/configs/vendor/myron-android-status.config` to the fragment
list above. On Canoe, `MYRON BOOT` reports the filesystems visible to
PID 1 and checks the vendor and ODM manifest paths against the roots of
init and servicemanager. A file result of 0 means the path resolved during
the kernel check. Negative numbers are lookup errors. A selected SKU
result of -61 means the bootconfig value was unavailable. Userspace still
parses the XML and applies its own access checks.

`SVC` gives the successful exec count and live PID of the latest instance
for each named service. A zero PID after an exec means that instance
exited. Service registration with Binder is a separate event. `ERROR`
repeats the first matching linker, init or modern VINTF error retained
from the kernel log in each group. Sampling starts after eight seconds
and repeats at twelve-second intervals for 24 samples.

The Evolution X myron build selects `DEVICE_MANIFEST_SKUS := canoe`. It
installs the base vendor manifest at `/vendor/etc/vintf/manifest_canoe.xml`.
When building vendor_boot for this device, add
`androidboot.product.vendor.sku=canoe` to `BOARD_BOOTCONFIG`. The bootloader
supplies a separate ODM SKU, `androidboot.product.hardware.sku=myron`.

For an existing matched image, the following command adds the same vendor
SKU, checks the AVB descriptor and verifies the repacked DTBs, fragments
and bootconfig. Set the paths to the kernel checkout, AOSP mkbootimg and
avbtool. A signed input with a missing selector needs its original key
via `--avb-key`.

```sh
make -C "$kernel/tools/bootconfig"
python3 prepare-android-vendor-boot.py --input original/vendor_boot.img \
    --output out/vendor_boot.img --mkbootimg-dir "$mkbootimg_dir" \
    --avbtool "$avbtool" --bootconfig-tool "$kernel/tools/bootconfig/bootconfig"
```

## Reproduce the virtual UFS regression

Run these tests on Linux with a QEMU build that includes the PCI UFS controller and SMMUv3. The tested version is 10.0.13.

```sh
python3 test_evidence.py
python3 qemu_test.py --candidate test-images --out virtual-logs
```

QEMU boots the kernel and both compressed ramdisks extracted from the final images. Four cases exercise two valid geometry copies, recovery through the backup copy, two invalid copies and an identity IOMMU domain. The fixture checks the expected 64 KiB digest and whole-disk immutability. Hardware-specific clocks, regulators, Qualcomm link training, the MMU-500 and the bootloader require a phone.
