// SPDX-License-Identifier: GPL-2.0-only
/*
 * Myron adaptation of Qualcomm BCL state-of-charge thermal reporting.
 * Based on Android MSM bcl_soc.c (Copyright 2018-2022, Qualcomm and
 * The Linux Foundation).
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>
#include "thermal_zone_internal.h"

struct bcl_soc {
	struct thermal_zone_device *tz;
	struct notifier_block psy_nb;
	struct work_struct work;
	struct mutex lock;
	int high;
	bool enabled;
};

static int bcl_soc_read(struct thermal_zone_device *tz, int *temp)
{
	struct power_supply *battery;
	union power_supply_propval value;
	int ret;

	battery = power_supply_get_by_name("battery");
	if (!battery)
		return -ENODEV;
	ret = power_supply_get_property(battery, POWER_SUPPLY_PROP_CAPACITY, &value);
	power_supply_put(battery);
	if (ret)
		return ret;
	if (value.intval < 0 || value.intval > 100)
		return -ERANGE;
	*temp = 100 - value.intval;
	return 0;
}

static int bcl_soc_set_trips(struct thermal_zone_device *tz, int low, int high)
{
	struct bcl_soc *bcl = thermal_zone_device_priv(tz);
	bool changed;

	mutex_lock(&bcl->lock);
	changed = bcl->high != high;
	bcl->high = high;
	bcl->enabled = high != INT_MAX;
	mutex_unlock(&bcl->lock);
	if (changed && high != INT_MAX)
		schedule_work(&bcl->work);
	return 0;
}

static int bcl_soc_trend(struct thermal_zone_device *tz,
			 const struct thermal_trip *trip, enum thermal_trend *trend)
{
	int temp = READ_ONCE(tz->temperature);

	if (temp >= trip->temperature)
		*trend = THERMAL_TREND_RAISING;
	else if (temp <= trip->temperature - trip->hysteresis)
		*trend = THERMAL_TREND_DROPPING;
	else
		*trend = THERMAL_TREND_STABLE;
	return 0;
}

static const struct thermal_zone_device_ops bcl_soc_ops = {
	.get_temp = bcl_soc_read,
	.set_trips = bcl_soc_set_trips,
	.get_trend = bcl_soc_trend,
	.change_mode = qti_tz_change_mode,
};

static void bcl_soc_evaluate(struct work_struct *work)
{
	struct bcl_soc *bcl = container_of(work, struct bcl_soc, work);
	int value;
	bool crossed;

	if (!READ_ONCE(bcl->tz) || bcl_soc_read(bcl->tz, &value))
		return;
	mutex_lock(&bcl->lock);
	crossed = bcl->enabled && value >= bcl->high;
	mutex_unlock(&bcl->lock);
	if (crossed)
		thermal_zone_device_update(bcl->tz, THERMAL_TRIP_VIOLATED);
}

static int bcl_soc_notify(struct notifier_block *nb, unsigned long event, void *data)
{
	struct bcl_soc *bcl = container_of(nb, struct bcl_soc, psy_nb);
	struct power_supply *psy = data;

	if (psy && psy->desc && !strcmp(psy->desc->name, "battery"))
		schedule_work(&bcl->work);
	return NOTIFY_OK;
}

static int bcl_soc_probe(struct platform_device *pdev)
{
	struct bcl_soc *bcl;
	int ret;

	bcl = devm_kzalloc(&pdev->dev, sizeof(*bcl), GFP_KERNEL);
	if (!bcl)
		return -ENOMEM;
	mutex_init(&bcl->lock);
	INIT_WORK(&bcl->work, bcl_soc_evaluate);
	bcl->high = INT_MAX;
	bcl->psy_nb.notifier_call = bcl_soc_notify;
	ret = power_supply_reg_notifier(&bcl->psy_nb);
	if (ret)
		return ret;

	bcl->tz = devm_thermal_of_zone_register(&pdev->dev, 0, bcl, &bcl_soc_ops);
	if (IS_ERR(bcl->tz)) {
		ret = PTR_ERR(bcl->tz);
		power_supply_unreg_notifier(&bcl->psy_nb);
		cancel_work_sync(&bcl->work);
		return ret;
	}
	platform_set_drvdata(pdev, bcl);
	thermal_zone_device_update(bcl->tz, THERMAL_DEVICE_UP);
	schedule_work(&bcl->work);
	return 0;
}

static void bcl_soc_remove(struct platform_device *pdev)
{
	struct bcl_soc *bcl = platform_get_drvdata(pdev);

	power_supply_unreg_notifier(&bcl->psy_nb);
	cancel_work_sync(&bcl->work);
}

static const struct of_device_id bcl_soc_match[] = {
	{ .compatible = "qcom,msm-bcl-soc" },
	{}
};
MODULE_DEVICE_TABLE(of, bcl_soc_match);

static struct platform_driver bcl_soc_driver = {
	.probe = bcl_soc_probe,
	.remove = bcl_soc_remove,
	.driver = {
		.name = "bcl_soc_peripheral",
		.of_match_table = bcl_soc_match,
	},
};
module_platform_driver(bcl_soc_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Qualcomm battery state-of-charge thermal sensor");
