// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2019, 2021 The Linux Foundation. All rights reserved.
 * Copyright (c) 2023 Qualcomm Innovation Center, Inc. All rights reserved.
 */

#include <linux/module.h>
#include <linux/nvmem-consumer.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/reboot.h>
#include <linux/slab.h>
#include <linux/string.h>

struct qcom_reboot_reason {
	struct device *dev;
	struct nvmem_cell *cell;
	struct notifier_block nb;
};

static const struct {
	const char *cmd;
	u8 value;
} qcom_reboot_reasons[] = {
	{ "recovery", 0x01 },
	{ "bootloader", 0x02 },
	{ "rtc", 0x03 },
	{ "dm-verity device corrupted", 0x04 },
	{ "dm-verity enforcing", 0x05 },
	{ "keys clear", 0x06 },
};

static int qcom_reboot_reason_notify(struct notifier_block *nb,
				     unsigned long event, void *cmd)
{
	struct qcom_reboot_reason *reason =
		container_of(nb, struct qcom_reboot_reason, nb);
	unsigned int i;
	int ret;

	if (event != SYS_RESTART || !cmd)
		return NOTIFY_DONE;

	for (i = 0; i < ARRAY_SIZE(qcom_reboot_reasons); i++) {
		u8 value = qcom_reboot_reasons[i].value;

		if (strcmp(cmd, qcom_reboot_reasons[i].cmd))
			continue;
		ret = nvmem_cell_write(reason->cell, &value, sizeof(value));
		if (ret < 0)
			dev_err(reason->dev, "failed to write restart reason: %d\n", ret);
		return NOTIFY_OK;
	}

	return NOTIFY_DONE;
}

static int qcom_reboot_reason_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct qcom_reboot_reason *reason;

	reason = devm_kzalloc(dev, sizeof(*reason), GFP_KERNEL);
	if (!reason)
		return -ENOMEM;

	reason->cell = devm_nvmem_cell_get(dev, "restart_reason");
	if (IS_ERR(reason->cell))
		return dev_err_probe(dev, PTR_ERR(reason->cell),
				     "failed to get restart reason cell\n");

	reason->dev = dev;
	reason->nb.notifier_call = qcom_reboot_reason_notify;
	reason->nb.priority = 255;

	return devm_register_reboot_notifier(dev, &reason->nb);
}

static const struct of_device_id qcom_reboot_reason_match[] = {
	{ .compatible = "qcom,reboot-reason" },
	{ }
};
MODULE_DEVICE_TABLE(of, qcom_reboot_reason_match);

static struct platform_driver qcom_reboot_reason_driver = {
	.probe = qcom_reboot_reason_probe,
	.driver = {
		.name = "qcom-reboot-reason",
		.of_match_table = qcom_reboot_reason_match,
	},
};
module_platform_driver(qcom_reboot_reason_driver);

MODULE_DESCRIPTION("Qualcomm PMIC SDAM reboot reason driver");
MODULE_LICENSE("GPL");
