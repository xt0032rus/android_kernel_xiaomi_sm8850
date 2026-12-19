# Redmi K90 Pro Max (myron) · Android common kernel 6.18

This branch targets the SM8850/Canoe phone running Evolution X. The source root uses Android common tag `android17-6.18-2026-09_r17` (Linux 6.18.32, `b1e96f99cc54fce82ed2e4f3ddc909e5e25fa5a3`). The board data and calibration tables come from the myron 6.12.118 kernel at `fdd7d9b99d979fc26e762525ab99f8992f0dd4dd`.

| Companion source | Revision tested with this port |
| --- | --- |
| [Kernel modules](https://github.com/yuwenhua653/android_kernel_xiaomi_sm8850-modules/tree/myron-6.18) | `ce2318ff8afd45a42c28686986062e192375febf` |
| [Device trees](https://github.com/yuwenhua653/android_kernel_xiaomi_sm8850-devicetrees/tree/myron-6.18) | `8ad311d2337589284797baf22e0a763cad0e9516` |

## Check out the three repositories

The Android kernel makefiles use these sibling directory names. Run the build commands below from `sm8850`.

```bash
git clone --depth=1 --branch myron-6.18 https://github.com/yuwenhua653/android_kernel_xiaomi_sm8850.git sm8850
git clone --depth=1 --branch myron-6.18 https://github.com/yuwenhua653/android_kernel_xiaomi_sm8850-modules.git sm8850-modules
git clone --depth=1 --branch myron-6.18 https://github.com/yuwenhua653/android_kernel_xiaomi_sm8850-devicetrees.git sm8850-devicetrees
cd sm8850
```

## Build the storage drivers

Use the Android Clang `r584948c` `bin/` directory on `PATH`. The tested compiler identifies itself as Android Clang 22.0.1. Run the following from the kernel root on Linux with normal arm64 kernel host build dependencies installed. Use an absolute output directory outside the source tree.

```bash
export ARCH=arm64 LLVM=1
out="$PWD/../out-myron-gki"
mkdir -p "$out"
make O="$out" gki_defconfig
scripts/kconfig/merge_config.sh -m -O "$out" "$out/.config" arch/arm64/configs/vendor/myron-early.config
make O="$out" olddefconfig
make -j"$(nproc)" O="$out" drivers/soc/qcom/cmd-db.o drivers/soc/qcom/rpmh-rsc.o \
    drivers/soc/qcom/rpmh.o drivers/clk/qcom/clk-rpmh.o drivers/regulator/rpmh-regulator.o \
    drivers/clk/qcom/gcc-canoe.o drivers/clk/qcom/tcsrcc-canoe.o \
    drivers/pinctrl/qcom/pinctrl-canoe.o drivers/phy/qualcomm/phy-qcom-ufs.o \
    drivers/phy/qualcomm/phy-qcom-ufs-qmp-v4-canoe.o drivers/ufs/host/ufs-qcom.o \
    drivers/soc/qcom/ice.o drivers/interconnect/qcom/canoe.o \
    drivers/interconnect/qcom/bcm-voter.o drivers/interconnect/qcom/icc-rpmh.o \
    drivers/iommu/arm/arm-smmu/arm-smmu.o drivers/iommu/arm/arm-smmu/arm-smmu-qcom.o
make -j"$(nproc)" O="$out" dtbs
```

For a complete arm64 link and module symbol check under a reduced configuration, use a separate directory. Set `modules` to the absolute path to the companion modules checkout.

```bash
export ARCH=arm64 LLVM=1
out="$PWD/../out-myron-smoke"
modules="$PWD/../sm8850-modules"
mkdir -p "$out"
cat arch/arm64/configs/vendor/myron-{smoke,early}.config > "$out/bringup.config"
make O="$out" KCONFIG_ALLCONFIG="$out/bringup.config" allnoconfig
make -j"$(nproc)" O="$out" Image modules
make O="$out" M="$modules/qcom/opensource/data-kernel/drivers/smem-mailbox" modules
```

## UFS power and clock bring-up

The APSS controller uses DRV2 at `0x18920000` and SPI 5. Its RSC provides three active, two sleep and two wake TCSs. Slot 7 is reserved for the separate firmware DCVS fast path. RPMh clock and regulator resource devices are direct children of the APSS controller. The driver resolves resource addresses and ARC levels from the AOP command database at boot.

| Consumer | Board wiring |
| --- | --- |
| UFS host at `0x1d84000` | GCC domain 3 at `0x77004` on CX. Device VCC uses L17B and VCCQ uses L4D. The host votes for S7F and L1G while active, and holds an additional L4D vote during shutdown. |
| QMP v4 PHY at `0x1d80000` | GCC domain 2 at `0x9e000` on MX. The analog rails for PHY, PLL, QREF and REFGEN use L4G, L1D, L3D and L3I. The PHY retains its board minimum of 912000 µV on L4G. |
| Reference clocks | The 76.8 MHz board oscillator feeds the XO pad at 38.4 MHz. A second divider supplies the 19.2 MHz `bi_tcxo` input to GCC and the PHY. The host’s independent `ref_clk` uses RPMh resource `C8A_E0` divided by two. |
| AXI, UniPro and ICE | Each clock has a 100 MHz and a 403 MHz operating point. GCC aggregates votes on `cx.lvl` and `mx.lvl` when a clock is prepared or changes rate. The embedded ICE driver resolves its dedicated `core_clk_ice` gate. |
| Reset and lanes | GCC supplies host reset 25. The host exports reset 0 to the PHY, which parks the three lane muxes on XO for Hibern8 or link-off and restores their symbol clocks on wake or successful calibration. The host keeps one PHY init reference across controller resets and holds PHY power while the link is active. |

### Host verification

Android Clang 22.0.1 compiled the storage driver objects with `gki_defconfig` and the board fragment. The reduced arm64 build linked `Image` and passed modpost for nine in-tree modules plus the companion `smem-mailbox` module, with inline crypto enabled. The UFS host module resolves its dependencies on `phy-qcom-ufs` and `qcom_ice`. Host-side regulator fault injection exercised handoff, overlapping clock votes, rate-change abort, link suspend/resume, shutdown proxy voting and rollback after partial failures. A separate 1,024-cycle test exercised the production host clock-gating and PHY reset paths with simulated hardware, including failures during lane switching, power-on and calibration. The final PHY init and power reference counts both returned to zero.

Native Kbuild compiled eight base device trees and 24 overlays. Evolution X’s existing `kernel/source_dt.py` with `dt-profile.json` at device revision `83bb1e170ff8755205bb436ca21ca4967002fc41` assembled `dtb.img` and `dtbo.img`. All eight final variants were checked for nine host clocks, nine PHY clocks, both power domains, five host supply handles, four PHY supplies, both operating points and the reset providers. All 51 GCC voltage tables and 22 RPMh clock IDs were compared with the 6.12 Canoe source.

## UFS interconnects and DMA

The board fragment builds the Canoe APSS interconnect driver and the Qualcomm ARM SMMU into the kernel. The interconnect driver uses the Linux v7.0 Kaanapali HLOS topology with the global endpoint numbers from the Canoe board bindings. All 127 HLOS nodes and 140 directed links were compared against the 6.12 Canoe tables. The first BCM voter in each of the 13 fabrics is the APSS voter.

| UFS path | Board endpoints | APSS BCMs | Vote states |
| --- | --- | --- | --- |
| `ufs-ddr` | `aggre_noc:58` to `mc_virt:512` | SN2, SN0, SH1, SH0, ACV, MC0 | Active, wake and sleep |
| `cpu-ufs` | `gem_noc:2` to `cnoc_cfg:545` | SH1, CN0 | Active and wake |

The HBA keeps its startup bandwidth until the first negotiated gear and lane count. Both paths must exist. A failed CPU-path vote restores the preceding DDR request. The command DB and QoS clocks are checked before the fabric is published.

The HBA's two-cell IOMMU specifier selects stream `0x60` with mask zero on the APSS MMU-500 at `0x15000000`. The ANOC1 QTB limits the master's IOVAs to 36 bits. The board requests 39-bit stage-1 tables with 4 KiB pages, reserves the first IOVA page and routes MSI to the GIC ITS. The HBA checks for a translated DMA domain before it can submit descriptors.

The eight Evolution X merged DTBs agree on both complete routes, the HLOS voter, all 113 SMMU interrupts and the UFS stream's sole owner. Register-model tests exercised stream attachment and removal with legacy and extended stream IDs. Bandwidth tests exercised active, wake and sleep aggregation, command DB retry, failed votes and rollback. An arm64 QEMU boot ran the ACK LPAE KUnit suite and the added `arm_lpae_36bit_master` regression. The regression maps the last page below 64 GiB to a distinct physical page above 64 GiB in a 39-bit stage-1 table, checks that its low 32-bit alias stays unmapped and verifies the unmap.

### First phone milestone

Cold-boot recovery with the matching kernel, DT images and early modules. Verify that `1d84000.ufshc` belongs to a translated IOMMU group, that link startup enumerates the SCSI LUNs without an SMMU fault, and that recovery can read `super`. Device enumeration, cold-boot storage I/O, wrapped-key operation and suspend/resume still need phone evidence.

The [recovery UFS test](tools/testing/myron-ufs/README.md) builds a GKI-derived `6.18.32-myron-ufsrec` Image with the storage dependencies built in. It prepares four matching recovery-test partitions and records a read-only 64 KiB read of the GPT `super` partition, logical partition geometry and the translated DMA domain. The prepared kernel and early ramdisks were exercised on QEMU PCI UFS behind an SMMUv3 with valid geometry, a valid backup only, two corrupt copies and an identity domain. The Qualcomm hardware milestone remains open until a cold-boot phone trace is collected.
