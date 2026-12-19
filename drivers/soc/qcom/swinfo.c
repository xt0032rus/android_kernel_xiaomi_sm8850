// SPDX-License-Identifier: GPL-2.0-only
/* Experimental Myron software information interface. */
#include <linux/io.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <soc/qcom/minidump.h>

static char build_master_fingerprint[128];
char build_fingerprint[128];
EXPORT_SYMBOL(build_fingerprint);

module_param_string(fingerprint, build_master_fingerprint,
		    sizeof(build_master_fingerprint), 0444);
MODULE_PARM_DESC(fingerprint, "Build fingerprint supplied by the boot scripts");

static struct proc_dir_entry *swinfo_dir;
static char *dump_fingerprint;
static struct md_region fingerprint_region;

/* The stock module's platform config blob has zero length. */
static ssize_t fingerprint_proc_read(struct file *file, char __user *buf,
				     size_t count, loff_t *pos)
{
	return 0;
}

static const struct proc_ops fingerprint_proc_ops = {
	.proc_read = fingerprint_proc_read,
	.proc_lseek = default_llseek,
};

static int __init swinfo_init(void)
{
	int ret;

	swinfo_dir = proc_mkdir("swinfo", NULL);
	if (!swinfo_dir)
		return -ENOMEM;
	if (!proc_create("FINGERPRINT", 0444, swinfo_dir, &fingerprint_proc_ops)) {
		remove_proc_entry("swinfo", NULL);
		return -ENOMEM;
	}

	strscpy(build_fingerprint, build_master_fingerprint,
		sizeof(build_fingerprint));
	if (!build_fingerprint[0])
		return 0;

	dump_fingerprint = kmemdup(build_fingerprint, sizeof(build_fingerprint),
				   GFP_KERNEL);
	if (!dump_fingerprint) {
		pr_warn("swinfo: cannot allocate minidump buffer\n");
		return 0;
	}

	strscpy(fingerprint_region.name, "FINGERPRINT",
		sizeof(fingerprint_region.name));
	fingerprint_region.id = ~0U;
	fingerprint_region.virt_addr = (uintptr_t)dump_fingerprint;
	fingerprint_region.phys_addr = virt_to_phys(dump_fingerprint);
	fingerprint_region.size = sizeof(build_fingerprint);
	ret = msm_minidump_add_region(&fingerprint_region);
	if (ret < 0) {
		pr_warn("swinfo: minidump registration failed: %d\n", ret);
		kfree(dump_fingerprint);
		dump_fingerprint = NULL;
	}
	return 0;
}

static void __exit swinfo_exit(void)
{
	int ret;

	remove_proc_subtree("swinfo", NULL);
	if (!dump_fingerprint)
		return;

	ret = msm_minidump_remove_region(&fingerprint_region);
	if (ret < 0) {
		/* The dump table may still refer to the buffer. */
		pr_warn("swinfo: retaining registered buffer: %d\n", ret);
		return;
	}
	kfree(dump_fingerprint);
}

module_init(swinfo_init);
module_exit(swinfo_exit);
MODULE_DESCRIPTION("Experimental Myron software information");
MODULE_LICENSE("GPL");
