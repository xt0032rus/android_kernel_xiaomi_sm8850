// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm CPU MPAM configfs interface, based on the vendor interface.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include <linux/bitmap.h>
#include <linux/configfs.h>
#include <linux/cpuhotplug.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pid.h>
#include <linux/platform_device.h>
#include <linux/qcom_mpam_task.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/slab.h>
#include <linux/smp.h>
#include <linux/tracepoint.h>
#include <asm/cpufeature.h>
#include <asm/sysreg.h>
#include <soc/qcom/mpam.h>
#include <trace/hooks/mpam.h>

struct cpu_partition {
	struct config_group group;
	struct list_head node;
	u64 tag;
	unsigned int id;
	int monitor;
	struct mpam_config_val val[MSC_MAX];
};

static DEFINE_MUTEX(cpu_mpam_lock);
static LIST_HEAD(cpu_partitions);
static DECLARE_BITMAP(part_ids, PARTID_AVAILABLE);
static DECLARE_BITMAP(mon_ids, MONITOR_MAX);
static u64 active_tags[PARTID_AVAILABLE];
static bool cpu_ready;
static int hp_state = -1;
static unsigned long msc_mask;
static const char *msc_names[MSC_MAX];
static struct mpam_config_val defaults[MSC_MAX];
static void __iomem *mon_base;
static struct cpu_partition default_part;

static struct cpu_partition *to_part(struct config_item *item)
{
	return container_of(to_config_group(item), struct cpu_partition, group);
}

static __always_inline unsigned int task_partition(struct task_struct *task)
{
	u64 tag = qcom_mpam_task_get_tag(task);
	unsigned int id = tag & 0xff;

	if (!id || id >= PARTID_AVAILABLE || READ_ONCE(active_tags[id]) != tag)
		return 0;
	return id;
}

static __always_inline void write_partid(unsigned int id)
{
	u64 part = id + PARTID_RESERVED;
	u64 reg = (part << PARTID_I_SHIFT) | (part << PARTID_D_SHIFT);

	write_sysreg_s(reg, SYS_MPAM0_EL1);
	write_sysreg_s(reg, SYS_MPAM1_EL1);
	isb();
}

static void notrace cpu_mpam_switch(void *unused, struct task_struct *prev,
			    struct task_struct *next)
{
	write_partid(task_partition(next));
}

static void refresh_cpu(void *unused)
{
	write_partid(task_partition(current));
}

static void clear_cpu(void *unused)
{
	write_sysreg_s(0, SYS_MPAM0_EL1);
	write_sysreg_s(0, SYS_MPAM1_EL1);
	isb();
}

static int mpam_cpu_online(unsigned int cpu)
{
	refresh_cpu(NULL);
	return 0;
}

static int mpam_cpu_offline(unsigned int cpu)
{
	clear_cpu(NULL);
	return 0;
}

static void part_release(struct config_item *item)
{
	kfree(to_part(item));
}

static struct configfs_item_operations part_ops = { .release = part_release };

static ssize_t cpu_part_id_show(struct config_item *item, char *page)
{
	return sysfs_emit(page, "%u\n", to_part(item)->id);
}
CONFIGFS_ATTR_RO(cpu_, part_id);

static ssize_t cpu_tasks_show(struct config_item *item, char *page)
{
	struct cpu_partition *p = to_part(item);
	struct task_struct *leader, *task;
	size_t len = 0;

	mutex_lock(&cpu_mpam_lock);
	if (!cpu_ready) {
		mutex_unlock(&cpu_mpam_lock);
		return -ENODEV;
	}
	rcu_read_lock();
	for_each_process_thread(leader, task) {
		pid_t pid;

		if (task_partition(task) != p->id)
			continue;
		pid = task_pid_vnr(task);
		if (pid > 0 && len < PAGE_SIZE - 16)
			len += sysfs_emit_at(page, len, "%d ", pid);
	}
	rcu_read_unlock();
	len += sysfs_emit_at(page, len, "\n");
	mutex_unlock(&cpu_mpam_lock);
	return len;
}

static ssize_t cpu_tasks_store(struct config_item *item, const char *page, size_t count)
{
	struct cpu_partition *p = to_part(item);
	char *buf, *cursor, *token;
	int ret = 0;

	buf = kstrndup(page, count, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	cursor = buf;
	mutex_lock(&cpu_mpam_lock);
	if (!cpu_ready || (p->id && READ_ONCE(active_tags[p->id]) != p->tag)) {
		ret = -ENODEV;
		goto out;
	}
	while ((token = strsep(&cursor, " \t\n"))) {
		struct task_struct *task;
		struct pid *pid;
		int nr;

		if (!*token)
			continue;
		if (kstrtoint(token, 10, &nr) || nr <= 0) {
			ret = -EINVAL;
			break;
		}
		pid = find_get_pid(nr);
		task = pid ? get_pid_task(pid, PIDTYPE_PID) : NULL;
		put_pid(pid);
		if (!task) {
			ret = -ESRCH;
			break;
		}
		qcom_mpam_task_set_tag(task, p->tag);
		put_task_struct(task);
	}
	/* A task may already be running on another CPU. */
	on_each_cpu(refresh_cpu, NULL, 1);
out:
	mutex_unlock(&cpu_mpam_lock);
	kfree(buf);
	return ret ? ret : count;
}
CONFIGFS_ATTR(cpu_, tasks);

static int set_partition(struct cpu_partition *p, unsigned int id,
			 struct mpam_config_val *val)
{
	struct mpam_set_cache_partition cfg = {
		.part_id = p->id + PARTID_RESERVED,
		.msc_id = id, .cache_capacity = val->capacity,
		.cpbm_mask = val->cpbm ? val->cpbm : 1,
		.dspri = val->dspri, .slc_partition_id = val->slc_partition_id,
		.mpam_config_ctrl = SET_ALL_CPU_TUNABLE,
	};

	if (!val->cpbm)
		cfg.cache_capacity = 0;
	return qcom_mpam_set_cache_partition(&cfg);
}

static ssize_t cpu_schemata_show(struct config_item *item, char *page)
{
	struct cpu_partition *p = to_part(item);
	size_t len = 0;
	int i;

	mutex_lock(&cpu_mpam_lock);
	if (!cpu_ready) {
		mutex_unlock(&cpu_mpam_lock);
		return -ENODEV;
	}
	for_each_set_bit(i, &msc_mask, MSC_MAX)
		len += sysfs_emit_at(page, len, "%s:cmax=%u,cpbm=0x%x,prio=%u,slc_partid=%u\n",
			msc_names[i], p->val[i].capacity, p->val[i].cpbm,
			p->val[i].dspri, p->val[i].slc_partition_id);
	mutex_unlock(&cpu_mpam_lock);
	return len;
}

static ssize_t cpu_schemata_store(struct config_item *item, const char *page, size_t count)
{
	struct cpu_partition *p = to_part(item);
	struct mpam_config_val vals[MSC_MAX];
	char *buf, *lines, *line;
	int ret = 0, i;

	buf = kstrndup(page, count, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	lines = buf;
	mutex_lock(&cpu_mpam_lock);
	if (!cpu_ready || (p->id && READ_ONCE(active_tags[p->id]) != p->tag)) {
		ret = -ENODEV;
		goto out;
	}
	memcpy(vals, p->val, sizeof(vals));
	while ((line = strsep(&lines, ";"))) {
		char *name = strsep(&line, ":"), *params, *token;
		unsigned long targets = msc_mask;

		if (!line) {
			line = name;
		} else {
			targets = 0;
			for_each_set_bit(i, &msc_mask, MSC_MAX)
				if (!strcmp(name, msc_names[i]))
					targets |= BIT(i);
			if (!targets) {
				ret = -EINVAL;
				goto out;
			}
		}
		params = line;
		while ((token = strsep(&params, ","))) {
			char *key = strsep(&token, "=");
			u32 value;

			if (!token || kstrtou32(token, 0, &value)) {
				ret = -EINVAL;
				goto out;
			}
			for_each_set_bit(i, &targets, MSC_MAX) {
				if (!strcmp(key, "cmax"))
					vals[i].capacity = value;
				else if (!strcmp(key, "cpbm"))
					vals[i].cpbm = value;
				else if (!strcmp(key, "prio"))
					vals[i].dspri = value;
				else if (!strcmp(key, "slc_partid"))
					vals[i].slc_partition_id = value;
				else {
					ret = -EINVAL;
					goto out;
				}
			}
		}
	}
	for_each_set_bit(i, &msc_mask, MSC_MAX) {
		ret = set_partition(p, i, &vals[i]);
		if (ret)
			break;
		p->val[i] = vals[i];
	}
out:
	mutex_unlock(&cpu_mpam_lock);
	kfree(buf);
	return ret ? ret : count;
}
CONFIGFS_ATTR(cpu_, schemata);

static int monitor_change(struct cpu_partition *p, int monitor, bool enable)
{
	struct mpam_monitor_configuration cfg = {
		.part_id = p->id + PARTID_RESERVED,
		.mon_instance = monitor,
		.mpam_config_ctrl = enable,
	};
	int i, type, ret;

	for_each_set_bit(i, &msc_mask, MSC_MAX) {
		cfg.msc_id = i;
		for (type = MPAM_TYPE_MBW_MONITOR; type <= MPAM_TYPE_CSU_MONITOR; type++) {
			cfg.mon_type = type;
			ret = qcom_mpam_config_monitor(&cfg);
			if (ret)
				return ret;
		}
	}
	return 0;
}

static ssize_t cpu_enable_monitor_show(struct config_item *item, char *page)
{
	struct cpu_partition *p = to_part(item);
	bool enabled;

	mutex_lock(&cpu_mpam_lock);
	enabled = p->monitor >= 0;
	mutex_unlock(&cpu_mpam_lock);
	return sysfs_emit(page, "%s\n", enabled ? "enabled" : "disabled");
}

static ssize_t cpu_enable_monitor_store(struct config_item *item,
					const char *page, size_t count)
{
	struct cpu_partition *p = to_part(item);
	bool enable;
	int id, ret;

	ret = kstrtobool(page, &enable);
	if (ret)
		return ret;
	mutex_lock(&cpu_mpam_lock);
	if (!cpu_ready || (p->id && READ_ONCE(active_tags[p->id]) != p->tag)) {
		ret = -ENODEV;
		goto out;
	}
	if (enable && p->monitor < 0) {
		id = find_first_zero_bit(mon_ids, MONITOR_MAX);
		if (id >= MONITOR_MAX) {
			ret = -ENOSPC;
			goto out;
		}
		__set_bit(id, mon_ids);
		ret = monitor_change(p, id, true);
		if (ret) {
			if (!monitor_change(p, id, false))
				__clear_bit(id, mon_ids);
			goto out;
		}
		p->monitor = id;
	} else if (!enable && p->monitor >= 0) {
		ret = monitor_change(p, p->monitor, false);
		if (!ret) {
			__clear_bit(p->monitor, mon_ids);
			p->monitor = -1;
		}
	}
out:
	mutex_unlock(&cpu_mpam_lock);
	return ret ? ret : count;
}
CONFIGFS_ATTR(cpu_, enable_monitor);

static int read_monitor(unsigned int msc, struct monitors_value *snapshot)
{
	void __iomem *addr = mon_base + msc * sizeof(*snapshot);
	u32 seq;
	int i;

	for (i = 0; i < MPAM_MAX_RETRY; i++) {
		seq = readl_relaxed(addr);
		if (seq & 1)
			continue;
		memcpy_fromio(snapshot, addr, sizeof(*snapshot));
		/* Read the sequence again after copying firmware-owned data. */
		rmb();
		if (seq == readl_relaxed(addr) && snapshot->msc_id == msc)
			return 0;
	}
	return -EAGAIN;
}

static ssize_t cpu_monitor_data_show(struct config_item *item, char *page)
{
	struct cpu_partition *p = to_part(item);
	struct monitors_value snapshot;
	size_t len = 0;
	int i, ret = 0;

	mutex_lock(&cpu_mpam_lock);
	if (!cpu_ready) {
		ret = -ENODEV;
		goto out;
	}
	if (p->monitor < 0) {
		len = sysfs_emit(page, "monitor not enabled\n");
		goto out;
	}
	for_each_set_bit(i, &msc_mask, MSC_MAX) {
		ret = read_monitor(i, &snapshot);
		if (ret)
			goto out;
		len += sysfs_emit_at(page, len, "%s:timestamp=%llu,csu=%u,mbwu=%llu\n",
			msc_names[i], snapshot.last_capture_time,
			snapshot.csu_mon_value[p->monitor], snapshot.mbw_mon_value[p->monitor]);
	}
out:
	mutex_unlock(&cpu_mpam_lock);
	return ret ? ret : len;
}
CONFIGFS_ATTR_RO(cpu_, monitor_data);

static ssize_t cpu_monitors_data_show(struct config_item *item, char *page)
{
	struct cpu_partition *p;
	struct monitors_value snapshot;
	size_t len = 0;
	int i, ret = 0;

	mutex_lock(&cpu_mpam_lock);
	if (!cpu_ready) {
		ret = -ENODEV;
		goto out;
	}
	for_each_set_bit(i, &msc_mask, MSC_MAX) {
		ret = read_monitor(i, &snapshot);
		if (ret)
			goto out;
		len += sysfs_emit_at(page, len, "%s:timestamp=%llu\n",
				     msc_names[i], snapshot.last_capture_time);
		if (default_part.monitor >= 0)
			len += sysfs_emit_at(page, len, "0:csu=%u,mbwu=%llu\n",
				snapshot.csu_mon_value[default_part.monitor],
				snapshot.mbw_mon_value[default_part.monitor]);
		list_for_each_entry(p, &cpu_partitions, node)
			if (p->monitor >= 0)
				len += sysfs_emit_at(page, len, "%u:csu=%u,mbwu=%llu\n",
					p->id, snapshot.csu_mon_value[p->monitor],
					snapshot.mbw_mon_value[p->monitor]);
	}
out:
	mutex_unlock(&cpu_mpam_lock);
	return ret ? ret : len;
}
CONFIGFS_ATTR_RO(cpu_, monitors_data);

static struct configfs_attribute *part_attrs[] = {
	&cpu_attr_part_id, &cpu_attr_schemata, &cpu_attr_tasks,
	&cpu_attr_enable_monitor, &cpu_attr_monitor_data, NULL,
};
static struct configfs_attribute *root_attrs[] = { &cpu_attr_monitors_data, NULL };
static const struct config_item_type part_type = {
	.ct_owner = THIS_MODULE, .ct_item_ops = &part_ops, .ct_attrs = part_attrs,
};
static const struct config_item_type default_part_type = {
	.ct_owner = THIS_MODULE, .ct_attrs = part_attrs,
};

static struct config_group *cpu_make_group(struct config_group *group, const char *name)
{
	struct cpu_partition *p;
	unsigned int id;
	int i, ret = 0;

	mutex_lock(&cpu_mpam_lock);
	if (!cpu_ready) {
		ret = -ENODEV;
		goto fail;
	}
	id = find_first_zero_bit(part_ids, PARTID_AVAILABLE);
	if (id >= PARTID_AVAILABLE) {
		ret = -ENOSPC;
		goto fail;
	}
	p = kzalloc(sizeof(*p), GFP_KERNEL);
	if (!p) {
		ret = -ENOMEM;
		goto fail;
	}
	p->id = id;
	p->monitor = -1;
	p->tag = qcom_mpam_new_tag(id);
	memcpy(p->val, defaults, sizeof(defaults));
	for_each_set_bit(i, &msc_mask, MSC_MAX) {
		ret = set_partition(p, i, &p->val[i]);
		if (ret)
			break;
	}
	if (ret) {
		bool clean = true;

		/* Do not reuse the ID if any controller could not be restored. */
		for_each_set_bit(i, &msc_mask, MSC_MAX)
			if (set_partition(p, i, &defaults[i]))
				clean = false;
		if (!clean)
			__set_bit(id, part_ids);
		ret = -EIO;
		kfree(p);
		goto fail;
	}
	__set_bit(id, part_ids);
	WRITE_ONCE(active_tags[id], p->tag);
	list_add(&p->node, &cpu_partitions);
	config_group_init_type_name(&p->group, name, &part_type);
	mutex_unlock(&cpu_mpam_lock);
	return &p->group;
fail:
	mutex_unlock(&cpu_mpam_lock);
	return ERR_PTR(ret);
}

static void cpu_drop_item(struct config_group *group, struct config_item *item)
{
	struct cpu_partition *p = to_part(item);
	int i;
	bool clean = true;

	mutex_lock(&cpu_mpam_lock);
	WRITE_ONCE(active_tags[p->id], 0);
	if (cpu_ready) {
		on_each_cpu(refresh_cpu, NULL, 1);
		if (p->monitor >= 0) {
			if (!monitor_change(p, p->monitor, false))
				__clear_bit(p->monitor, mon_ids);
		}
		for_each_set_bit(i, &msc_mask, MSC_MAX)
			if (set_partition(p, i, &defaults[i]))
				clean = false;
	}
	if (clean)
		__clear_bit(p->id, part_ids);
	list_del(&p->node);
	mutex_unlock(&cpu_mpam_lock);
	config_item_put(item);
}

static struct configfs_group_operations root_ops = {
	.make_group = cpu_make_group, .drop_item = cpu_drop_item,
};
static const struct config_item_type root_type = {
	.ct_owner = THIS_MODULE, .ct_group_ops = &root_ops, .ct_attrs = root_attrs,
};
static struct configfs_subsystem qcom_cpu_mpam_subsys = {
	.su_group = { .cg_item = { .ci_namebuf = "qcom_mpam", .ci_type = &root_type } },
};

static int cpu_probe(struct platform_device *pdev)
{
	struct device_node *child;
	struct mpam_ver_ret version;
	struct resource *res;
	struct mpam_read_cache_portion req;
	const char *name;
	u32 id;
	int ret, i;

	if (!system_supports_mpam())
		return -ENODEV;
	ret = qcom_mpam_get_version(&version);
	if (ret == -ENODEV)
		return -EPROBE_DEFER;
	if (ret)
		return ret;
	if (version.version < 0x10000)
		return -EOPNOTSUPP;

	mutex_lock(&cpu_mpam_lock);
	if (cpu_ready || !list_empty(&cpu_partitions)) {
		ret = -EBUSY;
		goto out;
	}
	msc_mask = 0;
	for_each_available_child_of_node(pdev->dev.of_node, child) {
		if (of_property_read_u32(child, "qcom,msc-id", &id) || id >= MSC_MAX ||
		    test_bit(id, &msc_mask) ||
		    of_property_read_string(child, "qcom,msc-name", &name)) {
			of_node_put(child);
			ret = -EINVAL;
			goto out;
		}
		__set_bit(id, &msc_mask);
		msc_names[id] = name;
	}
	if (!msc_mask) {
		ret = -ENODEV;
		goto out;
	}
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "mon-base");
	if (!res || resource_size(res) < (fls(msc_mask) * sizeof(struct monitors_value))) {
		ret = -EINVAL;
		goto out;
	}
	mon_base = devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR(mon_base)) {
		ret = PTR_ERR(mon_base);
		goto out;
	}
	for_each_set_bit(i, &msc_mask, MSC_MAX) {
		req.msc_id = i;
		req.part_id = PARTID_MAX - 1;
		ret = qcom_mpam_get_cache_partition(&req, &defaults[i]);
		if (ret)
			goto out;
		defaults[i].capacity = 100;
		defaults[i].dspri = 0;
	}
	bitmap_zero(part_ids, PARTID_AVAILABLE);
	bitmap_zero(mon_ids, MONITOR_MAX);
	__set_bit(0, part_ids);
	memset(active_tags, 0, sizeof(active_tags));
	memcpy(default_part.val, defaults, sizeof(defaults));
	default_part.monitor = -1;
	ret = register_trace_android_vh_mpam_set(cpu_mpam_switch, NULL);
	if (ret)
		goto out;
	hp_state = cpuhp_setup_state(CPUHP_AP_ONLINE_DYN, "soc/qcom/mpam:online",
				     mpam_cpu_online, mpam_cpu_offline);
	if (hp_state < 0) {
		ret = hp_state;
		unregister_trace_android_vh_mpam_set(cpu_mpam_switch, NULL);
		tracepoint_synchronize_unregister();
		on_each_cpu(clear_cpu, NULL, 1);
		goto out;
	}
	cpu_ready = true;
out:
	mutex_unlock(&cpu_mpam_lock);
	return ret;
}

static void cpu_remove(struct platform_device *pdev)
{
	struct cpu_partition *p;
	struct cpu_partition reset = {};
	int i;

	mutex_lock(&cpu_mpam_lock);
	cpu_ready = false;
	for (i = 0; i < PARTID_AVAILABLE; i++)
		WRITE_ONCE(active_tags[i], 0);
	unregister_trace_android_vh_mpam_set(cpu_mpam_switch, NULL);
	tracepoint_synchronize_unregister();
	cpuhp_remove_state(hp_state);
	hp_state = -1;
	if (default_part.monitor >= 0) {
		monitor_change(&default_part, default_part.monitor, false);
		default_part.monitor = -1;
	}
	for_each_set_bit(i, &msc_mask, MSC_MAX)
		if (set_partition(&default_part, i, &defaults[i]))
			dev_warn(&pdev->dev, "Failed to reset default MSC %d\n", i);
	list_for_each_entry(p, &cpu_partitions, node) {
		if (p->monitor >= 0) {
			monitor_change(p, p->monitor, false);
			p->monitor = -1;
		}
	}
	/* Include IDs quarantined after a failed configuration or reset. */
	for_each_set_bit(i, part_ids, PARTID_AVAILABLE) {
		int msc;

		if (!i)
			continue;
		reset.id = i;
		for_each_set_bit(msc, &msc_mask, MSC_MAX)
			if (set_partition(&reset, msc, &defaults[msc]))
				dev_warn(&pdev->dev, "Failed to reset PARTID %d MSC %d\n",
					 i + PARTID_RESERVED, msc);
	}
	mutex_unlock(&cpu_mpam_lock);
}

static const struct of_device_id cpu_match[] = {
	{ .compatible = "qcom,cpu-mpam" }, {}
};
MODULE_DEVICE_TABLE(of, cpu_match);

static struct platform_driver cpu_driver = {
	.probe = cpu_probe, .remove = cpu_remove,
	.driver = { .name = "cpu-mpam", .of_match_table = cpu_match, .suppress_bind_attrs = true },
};

static int __init cpu_mpam_init(void)
{
	int ret;

	default_part.id = 0;
	default_part.monitor = -1;
	config_group_init_type_name(&default_part.group, "default", &default_part_type);
	config_group_init(&qcom_cpu_mpam_subsys.su_group);
	mutex_init(&qcom_cpu_mpam_subsys.su_mutex);
	configfs_add_default_group(&default_part.group, &qcom_cpu_mpam_subsys.su_group);
	ret = configfs_register_subsystem(&qcom_cpu_mpam_subsys);
	if (ret)
		goto remove_defaults;
	ret = platform_driver_register(&cpu_driver);
	if (ret) {
		configfs_unregister_subsystem(&qcom_cpu_mpam_subsys);
		goto remove_defaults;
	}
	return 0;
remove_defaults:
	configfs_remove_default_groups(&qcom_cpu_mpam_subsys.su_group);
	return ret;
}

static void __exit cpu_mpam_exit(void)
{
	platform_driver_unregister(&cpu_driver);
	configfs_unregister_subsystem(&qcom_cpu_mpam_subsys);
	configfs_remove_default_groups(&qcom_cpu_mpam_subsys.su_group);
}
module_init(cpu_mpam_init);
module_exit(cpu_mpam_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Qualcomm CPU MPAM configfs interface");
