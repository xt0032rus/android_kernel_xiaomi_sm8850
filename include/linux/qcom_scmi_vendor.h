/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Qcom scmi vendor protocol's header
 *
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#ifndef _QCOM_SCMI_VENDOR_H
#define _QCOM_SCMI_VENDOR_H

#include <linux/bitfield.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/types.h>

#define QCOM_SCMI_VENDOR_PROTOCOL    0x80

enum qcom_scmi_platforms {
	QCOM_PLAT_CPUCP,
	QCOM_PLAT_PDP0,
	QCOM_PLAT_PDP1,
	QCOM_PLAT_PDP2,
	NUM_QCOM_SCMI_PLATFORMS,
};

struct scmi_protocol_handle;

struct scmi_device;

#if IS_REACHABLE(CONFIG_QCOM_SCMI_CLIENT)
/* The returned device is linked to consumer until the consumer unbinds. */
struct scmi_device *qcom_scmi_device_get(struct device *consumer,
					 enum qcom_scmi_platforms platform);
#else
static inline struct scmi_device *
qcom_scmi_device_get(struct device *consumer, enum qcom_scmi_platforms platform)
{
	return ERR_PTR(-ENODEV);
}
#endif

/**
 * struct qcom_scmi_vendor_ops - represents the various operations provided
 *      by qcom scmi vendor protocol
 *
 * @set_param: set scmi vendor protocol parameter specified by param_id
 * @get_param: retrieve parameter specified by param_id
 * @start_activity: Intiate a specific activity defined by algo_str
 * @stop_activity: Halt previously iniated activity specified by algo_str
 */
struct qcom_scmi_vendor_ops {
	int (*set_param)(const struct scmi_protocol_handle *ph, void *buf, u64 algo_str,
		u32 param_id, size_t size);
	int (*get_param)(const struct scmi_protocol_handle *ph, void *buf, u64 algo_str,
		u32 param_id, size_t tx_size, size_t rx_size);
	int (*start_activity)(const struct scmi_protocol_handle *ph, void *buf, u64 algo_str,
		u32 param_id, size_t size);
	int (*stop_activity)(const struct scmi_protocol_handle *ph, void *buf, u64 algo_str,
		u32 param_id, size_t size);
};

#endif /* _QCOM_SCMI_VENDOR_H */
