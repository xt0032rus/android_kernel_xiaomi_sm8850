// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm MPAM DSP bandwidth interface, based on the vendor driver.
 */
#include <linux/completion.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/rpmsg.h>
#include <linux/spinlock.h>
#include <soc/qcom/mpam.h>

#include "mpam_dsp.h"

#define MPAM_RPMSG_TIMEOUT msecs_to_jiffies(100)

/* The protocol has no request ID. Serialize requests and quarantine timeouts. */
static DEFINE_MUTEX(request_lock);
static DEFINE_SPINLOCK(state_lock);
static DECLARE_COMPLETION(reply);
static struct rpmsg_device *mpam_rpdev;
static struct dsp_status_t dsp_status;
static unsigned int dsp_version;
static bool waiting;
static bool channel_broken;
static struct platform_mpam_bw_limit_cfg bw_limit = {
	.limit_ratio = -1,
	.limit_mbps = -1,
};

struct platform_mpam_bw_limit_cfg *qcom_mpam_get_bw_limit(void)
{
	return &bw_limit;
}
EXPORT_SYMBOL_GPL(qcom_mpam_get_bw_limit);

static void update_limit(void)
{
	WRITE_ONCE(bw_limit.limit_ratio, dsp_status.ratio);
	WRITE_ONCE(bw_limit.limit_mbps, dsp_status.bwlimit);
	WRITE_ONCE(bw_limit.max_bw, dsp_status.bwmax);
}

static int mpam_request(unsigned int feature, unsigned int ratio)
{
	struct mpam2dsp_msg_t msg = {
		.feature_id = feature,
		.size = sizeof(msg),
		.version = MPAM_DSP_GLINK_VERSION,
	};
	struct rpmsg_device *dev;
	unsigned long flags;
	int ret;

	if (feature == MPAM_DSP_FEATURE_SET_BW_LIMIT) {
		msg.fs.limit_params.set_ratio = 1;
		msg.fs.limit_params.ratio = ratio;
	}

	mutex_lock(&request_lock);
	spin_lock_irqsave(&state_lock, flags);
	dev = mpam_rpdev;
	if (!dev || !dsp_version || channel_broken) {
		spin_unlock_irqrestore(&state_lock, flags);
		ret = -ENODEV;
		goto out;
	}
	reinit_completion(&reply);
	waiting = true;
	spin_unlock_irqrestore(&state_lock, flags);

	ret = rpmsg_send(dev->ept, &msg, sizeof(msg));
	if (!ret && !wait_for_completion_timeout(&reply, MPAM_RPMSG_TIMEOUT))
		ret = -ETIMEDOUT;

	spin_lock_irqsave(&state_lock, flags);
	waiting = false;
	if (ret) {
		/* A late response cannot be matched to a subsequent request. */
		channel_broken = true;
		WRITE_ONCE(bw_limit.limit_ratio, -1);
		WRITE_ONCE(bw_limit.limit_mbps, -1);
	} else if (dsp_status.status != MPAM_DSP_CMD_SUCCESS) {
		ret = -EIO;
	} else {
		update_limit();
	}
	spin_unlock_irqrestore(&state_lock, flags);
out:
	mutex_unlock(&request_lock);
	return ret;
}

int qcom_mpam_get_bw_limit_rpmsg(void)
{
	return mpam_request(MPAM_DSP_FEATURE_GET_BW_LIMIT, 0);
}
EXPORT_SYMBOL_GPL(qcom_mpam_get_bw_limit_rpmsg);

int qcom_mpam_set_bw_limit_rpmsg(int ratio)
{
	if (ratio < 0 || ratio > 100)
		return -EINVAL;
	return mpam_request(MPAM_DSP_FEATURE_SET_BW_LIMIT, ratio);
}
EXPORT_SYMBOL_GPL(qcom_mpam_set_bw_limit_rpmsg);

static int mpam_rpmsg_callback(struct rpmsg_device *dev, void *data, int len,
			       void *priv, u32 addr)
{
	struct dsp2mpam_msg_t *msg = data;
	unsigned long flags;

	if (!msg || len < sizeof(*msg) || msg->size < sizeof(*msg) || msg->size > len)
		return -EINVAL;
	if (msg->feature_id != MPAM_DSP_FEATURE_STATUS || !msg->version)
		return -EINVAL;

	spin_lock_irqsave(&state_lock, flags);
	if (mpam_rpdev != dev || channel_broken)
		goto out;
	if (!dsp_version) {
		dsp_status = msg->fs.dsp_state;
		dsp_version = msg->version;
		update_limit();
	} else if (waiting) {
		dsp_status = msg->fs.dsp_state;
		waiting = false;
		complete(&reply);
	}
out:
	spin_unlock_irqrestore(&state_lock, flags);
	return 0;
}

static int mpam_rpmsg_probe(struct rpmsg_device *dev)
{
	unsigned long flags;
	int ret = 0;

	mutex_lock(&request_lock);
	spin_lock_irqsave(&state_lock, flags);
	if (mpam_rpdev) {
		ret = -EBUSY;
	} else {
		mpam_rpdev = dev;
		dsp_version = 0;
		channel_broken = false;
		waiting = false;
	}
	spin_unlock_irqrestore(&state_lock, flags);
	mutex_unlock(&request_lock);
	return ret;
}

static void mpam_rpmsg_remove(struct rpmsg_device *dev)
{
	unsigned long flags;

	/* Keep the endpoint alive until any in-flight request has finished. */
	mutex_lock(&request_lock);
	spin_lock_irqsave(&state_lock, flags);
	if (mpam_rpdev == dev) {
		mpam_rpdev = NULL;
		dsp_version = 0;
		waiting = false;
		WRITE_ONCE(bw_limit.limit_ratio, -1);
		WRITE_ONCE(bw_limit.limit_mbps, -1);
		WRITE_ONCE(bw_limit.max_bw, 0);
	}
	spin_unlock_irqrestore(&state_lock, flags);
	mutex_unlock(&request_lock);
}

static const struct rpmsg_device_id mpam_rpmsg_ids[] = {
	{ MPAM_DSP_GLINK_GUID },
	{ }
};
MODULE_DEVICE_TABLE(rpmsg, mpam_rpmsg_ids);

static struct rpmsg_driver mpam_rpmsg_driver = {
	.id_table = mpam_rpmsg_ids,
	.probe = mpam_rpmsg_probe,
	.remove = mpam_rpmsg_remove,
	.callback = mpam_rpmsg_callback,
	.drv = { .name = "qcom_mpam_rpmsg" },
};

int qcom_mpam_rpmsg_init(void)
{
	return register_rpmsg_driver(&mpam_rpmsg_driver);
}

void qcom_mpam_rpmsg_exit(void)
{
	unregister_rpmsg_driver(&mpam_rpmsg_driver);
}
