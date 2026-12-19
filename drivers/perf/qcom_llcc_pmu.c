// SPDX-License-Identifier: GPL-2.0-only
/*
 * Myron LLCC PMU v3. Based on Qualcomm's Android MSM LLCC PMU driver.
 * Copyright (c) 2017-2021, The Linux Foundation. All rights reserved.
 */
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/perf_event.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <soc/qcom/qcom_llcc_pmu.h>

#define LLCC_EVENT_READ 0x1000
#define LLCC_CNT 0x220
#define LLCC_CTL 0x300
#define LLCC_ENABLE BIT(0)
#define LLCC_CLEAR BIT(4)
#define LLCC_COUNT_MASK GENMASK(23, 0)
#define LLCC_SCALE 3
#define LLCC_MAX_INDEX 31

struct myron_llcc_pmu {
	struct pmu pmu;
	void __iomem *base;
	raw_spinlock_t lock;
	u32 index[NR_CPUS];
	u32 users[NR_CPUS];
	u64 counts[NR_CPUS];
};

static struct myron_llcc_pmu *llcc_pmu;

int qcom_llcc_pmu_hw_type(u32 *type)
{
	struct myron_llcc_pmu *p = READ_ONCE(llcc_pmu);

	if (!type)
		return -EINVAL;
	if (!p || p->pmu.type < 0)
		return -EPROBE_DEFER;
	*type = p->pmu.type;
	return 0;
}
EXPORT_SYMBOL(qcom_llcc_pmu_hw_type);

/* All register operations and shared totals are protected by p->lock. */
static void llcc_update(struct myron_llcc_pmu *p, int cpu)
{
	void __iomem *ctl = p->base + LLCC_CTL + 4 * p->index[cpu];
	void __iomem *cnt = p->base + LLCC_CNT + 4 * p->index[cpu];
	u32 val = readl_relaxed(ctl);

	writel_relaxed(val & ~LLCC_ENABLE, ctl);
	p->counts[cpu] += (u64)(readl_relaxed(cnt) & LLCC_COUNT_MASK) << LLCC_SCALE;
	writel_relaxed((val & ~LLCC_ENABLE) | LLCC_CLEAR, ctl);
	writel_relaxed(val & ~LLCC_CLEAR, ctl);
}

static int llcc_event_init(struct perf_event *event)
{
	struct myron_llcc_pmu *p = container_of(event->pmu, struct myron_llcc_pmu, pmu);

	if (event->attr.config != LLCC_EVENT_READ)
		return -ENOENT;
	if (event->cpu < 0 || event->cpu >= nr_cpu_ids ||
	    !cpu_possible(event->cpu) ||
	    p->index[event->cpu] > LLCC_MAX_INDEX || event->attach_state & PERF_ATTACH_TASK)
		return -EINVAL;
	event->hw.config_base = LLCC_EVENT_READ;
	return 0;
}

static void llcc_event_read(struct perf_event *event)
{
	struct myron_llcc_pmu *p = container_of(event->pmu, struct myron_llcc_pmu, pmu);
	unsigned long flags;
	int cpu = event->cpu;

	raw_spin_lock_irqsave(&p->lock, flags);
	if (!(event->hw.state & PERF_HES_STOPPED)) {
		llcc_update(p, cpu);
		local64_add(p->counts[cpu] - local64_read(&event->hw.prev_count), &event->count);
		local64_set(&event->hw.prev_count, p->counts[cpu]);
	}
	raw_spin_unlock_irqrestore(&p->lock, flags);
}

static void llcc_event_start(struct perf_event *event, int flags)
{
	struct myron_llcc_pmu *p = container_of(event->pmu, struct myron_llcc_pmu, pmu);
	unsigned long irqflags;
	int cpu = event->cpu;

	raw_spin_lock_irqsave(&p->lock, irqflags);
	if (p->users[cpu])
		llcc_update(p, cpu);
	local64_set(&event->hw.prev_count, p->counts[cpu]);
	if (!p->users[cpu]++) {
		void __iomem *ctl = p->base + LLCC_CTL + 4 * p->index[cpu];
		u32 val = readl_relaxed(ctl);

		writel_relaxed(val | LLCC_CLEAR, ctl);
		writel_relaxed((val & ~LLCC_CLEAR) | LLCC_ENABLE, ctl);
	}
	event->hw.state = 0;
	raw_spin_unlock_irqrestore(&p->lock, irqflags);
}

static void llcc_event_stop(struct perf_event *event, int flags)
{
	struct myron_llcc_pmu *p = container_of(event->pmu, struct myron_llcc_pmu, pmu);
	unsigned long irqflags;
	int cpu = event->cpu;

	raw_spin_lock_irqsave(&p->lock, irqflags);
	if (!(event->hw.state & PERF_HES_STOPPED)) {
		void __iomem *ctl = p->base + LLCC_CTL + 4 * p->index[cpu];

		llcc_update(p, cpu);
		local64_add(p->counts[cpu] - local64_read(&event->hw.prev_count), &event->count);
		local64_set(&event->hw.prev_count, p->counts[cpu]);
		if (!--p->users[cpu])
			writel_relaxed(readl_relaxed(ctl) & ~LLCC_ENABLE, ctl);
		event->hw.state = PERF_HES_STOPPED | PERF_HES_UPTODATE;
	}
	raw_spin_unlock_irqrestore(&p->lock, irqflags);
}

static int llcc_event_add(struct perf_event *event, int flags)
{
	event->hw.state = PERF_HES_STOPPED | PERF_HES_UPTODATE;
	if (flags & PERF_EF_START)
		llcc_event_start(event, flags);
	return 0;
}

static void llcc_event_del(struct perf_event *event, int flags)
{
	llcc_event_stop(event, flags);
}

static int myron_llcc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct myron_llcc_pmu *p;
	struct resource *res;
	u32 table[NR_CPUS];
	int n, cpu, ret, i;

	if (READ_ONCE(llcc_pmu))
		return -EBUSY;
	n = of_property_count_u32_elems(dev->of_node, "qcom,idx-tbl");
	if (n <= 0 || n > NR_CPUS || n < nr_cpu_ids)
		return dev_err_probe(dev, -EINVAL, "invalid CPU index table\n");
	ret = of_property_read_u32_array(dev->of_node, "qcom,idx-tbl", table, n);
	if (ret)
		return ret;
	for (i = 0; i < n; i++) {
		int j;

		if (table[i] > LLCC_MAX_INDEX)
			return -EINVAL;
		for (j = 0; j < i; j++)
			if (table[j] == table[i])
				return -EINVAL;
	}

	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	for_each_possible_cpu(cpu)
		p->index[cpu] = table[cpu];
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "lagg-base");
	if (!res || resource_size(res) < LLCC_CTL + 4 * LLCC_MAX_INDEX + 4)
		return -EINVAL;
	p->base = devm_ioremap_resource(dev, res);
	if (IS_ERR(p->base))
		return PTR_ERR(p->base);
	raw_spin_lock_init(&p->lock);
	p->pmu = (struct pmu) {
		.module = THIS_MODULE,
		.task_ctx_nr = perf_invalid_context,
		.event_init = llcc_event_init,
		.add = llcc_event_add,
		.del = llcc_event_del,
		.start = llcc_event_start,
		.stop = llcc_event_stop,
		.read = llcc_event_read,
	};
	ret = perf_pmu_register(&p->pmu, "llcc-pmu", -1);
	if (ret)
		return ret;
	platform_set_drvdata(pdev, p);
	WRITE_ONCE(llcc_pmu, p);
	return 0;
}

static void myron_llcc_remove(struct platform_device *pdev)
{
	struct myron_llcc_pmu *p = platform_get_drvdata(pdev);

	WRITE_ONCE(llcc_pmu, NULL);
	perf_pmu_unregister(&p->pmu);
}

static const struct of_device_id myron_llcc_match[] = {
	{ .compatible = "qcom,llcc-pmu-ver3" },
	{ }
};
MODULE_DEVICE_TABLE(of, myron_llcc_match);

static struct platform_driver myron_llcc_driver = {
	.probe = myron_llcc_probe,
	.remove = myron_llcc_remove,
	.driver = {
		.name = "qcom-llcc-pmu",
		.of_match_table = myron_llcc_match,
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(myron_llcc_driver);
MODULE_DESCRIPTION("Experimental Myron LLCC PMU v3");
MODULE_LICENSE("GPL");
