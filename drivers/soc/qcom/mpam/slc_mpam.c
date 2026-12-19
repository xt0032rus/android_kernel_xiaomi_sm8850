// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm SLC MPAM configfs interface.
 * Based on the Qualcomm vendor interface.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include <linux/configfs.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/module.h>
#include <soc/qcom/mpam_configfs.h>
#include <soc/qcom/mpam_msc.h>
#include <soc/qcom/mpam_slc.h>

struct slc_group {
	struct config_group group;
	struct list_head node;
	struct mutex lock;
	struct msc_query query;
	u32 supported;
	u32 enabled;
	bool total;
	bool root;
};

struct slc_interface {
	struct list_head groups;
};

static struct slc_group *to_slc_group(struct config_item *item)
{
	return container_of(to_config_group(item), struct slc_group, group);
}

static void slc_group_release(struct config_item *item)
{
	kfree(to_slc_group(item));
}

static struct configfs_item_operations slc_item_ops = {
	.release = slc_group_release,
};

static ssize_t slc_schemata_show(struct config_item *item, char *page)
{
	struct slc_group *g = to_slc_group(item);
	struct qcom_slc_gear_val gear;
	int ret = msc_system_get_partition(SLC, &g->query, &gear);

	if (ret)
		return ret;
	return sysfs_emit(page, "gear=%u\n", gear.gear_val);
}

static ssize_t slc_schemata_store(struct config_item *item, const char *page,
				 size_t count)
{
	struct slc_group *g = to_slc_group(item);
	struct qcom_slc_gear_val gear;
	int ret;

	if (strncmp(page, "gear=", 5) || kstrtouint(page + 5, 0, &gear.gear_val))
		return -EINVAL;
	ret = msc_system_set_partition(SLC, &g->query, &gear);
	return ret ? ret : count;
}
CONFIGFS_ATTR(slc_, schemata);

static ssize_t slc_available_gear_show(struct config_item *item, char *page)
{
	struct slc_group *g = to_slc_group(item);
	union slc_partid_capability_def cap = {};
	u32 version, i, gear_num = 0;
	size_t len = 0;
	int ret;

	ret = msc_system_get_mpam_version(SLC, &version);
	if (ret)
		return ret;
	ret = msc_system_get_device_capability(SLC, &g->query, &cap);
	if (ret)
		return ret;
	if (version == SLC_MPAM_VERSION_0) {
		if (cap.v0_cap.num_gears > MAX_NUM_GEARS)
			return -EINVAL;
		for (i = 0; i < cap.v0_cap.num_gears; i++)
			len += sysfs_emit_at(page, len, "%u\n", cap.v0_cap.part_id_gears[i]);
	} else {
		for (i = 0; i < 32; i++)
			if (cap.v1_cap.cap_cfg.gear_flds_bitmap & BIT(i))
				len += sysfs_emit_at(page, len, "%u - %llu\n", gear_num++,
					(unsigned long long)i * cap.v1_cap.cap_cfg.slc_bitfield_capacity);
	}
	return len;
}
CONFIGFS_ATTR_RO(slc_, available_gear);

static const char * const monitor_names[] = { "cap", "miss", "fe", "be", "fe", "be" };

static ssize_t slc_monitor_schemata_show(struct config_item *item, char *page)
{
	struct slc_group *g = to_slc_group(item);
	size_t len = 0;
	int i;

	mutex_lock(&g->lock);
	for (i = 0; i < ARRAY_SIZE(monitor_names); i++)
		if (g->supported & BIT(i))
			len += sysfs_emit_at(page, len, "%s=%u,", monitor_names[i],
					     !!(g->enabled & BIT(i)));
	if (len)
		page[len - 1] = '\n';
	mutex_unlock(&g->lock);
	return len;
}

static ssize_t slc_monitor_schemata_store(struct config_item *item,
					  const char *page, size_t count)
{
	struct slc_group *g = to_slc_group(item);
	struct slc_mon_config_val cfg;
	char *buf, *cursor, *token, *value;
	bool enable;
	int i, ret = 0;

	buf = kstrndup(page, count, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	cursor = buf;
	mutex_lock(&g->lock);
	while ((token = strsep(&cursor, ","))) {
		value = strchr(token, '=');
		if (!value) {
			ret = -EINVAL;
			break;
		}
		*value++ = '\0';
		if (kstrtobool(value, &enable)) {
			ret = -EINVAL;
			break;
		}
		for (i = 0; i < ARRAY_SIZE(monitor_names); i++)
			if ((g->supported & BIT(i)) && !strcmp(token, monitor_names[i]))
				break;
		if (i == ARRAY_SIZE(monitor_names)) {
			ret = -EINVAL;
			break;
		}
		if (!!(g->enabled & BIT(i)) == enable)
			continue;
		cfg.slc_mon_function = i;
		cfg.enable = enable;
		ret = msc_system_mon_config(SLC, &g->query, &cfg);
		if (ret)
			break;
		if (enable)
			g->enabled |= BIT(i);
		else
			g->enabled &= ~BIT(i);
	}
	mutex_unlock(&g->lock);
	kfree(buf);
	return ret ? ret : count;
}
CONFIGFS_ATTR(slc_, monitor_schemata);

static ssize_t slc_monitor_data_show(struct config_item *item, char *page)
{
	struct slc_group *g = to_slc_group(item);
	union mon_values data = {};
	size_t len;
	int ret;

	mutex_lock(&g->lock);
	if (!g->enabled) {
		mutex_unlock(&g->lock);
		return 0;
	}
	data.ref.slc_mon_function = g->total ? CACHE_TOTAL_MON_STATS_READ : CACHE_MON_STATS_READ;
	ret = msc_system_mon_stats_read(SLC, &g->query, &data);
	if (ret) {
		mutex_unlock(&g->lock);
		return ret;
	}
	len = sysfs_emit(page, "timestamp=%llu", data.mon_stats.last_capture_time);
	if (g->enabled & BIT(CACHE_CAPACITY_CONFIG))
		len += sysfs_emit_at(page, len, ",cap_cnt=%u", data.mon_stats.num_cache_lines);
	if (g->enabled & BIT(CACHE_READ_MISS_CONFIG))
		len += sysfs_emit_at(page, len, ",miss_cnt=%llu", data.mon_stats.num_rd_misses);
	if (g->enabled & (BIT(CACHE_FE_MON_CONFIG) | BIT(CACHE_TOTAL_FE_MON_CONFIG)))
		len += sysfs_emit_at(page, len, ",fe_bytes=%llu", data.mon_stats.slc_fe_bytes);
	if (g->enabled & (BIT(CACHE_BE_MON_CONFIG) | BIT(CACHE_TOTAL_BE_MON_CONFIG)))
		len += sysfs_emit_at(page, len, ",be_bytes=%llu", data.mon_stats.slc_be_bytes);
	len += sysfs_emit_at(page, len, "\n");
	mutex_unlock(&g->lock);
	return len;
}
CONFIGFS_ATTR_RO(slc_, monitor_data);

static ssize_t slc_monitors_data_show(struct config_item *item, char *page)
{
	struct slc_group *g = to_slc_group(item);

	return msc_system_mon_read_all(SLC, &g->query, page);
}
CONFIGFS_ATTR_RO(slc_, monitors_data);

static struct configfs_attribute *slc_root_attrs[] = {
	&slc_attr_monitors_data, NULL,
};
static struct configfs_attribute *slc_partition_attrs[] = {
	&slc_attr_schemata, &slc_attr_available_gear,
	&slc_attr_monitor_schemata, &slc_attr_monitor_data, NULL,
};
static struct configfs_attribute *slc_monitor_attrs[] = {
	&slc_attr_monitor_schemata, &slc_attr_monitor_data, NULL,
};
static const struct config_item_type slc_root_type = {
	.ct_owner = THIS_MODULE, .ct_item_ops = &slc_item_ops, .ct_attrs = slc_root_attrs,
};
static const struct config_item_type slc_partition_type = {
	.ct_owner = THIS_MODULE, .ct_item_ops = &slc_item_ops, .ct_attrs = slc_partition_attrs,
};
static const struct config_item_type slc_monitor_type = {
	.ct_owner = THIS_MODULE, .ct_item_ops = &slc_item_ops, .ct_attrs = slc_monitor_attrs,
};
static const struct config_item_type slc_empty_type = {
	.ct_owner = THIS_MODULE, .ct_item_ops = &slc_item_ops,
};

static struct slc_group *slc_add_group(struct slc_interface *iface,
		struct config_group *parent, const char *name,
		const struct config_item_type *type, const struct msc_query *query,
		u32 supported, bool total)
{
	struct slc_group *g;
	int ret;

	g = kzalloc(sizeof(*g), GFP_KERNEL);
	if (!g)
		return ERR_PTR(-ENOMEM);
	mutex_init(&g->lock);
	g->query = *query;
	g->supported = supported;
	g->total = total;
	config_group_init_type_name(&g->group, name, type);
	ret = configfs_register_group(parent, &g->group);
	if (ret) {
		config_item_put(&g->group.cg_item);
		return ERR_PTR(ret);
	}
	list_add(&g->node, &iface->groups);
	return g;
}

static void slc_remove_groups(struct slc_interface *iface)
{
	struct slc_group *g, *next;

	list_for_each_entry_safe(g, next, &iface->groups, node) {
		int i;

		list_del(&g->node);
		configfs_unregister_group(&g->group);
		for (i = 0; i < ARRAY_SIZE(monitor_names); i++) {
			struct slc_mon_config_val cfg = { .slc_mon_function = i };

			if (g->enabled & BIT(i))
				msc_system_mon_config(SLC, &g->query, &cfg);
		}
		config_item_put(&g->group.cg_item);
	}
}

static int slc_interface_probe(struct platform_device *pdev)
{
	struct slc_interface *iface;
	struct qcom_mpam_msc *msc;
	struct qcom_slc_capability *cap;
	struct slc_group *root, *parent, *g;
	struct msc_query query = {};
	const char *name;
	u32 version;
	int i, j, ret;

	if (of_property_read_string(pdev->dev.of_node, "qcom,msc-name", &name))
		return -EINVAL;
	msc = qcom_msc_get(SLC);
	if (!msc)
		return -EPROBE_DEFER;
	if (smp_load_acquire(&msc->mpam_available) != MPAM_MONITRS_AVAILABLE) {
		ret = -EPROBE_DEFER;
		goto put_msc;
	}
	/* Remove configfs controls before the controller is unbound. */
	if (!device_link_add(&pdev->dev, msc->dev, DL_FLAG_AUTOREMOVE_CONSUMER)) {
		ret = -ENOMEM;
		goto put_msc;
	}
	cap = msc->msc_capability;
	query.qcom_msc_id = msc->qcom_msc_id;
	version = cap->firmware_ver.firmware_version;
	iface = kzalloc(sizeof(*iface), GFP_KERNEL);
	if (!iface) {
		ret = -ENOMEM;
		goto put_msc;
	}
	INIT_LIST_HEAD(&iface->groups);
	root = slc_add_group(iface, qcom_mpam_configfs_root(), name, &slc_root_type, &query, 0, false);
	if (IS_ERR(root)) {
		ret = PTR_ERR(root);
		goto fail;
	}
	for (i = 0; i < cap->num_clients; i++) {
		struct slc_client_capability *client = &cap->slc_client_cap[i];

		if (!client->enabled)
			continue;
		query.client_id = i;
		query.part_id = 0;
		parent = root;
		if (client->client_info.num_part_id > 1) {
			u32 support = 0;

			if (of_property_read_bool(pdev->dev.of_node, "qcom,client-level-mon") &&
			    version != SLC_MPAM_VERSION_0)
				support = BIT(CACHE_FE_MON_CONFIG) | BIT(CACHE_BE_MON_CONFIG);
			parent = slc_add_group(iface, &root->group, client->client_name,
				support ? &slc_monitor_type : &slc_empty_type, &query, support, false);
			if (IS_ERR(parent)) {
				ret = PTR_ERR(parent);
				goto fail;
			}
		}
		for (j = 0; j < client->client_info.num_part_id; j++) {
			char part_name[32];
			u32 support = BIT(CACHE_CAPACITY_CONFIG) | BIT(CACHE_READ_MISS_CONFIG);

			query.part_id = j;
			if (version != SLC_MPAM_VERSION_0) {
				union slc_partid_capability_def *pcap = &client->slc_partid_cap[j];

				support = pcap->v1_cap.mon_support & GENMASK(3, 0);
				if (parent != root)
					support &= ~(BIT(CACHE_FE_MON_CONFIG) | BIT(CACHE_BE_MON_CONFIG));
			}
			if (parent == root)
				strscpy(part_name, client->client_name, sizeof(part_name));
			else
				snprintf(part_name, sizeof(part_name), "partid%d", j);
			g = slc_add_group(iface, &parent->group, part_name, &slc_partition_type,
					  &query, support, false);
			if (IS_ERR(g)) {
				ret = PTR_ERR(g);
				goto fail;
			}
		}
	}
	if (version >= SLC_MPAM_VERSION_0_3) {
		query.client_id = 0;
		query.part_id = 0;
		g = slc_add_group(iface, &root->group, "total", &slc_monitor_type, &query,
				  BIT(CACHE_TOTAL_FE_MON_CONFIG) | BIT(CACHE_TOTAL_BE_MON_CONFIG), true);
		if (IS_ERR(g)) {
			ret = PTR_ERR(g);
			goto fail;
		}
	}
	platform_set_drvdata(pdev, iface);
	qcom_msc_put(msc);
	return 0;
fail:
	slc_remove_groups(iface);
	kfree(iface);
put_msc:
	qcom_msc_put(msc);
	return ret;
}

static void slc_interface_remove(struct platform_device *pdev)
{
	struct slc_interface *iface = platform_get_drvdata(pdev);

	slc_remove_groups(iface);
	kfree(iface);
}

static const struct of_device_id slc_interface_match[] = {
	{ .compatible = "qcom,mpam-slc" },
	{}
};
MODULE_DEVICE_TABLE(of, slc_interface_match);

static struct platform_driver slc_interface_driver = {
	.probe = slc_interface_probe,
	.remove = slc_interface_remove,
	.driver = {
		.name = "mpam-slc",
		.of_match_table = slc_interface_match,
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(slc_interface_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Qualcomm SLC MPAM configfs interface");
