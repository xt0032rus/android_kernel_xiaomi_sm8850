// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm MPAM MSC registry, based on the vendor driver.
 */
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <soc/qcom/mpam_msc.h>
#include <soc/qcom/mpam_slc.h>

static LIST_HEAD(msc_list);
static DEFINE_MUTEX(msc_lock);

struct qcom_mpam_msc *qcom_msc_get(u32 id)
{
	struct qcom_mpam_msc *msc;

	mutex_lock(&msc_lock);
	list_for_each_entry(msc, &msc_list, node) {
		if (msc->msc_id == id) {
			struct task_struct *owner = smp_load_acquire(&msc->initializing);

			if (owner && owner != current)
				continue;
			refcount_inc(&msc->users);
			mutex_unlock(&msc_lock);
			return msc;
		}
	}
	mutex_unlock(&msc_lock);
	return NULL;
}
EXPORT_SYMBOL_GPL(qcom_msc_get);

void qcom_msc_put(struct qcom_mpam_msc *msc)
{
	if (refcount_dec_and_test(&msc->users))
		complete(&msc->released);
}
EXPORT_SYMBOL_GPL(qcom_msc_put);

int attach_mpam_msc(struct device *dev, struct qcom_mpam_msc *msc, u32 type)
{
	struct qcom_mpam_msc *entry;

	if (!msc || !msc->ops || type != SLC || msc->qcom_msc_id.qcom_msc_type != type)
		return -EINVAL;

	mutex_lock(&msc_lock);
	list_for_each_entry(entry, &msc_list, node) {
		if (entry->msc_id == msc->msc_id) {
			mutex_unlock(&msc_lock);
			return -EEXIST;
		}
	}
	refcount_set(&msc->users, 1);
	init_completion(&msc->released);
	list_add_tail(&msc->node, &msc_list);
	mutex_unlock(&msc_lock);
	return 0;
}
EXPORT_SYMBOL_GPL(attach_mpam_msc);

void detach_mpam_msc(struct device *dev, struct qcom_mpam_msc *msc, u32 type)
{
	if (!msc || type != SLC)
		return;

	mutex_lock(&msc_lock);
	list_del_init(&msc->node);
	mutex_unlock(&msc_lock);
	qcom_msc_put(msc);
	wait_for_completion(&msc->released);
}
EXPORT_SYMBOL_GPL(detach_mpam_msc);

enum msc_operation {
	MSC_VERSION, MSC_GET, MSC_CAP, MSC_SET, MSC_RESET, MSC_CONFIG,
	MSC_READ, MSC_PRINT, MSC_CAPACITY, MSC_MISS, MSC_FE, MSC_BE,
	MSC_TOTAL_FE, MSC_TOTAL_BE,
};

/* Hold a reference throughout the callback. Nested queries are permitted. */
static int msc_dispatch(u32 id, void *arg1, void *arg2, enum msc_operation op)
{
	struct qcom_mpam_msc *msc;
	struct msc_query *query = arg1;
	union mon_values *mon = arg2;
	int ret = -EOPNOTSUPP;

	if (!arg1 || (op != MSC_VERSION && !arg2))
		return -EINVAL;
	msc = qcom_msc_get(id);
	if (!msc)
		return -ENODEV;
	if (!(smp_load_acquire(&msc->mpam_available) & MPAM_AVAILABLE) ||
	    msc->qcom_msc_id.qcom_msc_type != SLC ||
	    (op != MSC_VERSION && query->qcom_msc_id.qcom_msc_type != SLC)) {
		ret = -EINVAL;
		goto out;
	}

	switch (op) {
	case MSC_VERSION:
		if (msc->ops->get_firmware_version)
			ret = msc->ops->get_firmware_version(msc->dev, arg1);
		break;
	case MSC_GET:
		if (msc->ops->get_cache_partition)
			ret = msc->ops->get_cache_partition(msc->dev, arg1, arg2);
		break;
	case MSC_CAP:
		if (msc->ops->get_cache_partition_capability)
			ret = msc->ops->get_cache_partition_capability(msc->dev, arg1, arg2);
		break;
	case MSC_SET:
		if (msc->ops->set_cache_partition)
			ret = msc->ops->set_cache_partition(msc->dev, arg1, arg2);
		break;
	case MSC_RESET:
		if (msc->ops->reset_cache_partition)
			ret = msc->ops->reset_cache_partition(msc->dev, arg1, arg2);
		break;
	case MSC_CONFIG:
		if (msc->ops->mon_config)
			ret = msc->ops->mon_config(msc->dev, arg1, arg2);
		break;
	case MSC_PRINT:
		if (msc->ops->mon_stats_print)
			ret = msc->ops->mon_stats_print(msc->dev, arg1, arg2);
		break;
	default:
		if (!msc->ops->mon_stats_read)
			break;
		switch (op) {
		case MSC_CAPACITY: mon->ref.slc_mon_function = CACHE_CAPACITY_CONFIG; break;
		case MSC_MISS: mon->ref.slc_mon_function = CACHE_READ_MISS_CONFIG; break;
		case MSC_FE: mon->ref.slc_mon_function = CACHE_FE_MON_CONFIG; break;
		case MSC_BE: mon->ref.slc_mon_function = CACHE_BE_MON_CONFIG; break;
		case MSC_TOTAL_FE: mon->ref.slc_mon_function = CACHE_TOTAL_FE_MON_CONFIG; break;
		case MSC_TOTAL_BE: mon->ref.slc_mon_function = CACHE_TOTAL_BE_MON_CONFIG; break;
		default: break;
		}
		ret = msc->ops->mon_stats_read(msc->dev, arg1, arg2);
	}
out:
	qcom_msc_put(msc);
	return ret;
}

int msc_system_get_mpam_version(u32 id, void *arg)
{
	return msc_dispatch(id, arg, NULL, MSC_VERSION);
}
EXPORT_SYMBOL_GPL(msc_system_get_mpam_version);

int msc_system_get_partition(u32 id, void *arg1, void *arg2)
{
	return msc_dispatch(id, arg1, arg2, MSC_GET);
}
EXPORT_SYMBOL_GPL(msc_system_get_partition);

int msc_system_get_device_capability(u32 id, void *arg1, void *arg2)
{
	return msc_dispatch(id, arg1, arg2, MSC_CAP);
}
EXPORT_SYMBOL_GPL(msc_system_get_device_capability);

int msc_system_set_partition(u32 id, void *arg1, void *arg2)
{
	return msc_dispatch(id, arg1, arg2, MSC_SET);
}
EXPORT_SYMBOL_GPL(msc_system_set_partition);

int msc_system_reset_partition(u32 id, void *arg1, void *arg2)
{
	return msc_dispatch(id, arg1, arg2, MSC_RESET);
}
EXPORT_SYMBOL_GPL(msc_system_reset_partition);

int msc_system_mon_config(u32 id, void *arg1, void *arg2)
{
	return msc_dispatch(id, arg1, arg2, MSC_CONFIG);
}
EXPORT_SYMBOL_GPL(msc_system_mon_config);

int msc_system_mon_stats_read(u32 id, void *arg1, void *arg2)
{
	return msc_dispatch(id, arg1, arg2, MSC_READ);
}
EXPORT_SYMBOL_GPL(msc_system_mon_stats_read);

int msc_system_mon_read_all(u32 id, void *arg1, void *arg2)
{
	return msc_dispatch(id, arg1, arg2, MSC_PRINT);
}
EXPORT_SYMBOL_GPL(msc_system_mon_read_all);

int msc_system_mon_alloc_info(u32 id, void *arg1, void *arg2)
{
	return msc_dispatch(id, arg1, arg2, MSC_CAPACITY);
}
EXPORT_SYMBOL_GPL(msc_system_mon_alloc_info);

int msc_system_mon_read_miss_info(u32 id, void *arg1, void *arg2)
{
	return msc_dispatch(id, arg1, arg2, MSC_MISS);
}
EXPORT_SYMBOL_GPL(msc_system_mon_read_miss_info);

int msc_system_mon_fe_bw_info(u32 id, void *arg1, void *arg2)
{
	return msc_dispatch(id, arg1, arg2, MSC_FE);
}
EXPORT_SYMBOL_GPL(msc_system_mon_fe_bw_info);

int msc_system_mon_be_bw_info(u32 id, void *arg1, void *arg2)
{
	return msc_dispatch(id, arg1, arg2, MSC_BE);
}
EXPORT_SYMBOL_GPL(msc_system_mon_be_bw_info);

int msc_system_mon_total_fe_bw_info(u32 id, void *arg1, void *arg2)
{
	return msc_dispatch(id, arg1, arg2, MSC_TOTAL_FE);
}
EXPORT_SYMBOL_GPL(msc_system_mon_total_fe_bw_info);

int msc_system_mon_total_be_bw_info(u32 id, void *arg1, void *arg2)
{
	return msc_dispatch(id, arg1, arg2, MSC_TOTAL_BE);
}
EXPORT_SYMBOL_GPL(msc_system_mon_total_be_bw_info);

static int mpam_msc_probe(struct platform_device *pdev)
{
	return devm_of_platform_populate(&pdev->dev);
}

static const struct of_device_id mpam_msc_match[] = {
	{ .compatible = "qcom,mpam-msc" },
	{ }
};
MODULE_DEVICE_TABLE(of, mpam_msc_match);

static struct platform_driver mpam_msc_driver = {
	.probe = mpam_msc_probe,
	.driver = {
		.name = "mpam-msc",
		.of_match_table = mpam_msc_match,
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(mpam_msc_driver);

MODULE_DESCRIPTION("Qualcomm MPAM MSC registry");
MODULE_LICENSE("GPL");
