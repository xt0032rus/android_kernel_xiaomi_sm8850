/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __QCOM_QTEE_HEAP_H
#define __QCOM_QTEE_HEAP_H

#include <linux/types.h>

struct dma_buf;

int qcom_qtee_heap_share(struct dma_buf *dmabuf, phys_addr_t *phys);
void qcom_qtee_heap_unshare(struct dma_buf *dmabuf);

#endif
