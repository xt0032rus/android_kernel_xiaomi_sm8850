// SPDX-License-Identifier: GPL-2.0-only
/* Copyright (c) 2021, The Linux Foundation. All rights reserved. */

#include <linux/debugfs.h>
#include <linux/device.h>
#include <linux/interconnect-provider.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/rculist.h>
#include <linux/slab.h>
#include <trace/events/power.h>

#include "../internal.h"

static LIST_HEAD(icc_providers);
static DEFINE_MUTEX(debug_lock);
static struct dentry *dentry_suspend;
static bool debug_suspend;

struct qcom_icc_debug_provider {
	struct list_head list;
	struct icc_provider *provider;
};

static int icc_print_enabled(void)
{
	struct qcom_icc_debug_provider *dp;
	struct icc_provider *provider;
	struct icc_node *n;
	u32 avg_bw, peak_bw;

	/* Provider removal must unregister before freeing its nodes. */
	rcu_read_lock();
	list_for_each_entry_rcu(dp, &icc_providers, list) {
		provider = dp->provider;

		list_for_each_entry(n, &provider->nodes, node_list) {
			avg_bw = READ_ONCE(n->avg_bw);
			peak_bw = READ_ONCE(n->peak_bw);
			if (avg_bw || peak_bw)
				pr_info("%-42s %12u %12u\n",
					n->name, avg_bw, peak_bw);
		}
	}
	rcu_read_unlock();

	return 0;
}

static int icc_debug_suspend_get(void *data, u64 *val)
{
	*val = debug_suspend;

	return 0;
}

static void icc_debug_suspend_trace_probe(void *unused, const char *action,
					  int val, bool start)
{
	if (start && val > 0 && !strcmp("machine_suspend", action)) {
		pr_info("Enabled interconnect votes:\n");
		icc_print_enabled();
	}
}

static int icc_debug_suspend_set(void *data, u64 val)
{
	int ret;

	val = !!val;
	if (val == debug_suspend)
		return 0;

	if (val)
		ret = register_trace_suspend_resume(icc_debug_suspend_trace_probe, NULL);
	else
		ret = unregister_trace_suspend_resume(icc_debug_suspend_trace_probe, NULL);

	if (ret) {
		pr_err("%s: Failed to %sregister suspend trace callback, ret=%d\n",
		       __func__, val ? "" : "un", ret);
		return ret;
	}

	debug_suspend = val;

	return 0;
}
DEFINE_DEBUGFS_ATTRIBUTE(icc_debug_suspend_fops, icc_debug_suspend_get,
			 icc_debug_suspend_set, "%llu\n");

int qcom_icc_debug_register(struct icc_provider *provider)
{
	struct qcom_icc_debug_provider *dp;

	dp = kzalloc(sizeof(*dp), GFP_KERNEL);
	if (!dp)
		return -ENOMEM;

	dp->provider = provider;

	mutex_lock(&debug_lock);
	list_add_tail_rcu(&dp->list, &icc_providers);
	mutex_unlock(&debug_lock);

	return 0;
}
EXPORT_SYMBOL(qcom_icc_debug_register);

int qcom_icc_debug_unregister(struct icc_provider *provider)
{
	struct qcom_icc_debug_provider *dp;

	mutex_lock(&debug_lock);

	list_for_each_entry(dp, &icc_providers, list) {
		if (dp->provider == provider) {
			list_del_rcu(&dp->list);
			synchronize_rcu();
			kfree(dp);
			break;
		}
	}

	mutex_unlock(&debug_lock);

	return 0;
}
EXPORT_SYMBOL(qcom_icc_debug_unregister);

static int __init qcom_icc_debug_init(void)
{
	static struct dentry *dir;
	int ret;

	dir = debugfs_lookup("interconnect", NULL);
	if (IS_ERR_OR_NULL(dir)) {
		ret = PTR_ERR(dir);
		pr_err("%s: unable to find root interconnect debugfs directory, ret=%d\n",
		       __func__, ret);
		return 0;
	}

	dentry_suspend = debugfs_create_file_unsafe("debug_suspend",
						    0644, dir, NULL,
						    &icc_debug_suspend_fops);
	return 0;
}
module_init(qcom_icc_debug_init);

static void __exit qcom_icc_debug_exit(void)
{
	debugfs_remove(dentry_suspend);
	if (debug_suspend)
		unregister_trace_suspend_resume(icc_debug_suspend_trace_probe, NULL);
}
module_exit(qcom_icc_debug_exit);

MODULE_DESCRIPTION("QCOM ICC debug library");
MODULE_LICENSE("GPL v2");
