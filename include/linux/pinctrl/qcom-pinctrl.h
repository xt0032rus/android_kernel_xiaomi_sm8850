/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_PINCTRL_QCOM_PINCTRL_H
#define _LINUX_PINCTRL_QCOM_PINCTRL_H

#include <linux/types.h>

struct resource;

int msm_qup_write(u32 mode, u32 value);
int msm_qup_read(unsigned int mode);

int msm_gpio_mpm_wake_set(unsigned int gpio, bool enable);

bool msm_gpio_get_pin_address(unsigned int gpio, struct resource *res);

#endif
