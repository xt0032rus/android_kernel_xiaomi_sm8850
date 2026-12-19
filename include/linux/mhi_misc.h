/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MHI_MISC_H_
#define _MHI_MISC_H_
#include <linux/mhi.h>

struct mhi_buf_extended {
	struct list_head node;
	void *buf;
	const char *name;
	dma_addr_t dma_addr;
	phys_addr_t phys_addr;
	size_t len;
	bool is_io;
};

int mhi_device_configure(struct mhi_device *mhi_dev, enum dma_data_direction dir,
                         struct mhi_buf *cfg_tbl, int elements);

enum MHI_DEBUG_LEVEL {
	MHI_MSG_LVL_VERBOSE,
	MHI_MSG_LVL_INFO,
	MHI_MSG_LVL_ERROR,
	MHI_MSG_LVL_CRITICAL,
	MHI_MSG_LVL_MASK_ALL,
	MHI_MSG_LVL_MAX,
};

struct mhi_device *mhi_get_device_for_channel(struct mhi_controller *cntrl,
					      u32 channel);
long mhi_device_ioctl(struct mhi_device *mhi_dev, unsigned int cmd,
		      unsigned long arg);
#endif
