// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm MPAM SCMI interface, based on the vendor driver.
 */
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/qcom_scmi_vendor.h>
#include <linux/scmi_protocol.h>
#include <soc/qcom/mpam.h>

#define MPAM_ALGO_STR 0x4D50414D4558544E

enum mpam_set_param_ids {
	PARAM_SET_CACHE_PARTITION = 1,
	PARAM_SET_CONFIG_MONITOR = 2,
	PARAM_SET_CAPTURE_ALL_MONITOR = 3,
	PARAM_SET_PLATFORM_BW_CTRL = 4,
	PARAM_SET_PLATFORM_BW_MONITOR = 5,
};

enum mpam_get_param_ids {
	PARAM_GET_MPAM_VERSION = 1,
	PARAM_GET_CACHE_PARTITION = 2,
	PARAM_GET_PLATFORM_BW_CTRL_CONFIG = 3,
};

/* Serialize exported calls against unbind of the SCMI consumer. */
static DEFINE_MUTEX(mpam_lock);
static struct scmi_protocol_handle *mpam_ph;
static const struct qcom_scmi_vendor_ops *mpam_ops;

static int mpam_set(u32 id, void *param, size_t size)
{
	int ret = -ENODEV;

	mutex_lock(&mpam_lock);
	if (mpam_ops)
		ret = mpam_ops->set_param(mpam_ph, param, MPAM_ALGO_STR, id, size);
	mutex_unlock(&mpam_lock);
	return ret;
}

static int mpam_get(u32 id, void *buf, size_t tx, size_t rx)
{
	int ret = -ENODEV;

	mutex_lock(&mpam_lock);
	if (mpam_ops)
		ret = mpam_ops->get_param(mpam_ph, buf, MPAM_ALGO_STR, id, tx, rx);
	mutex_unlock(&mpam_lock);
	return ret;
}

int qcom_mpam_set_cache_partition(struct mpam_set_cache_partition *param)
{
	return mpam_set(PARAM_SET_CACHE_PARTITION, param, sizeof(*param));
}
EXPORT_SYMBOL_GPL(qcom_mpam_set_cache_partition);

int qcom_mpam_get_version(struct mpam_ver_ret *ver)
{
	return mpam_get(PARAM_GET_MPAM_VERSION, ver, 0, sizeof(*ver));
}
EXPORT_SYMBOL_GPL(qcom_mpam_get_version);

int qcom_mpam_get_cache_partition(struct mpam_read_cache_portion *param,
				  struct mpam_config_val *val)
{
	union {
		struct mpam_read_cache_portion req;
		struct mpam_config_val res;
	} buf = { .req = *param };
	int ret;

	ret = mpam_get(PARAM_GET_CACHE_PARTITION, &buf, sizeof(buf.req), sizeof(buf.res));
	if (!ret)
		*val = buf.res;
	return ret;
}
EXPORT_SYMBOL_GPL(qcom_mpam_get_cache_partition);

int qcom_mpam_config_monitor(struct mpam_monitor_configuration *param)
{
	return mpam_set(PARAM_SET_CONFIG_MONITOR, param, sizeof(*param));
}
EXPORT_SYMBOL_GPL(qcom_mpam_config_monitor);

int qcom_mpam_set_platform_bw_ctrl(struct platform_mpam_bw_ctrl_cfg *param)
{
	return mpam_set(PARAM_SET_PLATFORM_BW_CTRL, param, sizeof(*param));
}
EXPORT_SYMBOL_GPL(qcom_mpam_set_platform_bw_ctrl);

int qcom_mpam_get_platform_bw_ctrl(struct platform_mpam_read_bw_ctrl *param,
				   struct platform_mpam_bw_ctrl_config *val)
{
	union {
		struct platform_mpam_read_bw_ctrl req;
		struct platform_mpam_bw_ctrl_config res;
	} buf = { .req = *param };
	int ret;

	ret = mpam_get(PARAM_GET_PLATFORM_BW_CTRL_CONFIG, &buf, sizeof(buf.req), sizeof(buf.res));
	if (!ret)
		*val = buf.res;
	return ret;
}
EXPORT_SYMBOL_GPL(qcom_mpam_get_platform_bw_ctrl);

int qcom_mpam_set_platform_bw_monitor(struct platform_mpam_bw_monitor_cfg *param)
{
	return mpam_set(PARAM_SET_PLATFORM_BW_MONITOR, param, sizeof(*param));
}
EXPORT_SYMBOL_GPL(qcom_mpam_set_platform_bw_monitor);

static int qcom_mpam_probe(struct platform_device *pdev)
{
	struct scmi_protocol_handle *ph;
	const struct qcom_scmi_vendor_ops *ops;
	struct scmi_device *sdev;
	int ret = 0;

	sdev = qcom_scmi_device_get(&pdev->dev, QCOM_PLAT_CPUCP);
	if (IS_ERR(sdev))
		return PTR_ERR(sdev);
	ops = sdev->handle->devm_protocol_get(sdev, QCOM_SCMI_VENDOR_PROTOCOL, &ph);
	if (IS_ERR(ops))
		return PTR_ERR(ops);

	mutex_lock(&mpam_lock);
	if (mpam_ops) {
		ret = -EBUSY;
	} else {
		mpam_ph = ph;
		mpam_ops = ops;
	}
	mutex_unlock(&mpam_lock);
	return ret;
}

static void qcom_mpam_remove(struct platform_device *pdev)
{
	mutex_lock(&mpam_lock);
	mpam_ops = NULL;
	mpam_ph = NULL;
	mutex_unlock(&mpam_lock);
}

static const struct of_device_id qcom_mpam_match[] = {
	{ .compatible = "qcom,mpam" },
	{ }
};
MODULE_DEVICE_TABLE(of, qcom_mpam_match);

static struct platform_driver qcom_mpam_driver = {
	.probe = qcom_mpam_probe,
	.remove = qcom_mpam_remove,
	.driver = {
		.name = "qcom-mpam",
		.of_match_table = qcom_mpam_match,
		.suppress_bind_attrs = true,
	},
};

static int __init qcom_mpam_init(void)
{
	int ret = qcom_mpam_rpmsg_init();

	if (ret)
		return ret;
	ret = platform_driver_register(&qcom_mpam_driver);
	if (ret)
		qcom_mpam_rpmsg_exit();
	return ret;
}

static void __exit qcom_mpam_exit(void)
{
	platform_driver_unregister(&qcom_mpam_driver);
	qcom_mpam_rpmsg_exit();
}
module_init(qcom_mpam_init);
module_exit(qcom_mpam_exit);
MODULE_SOFTDEP("pre: qcom_scmi_client");
MODULE_DESCRIPTION("Qualcomm MPAM SCMI interface");
MODULE_LICENSE("GPL");
