// SPDX-License-Identifier: GPL-2.0-only
/*
 * IOMMU API for ARM architected SMMU implementations.
 *
 * Copyright (C) 2013 ARM Limited
 *
 * Author: Will Deacon <will.deacon@arm.com>
 *
 * This driver currently supports:
 *	- SMMUv1 and v2 implementations
 *	- Stream-matching and stream-indexing
 *	- v7/v8 long-descriptor format
 *	- Non-secure access to the SMMU
 *	- Context fault reporting
 *	- Extended Stream ID (16 bit)
 */

#define pr_fmt(fmt) "arm-smmu: " fmt

#include <linux/acpi.h>
#include <linux/acpi_iort.h>
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/err.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/qcom-iommu-util.h>
#include <linux/qcom-io-pgtable.h>
#include <linux/of_address.h>
#include <linux/pci.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/ratelimit.h>
#include <linux/slab.h>
#include <linux/string_choices.h>

#include <linux/fsl/mc.h>

#include "arm-smmu.h"
#include "../../dma-iommu.h"

/*
 * Apparently, some Qualcomm arm64 platforms which appear to expose their SMMU
 * global register space are still, in fact, using a hypervisor to mediate it
 * by trapping and emulating register accesses. Sadly, some deployed versions
 * of said trapping code have bugs wherein they go horribly wrong for stores
 * using r31 (i.e. XZR/WZR) as the source register.
 */
#define QCOM_DUMMY_VAL -1

#define MSI_IOVA_BASE			0x8000000
#define MSI_IOVA_LENGTH			0x100000

#ifdef CONFIG_OF_SIMPLEFB_EARLYCON
#define MYRON_SPLASH_BASE	0xfc800000UL
#define MYRON_SPLASH_BYTES	0xbf0400UL
#define MYRON_SPLASH_POOL	0x02b00000UL
#define MYRON_SPLASH_LEN	ALIGN(MYRON_SPLASH_BYTES, SZ_4K)
#define MYRON_DISPLAY_CB	2
#define MYRON_DISPLAY_SLOT	2

struct myron_splash_domain {
	struct arm_smmu_domain domain;
	struct device_node *master;
};

static bool myron_splash_map;
module_param(myron_splash_map, bool, 0400);
MODULE_PARM_DESC(myron_splash_map, "Map the myron diagnostic scanout read-only across SMMU reset");

/* The boot table and a new display DMA domain both start out empty. */
static int myron_map_scanout(struct io_pgtable_ops *ops)
{
	unsigned long addr = MYRON_SPLASH_BASE;
	const unsigned long end = addr + MYRON_SPLASH_LEN;

	while (addr < end) {
		size_t mapped = 0;
		int ret;

		ret = ops->map_pages(ops, addr, addr, SZ_4K, (end - addr) / SZ_4K,
				     IOMMU_READ | IOMMU_NOEXEC, GFP_KERNEL, &mapped);
		if (ret)
			return ret;
		if (!mapped || mapped > end - addr || !IS_ALIGNED(mapped, SZ_4K))
			return -EIO;
		addr += mapped;
	}
	/* Check our own tables, including both guard pages, without issuing ATS. */
	for (addr = MYRON_SPLASH_BASE; addr < end; addr += SZ_4K)
		if (ops->iova_to_phys(ops, addr) != addr)
			return -EIO;
	if (ops->iova_to_phys(ops, MYRON_SPLASH_BASE - SZ_4K) ||
	    ops->iova_to_phys(ops, end))
		return -EIO;
	return 0;
}
#endif

static int force_stage;
module_param(force_stage, int, S_IRUGO);
MODULE_PARM_DESC(force_stage,
	"Force SMMU mappings to be installed at a particular stage of translation. A value of '1' or '2' forces the corresponding stage. All other values are ignored (i.e. no stage is forced). Note that selecting a specific stage will disable support for nested translation.");
static bool disable_bypass =
	IS_ENABLED(CONFIG_ARM_SMMU_DISABLE_BYPASS_BY_DEFAULT);
module_param(disable_bypass, bool, S_IRUGO);
MODULE_PARM_DESC(disable_bypass,
	"Disable bypass streams such that incoming transactions from devices that are not attached to an iommu domain will report an abort back to the device and will not be allowed to pass through the SMMU.");

#define s2cr_init_val (struct arm_smmu_s2cr){				\
	.type = disable_bypass ? S2CR_TYPE_FAULT : S2CR_TYPE_BYPASS,	\
}

static bool using_legacy_binding, using_generic_binding;

static inline int arm_smmu_rpm_get(struct arm_smmu_device *smmu)
{
	if (pm_runtime_enabled(smmu->dev))
		return pm_runtime_resume_and_get(smmu->dev);

	return 0;
}

static inline void arm_smmu_rpm_put(struct arm_smmu_device *smmu)
{
	if (pm_runtime_enabled(smmu->dev)) {
		pm_runtime_mark_last_busy(smmu->dev);
		__pm_runtime_put_autosuspend(smmu->dev);

	}
}

static void arm_smmu_rpm_use_autosuspend(struct arm_smmu_device *smmu)
{
	/*
	 * Setup an autosuspend delay to avoid bouncing runpm state.
	 * Otherwise, if a driver for a suspended consumer device
	 * unmaps buffers, it will runpm resume/suspend for each one.
	 *
	 * For example, when used by a GPU device, when an application
	 * or game exits, it can trigger unmapping 100s or 1000s of
	 * buffers.  With a runpm cycle for each buffer, that adds up
	 * to 5-10sec worth of reprogramming the context bank, while
	 * the system appears to be locked up to the user.
	 */
	pm_runtime_set_autosuspend_delay(smmu->dev, 20);
	pm_runtime_use_autosuspend(smmu->dev);
}

static struct arm_smmu_domain *to_smmu_domain(struct iommu_domain *dom)
{
	return container_of(dom, struct arm_smmu_domain, domain);
}

static struct platform_driver arm_smmu_driver;
static const struct iommu_ops arm_smmu_ops;

#ifdef CONFIG_ARM_SMMU_LEGACY_DT_BINDINGS
static struct device_node *dev_get_dev_node(struct device *dev)
{
	if (dev_is_pci(dev)) {
		struct pci_bus *bus = to_pci_dev(dev)->bus;

		while (!pci_is_root_bus(bus))
			bus = bus->parent;
		return of_node_get(bus->bridge->parent->of_node);
	}

	return of_node_get(dev->of_node);
}

static int __arm_smmu_get_pci_sid(struct pci_dev *pdev, u16 alias, void *data)
{
	*((__be32 *)data) = cpu_to_be32(alias);
	return 0; /* Continue walking */
}

static int __find_legacy_master_phandle(struct device *dev, void *data)
{
	struct of_phandle_iterator *it = *(void **)data;
	struct device_node *np = it->node;
	int err;

	of_for_each_phandle(it, err, dev->of_node, "mmu-masters",
			    "#stream-id-cells", -1)
		if (it->node == np) {
			*(void **)data = dev;
			return 1;
		}
	it->node = np;
	return err == -ENOENT ? 0 : err;
}

static int arm_smmu_register_legacy_master(struct device *dev,
					   struct arm_smmu_device **smmu)
{
	struct device *smmu_dev;
	struct device_node *np;
	struct of_phandle_iterator it;
	void *data = &it;
	u32 *sids;
	__be32 pci_sid;
	int err;

	np = dev_get_dev_node(dev);
	if (!np || !of_property_present(np, "#stream-id-cells")) {
		of_node_put(np);
		return -ENODEV;
	}

	it.node = np;
	err = driver_for_each_device(&arm_smmu_driver.driver, NULL, &data,
				     __find_legacy_master_phandle);
	smmu_dev = data;
	of_node_put(np);
	if (err == 0)
		return -ENODEV;
	if (err < 0)
		return err;

	if (dev_is_pci(dev)) {
		/* "mmu-masters" assumes Stream ID == Requester ID */
		pci_for_each_dma_alias(to_pci_dev(dev), __arm_smmu_get_pci_sid,
				       &pci_sid);
		it.cur = &pci_sid;
		it.cur_count = 1;
	}

	err = iommu_fwspec_init(dev, NULL);
	if (err)
		return err;

	sids = kcalloc(it.cur_count, sizeof(*sids), GFP_KERNEL);
	if (!sids)
		return -ENOMEM;

	*smmu = dev_get_drvdata(smmu_dev);
	of_phandle_iterator_args(&it, sids, it.cur_count);
	err = iommu_fwspec_add_ids(dev, sids, it.cur_count);
	kfree(sids);
	return err;
}
#else
static int arm_smmu_register_legacy_master(struct device *dev,
					   struct arm_smmu_device **smmu)
{
	return -ENODEV;
}
#endif /* CONFIG_ARM_SMMU_LEGACY_DT_BINDINGS */

static void __arm_smmu_free_bitmap(unsigned long *map, int idx)
{
	clear_bit(idx, map);
}

/* Wait for any pending TLB invalidations to complete */
static void __arm_smmu_tlb_sync(struct arm_smmu_device *smmu, int page,
				int sync, int status)
{
	unsigned int spin_cnt, delay;
	u32 reg;

	if (smmu->impl && unlikely(smmu->impl->tlb_sync))
		return smmu->impl->tlb_sync(smmu, page, sync, status);

	arm_smmu_writel(smmu, page, sync, QCOM_DUMMY_VAL);
	for (delay = 1; delay < TLB_LOOP_TIMEOUT; delay *= 2) {
		for (spin_cnt = TLB_SPIN_COUNT; spin_cnt > 0; spin_cnt--) {
			reg = arm_smmu_readl(smmu, page, status);
			if (!(reg & ARM_SMMU_sTLBGSTATUS_GSACTIVE))
				return;
			cpu_relax();
		}
		udelay(delay);
	}
	dev_err_ratelimited(smmu->dev,
			    "TLB sync timed out -- SMMU may be deadlocked\n");
}

static void arm_smmu_tlb_sync_global(struct arm_smmu_device *smmu)
{
	unsigned long flags;

	spin_lock_irqsave(&smmu->global_sync_lock, flags);
	__arm_smmu_tlb_sync(smmu, ARM_SMMU_GR0, ARM_SMMU_GR0_sTLBGSYNC,
			    ARM_SMMU_GR0_sTLBGSTATUS);
	spin_unlock_irqrestore(&smmu->global_sync_lock, flags);
}

static void arm_smmu_tlb_sync_context(struct arm_smmu_domain *smmu_domain)
{
	struct arm_smmu_device *smmu = smmu_domain->smmu;
	unsigned long flags;

	spin_lock_irqsave(&smmu_domain->cb_lock, flags);
	__arm_smmu_tlb_sync(smmu, ARM_SMMU_CB(smmu, smmu_domain->cfg.cbndx),
			    ARM_SMMU_CB_TLBSYNC, ARM_SMMU_CB_TLBSTATUS);
	spin_unlock_irqrestore(&smmu_domain->cb_lock, flags);
}

static void arm_smmu_tlb_inv_context_s1(void *cookie)
{
	struct arm_smmu_domain *smmu_domain = cookie;
	/*
	 * The TLBI write may be relaxed, so ensure that PTEs cleared by the
	 * current CPU are visible beforehand.
	 */
	wmb();
	arm_smmu_cb_write(smmu_domain->smmu, smmu_domain->cfg.cbndx,
			  ARM_SMMU_CB_S1_TLBIASID, smmu_domain->cfg.asid);
	arm_smmu_tlb_sync_context(smmu_domain);
}

static void arm_smmu_tlb_inv_context_s2(void *cookie)
{
	struct arm_smmu_domain *smmu_domain = cookie;
	struct arm_smmu_device *smmu = smmu_domain->smmu;

	/* See above */
	wmb();
	arm_smmu_gr0_write(smmu, ARM_SMMU_GR0_TLBIVMID, smmu_domain->cfg.vmid);
	arm_smmu_tlb_sync_global(smmu);
}

static void arm_smmu_tlb_inv_range_s1(unsigned long iova, size_t size,
				      size_t granule, void *cookie, int reg)
{
	struct arm_smmu_domain *smmu_domain = cookie;
	struct arm_smmu_device *smmu = smmu_domain->smmu;
	struct arm_smmu_cfg *cfg = &smmu_domain->cfg;
	int idx = cfg->cbndx;

	if (smmu->features & ARM_SMMU_FEAT_COHERENT_WALK)
		wmb();

	if (cfg->fmt != ARM_SMMU_CTX_FMT_AARCH64) {
		iova = (iova >> 12) << 12;
		iova |= cfg->asid;
		do {
			arm_smmu_cb_write(smmu, idx, reg, iova);
			iova += granule;
		} while (size -= granule);
	} else {
		iova >>= 12;
		iova |= (u64)cfg->asid << 48;
		do {
			arm_smmu_cb_writeq(smmu, idx, reg, iova);
			iova += granule >> 12;
		} while (size -= granule);
	}
}

static void arm_smmu_tlb_inv_range_s2(unsigned long iova, size_t size,
				      size_t granule, void *cookie, int reg)
{
	struct arm_smmu_domain *smmu_domain = cookie;
	struct arm_smmu_device *smmu = smmu_domain->smmu;
	int idx = smmu_domain->cfg.cbndx;

	if (smmu->features & ARM_SMMU_FEAT_COHERENT_WALK)
		wmb();

	iova >>= 12;
	do {
		if (smmu_domain->cfg.fmt == ARM_SMMU_CTX_FMT_AARCH64)
			arm_smmu_cb_writeq(smmu, idx, reg, iova);
		else
			arm_smmu_cb_write(smmu, idx, reg, iova);
		iova += granule >> 12;
	} while (size -= granule);
}

static void arm_smmu_tlb_inv_walk_s1(unsigned long iova, size_t size,
				     size_t granule, void *cookie)
{
	struct arm_smmu_domain *smmu_domain = cookie;
	struct arm_smmu_cfg *cfg = &smmu_domain->cfg;

	if (cfg->flush_walk_prefer_tlbiasid) {
		arm_smmu_tlb_inv_context_s1(cookie);
	} else {
		arm_smmu_tlb_inv_range_s1(iova, size, granule, cookie,
					  ARM_SMMU_CB_S1_TLBIVA);
		arm_smmu_tlb_sync_context(cookie);
	}
}

static void arm_smmu_tlb_add_page_s1(struct iommu_iotlb_gather *gather,
				     unsigned long iova, size_t granule,
				     void *cookie)
{
	arm_smmu_tlb_inv_range_s1(iova, granule, granule, cookie,
				  ARM_SMMU_CB_S1_TLBIVAL);
}

static void arm_smmu_tlb_inv_walk_s2(unsigned long iova, size_t size,
				     size_t granule, void *cookie)
{
	arm_smmu_tlb_inv_range_s2(iova, size, granule, cookie,
				  ARM_SMMU_CB_S2_TLBIIPAS2);
	arm_smmu_tlb_sync_context(cookie);
}

static void arm_smmu_tlb_add_page_s2(struct iommu_iotlb_gather *gather,
				     unsigned long iova, size_t granule,
				     void *cookie)
{
	arm_smmu_tlb_inv_range_s2(iova, granule, granule, cookie,
				  ARM_SMMU_CB_S2_TLBIIPAS2L);
}

static void arm_smmu_tlb_inv_walk_s2_v1(unsigned long iova, size_t size,
					size_t granule, void *cookie)
{
	arm_smmu_tlb_inv_context_s2(cookie);
}
/*
 * On MMU-401 at least, the cost of firing off multiple TLBIVMIDs appears
 * almost negligible, but the benefit of getting the first one in as far ahead
 * of the sync as possible is significant, hence we don't just make this a
 * no-op and call arm_smmu_tlb_inv_context_s2() from .iotlb_sync as you might
 * think.
 */
static void arm_smmu_tlb_add_page_s2_v1(struct iommu_iotlb_gather *gather,
					unsigned long iova, size_t granule,
					void *cookie)
{
	struct arm_smmu_domain *smmu_domain = cookie;
	struct arm_smmu_device *smmu = smmu_domain->smmu;

	if (smmu->features & ARM_SMMU_FEAT_COHERENT_WALK)
		wmb();

	arm_smmu_gr0_write(smmu, ARM_SMMU_GR0_TLBIVMID, smmu_domain->cfg.vmid);
}

static const struct iommu_flush_ops arm_smmu_s1_tlb_ops = {
	.tlb_flush_all	= arm_smmu_tlb_inv_context_s1,
	.tlb_flush_walk	= arm_smmu_tlb_inv_walk_s1,
	.tlb_add_page	= arm_smmu_tlb_add_page_s1,
};

static const struct iommu_flush_ops arm_smmu_s2_tlb_ops_v2 = {
	.tlb_flush_all	= arm_smmu_tlb_inv_context_s2,
	.tlb_flush_walk	= arm_smmu_tlb_inv_walk_s2,
	.tlb_add_page	= arm_smmu_tlb_add_page_s2,
};

static const struct iommu_flush_ops arm_smmu_s2_tlb_ops_v1 = {
	.tlb_flush_all	= arm_smmu_tlb_inv_context_s2,
	.tlb_flush_walk	= arm_smmu_tlb_inv_walk_s2_v1,
	.tlb_add_page	= arm_smmu_tlb_add_page_s2_v1,
};


void arm_smmu_read_context_fault_info(struct arm_smmu_device *smmu, int idx,
				      struct arm_smmu_context_fault_info *cfi)
{
	cfi->iova = arm_smmu_cb_readq(smmu, idx, ARM_SMMU_CB_FAR);
	cfi->fsr = arm_smmu_cb_read(smmu, idx, ARM_SMMU_CB_FSR);
	cfi->fsynr = arm_smmu_cb_read(smmu, idx, ARM_SMMU_CB_FSYNR0);
	cfi->cbfrsynra = arm_smmu_gr1_read(smmu, ARM_SMMU_GR1_CBFRSYNRA(idx));
}

void arm_smmu_print_context_fault_info(struct arm_smmu_device *smmu, int idx,
				       const struct arm_smmu_context_fault_info *cfi)
{
	dev_err(smmu->dev,
		"Unhandled context fault: fsr=0x%x, iova=0x%08lx, fsynr=0x%x, cbfrsynra=0x%x, cb=%d\n",
		cfi->fsr, cfi->iova, cfi->fsynr, cfi->cbfrsynra, idx);

	dev_err(smmu->dev, "FSR    = %08x [%s%sFormat=%u%s%s%s%s%s%s%s%s], SID=0x%x\n",
		cfi->fsr,
		(cfi->fsr & ARM_SMMU_CB_FSR_MULTI)  ? "MULTI " : "",
		(cfi->fsr & ARM_SMMU_CB_FSR_SS)     ? "SS " : "",
		(u32)FIELD_GET(ARM_SMMU_CB_FSR_FORMAT, cfi->fsr),
		(cfi->fsr & ARM_SMMU_CB_FSR_UUT)    ? " UUT" : "",
		(cfi->fsr & ARM_SMMU_CB_FSR_ASF)    ? " ASF" : "",
		(cfi->fsr & ARM_SMMU_CB_FSR_TLBLKF) ? " TLBLKF" : "",
		(cfi->fsr & ARM_SMMU_CB_FSR_TLBMCF) ? " TLBMCF" : "",
		(cfi->fsr & ARM_SMMU_CB_FSR_EF)     ? " EF" : "",
		(cfi->fsr & ARM_SMMU_CB_FSR_PF)     ? " PF" : "",
		(cfi->fsr & ARM_SMMU_CB_FSR_AFF)    ? " AFF" : "",
		(cfi->fsr & ARM_SMMU_CB_FSR_TF)     ? " TF" : "",
		cfi->cbfrsynra);

	dev_err(smmu->dev, "FSYNR0 = %08x [S1CBNDX=%u%s%s%s%s%s%s PLVL=%u]\n",
		cfi->fsynr,
		(u32)FIELD_GET(ARM_SMMU_CB_FSYNR0_S1CBNDX, cfi->fsynr),
		(cfi->fsynr & ARM_SMMU_CB_FSYNR0_AFR) ? " AFR" : "",
		(cfi->fsynr & ARM_SMMU_CB_FSYNR0_PTWF) ? " PTWF" : "",
		(cfi->fsynr & ARM_SMMU_CB_FSYNR0_NSATTR) ? " NSATTR" : "",
		(cfi->fsynr & ARM_SMMU_CB_FSYNR0_IND) ? " IND" : "",
		(cfi->fsynr & ARM_SMMU_CB_FSYNR0_PNU) ? " PNU" : "",
		(cfi->fsynr & ARM_SMMU_CB_FSYNR0_WNR) ? " WNR" : "",
		(u32)FIELD_GET(ARM_SMMU_CB_FSYNR0_PLVL, cfi->fsynr));
}

static irqreturn_t arm_smmu_context_fault(int irq, void *dev)
{
	struct arm_smmu_context_fault_info cfi;
	struct arm_smmu_domain *smmu_domain = dev;
	struct arm_smmu_device *smmu = smmu_domain->smmu;
	static DEFINE_RATELIMIT_STATE(rs, DEFAULT_RATELIMIT_INTERVAL,
				      DEFAULT_RATELIMIT_BURST);
	int idx = smmu_domain->cfg.cbndx;
	int ret;

	arm_smmu_read_context_fault_info(smmu, idx, &cfi);

	if (!(cfi.fsr & ARM_SMMU_CB_FSR_FAULT))
		return IRQ_NONE;

	/* Some clients must wake their device before the fault is acknowledged. */
	if (smp_load_acquire(&smmu_domain->fault_handler_irq))
		smmu_domain->fault_handler_irq(&smmu_domain->domain,
					      smmu_domain->fault_handler_irq_token);

	ret = report_iommu_fault(&smmu_domain->domain, NULL, cfi.iova,
		cfi.fsynr & ARM_SMMU_CB_FSYNR0_WNR ? IOMMU_FAULT_WRITE : IOMMU_FAULT_READ);

	if (ret == -ENOSYS && __ratelimit(&rs))
		arm_smmu_print_context_fault_info(smmu, idx, &cfi);

	arm_smmu_cb_write(smmu, idx, ARM_SMMU_CB_FSR, cfi.fsr);

	if (cfi.fsr & ARM_SMMU_CB_FSR_SS) {
		arm_smmu_cb_write(smmu, idx, ARM_SMMU_CB_RESUME,
				  ret == -EAGAIN ? 0 : ARM_SMMU_RESUME_TERMINATE);
	}

	return IRQ_HANDLED;
}

static irqreturn_t arm_smmu_global_fault(int irq, void *dev)
{
	u32 gfsr, gfsynr0, gfsynr1, gfsynr2;
	struct arm_smmu_device *smmu = dev;
	static DEFINE_RATELIMIT_STATE(rs, DEFAULT_RATELIMIT_INTERVAL,
				      DEFAULT_RATELIMIT_BURST);

	gfsr = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_sGFSR);
	gfsynr0 = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_sGFSYNR0);
	gfsynr1 = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_sGFSYNR1);
	gfsynr2 = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_sGFSYNR2);

	if (!gfsr)
		return IRQ_NONE;

	if (__ratelimit(&rs)) {
		if (IS_ENABLED(CONFIG_ARM_SMMU_DISABLE_BYPASS_BY_DEFAULT) &&
		    (gfsr & ARM_SMMU_sGFSR_USF))
			dev_err(smmu->dev,
				"Blocked unknown Stream ID 0x%hx; boot with \"arm-smmu.disable_bypass=0\" to allow, but this may have security implications\n",
				(u16)gfsynr1);
		else
			dev_err(smmu->dev,
				"Unexpected global fault, this could be serious\n");
		dev_err(smmu->dev,
			"\tGFSR 0x%08x, GFSYNR0 0x%08x, GFSYNR1 0x%08x, GFSYNR2 0x%08x\n",
			gfsr, gfsynr0, gfsynr1, gfsynr2);
	}

	arm_smmu_gr0_write(smmu, ARM_SMMU_GR0_sGFSR, gfsr);
	return IRQ_HANDLED;
}

static void arm_smmu_init_context_bank(struct arm_smmu_domain *smmu_domain,
				       struct io_pgtable_cfg *pgtbl_cfg)
{
	struct arm_smmu_cfg *cfg = &smmu_domain->cfg;
	struct arm_smmu_cb *cb = &smmu_domain->smmu->cbs[cfg->cbndx];
	bool stage1 = cfg->cbar != CBAR_TYPE_S2_TRANS;

	cb->cfg = cfg;

	/* TCR */
	if (stage1) {
		if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH32_S) {
			cb->tcr[0] = pgtbl_cfg->arm_v7s_cfg.tcr;
		} else {
			cb->tcr[0] = arm_smmu_lpae_tcr(pgtbl_cfg);
			cb->tcr[1] = arm_smmu_lpae_tcr2(pgtbl_cfg);
			if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH64)
				cb->tcr[1] |= ARM_SMMU_TCR2_AS;
			else
				cb->tcr[0] |= ARM_SMMU_TCR_EAE;
		}
	} else {
		cb->tcr[0] = arm_smmu_lpae_vtcr(pgtbl_cfg);
	}

	/* TTBRs */
	if (stage1) {
		if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH32_S) {
			cb->ttbr[0] = pgtbl_cfg->arm_v7s_cfg.ttbr;
			cb->ttbr[1] = 0;
		} else {
			cb->ttbr[0] = FIELD_PREP(ARM_SMMU_TTBRn_ASID,
						 cfg->asid);
			cb->ttbr[1] = FIELD_PREP(ARM_SMMU_TTBRn_ASID,
						 cfg->asid);

			if (pgtbl_cfg->quirks & IO_PGTABLE_QUIRK_ARM_TTBR1)
				cb->ttbr[1] |= pgtbl_cfg->arm_lpae_s1_cfg.ttbr;
			else
				cb->ttbr[0] |= pgtbl_cfg->arm_lpae_s1_cfg.ttbr;
		}
	} else {
		cb->ttbr[0] = pgtbl_cfg->arm_lpae_s2_cfg.vttbr;
	}

	/* MAIRs (stage-1 only) */
	if (stage1) {
		if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH32_S) {
			cb->mair[0] = pgtbl_cfg->arm_v7s_cfg.prrr;
			cb->mair[1] = pgtbl_cfg->arm_v7s_cfg.nmrr;
		} else {
			cb->mair[0] = pgtbl_cfg->arm_lpae_s1_cfg.mair;
			cb->mair[1] = pgtbl_cfg->arm_lpae_s1_cfg.mair >> 32;
		}
	}
}

void arm_smmu_write_context_bank(struct arm_smmu_device *smmu, int idx)
{
	u32 reg;
	bool stage1;
	struct arm_smmu_cb *cb = &smmu->cbs[idx];
	struct arm_smmu_cfg *cfg = cb->cfg;

	/* Unassigned context banks only need disabling */
	if (!cfg) {
		arm_smmu_cb_write(smmu, idx, ARM_SMMU_CB_SCTLR, 0);
		return;
	}

	stage1 = cfg->cbar != CBAR_TYPE_S2_TRANS;

	/* CBA2R */
	if (smmu->version > ARM_SMMU_V1) {
		if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH64)
			reg = ARM_SMMU_CBA2R_VA64;
		else
			reg = 0;
		/* 16-bit VMIDs live in CBA2R */
		if (smmu->features & ARM_SMMU_FEAT_VMID16)
			reg |= FIELD_PREP(ARM_SMMU_CBA2R_VMID16, cfg->vmid);

		arm_smmu_gr1_write(smmu, ARM_SMMU_GR1_CBA2R(idx), reg);
	}

	/* CBAR */
	reg = FIELD_PREP(ARM_SMMU_CBAR_TYPE, cfg->cbar);
	if (smmu->version < ARM_SMMU_V2)
		reg |= FIELD_PREP(ARM_SMMU_CBAR_IRPTNDX, cfg->irptndx);

	/*
	 * Use the weakest shareability/memory types, so they are
	 * overridden by the ttbcr/pte.
	 */
	if (stage1) {
		reg |= FIELD_PREP(ARM_SMMU_CBAR_S1_BPSHCFG,
				  ARM_SMMU_CBAR_S1_BPSHCFG_NSH) |
		       FIELD_PREP(ARM_SMMU_CBAR_S1_MEMATTR,
				  ARM_SMMU_CBAR_S1_MEMATTR_WB);
	} else if (!(smmu->features & ARM_SMMU_FEAT_VMID16)) {
		/* 8-bit VMIDs live in CBAR */
		reg |= FIELD_PREP(ARM_SMMU_CBAR_VMID, cfg->vmid);
	}
	arm_smmu_gr1_write(smmu, ARM_SMMU_GR1_CBAR(idx), reg);

	/*
	 * TCR
	 * We must write this before the TTBRs, since it determines the
	 * access behaviour of some fields (in particular, ASID[15:8]).
	 */
	if (stage1 && smmu->version > ARM_SMMU_V1)
		arm_smmu_cb_write(smmu, idx, ARM_SMMU_CB_TCR2, cb->tcr[1]);
	arm_smmu_cb_write(smmu, idx, ARM_SMMU_CB_TCR, cb->tcr[0]);

	/* TTBRs */
	if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH32_S) {
		arm_smmu_cb_write(smmu, idx, ARM_SMMU_CB_CONTEXTIDR, cfg->asid);
		arm_smmu_cb_write(smmu, idx, ARM_SMMU_CB_TTBR0, cb->ttbr[0]);
		arm_smmu_cb_write(smmu, idx, ARM_SMMU_CB_TTBR1, cb->ttbr[1]);
	} else {
		arm_smmu_cb_writeq(smmu, idx, ARM_SMMU_CB_TTBR0, cb->ttbr[0]);
		if (stage1)
			arm_smmu_cb_writeq(smmu, idx, ARM_SMMU_CB_TTBR1,
					   cb->ttbr[1]);
	}

	/* MAIRs (stage-1 only) */
	if (stage1) {
		arm_smmu_cb_write(smmu, idx, ARM_SMMU_CB_S1_MAIR0, cb->mair[0]);
		arm_smmu_cb_write(smmu, idx, ARM_SMMU_CB_S1_MAIR1, cb->mair[1]);
	}

	/* SCTLR */
	reg = ARM_SMMU_SCTLR_CFIE | ARM_SMMU_SCTLR_CFRE | ARM_SMMU_SCTLR_AFE |
	      ARM_SMMU_SCTLR_TRE | ARM_SMMU_SCTLR_M;
#ifdef CONFIG_OF_SIMPLEFB_EARLYCON
	/* The immutable boot-only table has no IRQ owner. Fault recording stays on. */
	if (smmu->myron_splash && cfg == &smmu->myron_splash->domain.cfg)
		reg &= ~ARM_SMMU_SCTLR_CFIE;
#endif
	if (cfg->myron_fault_model >= 0) {
		if (cfg->myron_fault_model & QCOM_IOMMU_FAULT_MODEL_NO_CFRE)
			reg &= ~ARM_SMMU_SCTLR_CFRE;
		if (stage1 && !(cfg->myron_fault_model & QCOM_IOMMU_FAULT_MODEL_NO_STALL))
			reg |= ARM_SMMU_SCTLR_CFCFG;
		if (cfg->myron_fault_model & QCOM_IOMMU_FAULT_MODEL_HUPCF)
			reg |= ARM_SMMU_SCTLR_HUPCF;
	}
	if (stage1)
		reg |= ARM_SMMU_SCTLR_S1_ASIDPNE;
	if (IS_ENABLED(CONFIG_CPU_BIG_ENDIAN))
		reg |= ARM_SMMU_SCTLR_E;

	if (smmu->impl && smmu->impl->write_sctlr)
		smmu->impl->write_sctlr(smmu, idx, reg);
	else
		arm_smmu_cb_write(smmu, idx, ARM_SMMU_CB_SCTLR, reg);
}

static int arm_smmu_alloc_context_bank(struct arm_smmu_domain *smmu_domain,
				       struct arm_smmu_device *smmu,
				       struct device *dev, unsigned int start)
{
	if (smmu->impl && smmu->impl->alloc_context_bank)
		return smmu->impl->alloc_context_bank(smmu_domain, smmu, dev, start);

	return __arm_smmu_alloc_bitmap(smmu->context_map, start, smmu->num_context_banks);
}

static int arm_smmu_init_domain_context(struct arm_smmu_domain *smmu_domain,
					struct arm_smmu_device *smmu,
					struct device *dev)
{
	int irq, start, ret = 0;
	unsigned long ias, oas;
	struct io_pgtable_ops *pgtbl_ops;
	struct io_pgtable_cfg pgtbl_cfg;
	enum io_pgtable_fmt fmt;
	struct iommu_domain *domain = &smmu_domain->domain;
	struct arm_smmu_cfg *cfg = &smmu_domain->cfg;
	irqreturn_t (*context_fault)(int irq, void *dev);

	mutex_lock(&smmu_domain->init_mutex);
	if (smmu_domain->smmu)
		goto out_unlock;

	/*
	 * Mapping the requested stage onto what we support is surprisingly
	 * complicated, mainly because the spec allows S1+S2 SMMUs without
	 * support for nested translation. That means we end up with the
	 * following table:
	 *
	 * Requested        Supported        Actual
	 *     S1               N              S1
	 *     S1             S1+S2            S1
	 *     S1               S2             S2
	 *     S1               S1             S1
	 *     N                N              N
	 *     N              S1+S2            S2
	 *     N                S2             S2
	 *     N                S1             S1
	 *
	 * Note that you can't actually request stage-2 mappings.
	 */
	if (!(smmu->features & ARM_SMMU_FEAT_TRANS_S1))
		smmu_domain->stage = ARM_SMMU_DOMAIN_S2;
	if (!(smmu->features & ARM_SMMU_FEAT_TRANS_S2))
		smmu_domain->stage = ARM_SMMU_DOMAIN_S1;

	/*
	 * Choosing a suitable context format is even more fiddly. Until we
	 * grow some way for the caller to express a preference, and/or move
	 * the decision into the io-pgtable code where it arguably belongs,
	 * just aim for the closest thing to the rest of the system, and hope
	 * that the hardware isn't esoteric enough that we can't assume AArch64
	 * support to be a superset of AArch32 support...
	 */
	if (smmu->features & ARM_SMMU_FEAT_FMT_AARCH32_L)
		cfg->fmt = ARM_SMMU_CTX_FMT_AARCH32_L;
	if (IS_ENABLED(CONFIG_IOMMU_IO_PGTABLE_ARMV7S) &&
	    !IS_ENABLED(CONFIG_64BIT) && !IS_ENABLED(CONFIG_ARM_LPAE) &&
	    (smmu->features & ARM_SMMU_FEAT_FMT_AARCH32_S) &&
	    (smmu_domain->stage == ARM_SMMU_DOMAIN_S1))
		cfg->fmt = ARM_SMMU_CTX_FMT_AARCH32_S;
	if ((IS_ENABLED(CONFIG_64BIT) || cfg->fmt == ARM_SMMU_CTX_FMT_NONE) &&
	    (smmu->features & (ARM_SMMU_FEAT_FMT_AARCH64_64K |
			       ARM_SMMU_FEAT_FMT_AARCH64_16K |
			       ARM_SMMU_FEAT_FMT_AARCH64_4K)))
		cfg->fmt = ARM_SMMU_CTX_FMT_AARCH64;

	if (cfg->fmt == ARM_SMMU_CTX_FMT_NONE) {
		ret = -EINVAL;
		goto out_unlock;
	}

	switch (smmu_domain->stage) {
	case ARM_SMMU_DOMAIN_S1:
		cfg->cbar = CBAR_TYPE_S1_TRANS_S2_BYPASS;
		start = smmu->num_s2_context_banks;
		ias = smmu->va_size;
		oas = smmu->ipa_size;
		if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH64) {
			fmt = ARM_64_LPAE_S1;
			/* Qualcomm requests three levels for stage-1 tables. */
			if (of_property_read_bool(smmu->dev->of_node, "qcom,use-3-lvl-tables"))
				ias = min(ias, 39UL);
		} else if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH32_L) {
			fmt = ARM_32_LPAE_S1;
			ias = min(ias, 32UL);
			oas = min(oas, 40UL);
		} else {
			fmt = ARM_V7S;
			ias = min(ias, 32UL);
			oas = min(oas, 32UL);
		}
		smmu_domain->flush_ops = &arm_smmu_s1_tlb_ops;
		break;
	case ARM_SMMU_DOMAIN_NESTED:
		/*
		 * We will likely want to change this if/when KVM gets
		 * involved.
		 */
	case ARM_SMMU_DOMAIN_S2:
		cfg->cbar = CBAR_TYPE_S2_TRANS;
		start = 0;
		ias = smmu->ipa_size;
		oas = smmu->pa_size;
		if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH64) {
			fmt = ARM_64_LPAE_S2;
		} else {
			fmt = ARM_32_LPAE_S2;
			ias = min(ias, 40UL);
			oas = min(oas, 40UL);
		}
		if (smmu->version == ARM_SMMU_V2)
			smmu_domain->flush_ops = &arm_smmu_s2_tlb_ops_v2;
		else
			smmu_domain->flush_ops = &arm_smmu_s2_tlb_ops_v1;
		break;
	default:
		ret = -EINVAL;
		goto out_unlock;
	}

	ret = arm_smmu_alloc_context_bank(smmu_domain, smmu, dev, start);
	if (ret < 0) {
		goto out_unlock;
	}

	smmu_domain->smmu = smmu;

	cfg->cbndx = ret;
	/* Atomic map and unmap paths cannot resume the controller. */
	if (smmu_domain->myron_atomic) {
		ret = arm_smmu_rpm_get(smmu);
		if (ret < 0)
			goto out_clear_smmu;
		smmu_domain->rpm_always_on = true;
	}
	if (smmu->version < ARM_SMMU_V2) {
		cfg->irptndx = atomic_inc_return(&smmu->irptndx);
		cfg->irptndx %= smmu->num_context_irqs;
	} else {
		cfg->irptndx = cfg->cbndx;
	}

	if (smmu_domain->stage == ARM_SMMU_DOMAIN_S2)
		cfg->vmid = cfg->cbndx + 1;
	else
		cfg->asid = cfg->cbndx;

	pgtbl_cfg = (struct io_pgtable_cfg) {
		.pgsize_bitmap	= smmu->pgsize_bitmap,
		.ias		= ias,
		.oas		= oas,
		.coherent_walk	= smmu->features & ARM_SMMU_FEAT_COHERENT_WALK,
		.tlb		= smmu_domain->flush_ops,
		.iommu_dev	= smmu->dev,
	};

	if (smmu->impl && smmu->impl->init_context) {
		ret = smmu->impl->init_context(smmu_domain, &pgtbl_cfg, dev);
		if (ret)
			goto out_clear_smmu;
	}

	if (smmu_domain->pgtbl_quirks)
		pgtbl_cfg.quirks |= smmu_domain->pgtbl_quirks;

	if (smmu_domain->secure_vmid != VMID_INVAL) {
		struct qcom_io_pgtable_info info = {
			.cfg = pgtbl_cfg,
			.vmid = smmu_domain->secure_vmid,
			.iommu_tlb_ops = &qcom_adreno_tlb_ops,
		};

		if (fmt != ARM_64_LPAE_S1) {
			ret = -EOPNOTSUPP;
			goto out_clear_smmu;
		}
		pgtbl_ops = qcom_alloc_io_pgtable_ops(QCOM_ARM_64_LPAE_S1,
						     &info, smmu_domain);
		pgtbl_cfg = info.cfg;
	} else {
		pgtbl_ops = alloc_io_pgtable_ops(fmt, &pgtbl_cfg, smmu_domain);
	}
	if (!pgtbl_ops) {
		ret = -ENOMEM;
		goto out_clear_smmu;
	}

#ifdef CONFIG_OF_SIMPLEFB_EARLYCON
	/* Keep the stock reserved display IOVA occupied when its DMA domain attaches. */
	if (smmu->myron_splash && dev->of_node == smmu->myron_splash->master &&
	    iommu_is_dma_domain(domain)) {
		if (fmt != ARM_64_LPAE_S1 || !(pgtbl_cfg.pgsize_bitmap & SZ_4K))
			ret = -EOPNOTSUPP;
		else
			ret = myron_map_scanout(pgtbl_ops);
		if (ret) {
			if (smmu_domain->secure_vmid != VMID_INVAL)
				qcom_free_io_pgtable_ops(pgtbl_ops);
			else
				free_io_pgtable_ops(pgtbl_ops);
			goto out_clear_smmu;
		}
	}
#endif
	/* Update the domain's page sizes to reflect the page table format */
	domain->pgsize_bitmap = pgtbl_cfg.pgsize_bitmap;

	if (pgtbl_cfg.quirks & IO_PGTABLE_QUIRK_ARM_TTBR1) {
		domain->geometry.aperture_start = ~0UL << ias;
		domain->geometry.aperture_end = ~0UL;
	} else {
		domain->geometry.aperture_end = (1UL << ias) - 1;
	}

	domain->geometry.force_aperture = true;

	/* Initialise the context bank with our page table cfg */
	arm_smmu_init_context_bank(smmu_domain, &pgtbl_cfg);
	arm_smmu_write_context_bank(smmu, cfg->cbndx);

	/*
	 * Request context fault interrupt. Do this last to avoid the
	 * handler seeing a half-initialised domain state.
	 */
	irq = smmu->irqs[cfg->irptndx];

	if (smmu->impl && smmu->impl->context_fault)
		context_fault = smmu->impl->context_fault;
	else
		context_fault = arm_smmu_context_fault;

	if (smmu->impl && smmu->impl->context_fault_needs_threaded_irq)
		ret = devm_request_threaded_irq(smmu->dev, irq, NULL,
						context_fault,
						IRQF_ONESHOT | IRQF_SHARED,
						"arm-smmu-context-fault",
						smmu_domain);
	else
		ret = devm_request_irq(smmu->dev, irq, context_fault, IRQF_SHARED,
				       "arm-smmu-context-fault", smmu_domain);

	if (ret < 0) {
		dev_err(smmu->dev, "failed to request context IRQ %d (%u)\n",
			cfg->irptndx, irq);
		cfg->irptndx = ARM_SMMU_INVALID_IRPTNDX;
	}

	mutex_unlock(&smmu_domain->init_mutex);

	/* Publish page table ops for map/unmap */
	smmu_domain->pgtbl_ops = pgtbl_ops;
	return 0;

out_clear_smmu:
	if (smmu_domain->rpm_always_on) {
		arm_smmu_rpm_put(smmu);
		smmu_domain->rpm_always_on = false;
	}
	__arm_smmu_free_bitmap(smmu->context_map, cfg->cbndx);
	smmu_domain->smmu = NULL;
out_unlock:
	mutex_unlock(&smmu_domain->init_mutex);
	return ret;
}

static void arm_smmu_destroy_domain_context(struct arm_smmu_domain *smmu_domain)
{
	struct arm_smmu_device *smmu = smmu_domain->smmu;
	struct arm_smmu_cfg *cfg = &smmu_domain->cfg;
	int ret, irq;

	if (!smmu)
		return;

	ret = arm_smmu_rpm_get(smmu);
	if (ret < 0)
		return;

	/*
	 * Disable the context bank and free the page tables before freeing
	 * it.
	 */
	smmu->cbs[cfg->cbndx].cfg = NULL;
	arm_smmu_write_context_bank(smmu, cfg->cbndx);

	if (cfg->irptndx != ARM_SMMU_INVALID_IRPTNDX) {
		irq = smmu->irqs[cfg->irptndx];
		devm_free_irq(smmu->dev, irq, smmu_domain);
	}

	if (smmu_domain->secure_vmid != VMID_INVAL)
		qcom_free_io_pgtable_ops(smmu_domain->pgtbl_ops);
	else
		free_io_pgtable_ops(smmu_domain->pgtbl_ops);
	__arm_smmu_free_bitmap(smmu->context_map, cfg->cbndx);

	if (smmu_domain->rpm_always_on)
		arm_smmu_rpm_put(smmu);
	arm_smmu_rpm_put(smmu);
}

static struct iommu_domain *arm_smmu_domain_alloc_paging(struct device *dev)
{
	struct arm_smmu_domain *smmu_domain;
	struct arm_smmu_master_cfg *cfg = dev_iommu_priv_get(dev);
	struct arm_smmu_device *smmu = cfg->smmu;

	/*
	 * Allocate the domain and initialise some of its data structures.
	 * We can't really do anything meaningful until we've added a
	 * master.
	 */
	smmu_domain = kzalloc(sizeof(*smmu_domain), GFP_KERNEL);
	if (!smmu_domain)
		return NULL;

	if (dev->of_node) {
		struct device_node *group;
		const char *mode;

		group = of_parse_phandle(dev->of_node, "qcom,iommu-group", 0);
		if (!of_property_read_string(group ? group : dev->of_node,
					     "qcom,iommu-dma", &mode)) {
			/* Use the upstream DMA allocator for fastmap, as in
			 * Qualcomm's fallback when the fast allocator is disabled.
			 */
			smmu_domain->myron_atomic = !strcmp(mode, "atomic") ||
						   !strcmp(mode, "fastmap");
			smmu_domain->myron_mapping_unsupported =
				!smmu_domain->myron_atomic &&
				strcmp(mode, "default") && strcmp(mode, "disabled");
		}
		of_node_put(group);
	}

	mutex_init(&smmu_domain->init_mutex);
	smmu_domain->cfg.myron_fault_model = -1;
	smmu_domain->secure_vmid = VMID_INVAL;
	spin_lock_init(&smmu_domain->cb_lock);
	spin_lock_init(&smmu_domain->iopt_free_lock);
	INIT_LIST_HEAD(&smmu_domain->iopt_free_pages);
	smmu_domain->domain.pgsize_bitmap = smmu->pgsize_bitmap;

	return &smmu_domain->domain;
}

static void arm_smmu_domain_free(struct iommu_domain *domain)
{
	struct arm_smmu_domain *smmu_domain = to_smmu_domain(domain);

	/*
	 * Free the domain resources. We assume that all devices have
	 * already been detached.
	 */
	arm_smmu_destroy_domain_context(smmu_domain);
	kfree(smmu_domain);
}

static void arm_smmu_write_smr(struct arm_smmu_device *smmu, int idx)
{
	struct arm_smmu_smr *smr = smmu->smrs + idx;
	u32 reg = FIELD_PREP(ARM_SMMU_SMR_ID, smr->id) |
		  FIELD_PREP(ARM_SMMU_SMR_MASK, smr->mask);

	if (!(smmu->features & ARM_SMMU_FEAT_EXIDS) && smr->valid)
		reg |= ARM_SMMU_SMR_VALID;
	arm_smmu_gr0_write(smmu, ARM_SMMU_GR0_SMR(idx), reg);
}

static void arm_smmu_write_s2cr(struct arm_smmu_device *smmu, int idx)
{
	struct arm_smmu_s2cr *s2cr = smmu->s2crs + idx;
	u32 reg;

	if (smmu->impl && smmu->impl->write_s2cr) {
		smmu->impl->write_s2cr(smmu, idx);
		return;
	}

	reg = FIELD_PREP(ARM_SMMU_S2CR_TYPE, s2cr->type) |
	      FIELD_PREP(ARM_SMMU_S2CR_CBNDX, s2cr->cbndx) |
	      FIELD_PREP(ARM_SMMU_S2CR_PRIVCFG, s2cr->privcfg);

	if (smmu->features & ARM_SMMU_FEAT_EXIDS && smmu->smrs &&
	    smmu->smrs[idx].valid)
		reg |= ARM_SMMU_S2CR_EXIDVALID;
	arm_smmu_gr0_write(smmu, ARM_SMMU_GR0_S2CR(idx), reg);
}

static void arm_smmu_write_sme(struct arm_smmu_device *smmu, int idx)
{
	if (smmu->smrs && smmu->smrs[idx].pinned)
		return;
	arm_smmu_write_s2cr(smmu, idx);
	if (smmu->smrs)
		arm_smmu_write_smr(smmu, idx);
}

/*
 * The width of SMR's mask field depends on sCR0_EXIDENABLE, so this function
 * should be called after sCR0 is written.
 */
static void arm_smmu_test_smr_masks(struct arm_smmu_device *smmu)
{
	u32 smr;
	int i;

	if (!smmu->smrs)
		return;
	/*
	 * If we've had to accommodate firmware memory regions, we may
	 * have live SMRs by now; tread carefully...
	 *
	 * Somewhat perversely, not having a free SMR for this test implies we
	 * can get away without it anyway, as we'll only be able to 'allocate'
	 * these SMRs for the ID/mask values we're already trusting to be OK.
	 */
	for (i = 0; i < smmu->num_mapping_groups; i++)
		if (!smmu->smrs[i].valid)
			goto smr_ok;
	return;
smr_ok:
	/*
	 * SMR.ID bits may not be preserved if the corresponding MASK
	 * bits are set, so check each one separately. We can reject
	 * masters later if they try to claim IDs outside these masks.
	 */
	smr = FIELD_PREP(ARM_SMMU_SMR_ID, smmu->streamid_mask);
	arm_smmu_gr0_write(smmu, ARM_SMMU_GR0_SMR(i), smr);
	smr = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_SMR(i));
	smmu->streamid_mask = FIELD_GET(ARM_SMMU_SMR_ID, smr);

	smr = FIELD_PREP(ARM_SMMU_SMR_MASK, smmu->streamid_mask);
	arm_smmu_gr0_write(smmu, ARM_SMMU_GR0_SMR(i), smr);
	smr = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_SMR(i));
	smmu->smr_mask_mask = FIELD_GET(ARM_SMMU_SMR_MASK, smr);
}

static int arm_smmu_find_sme(struct arm_smmu_device *smmu, u16 id, u16 mask)
{
	struct arm_smmu_smr *smrs = smmu->smrs;
	int i, free_idx = -ENOSPC;

	/* Stream indexing is blissfully easy */
	if (!smrs)
		return id;

	/* Validating SMRs is... less so */
	for (i = 0; i < smmu->num_mapping_groups; ++i) {
		if (!smrs[i].valid) {
			/*
			 * Note the first free entry we come across, which
			 * we'll claim in the end if nothing else matches.
			 */
			if (free_idx < 0)
				free_idx = i;
			continue;
		}
		/*
		 * If the new entry is _entirely_ matched by an existing entry,
		 * then reuse that, with the guarantee that there also cannot
		 * be any subsequent conflicting entries. In normal use we'd
		 * expect simply identical entries for this case, but there's
		 * no harm in accommodating the generalisation.
		 */
		if ((mask & smrs[i].mask) == mask &&
		    !((id ^ smrs[i].id) & ~smrs[i].mask))
			return i;
		/*
		 * If the new entry has any other overlap with an existing one,
		 * though, then there always exists at least one stream ID
		 * which would cause a conflict, and we can't allow that risk.
		 */
		if (!((id ^ smrs[i].id) & ~(smrs[i].mask | mask)))
			return -EINVAL;
	}

	return free_idx;
}

static bool arm_smmu_free_sme(struct arm_smmu_device *smmu, int idx)
{
	if (--smmu->s2crs[idx].count)
		return false;
	of_node_put(smmu->s2crs[idx].group_node);
	smmu->s2crs[idx].group_node = NULL;
	smmu->s2crs[idx].group = NULL;
	if (smmu->smrs && smmu->smrs[idx].pinned)
		return false;

	smmu->s2crs[idx] = s2cr_init_val;
	if (smmu->smrs)
		smmu->smrs[idx].valid = false;

	return true;
}

static int arm_smmu_master_alloc_smes(struct device *dev)
{
	struct iommu_fwspec *fwspec = dev_iommu_fwspec_get(dev);
	struct arm_smmu_master_cfg *cfg = dev_iommu_priv_get(dev);
	struct arm_smmu_device *smmu = cfg->smmu;
	struct arm_smmu_smr *smrs = smmu->smrs;
	int i, idx, ret;

	mutex_lock(&smmu->stream_map_mutex);
	/* Figure out a viable stream map entry allocation */
	for_each_cfg_sme(cfg, fwspec, i, idx) {
		u16 sid = FIELD_GET(ARM_SMMU_SMR_ID, fwspec->ids[i]);
		u16 mask = FIELD_GET(ARM_SMMU_SMR_MASK, fwspec->ids[i]);

		if (idx != INVALID_SMENDX) {
			ret = -EEXIST;
			goto out_err;
		}

		ret = arm_smmu_find_sme(smmu, sid, mask);
		if (ret < 0)
			goto out_err;

		idx = ret;
		if (smrs && smmu->s2crs[idx].count == 0 && !smrs[idx].pinned) {
			smrs[idx].id = sid;
			smrs[idx].mask = mask;
			smrs[idx].valid = true;
		}
		smmu->s2crs[idx].count++;
		cfg->smendx[i] = (s16)idx;
	}

	/* It worked! Now, poke the actual hardware */
	for_each_cfg_sme(cfg, fwspec, i, idx)
		arm_smmu_write_sme(smmu, idx);

	mutex_unlock(&smmu->stream_map_mutex);
	return 0;

out_err:
	while (i--) {
		arm_smmu_free_sme(smmu, cfg->smendx[i]);
		cfg->smendx[i] = INVALID_SMENDX;
	}
	mutex_unlock(&smmu->stream_map_mutex);
	return ret;
}

static void arm_smmu_master_free_smes(struct arm_smmu_master_cfg *cfg,
				      struct iommu_fwspec *fwspec)
{
	struct arm_smmu_device *smmu = cfg->smmu;
	int i, idx;

	mutex_lock(&smmu->stream_map_mutex);
	for_each_cfg_sme(cfg, fwspec, i, idx) {
		if (arm_smmu_free_sme(smmu, idx))
			arm_smmu_write_sme(smmu, idx);
		cfg->smendx[i] = INVALID_SMENDX;
	}
	mutex_unlock(&smmu->stream_map_mutex);
}

static void arm_smmu_master_install_s2crs(struct arm_smmu_master_cfg *cfg,
					  enum arm_smmu_s2cr_type type,
					  u8 cbndx, struct iommu_fwspec *fwspec)
{
	struct arm_smmu_device *smmu = cfg->smmu;
	struct arm_smmu_s2cr *s2cr = smmu->s2crs;
	int i, idx;

	for_each_cfg_sme(cfg, fwspec, i, idx) {
		if (type == s2cr[idx].type && cbndx == s2cr[idx].cbndx)
			continue;

		s2cr[idx].type = type;
		s2cr[idx].privcfg = S2CR_PRIVCFG_DEFAULT;
		s2cr[idx].cbndx = cbndx;
		arm_smmu_write_s2cr(smmu, idx);
		/* The new domain now owns this stream. */
		if (smmu->smrs)
			smmu->smrs[idx].pinned = false;
	}
}

static int arm_smmu_attach_dev(struct iommu_domain *domain, struct device *dev)
{
	struct arm_smmu_domain *smmu_domain = to_smmu_domain(domain);
	struct iommu_fwspec *fwspec = dev_iommu_fwspec_get(dev);
	struct arm_smmu_master_cfg *cfg;
	struct arm_smmu_device *smmu;
	int ret;

	/*
	 * FIXME: The arch/arm DMA API code tries to attach devices to its own
	 * domains between of_xlate() and probe_device() - we have no way to cope
	 * with that, so until ARM gets converted to rely on groups and default
	 * domains, just say no (but more politely than by dereferencing NULL).
	 * This should be at least a WARN_ON once that's sorted.
	 */
	cfg = dev_iommu_priv_get(dev);
	if (!cfg)
		return -ENODEV;

	smmu = cfg->smmu;

	ret = arm_smmu_rpm_get(smmu);
	if (ret < 0)
		return ret;

	/* Ensure that the domain is finalised */
	ret = arm_smmu_init_domain_context(smmu_domain, smmu, dev);
	if (ret < 0)
		goto rpm_put;

	/*
	 * Sanity check the domain. We don't support domains across
	 * different SMMUs.
	 */
	if (smmu_domain->smmu != smmu) {
		ret = -EINVAL;
		goto rpm_put;
	}

	if (smmu->impl && smmu->impl->validate_context) {
		ret = smmu->impl->validate_context(smmu_domain, dev);
		if (ret)
			goto rpm_put;
	}

	/* Looks ok, so add the device to the domain */
	arm_smmu_master_install_s2crs(cfg, S2CR_TYPE_TRANS,
				      smmu_domain->cfg.cbndx, fwspec);
#ifdef CONFIG_OF_SIMPLEFB_EARLYCON
	if (smmu->myron_splash && dev->of_node == smmu->myron_splash->master &&
	    iommu_is_dma_domain(domain)) {
		u32 r = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_S2CR(MYRON_DISPLAY_SLOT));

		dev_info(dev, "MYRON display DMA attach: requested CB=%u, S2CR readback=%#x\n",
			 smmu_domain->cfg.cbndx, r);
	}
#endif
rpm_put:
	arm_smmu_rpm_put(smmu);
	return ret;
}

static int arm_smmu_attach_dev_type(struct device *dev,
				    enum arm_smmu_s2cr_type type)
{
	struct arm_smmu_master_cfg *cfg = dev_iommu_priv_get(dev);
	struct iommu_fwspec *fwspec = dev_iommu_fwspec_get(dev);
	struct arm_smmu_device *smmu;
	int ret;

	if (!cfg)
		return -ENODEV;
	smmu = cfg->smmu;

	ret = arm_smmu_rpm_get(smmu);
	if (ret < 0)
		return ret;

	arm_smmu_master_install_s2crs(cfg, type, 0, fwspec);
	arm_smmu_rpm_put(smmu);
	return 0;
}

static int arm_smmu_attach_dev_identity(struct iommu_domain *domain,
					struct device *dev)
{
	return arm_smmu_attach_dev_type(dev, S2CR_TYPE_BYPASS);
}

static const struct iommu_domain_ops arm_smmu_identity_ops = {
	.attach_dev = arm_smmu_attach_dev_identity,
};

static struct iommu_domain arm_smmu_identity_domain = {
	.type = IOMMU_DOMAIN_IDENTITY,
	.ops = &arm_smmu_identity_ops,
};

static int arm_smmu_attach_dev_blocked(struct iommu_domain *domain,
				       struct device *dev)
{
	return arm_smmu_attach_dev_type(dev, S2CR_TYPE_FAULT);
}

static const struct iommu_domain_ops arm_smmu_blocked_ops = {
	.attach_dev = arm_smmu_attach_dev_blocked,
};

static struct iommu_domain arm_smmu_blocked_domain = {
	.type = IOMMU_DOMAIN_BLOCKED,
	.ops = &arm_smmu_blocked_ops,
};

/* Atomic domains hold a runtime PM reference for their entire lifetime. */
static int arm_smmu_domain_rpm_get(struct arm_smmu_domain *domain)
{
	return domain->rpm_always_on ? 0 : arm_smmu_rpm_get(domain->smmu);
}

static void arm_smmu_domain_rpm_put(struct arm_smmu_domain *domain)
{
	if (!domain->rpm_always_on)
		arm_smmu_rpm_put(domain->smmu);
}

static int arm_smmu_map_pages(struct iommu_domain *domain, unsigned long iova,
			      phys_addr_t paddr, size_t pgsize, size_t pgcount,
			      int prot, gfp_t gfp, size_t *mapped)
{
	struct io_pgtable_ops *ops = to_smmu_domain(domain)->pgtbl_ops;
	int ret;

	if (!ops)
		return -ENODEV;

	arm_smmu_domain_rpm_get(to_smmu_domain(domain));
	ret = ops->map_pages(ops, iova, paddr, pgsize, pgcount, prot, gfp, mapped);
	arm_smmu_domain_rpm_put(to_smmu_domain(domain));

	return ret;
}

static size_t arm_smmu_unmap_pages(struct iommu_domain *domain, unsigned long iova,
				   size_t pgsize, size_t pgcount,
				   struct iommu_iotlb_gather *iotlb_gather)
{
	struct io_pgtable_ops *ops = to_smmu_domain(domain)->pgtbl_ops;
	size_t ret;

	if (!ops)
		return 0;

	arm_smmu_domain_rpm_get(to_smmu_domain(domain));
	ret = ops->unmap_pages(ops, iova, pgsize, pgcount, iotlb_gather);
	arm_smmu_domain_rpm_put(to_smmu_domain(domain));

	return ret;
}

static void arm_smmu_flush_iotlb_all(struct iommu_domain *domain)
{
	struct arm_smmu_domain *smmu_domain = to_smmu_domain(domain);
	struct arm_smmu_device *smmu = smmu_domain->smmu;
	struct page *page, *tmp;
	unsigned long flags;
	LIST_HEAD(pages);

	if (READ_ONCE(smmu_domain->skip_tlb_management))
		return;

	/* Pages queued before this invalidation can be released after it. */
	spin_lock_irqsave(&smmu_domain->iopt_free_lock, flags);
	list_splice_init(&smmu_domain->iopt_free_pages, &pages);
	spin_unlock_irqrestore(&smmu_domain->iopt_free_lock, flags);

	if (smmu_domain->flush_ops && smmu) {
		arm_smmu_domain_rpm_get(to_smmu_domain(domain));
		smmu_domain->flush_ops->tlb_flush_all(smmu_domain);
		arm_smmu_domain_rpm_put(to_smmu_domain(domain));
	} else if (!list_empty(&pages)) {
		/* Do not free page tables while the hardware may still use them. */
		spin_lock_irqsave(&smmu_domain->iopt_free_lock, flags);
		list_splice(&pages, &smmu_domain->iopt_free_pages);
		spin_unlock_irqrestore(&smmu_domain->iopt_free_lock, flags);
		return;
	}

	list_for_each_entry_safe(page, tmp, &pages, lru) {
		list_del(&page->lru);
		qcom_io_pgtable_free_page(page);
	}
}

static void arm_smmu_iotlb_sync(struct iommu_domain *domain,
				struct iommu_iotlb_gather *gather)
{
	struct arm_smmu_domain *smmu_domain = to_smmu_domain(domain);
	struct arm_smmu_device *smmu = smmu_domain->smmu;

	if (smmu_domain->secure_vmid != VMID_INVAL) {
		arm_smmu_flush_iotlb_all(domain);
		return;
	}

	if (!smmu)
		return;

	arm_smmu_domain_rpm_get(to_smmu_domain(domain));
	if (smmu->version == ARM_SMMU_V2 ||
	    smmu_domain->stage == ARM_SMMU_DOMAIN_S1)
		arm_smmu_tlb_sync_context(smmu_domain);
	else
		arm_smmu_tlb_sync_global(smmu);
	arm_smmu_domain_rpm_put(to_smmu_domain(domain));
}

static phys_addr_t arm_smmu_iova_to_phys_hard(struct iommu_domain *domain,
					      dma_addr_t iova, bool allow_fallback)
{
	struct arm_smmu_domain *smmu_domain = to_smmu_domain(domain);
	struct arm_smmu_device *smmu = smmu_domain->smmu;
	struct arm_smmu_cfg *cfg = &smmu_domain->cfg;
	struct io_pgtable_ops *ops= smmu_domain->pgtbl_ops;
	struct device *dev = smmu->dev;
	void __iomem *reg;
	u32 tmp;
	u64 phys;
	unsigned long va, flags;
	int ret, idx = cfg->cbndx;
	phys_addr_t addr = 0;

	ret = arm_smmu_domain_rpm_get(smmu_domain);
	if (ret < 0)
		return 0;

	spin_lock_irqsave(&smmu_domain->cb_lock, flags);
	va = iova & ~0xfffUL;
	if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH64)
		arm_smmu_cb_writeq(smmu, idx, ARM_SMMU_CB_ATS1PR, va);
	else
		arm_smmu_cb_write(smmu, idx, ARM_SMMU_CB_ATS1PR, va);

	reg = arm_smmu_page(smmu, ARM_SMMU_CB(smmu, idx)) + ARM_SMMU_CB_ATSR;
	if (readl_poll_timeout_atomic(reg, tmp, !(tmp & ARM_SMMU_CB_ATSR_ACTIVE),
				      5, 50)) {
		spin_unlock_irqrestore(&smmu_domain->cb_lock, flags);
		dev_err_ratelimited(dev, "iova to phys timed out on %pad\n", &iova);
		arm_smmu_domain_rpm_put(smmu_domain);
		return allow_fallback ? ops->iova_to_phys(ops, iova) : 0;
	}

	phys = arm_smmu_cb_readq(smmu, idx, ARM_SMMU_CB_PAR);
	spin_unlock_irqrestore(&smmu_domain->cb_lock, flags);
	if (phys & ARM_SMMU_CB_PAR_F) {
		dev_err(dev, "translation fault!\n");
		dev_err(dev, "PAR = 0x%llx\n", phys);
		goto out;
	}

	addr = (phys & GENMASK_ULL(39, 12)) | (iova & 0xfff);
out:
	arm_smmu_domain_rpm_put(smmu_domain);

	return addr;
}

/* Translate using the context bank associated with this domain. */
phys_addr_t qcom_iommu_iova_to_phys_hard(struct iommu_domain *domain,
					 struct qcom_iommu_atos_txn *txn)
{
	struct arm_smmu_domain *smmu_domain;

	if (!domain || !txn || domain->ops != arm_smmu_ops.default_domain_ops ||
	    txn->flags != IOMMU_TRANS_DEFAULT)
		return 0;
	smmu_domain = to_smmu_domain(domain);
	if (!smmu_domain->smmu || !smmu_domain->pgtbl_ops ||
	    !(smmu_domain->smmu->features & ARM_SMMU_FEAT_TRANS_OPS) ||
	    smmu_domain->stage != ARM_SMMU_DOMAIN_S1)
		return 0;
	/*
	 * QSMMUv500 requires a SID-specific TBU transaction. Do not issue
	 * architected ATS requests or report a software walk as hardware ATOS.
	 */
	if (of_device_is_compatible(smmu_domain->smmu->dev->of_node, "qcom,qsmmu-v500"))
		return 0;
	return arm_smmu_iova_to_phys_hard(domain, txn->addr, false);
}
EXPORT_SYMBOL_GPL(qcom_iommu_iova_to_phys_hard);

static phys_addr_t arm_smmu_iova_to_phys(struct iommu_domain *domain,
					dma_addr_t iova)
{
	struct arm_smmu_domain *smmu_domain = to_smmu_domain(domain);
	struct io_pgtable_ops *ops = smmu_domain->pgtbl_ops;

	if (!ops)
		return 0;

	/* QSMMUv500 has no supported architected ATS path here. */
	if (of_device_is_compatible(smmu_domain->smmu->dev->of_node, "qcom,qsmmu-v500"))
		return ops->iova_to_phys(ops, iova);

	if (smmu_domain->smmu->features & ARM_SMMU_FEAT_TRANS_OPS &&
			smmu_domain->stage == ARM_SMMU_DOMAIN_S1)
		return arm_smmu_iova_to_phys_hard(domain, iova, true);

	return ops->iova_to_phys(ops, iova);
}

static bool arm_smmu_capable(struct device *dev, enum iommu_cap cap)
{
	struct arm_smmu_master_cfg *cfg = dev_iommu_priv_get(dev);

	switch (cap) {
	case IOMMU_CAP_CACHE_COHERENCY:
		/*
		 * It's overwhelmingly the case in practice that when the pagetable
		 * walk interface is connected to a coherent interconnect, all the
		 * translation interfaces are too. Furthermore if the device is
		 * natively coherent, then its translation interface must also be.
		 */
		return cfg->smmu->features & ARM_SMMU_FEAT_COHERENT_WALK ||
			device_get_dma_attr(dev) == DEV_DMA_COHERENT;
	case IOMMU_CAP_NOEXEC:
	case IOMMU_CAP_DEFERRED_FLUSH:
		return true;
	default:
		return false;
	}
}

static
struct arm_smmu_device *arm_smmu_get_by_fwnode(struct fwnode_handle *fwnode)
{
	struct device *dev = bus_find_device_by_fwnode(&platform_bus_type, fwnode);

	put_device(dev);
	return dev ? dev_get_drvdata(dev) : NULL;
}

static struct iommu_device *arm_smmu_probe_device(struct device *dev)
{
	struct arm_smmu_device *smmu = NULL;
	struct arm_smmu_master_cfg *cfg;
	struct iommu_fwspec *fwspec = dev_iommu_fwspec_get(dev);
	int i, ret;

	if (using_legacy_binding) {
		ret = arm_smmu_register_legacy_master(dev, &smmu);

		/*
		 * If dev->iommu_fwspec is initally NULL, arm_smmu_register_legacy_master()
		 * will allocate/initialise a new one. Thus we need to update fwspec for
		 * later use.
		 */
		fwspec = dev_iommu_fwspec_get(dev);
		if (ret)
			goto out_free;
	} else {
		smmu = arm_smmu_get_by_fwnode(fwspec->iommu_fwnode);
	}

	ret = -EINVAL;
	for (i = 0; i < fwspec->num_ids; i++) {
		u16 sid = FIELD_GET(ARM_SMMU_SMR_ID, fwspec->ids[i]);
		u16 mask = FIELD_GET(ARM_SMMU_SMR_MASK, fwspec->ids[i]);

		if (sid & ~smmu->streamid_mask) {
			dev_err(dev, "stream ID 0x%x out of range for SMMU (0x%x)\n",
				sid, smmu->streamid_mask);
			goto out_free;
		}
		if (mask & ~smmu->smr_mask_mask) {
			dev_err(dev, "SMR mask 0x%x out of range for SMMU (0x%x)\n",
				mask, smmu->smr_mask_mask);
			goto out_free;
		}
	}

	ret = -ENOMEM;
	cfg = kzalloc(offsetof(struct arm_smmu_master_cfg, smendx[i]),
		      GFP_KERNEL);
	if (!cfg)
		goto out_free;

	cfg->smmu = smmu;
	dev_iommu_priv_set(dev, cfg);
	while (i--)
		cfg->smendx[i] = INVALID_SMENDX;

	ret = arm_smmu_rpm_get(smmu);
	if (ret < 0)
		goto out_cfg_free;

	ret = arm_smmu_master_alloc_smes(dev);
	arm_smmu_rpm_put(smmu);

	if (ret)
		goto out_cfg_free;

	device_link_add(dev, smmu->dev,
			DL_FLAG_PM_RUNTIME | DL_FLAG_AUTOREMOVE_SUPPLIER);

	return &smmu->iommu;

out_cfg_free:
	kfree(cfg);
out_free:
	return ERR_PTR(ret);
}

static void arm_smmu_release_device(struct device *dev)
{
	struct iommu_fwspec *fwspec = dev_iommu_fwspec_get(dev);
	struct arm_smmu_master_cfg *cfg = dev_iommu_priv_get(dev);
	int ret;

	ret = arm_smmu_rpm_get(cfg->smmu);
	if (ret < 0)
		return;

	arm_smmu_master_free_smes(cfg, fwspec);

	arm_smmu_rpm_put(cfg->smmu);

	kfree(cfg);
}

static void arm_smmu_probe_finalize(struct device *dev)
{
	struct arm_smmu_master_cfg *cfg;
	struct arm_smmu_device *smmu;

	cfg = dev_iommu_priv_get(dev);
	smmu = cfg->smmu;

	if (smmu->impl && smmu->impl->probe_finalize)
		smmu->impl->probe_finalize(smmu, dev);
}

/*
 * qcom,iommu-group can join devices with distinct stream IDs. Keep the
 * phandle alongside each live stream entry so the group follows its users.
 */
static struct iommu_group *arm_smmu_device_group(struct device *dev)
{
	struct arm_smmu_master_cfg *cfg = dev_iommu_priv_get(dev);
	struct iommu_fwspec *fwspec = dev_iommu_fwspec_get(dev);
	struct arm_smmu_device *smmu = cfg->smmu;
	struct iommu_group *group = NULL;
	struct device_node *node;
	int i, idx;

	node = of_parse_phandle(dev->of_node, "qcom,iommu-group", 0);
	mutex_lock(&smmu->stream_map_mutex);
	for_each_cfg_sme(cfg, fwspec, i, idx) {
		struct arm_smmu_s2cr *s2cr = &smmu->s2crs[idx];

		if (s2cr->group && group && group != s2cr->group)
			goto conflict;
		if (node && s2cr->group_node && node != s2cr->group_node)
			goto conflict;
		if (s2cr->group)
			group = s2cr->group;
	}

	if (node) {
		for (i = 0; i < smmu->num_mapping_groups; i++) {
			struct arm_smmu_s2cr *s2cr = &smmu->s2crs[i];

			if (s2cr->group_node != node || !s2cr->group)
				continue;
			if (group && group != s2cr->group)
				goto conflict;
			group = s2cr->group;
		}
	}

	if (group)
		group = iommu_group_ref_get(group);
	else if (node)
		group = generic_device_group(dev);
	else if (dev_is_pci(dev))
		group = pci_device_group(dev);
	else if (dev_is_fsl_mc(dev))
		group = fsl_mc_device_group(dev);
	else
		group = generic_device_group(dev);

	if (!IS_ERR(group)) {
		for_each_cfg_sme(cfg, fwspec, i, idx) {
			struct arm_smmu_s2cr *s2cr = &smmu->s2crs[idx];

			s2cr->group = group;
			if (node && !s2cr->group_node)
				s2cr->group_node = of_node_get(node);
		}
	}
	mutex_unlock(&smmu->stream_map_mutex);
	of_node_put(node);
	return group;

conflict:
	mutex_unlock(&smmu->stream_map_mutex);
	of_node_put(node);
	return ERR_PTR(-EINVAL);
}

static int arm_smmu_set_pgtable_quirks(struct iommu_domain *domain,
		unsigned long quirks)
{
	struct arm_smmu_domain *smmu_domain = to_smmu_domain(domain);
	int ret = 0;

	mutex_lock(&smmu_domain->init_mutex);
	if (smmu_domain->smmu)
		ret = -EPERM;
	else
		smmu_domain->pgtbl_quirks = quirks;
	mutex_unlock(&smmu_domain->init_mutex);

	return ret;
}

static int arm_smmu_of_xlate(struct device *dev,
			     const struct of_phandle_args *args)
{
	u32 mask, fwid = 0;

	if (args->args_count > 0)
		fwid |= FIELD_PREP(ARM_SMMU_SMR_ID, args->args[0]);

	if (args->args_count > 1)
		fwid |= FIELD_PREP(ARM_SMMU_SMR_MASK, args->args[1]);
	else if (!of_property_read_u32(args->np, "stream-match-mask", &mask))
		fwid |= FIELD_PREP(ARM_SMMU_SMR_MASK, mask);

	return iommu_fwspec_add_ids(dev, &fwid, 1);
}

static void arm_smmu_get_resv_regions(struct device *dev,
				      struct list_head *head)
{
	struct iommu_resv_region *region;
	int prot = IOMMU_WRITE | IOMMU_NOEXEC | IOMMU_MMIO;

	region = iommu_alloc_resv_region(MSI_IOVA_BASE, MSI_IOVA_LENGTH,
					 prot, IOMMU_RESV_SW_MSI, GFP_KERNEL);
	if (!region)
		return;

	list_add_tail(&region->list, head);

	iommu_dma_get_resv_regions(dev, head);
}

static int arm_smmu_def_domain_type(struct device *dev)
{
	struct arm_smmu_master_cfg *cfg = dev_iommu_priv_get(dev);
	const struct arm_smmu_impl *impl = cfg->smmu->impl;

	if (using_legacy_binding)
		return IOMMU_DOMAIN_IDENTITY;

	if (impl && impl->def_domain_type)
		return impl->def_domain_type(dev);

	return 0;
}

static const struct iommu_ops arm_smmu_ops = {
	.identity_domain	= &arm_smmu_identity_domain,
	.blocked_domain		= &arm_smmu_blocked_domain,
	.capable		= arm_smmu_capable,
	.domain_alloc_paging	= arm_smmu_domain_alloc_paging,
	.probe_device		= arm_smmu_probe_device,
	.release_device		= arm_smmu_release_device,
	.probe_finalize		= arm_smmu_probe_finalize,
	.device_group		= arm_smmu_device_group,
	.of_xlate		= arm_smmu_of_xlate,
	.get_resv_regions	= arm_smmu_get_resv_regions,
	.def_domain_type	= arm_smmu_def_domain_type,
	.owner			= THIS_MODULE,
	.default_domain_ops = &(const struct iommu_domain_ops) {
		.attach_dev		= arm_smmu_attach_dev,
		.map_pages		= arm_smmu_map_pages,
		.unmap_pages		= arm_smmu_unmap_pages,
		.flush_iotlb_all	= arm_smmu_flush_iotlb_all,
		.iotlb_sync		= arm_smmu_iotlb_sync,
		.iova_to_phys		= arm_smmu_iova_to_phys,
		.set_pgtable_quirks	= arm_smmu_set_pgtable_quirks,
		.free			= arm_smmu_domain_free,
	}
};

/*
 * Report only mappings supported by the upstream SMMU implementation.
 * Vendor modes must be implemented before they can be reported to clients.
 */
int qcom_iommu_get_mappings_configuration(struct iommu_domain *domain)
{
	struct arm_smmu_domain *smmu_domain;
	int ret;

	if (!domain)
		return -EINVAL;
	if (domain->ops == &arm_smmu_identity_ops)
		return QCOM_IOMMU_MAPPING_CONF_S1_BYPASS;
	if (domain->ops != arm_smmu_ops.default_domain_ops)
		return -EOPNOTSUPP;

	smmu_domain = to_smmu_domain(domain);
	mutex_lock(&smmu_domain->init_mutex);
	if (!smmu_domain->smmu)
		ret = -EPERM;
	else if (smmu_domain->myron_mapping_unsupported)
		ret = -EOPNOTSUPP;
	else
		ret = smmu_domain->myron_atomic ? QCOM_IOMMU_MAPPING_CONF_ATOMIC : 0;
	mutex_unlock(&smmu_domain->init_mutex);

	return ret;
}
EXPORT_SYMBOL_GPL(qcom_iommu_get_mappings_configuration);


/*
 * The upstream S1 context is enabled when the domain is attached. There is
 * no deferred-enable mode in this implementation.
 */
int qcom_iommu_enable_s1_translation(struct iommu_domain *domain)
{
	struct arm_smmu_domain *smmu_domain;
	int ret = 0;

	if (!domain || domain->ops != arm_smmu_ops.default_domain_ops)
		return -EOPNOTSUPP;

	smmu_domain = to_smmu_domain(domain);
	mutex_lock(&smmu_domain->init_mutex);
	if (!smmu_domain->smmu)
		ret = -EPERM;
	else if (smmu_domain->stage != ARM_SMMU_DOMAIN_S1 ||
		 smmu_domain->myron_mapping_unsupported)
		ret = -EOPNOTSUPP;
	mutex_unlock(&smmu_domain->init_mutex);
	return ret;
}
EXPORT_SYMBOL_GPL(qcom_iommu_enable_s1_translation);

static int myron_smmu_domain_number(struct iommu_domain *domain, bool asid)
{
	struct arm_smmu_domain *smmu_domain;
	int ret;

	if (!domain || domain->ops != arm_smmu_ops.default_domain_ops)
		return -EOPNOTSUPP;
	smmu_domain = to_smmu_domain(domain);
	mutex_lock(&smmu_domain->init_mutex);
	ret = !smmu_domain->smmu ? -EINVAL :
		(asid ? smmu_domain->cfg.asid : smmu_domain->cfg.cbndx);
	mutex_unlock(&smmu_domain->init_mutex);
	return ret;
}

int qcom_iommu_get_context_bank_nr(struct iommu_domain *domain)
{
	return myron_smmu_domain_number(domain, false);
}
EXPORT_SYMBOL_GPL(qcom_iommu_get_context_bank_nr);

int qcom_iommu_get_asid_nr(struct iommu_domain *domain)
{
	return myron_smmu_domain_number(domain, true);
}
EXPORT_SYMBOL_GPL(qcom_iommu_get_asid_nr);

int qcom_iommu_set_secure_vmid(struct iommu_domain *domain, enum vmid vmid)
{
	struct arm_smmu_domain *smmu_domain;
	int ret = 0;

	if (!domain || domain->ops != arm_smmu_ops.default_domain_ops)
		return -EOPNOTSUPP;
	if (vmid <= 0 || vmid >= VMID_LAST || vmid == VMID_HLOS)
		return -EINVAL;
	smmu_domain = to_smmu_domain(domain);
	mutex_lock(&smmu_domain->init_mutex);
	if (smmu_domain->smmu || smmu_domain->secure_vmid != VMID_INVAL)
		ret = -EPERM;
	else
		smmu_domain->secure_vmid = vmid;
	mutex_unlock(&smmu_domain->init_mutex);
	return ret;
}
EXPORT_SYMBOL_GPL(qcom_iommu_set_secure_vmid);

int qcom_skip_tlb_management(struct device *dev, bool skip)
{
	struct iommu_domain *domain = iommu_get_domain_for_dev(dev);

	if (!domain || domain->ops != arm_smmu_ops.default_domain_ops)
		return -EOPNOTSUPP;
	WRITE_ONCE(to_smmu_domain(domain)->skip_tlb_management, skip);
	return 0;
}
EXPORT_SYMBOL_GPL(qcom_skip_tlb_management);

int qcom_iommu_set_fault_handler_irq(struct iommu_domain *domain,
				     fault_handler_irq_t handler, void *token)
{
	struct arm_smmu_domain *smmu_domain;

	if (!domain || domain->ops != arm_smmu_ops.default_domain_ops)
		return -EOPNOTSUPP;
	smmu_domain = to_smmu_domain(domain);
	mutex_lock(&smmu_domain->init_mutex);
	if (smmu_domain->fault_handler_irq) {
		mutex_unlock(&smmu_domain->init_mutex);
		return -EBUSY;
	}
	smmu_domain->fault_handler_irq_token = token;
	smp_store_release(&smmu_domain->fault_handler_irq, handler);
	mutex_unlock(&smmu_domain->init_mutex);
	return 0;
}
EXPORT_SYMBOL_GPL(qcom_iommu_set_fault_handler_irq);

int qcom_iommu_set_fault_model(struct iommu_domain *domain, int model)
{
	struct arm_smmu_domain *smmu_domain;
	int ret = 0;

	if (!domain || domain->ops != arm_smmu_ops.default_domain_ops)
		return -EOPNOTSUPP;
	if (model & ~(QCOM_IOMMU_FAULT_MODEL_NON_FATAL | QCOM_IOMMU_FAULT_MODEL_NO_CFRE |
		      QCOM_IOMMU_FAULT_MODEL_NO_STALL | QCOM_IOMMU_FAULT_MODEL_HUPCF))
		return -EINVAL;
	smmu_domain = to_smmu_domain(domain);
	mutex_lock(&smmu_domain->init_mutex);
	if (smmu_domain->smmu)
		ret = -EPERM;
	else
		smmu_domain->cfg.myron_fault_model = model;
	mutex_unlock(&smmu_domain->init_mutex);
	return ret;
}
EXPORT_SYMBOL_GPL(qcom_iommu_set_fault_model);

int qcom_iommu_get_fault_ids(struct iommu_domain *domain,
			    struct qcom_iommu_fault_ids *ids)
{
	struct arm_smmu_domain *smmu_domain;
	struct arm_smmu_device *smmu;
	u32 fsr, fsynr1;
	int idx, ret;

	if (!domain || !ids)
		return -EINVAL;
	if (domain->ops != arm_smmu_ops.default_domain_ops)
		return -EOPNOTSUPP;
	smmu_domain = to_smmu_domain(domain);
	mutex_lock(&smmu_domain->init_mutex);
	smmu = smmu_domain->smmu;
	if (!smmu) {
		ret = -EPERM;
		goto unlock;
	}
	ret = arm_smmu_rpm_get(smmu);
	if (ret < 0)
		goto unlock;
	idx = smmu_domain->cfg.cbndx;
	fsr = arm_smmu_cb_read(smmu, idx, ARM_SMMU_CB_FSR);
	if (!(fsr & ARM_SMMU_CB_FSR_FAULT)) {
		ret = -EINVAL;
	} else {
		fsynr1 = arm_smmu_cb_read(smmu, idx, ARM_SMMU_CB_FSYNR1);
		ids->bid = FIELD_GET(ARM_SMMU_FSYNR1_BID, fsynr1);
		ids->pid = FIELD_GET(ARM_SMMU_FSYNR1_PID, fsynr1);
		ids->mid = FIELD_GET(ARM_SMMU_FSYNR1_MID, fsynr1);
		ret = 0;
	}
	arm_smmu_rpm_put(smmu);
unlock:
	mutex_unlock(&smmu_domain->init_mutex);
	return ret;
}
EXPORT_SYMBOL_GPL(qcom_iommu_get_fault_ids);


struct myron_sid_power {
	struct list_head node;
	struct arm_smmu_device *smmu;
};

struct myron_sid_switch {
	enum sid_switch_direction dir;
	bool validate;
	struct list_head power;
};

/* Hold one runtime PM reference per controller until the group is switched. */
static int myron_sid_power_get(struct myron_sid_switch *request,
			       struct arm_smmu_device *smmu)
{
	struct myron_sid_power *power;
	int ret;

	list_for_each_entry(power, &request->power, node)
		if (power->smmu == smmu)
			return 0;

	power = kzalloc(sizeof(*power), GFP_KERNEL);
	if (!power)
		return -ENOMEM;
	ret = arm_smmu_rpm_get(smmu);
	if (ret < 0) {
		kfree(power);
		return ret;
	}
	power->smmu = smmu;
	list_add(&power->node, &request->power);
	return 0;
}

static bool myron_sid_power_held(struct myron_sid_switch *request,
				 struct arm_smmu_device *smmu)
{
	struct myron_sid_power *power;

	list_for_each_entry(power, &request->power, node)
		if (power->smmu == smmu)
			return true;
	return false;
}

static int myron_switch_device_sids(struct device *dev, void *data)
{
	struct myron_sid_switch *request = data;
	struct iommu_domain *domain = iommu_get_domain_for_dev(dev);
	struct arm_smmu_master_cfg *cfg;
	struct iommu_fwspec *fwspec;
	struct arm_smmu_device *smmu;
	int i, idx;

	/* Check the domain before interpreting driver-private device data. */
	if (!domain || domain->ops != arm_smmu_ops.default_domain_ops)
		return -EOPNOTSUPP;
	cfg = dev_iommu_priv_get(dev);
	fwspec = dev_iommu_fwspec_get(dev);
	if (!cfg || !fwspec || !fwspec->num_ids || !cfg->smmu ||
	    to_smmu_domain(domain)->smmu != cfg->smmu)
		return -EINVAL;
	smmu = cfg->smmu;
	if (!smmu->smrs)
		return -EOPNOTSUPP;

	mutex_lock(&smmu->stream_map_mutex);
	for_each_cfg_sme(cfg, fwspec, i, idx) {
		if (idx < 0 || idx >= smmu->num_mapping_groups ||
		    smmu->smrs[idx].pinned ||
		    (request->dir == SID_ACQUIRE &&
		     (smmu->s2crs[idx].type != S2CR_TYPE_TRANS ||
		      smmu->s2crs[idx].cbndx >= smmu->num_context_banks ||
		      !smmu->cbs[smmu->s2crs[idx].cbndx].cfg))) {
			mutex_unlock(&smmu->stream_map_mutex);
			return -EINVAL;
		}
	}
	mutex_unlock(&smmu->stream_map_mutex);
	if (request->validate)
		return myron_sid_power_get(request, smmu);
	/* A member may have joined the group between the two passes. */
	if (!myron_sid_power_held(request, smmu))
		return -EAGAIN;

	mutex_lock(&smmu->stream_map_mutex);
	/* A virtualized SMR may require its context bank to be refreshed. */
	if (request->dir == SID_ACQUIRE) {
		idx = cfg_smendx(cfg, fwspec, 0);
		arm_smmu_write_context_bank(smmu, smmu->s2crs[idx].cbndx);
	}
	for_each_cfg_sme(cfg, fwspec, i, idx) {
		smmu->smrs[idx].valid = request->dir == SID_ACQUIRE;
		arm_smmu_write_sme(smmu, idx);
	}
	wmb();
	mutex_unlock(&smmu->stream_map_mutex);
	return 0;
}

int qcom_iommu_sid_switch(struct device *dev, enum sid_switch_direction dir)
{
	struct myron_sid_switch request = { .dir = dir, .validate = true };
	struct myron_sid_power *power, *next;
	struct iommu_group *group;
	int ret;

	if (!dev || (dir != SID_ACQUIRE && dir != SID_RELEASE))
		return -EINVAL;
	group = iommu_group_get(dev);
	if (!group)
		return -ENODEV;

	/* Validate members and resume controllers before changing any entries. */
	INIT_LIST_HEAD(&request.power);
	ret = iommu_group_for_each_dev(group, &request, myron_switch_device_sids);
	if (!ret) {
		request.validate = false;
		ret = iommu_group_for_each_dev(group, &request, myron_switch_device_sids);
	}
	list_for_each_entry_safe(power, next, &request.power, node) {
		arm_smmu_rpm_put(power->smmu);
		list_del(&power->node);
		kfree(power);
	}
	iommu_group_put(group);
	return ret;
}
EXPORT_SYMBOL_GPL(qcom_iommu_sid_switch);

/* Opt-in probe diagnostics; runtime and shutdown reset paths never sleep here. */
static bool myron_reset_steps;
module_param(myron_reset_steps, bool, 0400);
MODULE_PARM_DESC(myron_reset_steps, "Pause at Myron probe reset stages for screen capture");

static void myron_reset_step(struct arm_smmu_device *smmu, bool trace,
			     const char *stage)
{
	if (!trace)
		return;
	dev_info(smmu->dev, "MYRON RESET: %s (10 seconds)\n", stage);
	msleep(10000);
}

static void arm_smmu_device_reset(struct arm_smmu_device *smmu, bool trace)
{
	int i;
	u32 reg;

	myron_reset_step(smmu, trace, "enter");
	/* clear global FSR */
	reg = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_sGFSR);
	arm_smmu_gr0_write(smmu, ARM_SMMU_GR0_sGFSR, reg);

	/*
	 * Reset stream mapping groups: Initial values mark all SMRn as
	 * invalid and all S2CRn as bypass unless overridden.
	 */
	for (i = 0; i < smmu->num_mapping_groups; ++i)
		arm_smmu_write_sme(smmu, i);

	myron_reset_step(smmu, trace, "streams written");
	/* Make sure all context banks are disabled and clear CB_FSR  */
	for (i = 0; i < smmu->num_context_banks; ++i) {
		if (test_bit(i, smmu->boot_context_map))
			continue;
		arm_smmu_write_context_bank(smmu, i);
		arm_smmu_cb_write(smmu, i, ARM_SMMU_CB_FSR, ARM_SMMU_CB_FSR_FAULT);
	}

	myron_reset_step(smmu, trace, "context banks written");
	/* Invalidate the TLB, just in case */
	arm_smmu_gr0_write(smmu, ARM_SMMU_GR0_TLBIALLH, QCOM_DUMMY_VAL);
	arm_smmu_gr0_write(smmu, ARM_SMMU_GR0_TLBIALLNSNH, QCOM_DUMMY_VAL);

	reg = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_sCR0);

	/* Enable fault reporting */
	reg |= (ARM_SMMU_sCR0_GFRE | ARM_SMMU_sCR0_GFIE |
		ARM_SMMU_sCR0_GCFGFRE | ARM_SMMU_sCR0_GCFGFIE);

	/* Disable TLB broadcasting. */
	reg |= (ARM_SMMU_sCR0_VMIDPNE | ARM_SMMU_sCR0_PTM);

	/* Enable client access, handling unmatched streams as appropriate */
	reg &= ~ARM_SMMU_sCR0_CLIENTPD;
	if (disable_bypass)
		reg |= ARM_SMMU_sCR0_USFCFG;
	else
		reg &= ~ARM_SMMU_sCR0_USFCFG;

	/* Disable forced broadcasting */
	reg &= ~ARM_SMMU_sCR0_FB;

	/* Don't upgrade barriers */
	reg &= ~(ARM_SMMU_sCR0_BSU);

	if (smmu->features & ARM_SMMU_FEAT_VMID16)
		reg |= ARM_SMMU_sCR0_VMID16EN;

	if (smmu->features & ARM_SMMU_FEAT_EXIDS)
		reg |= ARM_SMMU_sCR0_EXIDENABLE;

	myron_reset_step(smmu, trace, "before implementation reset");
	if (smmu->impl && smmu->impl->reset)
		smmu->impl->reset(smmu);

	myron_reset_step(smmu, trace, "implementation reset returned");
	/* Push the button */
	arm_smmu_tlb_sync_global(smmu);
	arm_smmu_gr0_write(smmu, ARM_SMMU_GR0_sCR0, reg);
	myron_reset_step(smmu, trace, "reset complete");
}

static int arm_smmu_id_size_to_bits(int size)
{
	switch (size) {
	case 0:
		return 32;
	case 1:
		return 36;
	case 2:
		return 40;
	case 3:
		return 42;
	case 4:
		return 44;
	case 5:
	default:
		return 48;
	}
}

static int arm_smmu_device_cfg_probe(struct arm_smmu_device *smmu)
{
	unsigned int size;
	u32 id;
	bool cttw_reg, cttw_fw = smmu->features & ARM_SMMU_FEAT_COHERENT_WALK;
	int i, ret;

	dev_notice(smmu->dev, "probing hardware configuration...\n");
	dev_notice(smmu->dev, "SMMUv%d with:\n",
			smmu->version == ARM_SMMU_V2 ? 2 : 1);

	/* ID0 */
	id = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_ID0);

	/* Restrict available stages based on module parameter */
	if (force_stage == 1)
		id &= ~(ARM_SMMU_ID0_S2TS | ARM_SMMU_ID0_NTS);
	else if (force_stage == 2)
		id &= ~(ARM_SMMU_ID0_S1TS | ARM_SMMU_ID0_NTS);

	if (id & ARM_SMMU_ID0_S1TS) {
		smmu->features |= ARM_SMMU_FEAT_TRANS_S1;
		dev_notice(smmu->dev, "\tstage 1 translation\n");
	}

	if (id & ARM_SMMU_ID0_S2TS) {
		smmu->features |= ARM_SMMU_FEAT_TRANS_S2;
		dev_notice(smmu->dev, "\tstage 2 translation\n");
	}

	if (id & ARM_SMMU_ID0_NTS) {
		smmu->features |= ARM_SMMU_FEAT_TRANS_NESTED;
		dev_notice(smmu->dev, "\tnested translation\n");
	}

	if (!(smmu->features &
		(ARM_SMMU_FEAT_TRANS_S1 | ARM_SMMU_FEAT_TRANS_S2))) {
		dev_err(smmu->dev, "\tno translation support!\n");
		return -ENODEV;
	}

	if ((id & ARM_SMMU_ID0_S1TS) &&
	    ((smmu->version < ARM_SMMU_V2) || !(id & ARM_SMMU_ID0_ATOSNS))) {
		smmu->features |= ARM_SMMU_FEAT_TRANS_OPS;
		dev_notice(smmu->dev, "\taddress translation ops\n");
	}

	/*
	 * In order for DMA API calls to work properly, we must defer to what
	 * the FW says about coherency, regardless of what the hardware claims.
	 * Fortunately, this also opens up a workaround for systems where the
	 * ID register value has ended up configured incorrectly.
	 */
	cttw_reg = !!(id & ARM_SMMU_ID0_CTTW);
	if (cttw_fw || cttw_reg)
		dev_notice(smmu->dev, "\t%scoherent table walk\n",
			   cttw_fw ? "" : "non-");
	if (cttw_fw != cttw_reg)
		dev_notice(smmu->dev,
			   "\t(IDR0.CTTW overridden by FW configuration)\n");

	/* Max. number of entries we have for stream matching/indexing */
	if (smmu->version == ARM_SMMU_V2 && id & ARM_SMMU_ID0_EXIDS) {
		smmu->features |= ARM_SMMU_FEAT_EXIDS;
		size = 1 << 16;
	} else {
		size = 1 << FIELD_GET(ARM_SMMU_ID0_NUMSIDB, id);
	}
	smmu->streamid_mask = size - 1;
	if (id & ARM_SMMU_ID0_SMS) {
		smmu->features |= ARM_SMMU_FEAT_STREAM_MATCH;
		size = FIELD_GET(ARM_SMMU_ID0_NUMSMRG, id);
		if (size == 0) {
			dev_err(smmu->dev,
				"stream-matching supported, but no SMRs present!\n");
			return -ENODEV;
		}

		/* Zero-initialised to mark as invalid */
		smmu->smrs = devm_kcalloc(smmu->dev, size, sizeof(*smmu->smrs),
					  GFP_KERNEL);
		if (!smmu->smrs)
			return -ENOMEM;

		dev_notice(smmu->dev,
			   "\tstream matching with %u register groups", size);
	}
	/* s2cr->type == 0 means translation, so initialise explicitly */
	smmu->s2crs = devm_kmalloc_array(smmu->dev, size, sizeof(*smmu->s2crs),
					 GFP_KERNEL);
	if (!smmu->s2crs)
		return -ENOMEM;
	for (i = 0; i < size; i++)
		smmu->s2crs[i] = s2cr_init_val;

	smmu->num_mapping_groups = size;
	mutex_init(&smmu->stream_map_mutex);
	spin_lock_init(&smmu->global_sync_lock);

	if (smmu->version < ARM_SMMU_V2 ||
	    !(id & ARM_SMMU_ID0_PTFS_NO_AARCH32)) {
		smmu->features |= ARM_SMMU_FEAT_FMT_AARCH32_L;
		if (!(id & ARM_SMMU_ID0_PTFS_NO_AARCH32S))
			smmu->features |= ARM_SMMU_FEAT_FMT_AARCH32_S;
	}

	/* ID1 */
	id = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_ID1);
	smmu->pgshift = (id & ARM_SMMU_ID1_PAGESIZE) ? 16 : 12;

	/* Check for size mismatch of SMMU address space from mapped region */
	size = 1 << (FIELD_GET(ARM_SMMU_ID1_NUMPAGENDXB, id) + 1);
	if (smmu->numpage != 2 * size << smmu->pgshift)
		dev_warn(smmu->dev,
			"SMMU address space size (0x%x) differs from mapped region size (0x%x)!\n",
			2 * size << smmu->pgshift, smmu->numpage);
	/* Now properly encode NUMPAGE to subsequently derive SMMU_CB_BASE */
	smmu->numpage = size;

	smmu->num_s2_context_banks = FIELD_GET(ARM_SMMU_ID1_NUMS2CB, id);
	smmu->num_context_banks = FIELD_GET(ARM_SMMU_ID1_NUMCB, id);
	if (smmu->num_s2_context_banks > smmu->num_context_banks) {
		dev_err(smmu->dev, "impossible number of S2 context banks!\n");
		return -ENODEV;
	}
	dev_notice(smmu->dev, "\t%u context banks (%u stage-2 only)\n",
		   smmu->num_context_banks, smmu->num_s2_context_banks);
	smmu->cbs = devm_kcalloc(smmu->dev, smmu->num_context_banks,
				 sizeof(*smmu->cbs), GFP_KERNEL);
	if (!smmu->cbs)
		return -ENOMEM;

	/* ID2 */
	id = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_ID2);
	size = arm_smmu_id_size_to_bits(FIELD_GET(ARM_SMMU_ID2_IAS, id));
	smmu->ipa_size = size;

	/* The output mask is also applied for bypass */
	size = arm_smmu_id_size_to_bits(FIELD_GET(ARM_SMMU_ID2_OAS, id));
	smmu->pa_size = size;

	if (id & ARM_SMMU_ID2_VMID16)
		smmu->features |= ARM_SMMU_FEAT_VMID16;

	/*
	 * What the page table walker can address actually depends on which
	 * descriptor format is in use, but since a) we don't know that yet,
	 * and b) it can vary per context bank, this will have to do...
	 */
	if (dma_set_mask_and_coherent(smmu->dev, DMA_BIT_MASK(size)))
		dev_warn(smmu->dev,
			 "failed to set DMA mask for table walker\n");

	if (smmu->version < ARM_SMMU_V2) {
		smmu->va_size = smmu->ipa_size;
		if (smmu->version == ARM_SMMU_V1_64K)
			smmu->features |= ARM_SMMU_FEAT_FMT_AARCH64_64K;
	} else {
		size = FIELD_GET(ARM_SMMU_ID2_UBS, id);
		smmu->va_size = arm_smmu_id_size_to_bits(size);
		if (id & ARM_SMMU_ID2_PTFS_4K)
			smmu->features |= ARM_SMMU_FEAT_FMT_AARCH64_4K;
		if (id & ARM_SMMU_ID2_PTFS_16K)
			smmu->features |= ARM_SMMU_FEAT_FMT_AARCH64_16K;
		if (id & ARM_SMMU_ID2_PTFS_64K)
			smmu->features |= ARM_SMMU_FEAT_FMT_AARCH64_64K;
	}

	if (smmu->impl && smmu->impl->cfg_probe) {
		ret = smmu->impl->cfg_probe(smmu);
		if (ret)
			return ret;
	}

	/* Now we've corralled the various formats, what'll it do? */
	if (smmu->features & ARM_SMMU_FEAT_FMT_AARCH32_S)
		smmu->pgsize_bitmap |= SZ_4K | SZ_64K | SZ_1M | SZ_16M;
	if (smmu->features &
	    (ARM_SMMU_FEAT_FMT_AARCH32_L | ARM_SMMU_FEAT_FMT_AARCH64_4K))
		smmu->pgsize_bitmap |= SZ_4K | SZ_2M | SZ_1G;
	if (smmu->features & ARM_SMMU_FEAT_FMT_AARCH64_16K)
		smmu->pgsize_bitmap |= SZ_16K | SZ_32M;
	if (smmu->features & ARM_SMMU_FEAT_FMT_AARCH64_64K)
		smmu->pgsize_bitmap |= SZ_64K | SZ_512M;

	dev_notice(smmu->dev, "\tSupported page sizes: 0x%08lx\n",
		   smmu->pgsize_bitmap);


	if (smmu->features & ARM_SMMU_FEAT_TRANS_S1)
		dev_notice(smmu->dev, "\tStage-1: %lu-bit VA -> %lu-bit IPA\n",
			   smmu->va_size, smmu->ipa_size);

	if (smmu->features & ARM_SMMU_FEAT_TRANS_S2)
		dev_notice(smmu->dev, "\tStage-2: %lu-bit IPA -> %lu-bit PA\n",
			   smmu->ipa_size, smmu->pa_size);

	return 0;
}

struct arm_smmu_match_data {
	enum arm_smmu_arch_version version;
	enum arm_smmu_implementation model;
};

#define ARM_SMMU_MATCH_DATA(name, ver, imp)	\
static const struct arm_smmu_match_data name = { .version = ver, .model = imp }

ARM_SMMU_MATCH_DATA(smmu_generic_v1, ARM_SMMU_V1, GENERIC_SMMU);
ARM_SMMU_MATCH_DATA(smmu_generic_v2, ARM_SMMU_V2, GENERIC_SMMU);
ARM_SMMU_MATCH_DATA(arm_mmu401, ARM_SMMU_V1_64K, GENERIC_SMMU);
ARM_SMMU_MATCH_DATA(arm_mmu500, ARM_SMMU_V2, ARM_MMU500);
ARM_SMMU_MATCH_DATA(cavium_smmuv2, ARM_SMMU_V2, CAVIUM_SMMUV2);
ARM_SMMU_MATCH_DATA(qcom_smmuv2, ARM_SMMU_V2, QCOM_SMMUV2);
ARM_SMMU_MATCH_DATA(qcom_qsmmuv500, ARM_SMMU_V2, QCOM_SMMUV2);

static const struct of_device_id arm_smmu_of_match[] = {
	{ .compatible = "arm,smmu-v1", .data = &smmu_generic_v1 },
	{ .compatible = "arm,smmu-v2", .data = &smmu_generic_v2 },
	{ .compatible = "arm,mmu-400", .data = &smmu_generic_v1 },
	{ .compatible = "arm,mmu-401", .data = &arm_mmu401 },
	{ .compatible = "arm,mmu-500", .data = &arm_mmu500 },
	{ .compatible = "cavium,smmu-v2", .data = &cavium_smmuv2 },
	{ .compatible = "nvidia,smmu-500", .data = &arm_mmu500 },
	{ .compatible = "qcom,smmu-v2", .data = &qcom_smmuv2 },
	{ .compatible = "qcom,qsmmu-v500", .data = &qcom_qsmmuv500 },
	{ },
};
MODULE_DEVICE_TABLE(of, arm_smmu_of_match);

#ifdef CONFIG_ACPI
static int acpi_smmu_get_data(u32 model, struct arm_smmu_device *smmu)
{
	int ret = 0;

	switch (model) {
	case ACPI_IORT_SMMU_V1:
	case ACPI_IORT_SMMU_CORELINK_MMU400:
		smmu->version = ARM_SMMU_V1;
		smmu->model = GENERIC_SMMU;
		break;
	case ACPI_IORT_SMMU_CORELINK_MMU401:
		smmu->version = ARM_SMMU_V1_64K;
		smmu->model = GENERIC_SMMU;
		break;
	case ACPI_IORT_SMMU_V2:
		smmu->version = ARM_SMMU_V2;
		smmu->model = GENERIC_SMMU;
		break;
	case ACPI_IORT_SMMU_CORELINK_MMU500:
		smmu->version = ARM_SMMU_V2;
		smmu->model = ARM_MMU500;
		break;
	case ACPI_IORT_SMMU_CAVIUM_THUNDERX:
		smmu->version = ARM_SMMU_V2;
		smmu->model = CAVIUM_SMMUV2;
		break;
	default:
		ret = -ENODEV;
	}

	return ret;
}

static int arm_smmu_device_acpi_probe(struct arm_smmu_device *smmu,
				      u32 *global_irqs, u32 *pmu_irqs)
{
	struct device *dev = smmu->dev;
	struct acpi_iort_node *node =
		*(struct acpi_iort_node **)dev_get_platdata(dev);
	struct acpi_iort_smmu *iort_smmu;
	int ret;

	/* Retrieve SMMU1/2 specific data */
	iort_smmu = (struct acpi_iort_smmu *)node->node_data;

	ret = acpi_smmu_get_data(iort_smmu->model, smmu);
	if (ret < 0)
		return ret;

	/* Ignore the configuration access interrupt */
	*global_irqs = 1;
	*pmu_irqs = 0;

	if (iort_smmu->flags & ACPI_IORT_SMMU_COHERENT_WALK)
		smmu->features |= ARM_SMMU_FEAT_COHERENT_WALK;

	return 0;
}
#else
static inline int arm_smmu_device_acpi_probe(struct arm_smmu_device *smmu,
					     u32 *global_irqs, u32 *pmu_irqs)
{
	return -ENODEV;
}
#endif

static int arm_smmu_device_dt_probe(struct arm_smmu_device *smmu,
				    u32 *global_irqs, u32 *pmu_irqs)
{
	const struct arm_smmu_match_data *data;
	struct device *dev = smmu->dev;
	bool legacy_binding;

	if (of_property_read_u32(dev->of_node, "#global-interrupts", global_irqs))
		return dev_err_probe(dev, -ENODEV,
				     "missing #global-interrupts property\n");
	*pmu_irqs = 0;

	data = of_device_get_match_data(dev);
	smmu->version = data->version;
	smmu->model = data->model;

	legacy_binding = of_find_property(dev->of_node, "mmu-masters", NULL);
	if (legacy_binding && !using_generic_binding) {
		if (!using_legacy_binding) {
			pr_notice("deprecated \"mmu-masters\" DT property in use; %s support unavailable\n",
				  IS_ENABLED(CONFIG_ARM_SMMU_LEGACY_DT_BINDINGS) ? "DMA API" : "SMMU");
		}
		using_legacy_binding = true;
	} else if (!legacy_binding && !using_legacy_binding) {
		using_generic_binding = true;
	} else {
		dev_err(dev, "not probing due to mismatched DT properties\n");
		return -ENODEV;
	}

	if (of_dma_is_coherent(dev->of_node))
		smmu->features |= ARM_SMMU_FEAT_COHERENT_WALK;

	return 0;
}

/*
 * Preserve the firmware routes listed in qcom,handoff-smrs. Based on
 * arm_smmu_handoff_cbs in the Qualcomm SM8850 kernel (GPL-2.0-only).
 * Keep their context banks reserved for the lifetime of the controller.
 */
static int arm_smmu_qsmmu_handoff(struct arm_smmu_device *smmu)
{
	struct device_node *np = smmu->dev->of_node;
	int n, i, j, count = 0;
	bool exids;

	if (!of_device_is_compatible(np, "qcom,qsmmu-v500") ||
	    !of_find_property(np, "qcom,handoff-smrs", NULL))
		return 0;
	n = of_property_count_u32_elems(np, "qcom,handoff-smrs");
	if (n < 0 || n % 2 || !smmu->smrs)
		return -EINVAL;
	exids = (smmu->features & ARM_SMMU_FEAT_EXIDS) &&
		(arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_sCR0) & ARM_SMMU_sCR0_EXIDENABLE);
	for (i = 0; i < smmu->num_mapping_groups; i++) {
		u32 smr = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_SMR(i));
		u32 route = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_S2CR(i));
		u32 id, mask;

		if (exids ? !(route & ARM_SMMU_S2CR_EXIDVALID) : !(smr & ARM_SMMU_SMR_VALID))
			continue;
		id = FIELD_GET(ARM_SMMU_SMR_ID, smr);
		mask = FIELD_GET(ARM_SMMU_SMR_MASK, smr & ~ARM_SMMU_SMR_VALID);
		for (j = 0; j < n; j += 2) {
			u32 wanted, ignore, type, cb;

			if (of_property_read_u32_index(np, "qcom,handoff-smrs", j, &wanted) ||
			    of_property_read_u32_index(np, "qcom,handoff-smrs", j + 1, &ignore))
				return -EINVAL;
			if ((ignore & mask) != mask || ((wanted ^ id) & ~ignore))
				continue;
			type = FIELD_GET(ARM_SMMU_S2CR_TYPE, route);
			cb = FIELD_GET(ARM_SMMU_S2CR_CBNDX, route);
			if (type == S2CR_TYPE_TRANS) {
				if (cb >= smmu->num_context_banks)
					return -EINVAL;
				set_bit(cb, smmu->context_map);
				set_bit(cb, smmu->boot_context_map);
			}
			smmu->smrs[i].id = id;
			smmu->smrs[i].mask = mask;
			smmu->smrs[i].valid = true;
			smmu->smrs[i].pinned = true;
			smmu->s2crs[i].type = type;
			smmu->s2crs[i].cbndx = cb;
			smmu->s2crs[i].privcfg = FIELD_GET(ARM_SMMU_S2CR_PRIVCFG, route);
			count++;
			break;
		}
	}
	dev_notice(smmu->dev, "preserved %d QSMMU firmware routes\n", count);
	return 0;
}

static void arm_smmu_rmr_install_bypass_smr(struct arm_smmu_device *smmu)
{
	struct list_head rmr_list;
	struct iommu_resv_region *e;
	int idx, cnt = 0;
	u32 reg;

	INIT_LIST_HEAD(&rmr_list);
	iort_get_rmr_sids(dev_fwnode(smmu->dev), &rmr_list);
	if (list_empty(&rmr_list)) {
		iort_put_rmr_sids(dev_fwnode(smmu->dev), &rmr_list);
		return;
	}

	/*
	 * Rather than trying to look at existing mappings that
	 * are setup by the firmware and then invalidate the ones
	 * that do no have matching RMR entries, just disable the
	 * SMMU until it gets enabled again in the reset routine.
	 */
	reg = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_sCR0);
	reg |= ARM_SMMU_sCR0_CLIENTPD;
	arm_smmu_gr0_write(smmu, ARM_SMMU_GR0_sCR0, reg);

	list_for_each_entry(e, &rmr_list, list) {
		struct iommu_iort_rmr_data *rmr;
		int i;

		rmr = container_of(e, struct iommu_iort_rmr_data, rr);
		for (i = 0; i < rmr->num_sids; i++) {
			idx = arm_smmu_find_sme(smmu, rmr->sids[i], ~0);
			if (idx < 0)
				continue;

			if (smmu->s2crs[idx].count == 0) {
				smmu->smrs[idx].id = rmr->sids[i];
				smmu->smrs[idx].mask = 0;
				smmu->smrs[idx].valid = true;
			}
			smmu->s2crs[idx].count++;
			smmu->s2crs[idx].type = S2CR_TYPE_BYPASS;
			smmu->s2crs[idx].privcfg = S2CR_PRIVCFG_DEFAULT;

			cnt++;
		}
	}

	dev_notice(smmu->dev, "\tpreserved %d boot mapping%s\n", cnt,
		   str_plural(cnt));
	iort_put_rmr_sids(dev_fwnode(smmu->dev), &rmr_list);
}

#ifdef CONFIG_OF_SIMPLEFB_EARLYCON
static bool myron_screen_pause;
module_param(myron_screen_pause, bool, 0400);
MODULE_PARM_DESC(myron_screen_pause,
		 "Pause once before the myron APSS SMMU boot handoff");

/* Only inspect routes dedicated to the two non-secure display stream IDs. */
static int myron_display_slot(struct arm_smmu_device *smmu, u16 sid)
{
	int slot = -ENOENT;
	unsigned int i;

	for (i = 0; i < smmu->num_mapping_groups; i++) {
		const struct arm_smmu_smr *smr = &smmu->smrs[i];

		if (!smr->valid || ((smr->id ^ sid) & ~smr->mask))
			continue;
		if (slot != -ENOENT)
			return -EEXIST;
		if (smr->mask & ~0x2)
			slot = -ERANGE;
		else if (i >= 128)
			slot = -EOPNOTSUPP;
		else
			slot = i;
	}
	return slot;
}

static void myron_log_display_slot(struct arm_smmu_device *smmu, const char *sid,
				   int slot, u32 scr0)
{
	static const char * const types[] = { "TRANS", "BYPASS", "FAULT", "UNKNOWN" };
	char bank[16] = "";
	u32 route, type;
	bool exids;

	if (slot < 0) {
		const char *why = "no match";

		if (slot == -EEXIST)
			why = "multiple matches";
		else if (slot == -ERANGE)
			why = "wider mask";
		else if (slot == -EOPNOTSUPP)
			why = "outside safe register range";
		dev_info(smmu->dev, "MYRON display SID %s UNKNOWN (%s, %u usable slots)\n",
			 sid, why, smmu->num_mapping_groups);
		return;
	}

	route = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_S2CR(slot));
	exids = (smmu->features & ARM_SMMU_FEAT_EXIDS) &&
		(scr0 & ARM_SMMU_sCR0_EXIDENABLE);
	if (exids && !(route & ARM_SMMU_S2CR_EXIDVALID)) {
		dev_info(smmu->dev, "MYRON display SID %s UNKNOWN (slot %d no longer valid)\n",
			 sid, slot);
		return;
	}

	type = FIELD_GET(ARM_SMMU_S2CR_TYPE, route);
	if (type == S2CR_TYPE_TRANS)
		scnprintf(bank, sizeof(bank), " CB=%u", (u32)FIELD_GET(ARM_SMMU_S2CR_CBNDX, route));
	dev_info(smmu->dev, "MYRON display SID %s slot=%d S2CR=%s%s raw=%#x CLIENTPD=%u\n",
		 sid, slot, types[type], bank, route, !!(scr0 & ARM_SMMU_sCR0_CLIENTPD));
}

static void myron_log_display_routes(struct arm_smmu_device *smmu)
{
	struct device_node *np = smmu->dev->of_node;
	u32 handoff[2], scr0 = 0;
	int slot800, slot802;

	if (!smmu->smrs || of_property_count_u32_elems(np, "qcom,handoff-smrs") != 2 ||
	    of_property_read_u32_array(np, "qcom,handoff-smrs", handoff, ARRAY_SIZE(handoff)) ||
	    handoff[0] != 0x800 || handoff[1] != 2) {
		dev_info(smmu->dev, "MYRON display SID 800/802 UNKNOWN (no matching handoff)\n");
		return;
	}

	slot800 = myron_display_slot(smmu, 0x800);
	slot802 = myron_display_slot(smmu, 0x802);
	if (slot800 >= 0 || slot802 >= 0)
		scr0 = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_sCR0);
	if (slot800 == slot802) {
		myron_log_display_slot(smmu, "800/802", slot800, scr0);
	} else {
		myron_log_display_slot(smmu, "800", slot800, scr0);
		myron_log_display_slot(smmu, "802", slot802, scr0);
	}
}

/* Match the diagnostic DT and the original display client's IOVA reservation. */
static struct device_node *myron_scanout_master(struct arm_smmu_device *smmu)
{
	struct device_node *fb __free(device_node) =
		of_get_compatible_child(of_chosen, "simple-framebuffer");
	struct device_node *display __free(device_node) = of_parse_phandle(fb, "display", 0);
	struct device_node *pool __free(device_node) =
		of_find_node_by_path("/reserved-memory/splash_region");
	struct device_node *master __free(device_node) =
		of_find_node_by_path("/soc/qcom,smmu_sde_unsec_cb");
	struct device_node *partition __free(device_node) =
		of_parse_phandle(master, "memory-region", 0);
	struct resource res;
	u32 spec[3], handoff[2], maps[15], connector, width, height, stride;
	const char *format, *label;

	if ((!of_machine_is_compatible("qcom,canoe") && !of_machine_is_compatible("qcom,canoep")) ||
	    !of_device_is_available(display) || !of_device_is_compatible(display, "qcom,sde-kms") ||
	    of_address_to_resource(display, 0, &res) || res.start != 0x9800000 ||
	    !of_device_is_available(fb) || !pool || !of_device_is_available(master) ||
	    !of_device_is_compatible(master, "qcom,smmu_sde_unsec") ||
	    of_address_to_resource(fb, 0, &res) || res.start != MYRON_SPLASH_BASE ||
	    resource_size(&res) != MYRON_SPLASH_BYTES ||
	    of_property_read_u32(fb, "width", &width) || width != 1200 ||
	    of_property_read_u32(fb, "height", &height) || height != 2608 ||
	    of_property_read_u32(fb, "stride", &stride) || stride != 4800 ||
	    of_property_read_string(fb, "format", &format) || strcmp(format, "x8r8g8b8"))
		return NULL;
	if (!of_property_present(pool, "no-map") || of_property_present(pool, "reusable") ||
	    of_property_read_string(pool, "label", &label) || strcmp(label, "cont_splash_region") ||
	    of_address_to_resource(pool, 0, &res) || res.start != MYRON_SPLASH_BASE ||
	    resource_size(&res) != MYRON_SPLASH_POOL)
		return NULL;
	if (!of_property_present(master, "qcom,iommu-earlymap") ||
	    of_property_read_u32_index(display, "connectors", 1, &connector) ||
	    connector != master->phandle ||
	    of_property_count_u32_elems(smmu->dev->of_node, "qcom,handoff-smrs") != 2 ||
	    of_property_read_u32_array(smmu->dev->of_node, "qcom,handoff-smrs", handoff, 2) ||
	    handoff[0] != 0x800 || handoff[1] != 2 ||
	    of_property_count_u32_elems(master, "iommus") != 3 ||
	    of_property_read_u32_array(master, "iommus", spec, 3) ||
	    spec[0] != smmu->dev->of_node->phandle || spec[1] != 0x800 || spec[2] != 2 ||
	    !partition || of_property_present(partition, "reg") ||
	    of_property_count_u32_elems(partition, "iommu-addresses") != ARRAY_SIZE(maps) ||
	    of_property_read_u32_array(partition, "iommu-addresses", maps, ARRAY_SIZE(maps)))
		return NULL;
	/* This stock board uses two address and two size cells in each tuple. */
	if (maps[5] != master->phandle || maps[6] || maps[7] != MYRON_SPLASH_BASE ||
	    maps[8] || maps[9] != MYRON_SPLASH_POOL)
		return NULL;
	return of_node_get(master);
}

static int myron_prepare_splash(struct arm_smmu_device *smmu)
{
	struct device_node *master __free(device_node) = myron_scanout_master(smmu);
	struct myron_splash_domain *splash;
	struct io_pgtable_cfg cfg = {
		.pgsize_bitmap = SZ_4K,
		.ias = smmu->va_size,
		.oas = smmu->ipa_size,
		.coherent_walk = smmu->features & ARM_SMMU_FEAT_COHERENT_WALK,
		.iommu_dev = smmu->dev,
	};
	struct arm_smmu_domain *d;
	u32 scr0, route;
	unsigned int i;
	int ret;

	if (!master)
		return dev_err_probe(smmu->dev, -ENODEV, "MYRON display: board or splash DT mismatch\n");
	if (!smmu->smrs ||
	    (smmu->num_mapping_groups != 115 && smmu->num_mapping_groups != 116) ||
	    smmu->num_context_banks <= MYRON_DISPLAY_CB ||
	    smmu->num_s2_context_banks > MYRON_DISPLAY_CB ||
	    !(smmu->features & ARM_SMMU_FEAT_TRANS_S1) ||
	    !(smmu->features & ARM_SMMU_FEAT_FMT_AARCH64_4K))
		return dev_err_probe(smmu->dev, -ENODEV, "MYRON display: unsupported SMMU layout\n");
	if (myron_display_slot(smmu, 0x800) != MYRON_DISPLAY_SLOT ||
	    myron_display_slot(smmu, 0x802) != MYRON_DISPLAY_SLOT)
		return dev_err_probe(smmu->dev, -ENODEV, "MYRON display: stream slot changed\n");
	scr0 = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_sCR0);
	/* Only adopt the exact pre-reset stream encoding seen on the handset. */
	if (scr0 & (ARM_SMMU_sCR0_CLIENTPD | ARM_SMMU_sCR0_EXIDENABLE) ||
	    arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_S2CR(MYRON_DISPLAY_SLOT)) != MYRON_DISPLAY_CB)
		return dev_err_probe(smmu->dev, -ENODEV, "MYRON display: firmware route changed\n");
	for (i = 0; i < smmu->num_mapping_groups; ++i) {
		if (!smmu->smrs[i].valid || i == MYRON_DISPLAY_SLOT)
			continue;
		route = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_S2CR(i));
		if (FIELD_GET(ARM_SMMU_S2CR_TYPE, route) == S2CR_TYPE_TRANS &&
		    FIELD_GET(ARM_SMMU_S2CR_CBNDX, route) == MYRON_DISPLAY_CB)
			return dev_err_probe(smmu->dev, -EBUSY, "MYRON display: CB2 shared by firmware\n");
	}
	if (test_bit(MYRON_DISPLAY_CB, smmu->context_map))
		return dev_err_probe(smmu->dev, -EBUSY, "MYRON display: CB2 already allocated\n");

	splash = devm_kzalloc(smmu->dev, sizeof(*splash), GFP_KERNEL);
	if (!splash)
		return -ENOMEM;
	d = &splash->domain;
	d->smmu = smmu;
	d->stage = ARM_SMMU_DOMAIN_S1;
	d->cfg.fmt = ARM_SMMU_CTX_FMT_AARCH64;
	d->cfg.cbar = CBAR_TYPE_S1_TRANS_S2_BYPASS;
	d->cfg.cbndx = MYRON_DISPLAY_CB;
	d->cfg.asid = MYRON_DISPLAY_CB;
	spin_lock_init(&d->cb_lock);
	/* This table is immutable while live. Teardown drains the context first. */
	d->pgtbl_ops = alloc_io_pgtable_ops(ARM_64_LPAE_S1, &cfg, NULL);
	if (!d->pgtbl_ops)
		return -ENOMEM;
	ret = myron_map_scanout(d->pgtbl_ops);
	if (ret) {
		free_io_pgtable_ops(d->pgtbl_ops);
		return dev_err_probe(smmu->dev, ret, "MYRON display: scanout table verification failed\n");
	}
	splash->master = of_node_get(master);
	smmu->myron_splash = splash;
	set_bit(MYRON_DISPLAY_CB, smmu->context_map);
	smmu->s2crs[MYRON_DISPLAY_SLOT].type = S2CR_TYPE_TRANS;
	smmu->s2crs[MYRON_DISPLAY_SLOT].privcfg = S2CR_PRIVCFG_DEFAULT;
	smmu->s2crs[MYRON_DISPLAY_SLOT].cbndx = MYRON_DISPLAY_CB;
	/* Stage only: the existing reset writes the new bank under CLIENTPD. */
	arm_smmu_init_context_bank(d, &cfg);
	dev_info(smmu->dev, "MYRON display: CB2 scanout table ready, 3057 pages RO/XN\n");
	return 0;
}

/* Called with controller clocks enabled, before freeing any table memory. */
static void myron_release_splash(struct arm_smmu_device *smmu)
{
	struct myron_splash_domain *splash = smmu->myron_splash;
	struct arm_smmu_s2cr *s2cr;

	if (!splash)
		return;
	s2cr = &smmu->s2crs[MYRON_DISPLAY_SLOT];
	if (s2cr->type == S2CR_TYPE_TRANS && s2cr->cbndx == MYRON_DISPLAY_CB) {
		s2cr->type = S2CR_TYPE_FAULT;
		arm_smmu_write_s2cr(smmu, MYRON_DISPLAY_SLOT);
	}
	smmu->cbs[MYRON_DISPLAY_CB].cfg = NULL;
	arm_smmu_write_context_bank(smmu, MYRON_DISPLAY_CB);
	arm_smmu_tlb_inv_context_s1(&splash->domain);
	free_io_pgtable_ops(splash->domain.pgtbl_ops);
	clear_bit(MYRON_DISPLAY_CB, smmu->context_map);
	of_node_put(splash->master);
	smmu->myron_splash = NULL;
}

static int arm_smmu_myron_screen_pause(struct arm_smmu_device *smmu)
{
	static atomic_t used = ATOMIC_INIT(0);
	struct device_node *fb;
	bool active;

	if ((!myron_screen_pause && !myron_splash_map) || smmu->ioaddr != 0x15000000)
		return false;
	/* Both Myron DT profiles use the same validated display stream. */
	if (!of_device_is_compatible(smmu->dev->of_node, "qcom,qsmmu-v500") &&
	    !of_device_is_compatible(smmu->dev->of_node, "qcom,kaanapali-smmu-500"))
		return false;

	fb = of_get_compatible_child(of_chosen, "simple-framebuffer");
	active = of_device_is_available(fb);
	of_node_put(fb);
	if (!active)
		return myron_splash_map ? -ENODEV : 0;
	if (!myron_splash_map && atomic_cmpxchg(&used, 0, 1))
		return 0;

	myron_log_display_routes(smmu);
	if (myron_splash_map) {
		int ret = myron_prepare_splash(smmu);

		if (ret)
			return ret;
	}
	return myron_screen_pause;
}
#else
static void myron_release_splash(struct arm_smmu_device *smmu) {}

static int arm_smmu_myron_screen_pause(struct arm_smmu_device *smmu)
{
	return false;
}
#endif

static int arm_smmu_device_probe(struct platform_device *pdev)
{
	struct resource *res;
	struct arm_smmu_device *smmu;
	struct device *dev = &pdev->dev;
	int num_irqs, i, err, screen_pause;
	u32 global_irqs, pmu_irqs;
	irqreturn_t (*global_fault)(int irq, void *dev);

	smmu = devm_kzalloc(dev, sizeof(*smmu), GFP_KERNEL);
	if (!smmu) {
		dev_err(dev, "failed to allocate arm_smmu_device\n");
		return -ENOMEM;
	}
	smmu->dev = dev;

	if (dev->of_node)
		err = arm_smmu_device_dt_probe(smmu, &global_irqs, &pmu_irqs);
	else
		err = arm_smmu_device_acpi_probe(smmu, &global_irqs, &pmu_irqs);
	if (err)
		return err;

	smmu->base = devm_platform_get_and_ioremap_resource(pdev, 0, &res);
	if (IS_ERR(smmu->base))
		return PTR_ERR(smmu->base);
	smmu->ioaddr = res->start;

	/*
	 * The resource size should effectively match the value of SMMU_TOP;
	 * stash that temporarily until we know PAGESIZE to validate it with.
	 */
	smmu->numpage = resource_size(res);

	smmu = arm_smmu_impl_init(smmu);
	if (IS_ERR(smmu))
		return PTR_ERR(smmu);

	num_irqs = platform_irq_count(pdev);

	smmu->num_context_irqs = num_irqs - global_irqs - pmu_irqs;
	if (smmu->num_context_irqs <= 0)
		return dev_err_probe(dev, -ENODEV,
				"found %d interrupts but expected at least %d\n",
				num_irqs, global_irqs + pmu_irqs + 1);

	smmu->irqs = devm_kcalloc(dev, smmu->num_context_irqs,
				  sizeof(*smmu->irqs), GFP_KERNEL);
	if (!smmu->irqs)
		return dev_err_probe(dev, -ENOMEM, "failed to allocate %d irqs\n",
				     smmu->num_context_irqs);

	for (i = 0; i < smmu->num_context_irqs; i++) {
		int irq = platform_get_irq(pdev, global_irqs + pmu_irqs + i);

		if (irq < 0)
			return irq;
		smmu->irqs[i] = irq;
	}

	err = devm_clk_bulk_get_all(dev, &smmu->clks);
	if (err < 0) {
		dev_err(dev, "failed to get clocks %d\n", err);
		return err;
	}
	smmu->num_clks = err;

	err = clk_bulk_prepare_enable(smmu->num_clks, smmu->clks);
	if (err)
		return err;

	err = arm_smmu_device_cfg_probe(smmu);
	if (err)
		return err;

	if (smmu->version == ARM_SMMU_V2) {
		if (smmu->num_context_banks > smmu->num_context_irqs) {
			dev_err(dev,
			      "found only %d context irq(s) but %d required\n",
			      smmu->num_context_irqs, smmu->num_context_banks);
			return -ENODEV;
		}

		/* Ignore superfluous interrupts */
		smmu->num_context_irqs = smmu->num_context_banks;
	}

	if (smmu->impl && smmu->impl->global_fault)
		global_fault = smmu->impl->global_fault;
	else
		global_fault = arm_smmu_global_fault;

	for (i = 0; i < global_irqs; i++) {
		int irq = platform_get_irq(pdev, i);

		if (irq < 0)
			return irq;

		err = devm_request_irq(dev, irq, global_fault, IRQF_SHARED,
				       "arm-smmu global fault", smmu);
		if (err)
			return dev_err_probe(dev, err,
					"failed to request global IRQ %d (%u)\n",
					i, irq);
	}

	platform_set_drvdata(pdev, smmu);

	err = arm_smmu_qsmmu_handoff(smmu);
	if (err) {
		clk_bulk_disable_unprepare(smmu->num_clks, smmu->clks);
		return dev_err_probe(dev, err, "invalid QSMMU handoff\n");
	}

	/* The RMR setup already changes sCR0. Pause before either step. */
	screen_pause = arm_smmu_myron_screen_pause(smmu);
	if (screen_pause < 0) {
		dev_err(dev, "MYRON display: handoff stopped (%d), before reset\n", screen_pause);
		clk_bulk_disable_unprepare(smmu->num_clks, smmu->clks);
		return screen_pause;
	}
	if (screen_pause) {
		dev_info(dev, "MYRON SMMU: before reset, pausing 90 seconds\n");
		msleep(90000);
	}

	/* Check for RMRs and install bypass SMRs if any */
	arm_smmu_rmr_install_bypass_smr(smmu);

	arm_smmu_device_reset(smmu, myron_reset_steps && smmu->ioaddr == 0x15000000);
	if (screen_pause)
		dev_info(dev, "MYRON SMMU: reset returned\n");
#ifdef CONFIG_OF_SIMPLEFB_EARLYCON
	if (smmu->myron_splash) {
		u32 route = arm_smmu_gr0_read(smmu, ARM_SMMU_GR0_S2CR(MYRON_DISPLAY_SLOT));
		u32 sctlr = arm_smmu_cb_read(smmu, MYRON_DISPLAY_CB, ARM_SMMU_CB_SCTLR);

		dev_info(dev, "MYRON display: post-reset S2CR=%#x CB2.M=%u\n",
			 route, !!(sctlr & ARM_SMMU_SCTLR_M));
	}
#endif
	arm_smmu_test_smr_masks(smmu);

	err = iommu_device_sysfs_add(&smmu->iommu, smmu->dev, NULL,
				     "smmu.%pa", &smmu->ioaddr);
	if (err) {
		myron_release_splash(smmu);
		return dev_err_probe(dev, err, "Failed to register iommu in sysfs\n");
	}

	/*
	 * Registration can synchronously attach domains to this controller.
	 * Enable runtime PM first so atomic domains can acquire a reference.
	 */
	if (dev->pm_domain) {
		pm_runtime_set_active(dev);
		pm_runtime_enable(dev);
		arm_smmu_rpm_use_autosuspend(smmu);
	}

	err = iommu_device_register(&smmu->iommu, &arm_smmu_ops,
				    using_legacy_binding ? NULL : dev);
	if (err) {
		iommu_device_sysfs_remove(&smmu->iommu);
		myron_release_splash(smmu);
		if (dev->pm_domain)
			pm_runtime_disable(dev);
		return dev_err_probe(dev, err, "Failed to register iommu\n");
	}

	return 0;
}

static void arm_smmu_device_shutdown(struct platform_device *pdev)
{
	struct arm_smmu_device *smmu = platform_get_drvdata(pdev);

	if (!bitmap_empty(smmu->context_map, ARM_SMMU_MAX_CBS))
		dev_notice(&pdev->dev, "disabling translation\n");

	arm_smmu_rpm_get(smmu);
	/* Turn the thing off */
	arm_smmu_gr0_write(smmu, ARM_SMMU_GR0_sCR0, ARM_SMMU_sCR0_CLIENTPD);
	myron_release_splash(smmu);
	arm_smmu_rpm_put(smmu);

	if (pm_runtime_enabled(smmu->dev))
		pm_runtime_force_suspend(smmu->dev);
	else
		clk_bulk_disable(smmu->num_clks, smmu->clks);

	clk_bulk_unprepare(smmu->num_clks, smmu->clks);
}

static void arm_smmu_device_remove(struct platform_device *pdev)
{
	struct arm_smmu_device *smmu = platform_get_drvdata(pdev);

	iommu_device_unregister(&smmu->iommu);
	iommu_device_sysfs_remove(&smmu->iommu);

	arm_smmu_device_shutdown(pdev);
}

static int __maybe_unused arm_smmu_runtime_resume(struct device *dev)
{
	struct arm_smmu_device *smmu = dev_get_drvdata(dev);
	int ret;

	ret = clk_bulk_enable(smmu->num_clks, smmu->clks);
	if (ret)
		return ret;

	arm_smmu_device_reset(smmu, false);

	return 0;
}

static int __maybe_unused arm_smmu_runtime_suspend(struct device *dev)
{
	struct arm_smmu_device *smmu = dev_get_drvdata(dev);

	clk_bulk_disable(smmu->num_clks, smmu->clks);

	return 0;
}

static int __maybe_unused arm_smmu_pm_resume(struct device *dev)
{
	int ret;
	struct arm_smmu_device *smmu = dev_get_drvdata(dev);

	ret = clk_bulk_prepare(smmu->num_clks, smmu->clks);
	if (ret)
		return ret;

	if (pm_runtime_suspended(dev))
		return 0;

	ret = arm_smmu_runtime_resume(dev);
	if (ret)
		clk_bulk_unprepare(smmu->num_clks, smmu->clks);

	return ret;
}

static int __maybe_unused arm_smmu_pm_suspend(struct device *dev)
{
	int ret = 0;
	struct arm_smmu_device *smmu = dev_get_drvdata(dev);

	if (pm_runtime_suspended(dev))
		goto clk_unprepare;

	ret = arm_smmu_runtime_suspend(dev);
	if (ret)
		return ret;

clk_unprepare:
	clk_bulk_unprepare(smmu->num_clks, smmu->clks);
	return ret;
}

static const struct dev_pm_ops arm_smmu_pm_ops = {
	SET_SYSTEM_SLEEP_PM_OPS(arm_smmu_pm_suspend, arm_smmu_pm_resume)
	SET_RUNTIME_PM_OPS(arm_smmu_runtime_suspend,
			   arm_smmu_runtime_resume, NULL)
};

static struct platform_driver arm_smmu_driver = {
	.driver	= {
		.name			= "arm-smmu",
		.of_match_table		= arm_smmu_of_match,
		.pm			= &arm_smmu_pm_ops,
		.suppress_bind_attrs    = true,
	},
	.probe	= arm_smmu_device_probe,
	.remove = arm_smmu_device_remove,
	.shutdown = arm_smmu_device_shutdown,
};

static int __init arm_smmu_init(void)
{
	int ret;

	ret = platform_driver_register(&arm_smmu_driver);
	if (ret)
		return ret;

	ret = arm_smmu_impl_module_init();
	if (ret)
		platform_driver_unregister(&arm_smmu_driver);

	return ret;
}
module_init(arm_smmu_init);

static void __exit arm_smmu_exit(void)
{
	arm_smmu_impl_module_exit();
	platform_driver_unregister(&arm_smmu_driver);
}
module_exit(arm_smmu_exit);

MODULE_DESCRIPTION("IOMMU API for ARM architected SMMU implementations");
MODULE_AUTHOR("Will Deacon <will@kernel.org>");
MODULE_ALIAS("platform:arm-smmu");
MODULE_LICENSE("GPL v2");
