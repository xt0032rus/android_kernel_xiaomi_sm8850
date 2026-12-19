/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __QCOM_CLK_DUMMY_H
#define __QCOM_CLK_DUMMY_H
#include <linux/clk-provider.h>
#include <linux/reset-controller.h>
struct clk_dummy {
	struct clk_hw hw;
	struct reset_controller_dev reset;
	unsigned long rrate;
};

extern const struct clk_ops clk_dummy_ops;
#endif
