/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MHI_MISC_H_
#define _MHI_MISC_H_
#include <linux/mhi.h>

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
