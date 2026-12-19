/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MCA_GPIO_COMPAT_H
#define MCA_GPIO_COMPAT_H

#include <linux/device.h>
#include <linux/gpio.h>

static inline void mca_gpio_release(void *data)
{
	gpio_free((unsigned long)data);
}

/* Request the GPIO without changing its direction or value. */
static inline int mca_devm_gpio_request(struct device *dev, unsigned int gpio,
				       const char *label)
{
	int ret = gpio_request(gpio, label);

	if (ret)
		return ret;
	return devm_add_action_or_reset(dev, mca_gpio_release, (void *)(unsigned long)gpio);
}
#endif
