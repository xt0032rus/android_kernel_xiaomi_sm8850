// SPDX-License-Identifier: GPL-2.0-only
#include <linux/configfs.h>
#include <linux/module.h>
#include <soc/qcom/mpam_configfs.h>

static const struct config_item_type mpam_root_type = {
	.ct_owner = THIS_MODULE,
};

static struct configfs_subsystem mpam_subsys = {
	.su_group = {
		.cg_item = { .ci_namebuf = "platform_mpam", .ci_type = &mpam_root_type },
	},
};

struct config_group *qcom_mpam_configfs_root(void)
{
	return &mpam_subsys.su_group;
}
EXPORT_SYMBOL_GPL(qcom_mpam_configfs_root);

static int __init mpam_configfs_init(void)
{
	config_group_init(&mpam_subsys.su_group);
	mutex_init(&mpam_subsys.su_mutex);
	return configfs_register_subsystem(&mpam_subsys);
}

static void __exit mpam_configfs_exit(void)
{
	configfs_unregister_subsystem(&mpam_subsys);
}

module_init(mpam_configfs_init);
module_exit(mpam_configfs_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Qualcomm MPAM configfs root");
