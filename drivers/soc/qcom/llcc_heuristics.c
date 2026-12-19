// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2024-2025, Qualcomm Innovation Center, Inc. All rights reserved.
 */

#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/qcom_scmi_vendor.h>
#include <linux/scmi_protocol.h>
#include <soc/qcom/llcc_heuristics.h>

struct llcc_heuristics {
	struct scmi_device *sdev;
	struct scmi_protocol_handle *ph;
	const struct qcom_scmi_vendor_ops *ops;
	bool v2;
};

static void llcc_protocol_put(void *data)
{
	struct scmi_device *sdev = data;

	sdev->handle->devm_protocol_put(sdev, QCOM_SCMI_VENDOR_PROTOCOL);
}

static int llcc_set(struct llcc_heuristics *data, void *params, size_t size,
		    u32 command)
{
	return data->ops->set_param(data->ph, params,
				    SCID_HEURISTICS_SCMI_STR, command, size);
}

static int heuristics_scid_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct llcc_heuristics *data;
	struct scid_heuristics_params v1 = {};
	struct scid_heuristics_params_v2 v2 = {};
	u32 scid, freq, residency;
	bool enabled;
	int count, i, ret;

	data = devm_kzalloc(dev, sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;

	data->v2 = !dev->parent ||
		!of_device_is_compatible(dev->parent->of_node, "qcom,sun-llcc");
	ret = of_property_read_u32(np, "qcom,heuristics-scid", &scid);
	if (ret)
		return dev_err_probe(dev, ret, "Missing heuristics SCID\n");
	enabled = of_property_read_bool(np, "qcom,scid-heuristics-enabled");
	count = of_property_count_u32_elems(np, "qcom,freq-threshold-idx");
	if (enabled && (count <= 0 || count > (data->v2 ? CD_MAX_V2 : CD_MAX)))
		return dev_err_probe(dev, -EINVAL, "Invalid frequency thresholds\n");

	if (data->v2) {
		v2.heuristics_scid = enabled ? scid : 0;
		v2.scid_heuristics_enabled = enabled;
	} else {
		v1.heuristics_scid = enabled ? scid : 0;
		v1.scid_heuristics_enabled = enabled;
	}

	for (i = 0; enabled && i < count; i++) {
		ret = of_property_read_u32_index(np, "qcom,freq-threshold-idx", i, &freq);
		if (ret)
			return ret;
		ret = of_property_read_u32_index(np, "qcom,frequency-threshold-residency",
						 i, &residency);
		if (ret)
			return dev_err_probe(dev, ret, "Missing residency\n");
		if (data->v2) {
			v2.freq_idx[i] = freq;
			v2.freq_idx_residency[i] = residency;
		} else {
			v1.freq_idx[i] = freq;
			v1.freq_idx_residency[i] = residency;
		}
	}

	data->sdev = qcom_scmi_device_get(dev, QCOM_PLAT_CPUCP);
	if (IS_ERR(data->sdev))
		return PTR_ERR(data->sdev);
	data->ops = data->sdev->handle->devm_protocol_get(data->sdev,
					QCOM_SCMI_VENDOR_PROTOCOL, &data->ph);
	if (IS_ERR(data->ops))
		return dev_err_probe(dev, PTR_ERR(data->ops), "SCMI protocol unavailable\n");
	ret = devm_add_action_or_reset(dev, llcc_protocol_put, data->sdev);
	if (ret)
		return ret;

	if (data->v2)
		ret = llcc_set(data, &v2, sizeof(v2),
			       enabled ? HEURISTICS_INIT : SCID_ACTIVATION_CONTROL);
	else
		ret = llcc_set(data, &v1, sizeof(v1),
			       enabled ? HEURISTICS_INIT : SCID_ACTIVATION_CONTROL);
	if (ret)
		return dev_err_probe(dev, ret, "SCMI configuration failed\n");

	platform_set_drvdata(pdev, data);
	return 0;
}

static void heuristics_scid_remove(struct platform_device *pdev)
{
	struct llcc_heuristics *data = platform_get_drvdata(pdev);
	struct scid_heuristics_params v1 = {};
	struct scid_heuristics_params_v2 v2 = {};
	int ret;

	if (data->v2)
		ret = llcc_set(data, &v2, sizeof(v2), SCID_ACTIVATION_CONTROL);
	else
		ret = llcc_set(data, &v1, sizeof(v1), SCID_ACTIVATION_CONTROL);
	if (ret)
		dev_warn(&pdev->dev, "Failed to disable heuristics: %d\n", ret);
}

static const struct of_device_id heuristics_scid_table[] = {
	{ .compatible = "qcom,scid-heuristics" },
	{}
};
MODULE_DEVICE_TABLE(of, heuristics_scid_table);

static struct platform_driver heuristics_scid_driver = {
	.driver = {
		.name = "scid-heuristics",
		.of_match_table = heuristics_scid_table,
	},
	.probe = heuristics_scid_probe,
	.remove = heuristics_scid_remove,
};
module_platform_driver(heuristics_scid_driver);
MODULE_DESCRIPTION("Qualcomm LLCC SCID heuristics");
MODULE_LICENSE("GPL");
