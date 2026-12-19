// SPDX-License-Identifier: GPL-2.0-only
/*
 * Xiaomi T1 GPIO control for the Myron device-tree configuration.
 * The vendor 6.12 driver provides the reference property and proc names.
 */
#include <linux/fs.h>
#include <linux/gpio.h>
#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>

#define MI_T1_MAX_GPIOS 12
#define MI_T1_PROC_NAME "modem_t1_gpio_ctrl"

struct mi_t1_gpio {
	struct mutex lock;
	unsigned int count;
	int gpio[MI_T1_MAX_GPIOS];
	int offset[MI_T1_MAX_GPIOS];
	char names[MI_T1_MAX_GPIOS][24];
	struct proc_dir_entry *proc;
	struct miscdevice misc;
};

static int mi_t1_show(struct seq_file *seq, void *unused)
{
	struct mi_t1_gpio *t1 = seq->private;
	unsigned int i;
	int value;

	mutex_lock(&t1->lock);
	seq_printf(seq, "GPIO cout=%u : \n", t1->count);
	for (i = 0; i < t1->count; i++) {
		value = gpio_get_value_cansleep(t1->gpio[i]);
		if (value < 0) {
			mutex_unlock(&t1->lock);
			return value;
		}
		seq_printf(seq, "GPIO-%d state=%d \n", t1->offset[i], value);
	}
	mutex_unlock(&t1->lock);
	return 0;
}

static int mi_t1_open(struct inode *inode, struct file *file)
{
	return single_open(file, mi_t1_show, pde_data(inode));
}

static ssize_t mi_t1_write(struct file *file, const char __user *buf,
			   size_t len, loff_t *pos)
{
	struct mi_t1_gpio *t1 = pde_data(file_inode(file));
	char values[MI_T1_MAX_GPIOS + 1];
	size_t original_len = len;
	unsigned int i;
	int ret = 0;

	if (!len || len > t1->count + 1)
		return -EINVAL;
	if (copy_from_user(values, buf, len))
		return -EFAULT;
	if (values[len - 1] == '\n')
		len--;
	if (!len || len > t1->count)
		return -EINVAL;
	for (i = 0; i < len; i++)
		if (values[i] != '0' && values[i] != '1' &&
		    (unsigned char)values[i] != 0xff)
			return -EINVAL;

	mutex_lock(&t1->lock);
	for (i = 0; i < len; i++) {
		if ((unsigned char)values[i] == 0xff)
			continue;
		ret = gpio_direction_output(t1->gpio[i], values[i] == '1');
		if (ret)
			break;
	}
	mutex_unlock(&t1->lock);
	return ret ? ret : (ssize_t)original_len;
}

static const struct proc_ops mi_t1_proc_ops = {
	.proc_open = mi_t1_open,
	.proc_read = seq_read,
	.proc_write = mi_t1_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static const struct file_operations mi_t1_misc_ops = {
	.owner = THIS_MODULE,
};

static int mi_t1_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mi_t1_gpio *t1;
	u32 count, first;
	unsigned int i;
	int ret;

	/* The legacy and clock-controlled variants require separate handling. */
	if (of_find_property(dev->of_node, "clock-names", NULL))
		return -EOPNOTSUPP;
	if (of_property_read_u32(dev->of_node, "gpio-count", &count) ||
	    of_property_read_u32(dev->of_node, "first-gpio", &first) ||
	    !count || count > MI_T1_MAX_GPIOS || first > INT_MAX)
		return -EINVAL;

	t1 = devm_kzalloc(dev, sizeof(*t1), GFP_KERNEL);
	if (!t1)
		return -ENOMEM;
	mutex_init(&t1->lock);
	t1->count = count;
	for (i = 0; i < count; i++) {
		struct of_phandle_args spec;
		bool supported;
		char *name = t1->names[i];
		int gpio;
		s64 offset;

		snprintf(name, sizeof(t1->names[i]), "mi-t1-gpio-%u", i + 1);
		ret = of_parse_phandle_with_args(dev->of_node, name, "#gpio-cells", 0, &spec);
		if (ret)
			return dev_err_probe(dev, ret, "invalid GPIO specifier for %s\n", name);
		supported = spec.args_count == 2 && !spec.args[1];
		of_node_put(spec.np);
		if (!supported)
			return dev_err_probe(dev, -EOPNOTSUPP, "unsupported flags for %s\n", name);
		gpio = of_get_named_gpio(dev->of_node, name, 0);
		if (gpio < 0)
			return dev_err_probe(dev, gpio, "failed to get %s\n", name);
		/* Preserve the vendor driver's initial levels for this variant. */
		ret = devm_gpio_request_one(dev, gpio,
					    i == 10 ? GPIOF_OUT_INIT_HIGH : GPIOF_OUT_INIT_LOW,
					    name);
		if (ret)
			return dev_err_probe(dev, ret, "failed to request %s\n", name);
		t1->gpio[i] = gpio;
		offset = (s64)gpio - t1->gpio[0] + first;
		if (offset < INT_MIN || offset > INT_MAX)
			return -ERANGE;
		t1->offset[i] = offset;
	}
	t1->misc.minor = MISC_DYNAMIC_MINOR;
	t1->misc.name = "mi_t1_chip";
	t1->misc.fops = &mi_t1_misc_ops;
	t1->misc.parent = dev;
	ret = misc_register(&t1->misc);
	if (ret)
		return ret;
	t1->proc = proc_create_data(MI_T1_PROC_NAME, 0660, NULL, &mi_t1_proc_ops, t1);
	if (!t1->proc) {
		misc_deregister(&t1->misc);
		return -ENOMEM;
	}
	platform_set_drvdata(pdev, t1);
	return 0;
}

static void mi_t1_remove(struct platform_device *pdev)
{
	struct mi_t1_gpio *t1 = platform_get_drvdata(pdev);

	proc_remove(t1->proc);
	misc_deregister(&t1->misc);
}

static const struct of_device_id mi_t1_match[] = {
	{ .compatible = "mdm,mi_t1_chip" },
	{ }
};
MODULE_DEVICE_TABLE(of, mi_t1_match);

static struct platform_driver mi_t1_driver = {
	.probe = mi_t1_probe,
	.remove = mi_t1_remove,
	.driver = {
		.name = "gpio-mi-t1",
		.of_match_table = mi_t1_match,
	},
};
module_platform_driver(mi_t1_driver);

MODULE_DESCRIPTION("Xiaomi T1 GPIO control for Myron");
MODULE_LICENSE("GPL");
