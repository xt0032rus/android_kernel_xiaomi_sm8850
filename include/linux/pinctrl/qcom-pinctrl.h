/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_PINCTRL_QCOM_PINCTRL_H
#define _LINUX_PINCTRL_QCOM_PINCTRL_H

#include <linux/types.h>

struct resource;

bool msm_gpio_get_pin_address(unsigned int gpio, struct resource *res);

#endif
