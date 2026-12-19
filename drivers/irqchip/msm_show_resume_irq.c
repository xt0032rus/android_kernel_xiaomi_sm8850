// SPDX-License-Identifier: GPL-2.0-only
/*
 * Read-only GIC distributor diagnostics for qcom,show-resume-irqs.
 * Based on the Qualcomm vendor driver.
 */
#include <linux/bitops.h>
#include <linux/io.h>
#include <linux/irqchip/arm-gic-v3.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/syscore_ops.h>
#if IS_ENABLED(CONFIG_ANDROID_VENDOR_HOOKS) && IS_ENABLED(CONFIG_CPU_IDLE)
#include <trace/hooks/cpuidle_psci.h>
#endif

static int debug_mask;
module_param(debug_mask, int, 0644);
MODULE_PARM_DESC(debug_mask, "Log pending enabled SPIs on resume when nonzero");

static DEFINE_MUTEX(show_resume_lock);
static void __iomem *gic_dist;

static void show_pending_spis(void)
{
	void __iomem *dist = READ_ONCE(gic_dist);
	unsigned int count, word;

	if (!READ_ONCE(debug_mask) || !dist)
		return;

	count = min(GICD_TYPER_SPIS(readl_relaxed(dist + GICD_TYPER)), 1020U);
	/* SGIs and PPIs are in the redistributor, not the distributor. */
	for (word = 1; word * 32 < count; word++) {
		u32 enabled, pending;

		enabled = readl_relaxed(dist + GICD_ISENABLER + word * 4);
		pending = readl_relaxed(dist + GICD_ISPENDR + word * 4);
		pending &= enabled;
		while (pending) {
			unsigned int bit = __ffs(pending);
			unsigned int hwirq = word * 32 + bit;

			if (hwirq < count)
				pr_info("show-resume-irqs: HWIRQ %u pending\n", hwirq);
			pending &= ~BIT(bit);
		}
	}
}

static struct syscore_ops show_resume_syscore_ops = {
	.resume = show_pending_spis,
};

#if IS_ENABLED(CONFIG_ANDROID_VENDOR_HOOKS) && IS_ENABLED(CONFIG_CPU_IDLE)
static DEFINE_PER_CPU(bool, in_s2idle);
static atomic_t s2idle_cpus = ATOMIC_INIT(0);

static void show_s2idle_enter(void *unused, struct cpuidle_device *dev, bool s2idle)
{
	if (s2idle && !this_cpu_read(in_s2idle)) {
		this_cpu_write(in_s2idle, true);
		atomic_inc(&s2idle_cpus);
	}
}

static void show_s2idle_exit(void *unused, struct cpuidle_device *dev, bool s2idle)
{
	if (s2idle && this_cpu_read(in_s2idle)) {
		this_cpu_write(in_s2idle, false);
		if (atomic_dec_return(&s2idle_cpus) == num_online_cpus() - 1)
			show_pending_spis();
	}
}

static int show_register_idle_hooks(void)
{
	int ret;

	ret = register_trace_android_vh_cpuidle_psci_enter(show_s2idle_enter, NULL);
	if (ret)
		return ret;
	ret = register_trace_android_vh_cpuidle_psci_exit(show_s2idle_exit, NULL);
	if (ret) {
		unregister_trace_android_vh_cpuidle_psci_enter(show_s2idle_enter, NULL);
		tracepoint_synchronize_unregister();
	}
	return ret;
}

static void show_unregister_idle_hooks(void)
{
	unregister_trace_android_vh_cpuidle_psci_exit(show_s2idle_exit, NULL);
	unregister_trace_android_vh_cpuidle_psci_enter(show_s2idle_enter, NULL);
	tracepoint_synchronize_unregister();
}
#else
static int show_register_idle_hooks(void) { return 0; }
static void show_unregister_idle_hooks(void) { }
#endif

static int show_resume_probe(struct platform_device *pdev)
{
	struct resource *res;
	void __iomem *dist;
	int ret;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res || resource_size(res) < GICD_ISPENDR + 32 * sizeof(u32))
		return -EINVAL;

	/* The GIC driver also maps this distributor; do not reserve it again. */
	dist = devm_ioremap(&pdev->dev, res->start, resource_size(res));
	if (!dist)
		return -ENOMEM;

	mutex_lock(&show_resume_lock);
	if (gic_dist) {
		ret = -EBUSY;
		goto out;
	}
	WRITE_ONCE(gic_dist, dist);
	ret = show_register_idle_hooks();
	if (ret) {
		WRITE_ONCE(gic_dist, NULL);
		goto out;
	}
	register_syscore_ops(&show_resume_syscore_ops);
	platform_set_drvdata(pdev, dist);
out:
	mutex_unlock(&show_resume_lock);
	return ret;
}

static void show_resume_remove(struct platform_device *pdev)
{
	mutex_lock(&show_resume_lock);
	unregister_syscore_ops(&show_resume_syscore_ops);
	show_unregister_idle_hooks();
	WRITE_ONCE(gic_dist, NULL);
	mutex_unlock(&show_resume_lock);
}

static const struct of_device_id show_resume_match[] = {
	{ .compatible = "qcom,show-resume-irqs" },
	{ }
};
MODULE_DEVICE_TABLE(of, show_resume_match);

static struct platform_driver show_resume_driver = {
	.probe = show_resume_probe,
	.remove = show_resume_remove,
	.driver = {
		.name = "show-resume-irqs",
		.of_match_table = show_resume_match,
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(show_resume_driver);

MODULE_DESCRIPTION("Qualcomm resume interrupt diagnostics");
MODULE_LICENSE("GPL");
