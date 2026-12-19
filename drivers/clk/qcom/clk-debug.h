/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __QCOM_CLK_DEBUG_H__
#define __QCOM_CLK_DEBUG_H__
#include <linux/seq_file.h>
#include <linux/clk-provider.h>
#define WARN_CLK(hw, cond, fmt, ...) WARN(cond, fmt, ##__VA_ARGS__)
#define clock_debug_output(m, fmt, ...) do { if (m) seq_printf(m, fmt, ##__VA_ARGS__); else pr_info(fmt, ##__VA_ARGS__); } while (0)
#define clock_debug_output_cont(s, fmt, ...) pr_cont(fmt, ##__VA_ARGS__)
static inline int clk_hw_debug_register(struct device *dev, struct clk_hw *hw) { return 0; }
static inline void clk_debug_register_minidump(struct clk_hw *hw) {}
static inline void clk_common_debug_init(struct clk_hw *hw, struct dentry *dentry) {}
#endif
