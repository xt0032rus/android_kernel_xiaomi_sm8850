// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#include <linux/device.h>
#include <linux/err.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/qcom_scmi_vendor.h>
#include <linux/scmi_protocol.h>
#include <linux/string.h>

static const char * const platform_names[] = {
	[QCOM_PLAT_CPUCP] = "CPUCP",
	[QCOM_PLAT_PDP0] = "PDP0",
	[QCOM_PLAT_PDP1] = "PDP1",
	[QCOM_PLAT_PDP2] = "PDP2",
};

static DEFINE_MUTEX(scmi_devices_lock);
static struct scmi_device *scmi_devices[NUM_QCOM_SCMI_PLATFORMS];

/*
 * Link the consumer to the bound SCMI device. The driver core then unbinds
 * consumers before the supplier, and removes the link with the consumer.
 */
struct scmi_device *qcom_scmi_device_get(struct device *consumer,
				       enum qcom_scmi_platforms platform)
{
	struct scmi_device *sdev;

	if (!consumer || (unsigned int)platform >= NUM_QCOM_SCMI_PLATFORMS)
		return ERR_PTR(-EINVAL);

	mutex_lock(&scmi_devices_lock);
	sdev = scmi_devices[platform];
	if (!sdev || !device_link_add(consumer, &sdev->dev,
				     DL_FLAG_AUTOREMOVE_CONSUMER))
		sdev = ERR_PTR(-EPROBE_DEFER);
	mutex_unlock(&scmi_devices_lock);
	return sdev;
}
EXPORT_SYMBOL_GPL(qcom_scmi_device_get);

static int qcom_scmi_client_probe(struct scmi_device *sdev)
{
	const char *sub_vendor;
	int i, ret = 0;

	if (!sdev->handle || !sdev->handle->version)
		return -ENODEV;

	sub_vendor = sdev->handle->version->sub_vendor_id;
	for (i = 0; i < NUM_QCOM_SCMI_PLATFORMS; i++)
		if (!strncmp(platform_names[i], sub_vendor, SCMI_SHORT_NAME_MAX_SIZE))
			break;

	if (i == NUM_QCOM_SCMI_PLATFORMS) {
		dev_warn(&sdev->dev, "Unknown sub-vendor, using CPUCP\n");
		i = QCOM_PLAT_CPUCP;
	}

	mutex_lock(&scmi_devices_lock);
	if (scmi_devices[i])
		ret = -EBUSY;
	else
		scmi_devices[i] = sdev;
	mutex_unlock(&scmi_devices_lock);
	return ret;
}

static void qcom_scmi_client_remove(struct scmi_device *sdev)
{
	int i;

	mutex_lock(&scmi_devices_lock);
	for (i = 0; i < NUM_QCOM_SCMI_PLATFORMS; i++)
		if (scmi_devices[i] == sdev)
			scmi_devices[i] = NULL;
	mutex_unlock(&scmi_devices_lock);
}

static const struct scmi_device_id qcom_scmi_client_ids[] = {
	{ .protocol_id = QCOM_SCMI_VENDOR_PROTOCOL,
	  .name = "qcom_scmi_vendor_protocol" },
	{ }
};
MODULE_DEVICE_TABLE(scmi, qcom_scmi_client_ids);

static struct scmi_driver qcom_scmi_client_driver = {
	.name = "qcom-scmi-client",
	.probe = qcom_scmi_client_probe,
	.remove = qcom_scmi_client_remove,
	.id_table = qcom_scmi_client_ids,
};
module_scmi_driver(qcom_scmi_client_driver);

MODULE_SOFTDEP("pre: qcom_scmi_vendor");
MODULE_DESCRIPTION("Qualcomm SCMI vendor device client");
MODULE_LICENSE("GPL");
