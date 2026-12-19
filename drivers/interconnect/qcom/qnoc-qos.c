// SPDX-License-Identifier: GPL-2.0
/*
 * Qualcomm QNOC QoS register configuration.
 * Copyright (c) 2020, The Linux Foundation. All rights reserved.
 * Copyright (c) 2024 Qualcomm Innovation Center, Inc. All rights reserved.
 */

#include <linux/bitfield.h>
#include <linux/interconnect-provider.h>
#include <linux/platform_device.h>
#include <linux/module.h>
#include <linux/regmap.h>

#include "icc-rpmh.h"

/* QNOC QoS */
#define QOSGEN_MAINCTL_LO(p, qp)	(0x8 + (p->port_offsets[qp]))
#define QOS_SLV_URG_MSG_EN_MASK		GENMASK(3, 3)
#define QOS_DFLT_PRIO_MASK		GENMASK(6, 4)
#define QOS_DISABLE_MASK		GENMASK(24, 24)

/**
 * qcom_icc_set_qos - initialize static QoS configurations
 * @qp: qcom icc provider to which @node belongs
 * @node: qcom icc node to operate on
 */
int qcom_icc_set_qos(struct qcom_icc_provider *qp,
			    struct qcom_icc_node *node)
{
	const struct qcom_icc_qosbox *qos = node->qosbox;
	u32 val = FIELD_PREP(QOS_DISABLE_MASK, qos->prio_fwd_disable) |
		  FIELD_PREP(QOS_DFLT_PRIO_MASK, qos->prio) |
		  FIELD_PREP(QOS_SLV_URG_MSG_EN_MASK, qos->urg_fwd);
	int port, ret;

	for (port = 0; port < qos->num_ports; port++) {
		ret = regmap_update_bits(qp->regmap, QOSGEN_MAINCTL_LO(qos, port),
					 QOS_DISABLE_MASK | QOS_DFLT_PRIO_MASK |
					 QOS_SLV_URG_MSG_EN_MASK, val);
		if (ret)
			return ret;
	}

	return 0;
}

EXPORT_SYMBOL_GPL(qcom_icc_set_qos);

MODULE_DESCRIPTION("Qualcomm QNOC QoS configuration");
MODULE_LICENSE("GPL");
