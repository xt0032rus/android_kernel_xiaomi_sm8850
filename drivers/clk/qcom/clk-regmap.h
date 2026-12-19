/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (c) 2014, The Linux Foundation. All rights reserved. */

#ifndef __QCOM_CLK_REGMAP_H__
#define __QCOM_CLK_REGMAP_H__

#include <linux/clk-provider.h>
#include <linux/list.h>
#include <soc/qcom/crm.h>
#include "vdd-class.h"

struct regmap;
struct clk_crm;
struct clk_regmap_ops {
	unsigned long (*calc_pll)(struct clk_hw *hw, u32 l, u64 alpha);
	unsigned long (*set_crm_rate)(struct clk_hw *hw, enum crm_drv_type type,
				      u32 client, u32 state, unsigned long rate);
	unsigned long (*set_crmb_rate)(struct clk_hw *hw, enum crm_drv_type type,
				       u32 client, u32 resource, u32 state,
				       u32 ab, u32 ib);
};

/**
 * struct clk_regmap - regmap supporting clock
 * @hw:		handle between common and hardware-specific interfaces
 * @regmap:	regmap to use for regmap helpers and/or by providers
 * @enable_reg: register when using regmap enable/disable ops
 * @enable_mask: mask when using regmap enable/disable ops
 * @enable_is_inverted: flag to indicate set enable_mask bits to disable
 *                      when using clock_enable_regmap and friends APIs.
 */
struct clk_regmap {
	struct clk_hw hw;
	struct regmap *regmap;
	unsigned int enable_reg;
	unsigned int enable_mask;
	bool enable_is_inverted;
	struct clk_regmap_ops *ops;
	int (*set_flags)(struct clk_hw *hw, unsigned long flags);
	struct list_head list_node;
	struct device *dev;
	struct clk_crm *crm;
	struct clk_vdd_class_data vdd_data;
	u8 crm_vcd, crm_base_node, crm_num_node;
};

static inline struct clk_regmap *to_clk_regmap(struct clk_hw *hw)
{
	return container_of(hw, struct clk_regmap, hw);
}

int clk_is_enabled_regmap(struct clk_hw *hw);
int clk_enable_regmap(struct clk_hw *hw);
void clk_disable_regmap(struct clk_hw *hw);
int clk_runtime_get_regmap(struct clk_regmap *rclk);
void clk_runtime_put_regmap(struct clk_regmap *rclk);
bool clk_is_regmap_clk(struct clk_hw *hw);
int devm_clk_register_regmap(struct device *dev, struct clk_regmap *rclk);

#endif
