/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QCOM_SI_BRIDGE_H
#define QCOM_SI_BRIDGE_H

#include <linux/firmware/qcom/qcom_tzmem.h>
#include <linux/sizes.h>
#include <linux/string.h>

struct qtee_shm {
	phys_addr_t paddr;
	void *vaddr;
	size_t size;
};

static inline int si_shm_alloc(struct qcom_tzmem_pool *pool, size_t size,
			       struct qtee_shm *shm)
{
	shm->vaddr = qcom_tzmem_alloc(pool, size, GFP_KERNEL);
	if (!shm->vaddr)
		return -ENOMEM;
	shm->paddr = qcom_tzmem_to_phys(shm->vaddr);
	shm->size = size;
	return 0;
}

static inline void si_shm_free(struct qtee_shm *shm)
{
	memzero_explicit(shm->vaddr, shm->size);
	qcom_tzmem_free(shm->vaddr);
}

bool si_core_ready(void);

#endif
