// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2014, The Linux Foundation. All rights reserved.
 */

#include <linux/device.h>
#include <linux/clk-provider.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/export.h>

#include "clk-regmap.h"

/**
 * clk_is_enabled_regmap - standard is_enabled() for regmap users
 *
 * @hw: clk to operate on
 *
 * Clocks that use regmap for their register I/O can set the
 * enable_reg and enable_mask fields in their struct clk_regmap and then use
 * this as their is_enabled operation, saving some code.
 */
int clk_is_enabled_regmap(struct clk_hw *hw)
{
	struct clk_regmap *rclk = to_clk_regmap(hw);
	unsigned int val;
	int ret;

	ret = regmap_read(rclk->regmap, rclk->enable_reg, &val);
	if (ret != 0)
		return ret;

	if (rclk->enable_is_inverted)
		return (val & rclk->enable_mask) == 0;
	else
		return (val & rclk->enable_mask) != 0;
}
EXPORT_SYMBOL_GPL(clk_is_enabled_regmap);

/**
 * clk_enable_regmap - standard enable() for regmap users
 *
 * @hw: clk to operate on
 *
 * Clocks that use regmap for their register I/O can set the
 * enable_reg and enable_mask fields in their struct clk_regmap and then use
 * this as their enable() operation, saving some code.
 */
int clk_enable_regmap(struct clk_hw *hw)
{
	struct clk_regmap *rclk = to_clk_regmap(hw);
	unsigned int val;

	if (rclk->enable_is_inverted)
		val = 0;
	else
		val = rclk->enable_mask;

	return regmap_update_bits(rclk->regmap, rclk->enable_reg,
				  rclk->enable_mask, val);
}
EXPORT_SYMBOL_GPL(clk_enable_regmap);

/**
 * clk_disable_regmap - standard disable() for regmap users
 *
 * @hw: clk to operate on
 *
 * Clocks that use regmap for their register I/O can set the
 * enable_reg and enable_mask fields in their struct clk_regmap and then use
 * this as their disable() operation, saving some code.
 */
void clk_disable_regmap(struct clk_hw *hw)
{
	struct clk_regmap *rclk = to_clk_regmap(hw);
	unsigned int val;

	if (rclk->enable_is_inverted)
		val = rclk->enable_mask;
	else
		val = 0;

	regmap_update_bits(rclk->regmap, rclk->enable_reg, rclk->enable_mask,
			   val);
}
EXPORT_SYMBOL_GPL(clk_disable_regmap);

/**
 * devm_clk_register_regmap - register a clk_regmap clock
 *
 * @dev: reference to the caller's device
 * @rclk: clk to operate on
 *
 * Clocks that use regmap for their register I/O should register their
 * clk_regmap struct via this function so that the regmap is initialized
 * and so that the clock is registered with the common clock framework.
 */
static LIST_HEAD(qcom_regmap_clocks);
static DEFINE_SPINLOCK(qcom_regmap_clocks_lock);

bool clk_is_regmap_clk(struct clk_hw *hw)
{
	struct clk_regmap *rclk;
	bool found = false;

	spin_lock(&qcom_regmap_clocks_lock);
	list_for_each_entry(rclk, &qcom_regmap_clocks, list_node) {
		if (&rclk->hw == hw) {
			found = true;
			break;
		}
	}
	spin_unlock(&qcom_regmap_clocks_lock);
	return found;
}
EXPORT_SYMBOL_GPL(clk_is_regmap_clk);

static void qcom_regmap_clock_remove(void *data)
{
	struct clk_regmap *rclk = data;

	spin_lock(&qcom_regmap_clocks_lock);
	list_del(&rclk->list_node);
	spin_unlock(&qcom_regmap_clocks_lock);
}

int devm_clk_register_regmap(struct device *dev, struct clk_regmap *rclk)
{
	if (dev && dev_get_regmap(dev, NULL))
		rclk->regmap = dev_get_regmap(dev, NULL);
	else if (dev && dev->parent)
		rclk->regmap = dev_get_regmap(dev->parent, NULL);

	int ret;

	rclk->dev = dev;
	ret = devm_clk_hw_register(dev, &rclk->hw);
	if (ret)
		return ret;
	spin_lock(&qcom_regmap_clocks_lock);
	list_add(&rclk->list_node, &qcom_regmap_clocks);
	spin_unlock(&qcom_regmap_clocks_lock);
	return devm_add_action_or_reset(dev, qcom_regmap_clock_remove, rclk);
}
EXPORT_SYMBOL_GPL(devm_clk_register_regmap);

int clk_runtime_get_regmap(struct clk_regmap *rclk)
{
	int ret;

	if (!rclk->dev)
		return -ENODEV;
	if (rclk->dev->parent && pm_runtime_enabled(rclk->dev->parent)) {
		ret = pm_runtime_resume_and_get(rclk->dev->parent);
		if (ret < 0)
			return ret;
	}
	if (pm_runtime_enabled(rclk->dev)) {
		ret = pm_runtime_resume_and_get(rclk->dev);
		if (ret < 0) {
			if (rclk->dev->parent && pm_runtime_enabled(rclk->dev->parent))
				pm_runtime_put_sync(rclk->dev->parent);
			return ret;
		}
	}
	return 0;
}
EXPORT_SYMBOL_GPL(clk_runtime_get_regmap);

void clk_runtime_put_regmap(struct clk_regmap *rclk)
{
	if (pm_runtime_enabled(rclk->dev))
		pm_runtime_put_sync(rclk->dev);
	if (rclk->dev->parent && pm_runtime_enabled(rclk->dev->parent))
		pm_runtime_put_sync(rclk->dev->parent);
}
EXPORT_SYMBOL_GPL(clk_runtime_put_regmap);
