// SPDX-License-Identifier: GPL-2.0-only
/*
 * Coherent memory registrations for Qualcomm GLINK zero-copy messages.
 */
#include <linux/err.h>
#include <linux/completion.h>
#include <linux/refcount.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/overflow.h>
#include <linux/rculist.h>
#include <linux/slab.h>
#include <linux/rpmsg/qcom_glink.h>
#include "qcom_glink_native.h"

struct qcom_glink_mem_entry {
	void *va;
	u64 da;
	size_t len;
	struct list_head node;
	refcount_t refs;
	struct completion released;
};

static LIST_HEAD(glink_mem_entries);
static DEFINE_MUTEX(glink_mem_lock);

/*
 * The caller owns a coherent DMA allocation and must retain it until
 * qcom_glink_mem_entry_remove() returns. Registration and removal may sleep.
 */
struct qcom_glink_mem_entry *
qcom_glink_mem_entry_add(void *va, dma_addr_t dma, size_t len)
{
	struct qcom_glink_mem_entry *entry, *other;
	u64 da = dma, end;

	if (ZERO_OR_NULL_PTR(va) || !len || check_add_overflow(da, (u64)len, &end))
		return ERR_PTR(-EINVAL);

	entry = kzalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry)
		return ERR_PTR(-ENOMEM);
	refcount_set(&entry->refs, 1);
	init_completion(&entry->released);
	entry->va = va;
	entry->da = da;
	entry->len = len;

	mutex_lock(&glink_mem_lock);
	list_for_each_entry(other, &glink_mem_entries, node) {
		if (da < other->da + other->len && other->da < end) {
			mutex_unlock(&glink_mem_lock);
			kfree(entry);
			return ERR_PTR(-EEXIST);
		}
	}
	list_add_rcu(&entry->node, &glink_mem_entries);
	mutex_unlock(&glink_mem_lock);
	return entry;
}
EXPORT_SYMBOL_GPL(qcom_glink_mem_entry_add);

void qcom_glink_mem_entry_remove(struct qcom_glink_mem_entry *entry)
{
	if (IS_ERR_OR_NULL(entry))
		return;

	mutex_lock(&glink_mem_lock);
	list_del_rcu(&entry->node);
	mutex_unlock(&glink_mem_lock);
	synchronize_rcu();
	if (!refcount_dec_and_test(&entry->refs))
		wait_for_completion(&entry->released);
	kfree(entry);
}
EXPORT_SYMBOL_GPL(qcom_glink_mem_entry_remove);

/* The returned pointer is valid only inside the caller's RCU read section. */
void *qcom_glink_mem_lookup(u64 da, size_t len)
{
	struct qcom_glink_mem_entry *entry;

	if (!len)
		return NULL;

	list_for_each_entry_rcu(entry, &glink_mem_entries, node) {
		u64 offset;

		if (da < entry->da)
			continue;
		offset = da - entry->da;
		if (offset <= entry->len && len <= entry->len - offset)
			return entry->va + offset;
	}
	return NULL;
}

/* Hold a registration across a deferred receive. Removal waits for users. */
void *qcom_glink_mem_get(u64 da, size_t len, struct qcom_glink_mem_entry **out)
{
	struct qcom_glink_mem_entry *entry;
	void *ptr = NULL;

	*out = NULL;
	if (!len)
		return NULL;
	rcu_read_lock();
	list_for_each_entry_rcu(entry, &glink_mem_entries, node) {
		u64 offset;

		if (da < entry->da)
			continue;
		offset = da - entry->da;
		if (offset <= entry->len && len <= entry->len - offset &&
		    refcount_inc_not_zero(&entry->refs)) {
			*out = entry;
			ptr = entry->va + offset;
			break;
		}
	}
	rcu_read_unlock();
	return ptr;
}

void qcom_glink_mem_put(struct qcom_glink_mem_entry *entry)
{
	if (entry && refcount_dec_and_test(&entry->refs))
		complete(&entry->released);
}
