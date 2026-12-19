/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_QCOM_MPAM_TASK_H
#define _LINUX_QCOM_MPAM_TASK_H

#include <linux/sched.h>

/*
 * Use task_struct's second Android KABI reserve without changing its type.
 * QTI_MPAM_TASK_TAGS requires CONFIG_ANDROID_KABI_RESERVE. The tag is copied
 * on fork and zero denotes the default partition.
 */
#ifdef CONFIG_QTI_MPAM_TASK_TAGS
static inline u64 qcom_mpam_task_get_tag(struct task_struct *task)
{
	return READ_ONCE(task->__kabi_reserved2);
}

static inline void qcom_mpam_task_set_tag(struct task_struct *task, u64 tag)
{
	WRITE_ONCE(task->__kabi_reserved2, tag);
}

/* Low eight bits identify the partition. */
u64 qcom_mpam_new_tag(unsigned int partition);
#endif

#endif
