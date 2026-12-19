/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QCOM_SI_MEMORY_OBJECT_H
#define QCOM_SI_MEMORY_OBJECT_H

#include <linux/dma-buf.h>
#include <linux/platform_device.h>
#include "si_object.h"

int mem_object_init(struct platform_device *pdev);
int is_mem_object(struct si_object *object);
struct dma_buf *mem_object_to_dma_buf(struct si_object *object);
struct si_object *init_si_mem_object_user(struct dma_buf *dmabuf,
			void (*release)(void *), void *private);

#endif
