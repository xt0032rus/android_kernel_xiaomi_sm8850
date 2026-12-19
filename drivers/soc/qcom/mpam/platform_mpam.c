// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm platform MPAM configfs interface.
 * Based on the Qualcomm vendor interface.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include <linux/configfs.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <soc/qcom/mpam.h>
#include <soc/qcom/mpam_configfs.h>

struct noc_gear {
	u32 id;
	const char *name;
};

struct noc_group {
	struct config_group group;
	struct list_head node;
	struct mutex lock;
	struct noc_gear *gears;
	unsigned int num_gears, index;
	u32 msc_id, client_id, version;
	void __iomem *mon;
	bool enabled, bw_limit;
};

struct noc_interface {
	struct list_head groups;
	struct noc_gear *gears;
};

static struct noc_group *to_noc_group(struct config_item *item)
{
	return container_of(to_config_group(item), struct noc_group, group);
}

static void noc_release(struct config_item *item)
{
	kfree(to_noc_group(item));
}

static struct configfs_item_operations noc_item_ops = { .release = noc_release };

static ssize_t noc_schemata_show(struct config_item *item, char *page)
{
	struct noc_group *g = to_noc_group(item);
	struct platform_mpam_read_bw_ctrl req = { g->msc_id, g->client_id };
	struct platform_mpam_bw_ctrl_config cfg;
	struct platform_mpam_bw_limit_cfg *limit;
	int ret;
	size_t len;

	mutex_lock(&g->lock);
	ret = qcom_mpam_get_platform_bw_ctrl(&req, &cfg);
	if (ret)
		goto out;
	len = sysfs_emit(page, "gear=%u", cfg.platform_mpam_gear);
	if (g->bw_limit && !qcom_mpam_get_bw_limit_rpmsg()) {
		limit = qcom_mpam_get_bw_limit();
		if (limit)
			len += sysfs_emit_at(page, len, ",limit_ratio=%d,limit_mbps=%lld",
				READ_ONCE(limit->limit_ratio),
				(long long)READ_ONCE(limit->limit_ratio) * READ_ONCE(limit->max_bw) / 100);
	}
	len += sysfs_emit_at(page, len, "\n");
out:
	mutex_unlock(&g->lock);
	return ret ? ret : len;
}

static ssize_t noc_schemata_store(struct config_item *item, const char *page, size_t count)
{
	struct noc_group *g = to_noc_group(item);
	struct platform_mpam_bw_ctrl_cfg cfg = { .msc_id = g->msc_id, .client_id = g->client_id };
	struct platform_mpam_bw_limit_cfg *limit;
	char *buf, *cursor, *token, *value;
	u32 gear = 0, ratio = 0;
	bool set_gear = false, set_ratio = false;
	unsigned int i;
	int ret = 0, max_bw;

	buf = kstrndup(page, count, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	cursor = buf;
	mutex_lock(&g->lock);
	while ((token = strsep(&cursor, ","))) {
		value = strchr(token, '=');
		if (!value) {
			ret = -EINVAL;
			goto out;
		}
		*value++ = '\0';
		if (kstrtou32(value, 0, &gear)) {
			ret = -EINVAL;
			goto out;
		}
		if (!strcmp(token, "gear")) {
			for (i = 0; i < g->num_gears; i++)
				if (g->gears[i].id == gear)
					break;
			if (i == g->num_gears || set_gear) {
				ret = -EINVAL;
				goto out;
			}
			cfg.platform_mpam_gear = gear;
			set_gear = true;
		} else if (g->bw_limit && !set_ratio && !strcmp(token, "limit_ratio")) {
			ratio = gear;
			set_ratio = true;
		} else if (g->bw_limit && !set_ratio && !strcmp(token, "limit_mbps")) {
			limit = qcom_mpam_get_bw_limit();
			max_bw = limit ? READ_ONCE(limit->max_bw) : 0;
			if (max_bw <= 0) {
				ret = -ENODEV;
				goto out;
			}
			if ((u64)gear > max_bw) {
				ret = -ERANGE;
				goto out;
			}
			ratio = DIV_ROUND_UP_ULL((u64)gear * 100, max_bw);
			set_ratio = true;
		} else {
			ret = -EINVAL;
			goto out;
		}
	}
	if (set_ratio && ratio > 100) {
		ret = -ERANGE;
		goto out;
	}
	if (set_gear)
		ret = qcom_mpam_set_platform_bw_ctrl(&cfg);
	if (!ret && set_ratio)
		ret = qcom_mpam_set_bw_limit_rpmsg(ratio);
out:
	mutex_unlock(&g->lock);
	kfree(buf);
	return ret ? ret : count;
}
CONFIGFS_ATTR(noc_, schemata);

static ssize_t noc_available_gear_show(struct config_item *item, char *page)
{
	struct noc_group *g = to_noc_group(item);
	size_t len = 0;
	unsigned int i;

	for (i = 0; i < g->num_gears && len < PAGE_SIZE - 1; i++)
		len += sysfs_emit_at(page, len, "%u - %s\n", g->gears[i].id, g->gears[i].name);
	return len;
}
CONFIGFS_ATTR_RO(noc_, available_gear);

static ssize_t noc_enable_monitor_show(struct config_item *item, char *page)
{
	struct noc_group *g = to_noc_group(item);

	return sysfs_emit(page, "%s\n", READ_ONCE(g->enabled) ? "enabled" : "disabled");
}

static ssize_t noc_enable_monitor_store(struct config_item *item, const char *page, size_t count)
{
	struct noc_group *g = to_noc_group(item);
	struct platform_mpam_bw_monitor_cfg cfg = {
		.msc_id = g->msc_id, .client_id = g->client_id,
		.mon_instance = g->index, .mon_type = MPAM_TYPE_MBW_MONITOR,
	};
	bool enable;
	int ret = kstrtobool(page, &enable);

	if (ret)
		return ret;
	mutex_lock(&g->lock);
	if (g->enabled != enable) {
		cfg.config_ctrl = enable;
		ret = qcom_mpam_set_platform_bw_monitor(&cfg);
		if (!ret)
			g->enabled = enable;
	}
	mutex_unlock(&g->lock);
	return ret ? ret : count;
}
CONFIGFS_ATTR(noc_, enable_monitor);

static ssize_t noc_monitor_data_show(struct config_item *item, char *page)
{
	struct noc_group *g = to_noc_group(item);
	union platform_monitor_value data;
	void __iomem *addr;
	size_t stride;
	u32 seq;
	u64 timestamp, bytes;
	int i, ret = -EAGAIN;

	mutex_lock(&g->lock);
	if (!g->enabled) {
		ret = sysfs_emit(page, "monitor not enabled\n");
		goto out;
	}
	stride = g->version >= 0x10002 ? sizeof(data.V2) : sizeof(data.V1);
	addr = g->mon + g->index * stride;
	for (i = 0; i < 500; i++) {
		seq = readl_relaxed(addr);
		if (seq & 1)
			continue;
		memcpy_fromio(&data, addr, stride);
		rmb();
		if (seq != readl_relaxed(addr))
			continue;
		if (g->version >= 0x10002) {
			if (data.V2.msc_id != g->msc_id || data.V2.client_id != g->client_id)
				goto out;
			timestamp = data.V2.last_capture_time;
			bytes = data.V2.bwmon_byte_count;
		} else {
			if (data.V1.msc_id != g->msc_id || data.V1.client_id != g->client_id)
				goto out;
			timestamp = data.V1.last_capture_time;
			bytes = data.V1.bwmon_byte_count;
		}
		ret = sysfs_emit(page, "timestamp=%llu,byte_cnt=%llu\n", timestamp, bytes);
		break;
	}
out:
	mutex_unlock(&g->lock);
	return ret;
}
CONFIGFS_ATTR_RO(noc_, monitor_data);

static struct configfs_attribute *noc_attrs[] = {
	&noc_attr_schemata, &noc_attr_enable_monitor, &noc_attr_monitor_data,
	&noc_attr_available_gear, NULL,
};
static const struct config_item_type noc_root_type = {
	.ct_owner = THIS_MODULE, .ct_item_ops = &noc_item_ops,
};
static const struct config_item_type noc_group_type = {
	.ct_owner = THIS_MODULE, .ct_item_ops = &noc_item_ops, .ct_attrs = noc_attrs,
};

static struct noc_group *noc_add(struct noc_interface *iface, struct config_group *parent,
		const char *name, const struct config_item_type *type,
		const struct noc_group *init)
{
	struct noc_group *g = kzalloc(sizeof(*g), GFP_KERNEL);
	int ret;

	if (!g)
		return ERR_PTR(-ENOMEM);
	mutex_init(&g->lock);
	if (init) {
		g->gears = init->gears;
		g->num_gears = init->num_gears;
		g->index = init->index;
		g->msc_id = init->msc_id;
		g->client_id = init->client_id;
		g->version = init->version;
		g->mon = init->mon;
		g->bw_limit = init->bw_limit;
	}
	config_group_init_type_name(&g->group, name, type);
	ret = configfs_register_group(parent, &g->group);
	if (ret) {
		config_item_put(&g->group.cg_item);
		return ERR_PTR(ret);
	}
	list_add(&g->node, &iface->groups);
	return g;
}

static void noc_remove_groups(struct noc_interface *iface)
{
	struct noc_group *g, *next;

	list_for_each_entry_safe(g, next, &iface->groups, node) {
		list_del(&g->node);
		configfs_unregister_group(&g->group);
		if (g->enabled) {
			struct platform_mpam_bw_monitor_cfg cfg = {
				.msc_id = g->msc_id, .client_id = g->client_id,
				.mon_instance = g->index, .mon_type = MPAM_TYPE_MBW_MONITOR,
			};
			qcom_mpam_set_platform_bw_monitor(&cfg);
		}
		config_item_put(&g->group.cg_item);
	}
}

static int noc_probe(struct platform_device *pdev)
{
	struct device_node *np = pdev->dev.of_node, *child;
	struct noc_interface *iface;
	struct noc_group *root, *group;
	struct noc_group init = {};
	struct platform_mpam_read_bw_ctrl req;
	struct platform_mpam_bw_ctrl_config cfg;
	struct mpam_ver_ret version;
	struct resource *res;
	const char *name, *child_name;
	void __iomem *mon;
	size_t stride;
	u32 msc_id, client_id;
	int count, gears, i, ret;

	ret = qcom_mpam_get_version(&version);
	if (ret == -ENODEV)
		return -EPROBE_DEFER;
	if (ret)
		return ret;
	if (version.version < 0x10000)
		return -EOPNOTSUPP;
	if (of_property_read_u32(np, "qcom,msc-id", &msc_id) || msc_id >= MSC_MAX ||
	    of_property_read_string(np, "qcom,msc-name", &name))
		return -EINVAL;
	gears = of_property_count_strings(np, "qcom,gears");
	count = of_get_available_child_count(np);
	if (gears <= 0 || count <= 0 ||
	    of_property_count_u32_elems(np, "qcom,gear-id") != gears)
		return -EINVAL;

	stride = version.version >= 0x10002 ?
		sizeof(((union platform_monitor_value *)0)->V2) :
		sizeof(((union platform_monitor_value *)0)->V1);
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "mon-base");
	if (!res || resource_size(res) / stride < count)
		return -EINVAL;
	mon = devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR(mon))
		return PTR_ERR(mon);

	iface = kzalloc(sizeof(*iface), GFP_KERNEL);
	if (!iface)
		return -ENOMEM;
	INIT_LIST_HEAD(&iface->groups);
	iface->gears = devm_kcalloc(&pdev->dev, gears, sizeof(*iface->gears), GFP_KERNEL);
	if (!iface->gears) {
		ret = -ENOMEM;
		goto fail;
	}
	for (i = 0; i < gears; i++) {
		if (of_property_read_string_index(np, "qcom,gears", i, &iface->gears[i].name) ||
		    of_property_read_u32_index(np, "qcom,gear-id", i, &iface->gears[i].id)) {
			ret = -EINVAL;
			goto fail;
		}
	}
	root = noc_add(iface, qcom_mpam_configfs_root(), name, &noc_root_type, NULL);
	if (IS_ERR(root)) {
		ret = PTR_ERR(root);
		goto fail;
	}

	i = 0;
	for_each_available_child_of_node(np, child) {
		if (of_property_read_u32(child, "qcom,client-id", &client_id) ||
		    of_property_read_string(child, "qcom,client-name", &child_name)) {
			ret = -EINVAL;
			goto put_child;
		}
		req.msc_id = msc_id;
		req.client_id = client_id;
		ret = qcom_mpam_get_platform_bw_ctrl(&req, &cfg);
		if (ret)
			goto put_child;
		init.gears = iface->gears;
		init.num_gears = gears;
		init.index = i++;
		init.msc_id = msc_id;
		init.client_id = client_id;
		init.version = version.version;
		init.mon = mon;
		init.bw_limit = of_property_read_bool(child, "qcom,support-bw-limit");
		group = noc_add(iface, &root->group, child_name, &noc_group_type, &init);
		if (IS_ERR(group)) {
			ret = PTR_ERR(group);
			goto put_child;
		}
	}
	platform_set_drvdata(pdev, iface);
	return 0;

put_child:
	of_node_put(child);
fail:
	noc_remove_groups(iface);
	kfree(iface);
	return ret;
}

static void noc_remove(struct platform_device *pdev)
{
	struct noc_interface *iface = platform_get_drvdata(pdev);

	noc_remove_groups(iface);
	kfree(iface);
}

static const struct of_device_id noc_match[] = {
	{ .compatible = "qcom,platform-mpam" },
	{}
};
MODULE_DEVICE_TABLE(of, noc_match);

static struct platform_driver noc_driver = {
	.probe = noc_probe,
	.remove = noc_remove,
	.driver = {
		.name = "platform-mpam",
		.of_match_table = noc_match,
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(noc_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Qualcomm platform MPAM configfs interface");
