// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2023-2024 Qualcomm Innovation Center, Inc. All rights reserved.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/init.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/io.h>
#include <linux/err.h>
#include <linux/slab.h>
#include <linux/of.h>
#include <linux/coresight.h>
#include <linux/clk.h>
#include <linux/mutex.h>
#include <linux/cdev.h>
#include <linux/of_address.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/dma-mapping.h>
#include <linux/of_reserved_mem.h>
#include <linux/pm_runtime.h>
#include <dt-bindings/firmware/qcom,scm.h>
#include <linux/scatterlist.h>
#include "coresight-priv.h"

#include "coresight-priv.h"
#include "coresight-common.h"
#include "coresight-tmc.h"
#include "coresight-qmi.h"

#define APSS 1
#define MPSS 2
#define ETR1 1

/*
 * struct secure_etr_buf description of secure etr buffer
 * @base：virtual address of the buffer.
 * @paddr: physical address of the buffer.
 * @size: size of the buffer.
 */

struct secure_etr_buf {
	void __iomem	*base;
	phys_addr_t	paddr;
	dma_addr_t	dma;
	size_t	size;
};

/*
 * struct secure_etr_drvdata description of secure etr driver data
 * @dev:	the device entity associated to this component.
 * @csdev: standard CoreSight device information.
 * @real_name: real etr device name associated with it.
 * @real_sink: real etr drvdata.
 * @sram_node: name of handle "/dev/xxx.tmc" entry
 * @etm_inst_id: supported secure etm inst_id.
 * @secure_etr_buf: secure etr buffer.
 * @mode: how this TMC is being used.
 * @coresight_csr: related csr.
 * @csr_name: name of related csr.
 * @atid_offset: atid register offset of csr.
 * @mem_size: sise of reserved memory region.
 * @clk: clock of etr
 */
struct secure_etr_drvdata {
	struct device	*dev;
	struct coresight_device	*csdev;
	const char	*sram_node;
	struct cdev	sram_dev;
	struct class	*sram_class;
	const char	*real_name;
	struct tmc_drvdata	*real_sink;
	struct coresight_device *real_csdev;
	bool remote_owned;
	uint32_t	etm_inst_id;

	struct mutex	mem_lock;
	spinlock_t	spinlock;
	bool	reading;

	struct secure_etr_buf	*etr_buf;

	struct coresight_csr	*csr;
	const char	*csr_name;
	u32	atid_offset;
	u32 mem_size;
	struct clk	*clk;
};

DEFINE_CORESIGHT_DEVLIST(secure_etr_devs, "secure_etr");

/*
 * TMC SECURE ETR could be connected to a QMI device, which can send commmand
 * to subsystem via QMI. This is represented by the Output port of the TMC
 * (ETR) connected to the input port of the QMI.
 *
 * Returns	: coresight_device ptr for the QMI device if a QMI is found.
 *		: NULL otherwise.
 */
static struct coresight_device *
secure_etr_get_qmi_device(struct secure_etr_drvdata *drvdata)
{
	int i;
	struct coresight_device *tmp, *etr = drvdata->csdev;

	if (!IS_ENABLED(CONFIG_CORESIGHT_QMI))
		return NULL;

	for (i = 0; i < etr->pdata->nr_outconns; i++) {
		tmp = etr->pdata->out_conns[i]->dest_dev;
		if (tmp && coresight_is_qmi_device(tmp))
			return tmp;
	}

	return NULL;
}

static int secure_etr_assign(struct secure_etr_drvdata *drvdata, u32 subsystem)
{
	struct coresight_device *qmi = secure_etr_get_qmi_device(drvdata);
	struct coresight_etr_assign_req_msg_v01 req = {
		.subsys_id = subsystem,
		.etr_id = ETR1,
		.buffer_base = drvdata->etr_buf->paddr,
		.buffer_size = drvdata->etr_buf->size,
	};

	if (!qmi)
		return -ENODEV;
	return coresight_qmi_etr_assign(qmi, &req);
}

static int secure_etr_assign_to_mpss(struct secure_etr_drvdata *drvdata)
{
	return secure_etr_assign(drvdata, MPSS);
}

static int secure_etr_assign_to_apss(struct secure_etr_drvdata *drvdata)
{
	return secure_etr_assign(drvdata, APSS);
}

static int secure_etr_reenable_remote_source(struct secure_etr_drvdata *drvdata)
{
	struct coresight_device *qmi = secure_etr_get_qmi_device(drvdata);

	return qmi ? coresight_qmi_remote_etm_enable(qmi) : -ENODEV;
}

static ssize_t buffer_size_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct secure_etr_drvdata *drvdata = dev_get_drvdata(dev->parent);

	return scnprintf(buf, PAGE_SIZE, "%#x\n", drvdata->mem_size);
}

static DEVICE_ATTR_RO(buffer_size);

static struct attribute *coresight_secure_etr_attrs[] = {
	&dev_attr_buffer_size.attr,
	NULL,
};

static const struct attribute_group coresight_secure_etr_group = {
	.attrs = coresight_secure_etr_attrs,
};

static const struct attribute_group *coresight_secure_etr_groups[] = {
	&coresight_secure_etr_group,
	NULL,
};

/*
 *secure_etr_map_mem_permission - assign the reserved memory region to mpss
 */
static int secure_etr_map_mem_permission(struct secure_etr_buf *etr_buf)
{
	struct qcom_scm_vmperm dst_perms;
	u64 src_perms;
	int ret;

	src_perms = BIT(QCOM_SCM_VMID_HLOS);

	dst_perms.vmid = QCOM_SCM_VMID_MSS_MSA;
	dst_perms.perm = QCOM_SCM_PERM_RW;

	ret = qcom_scm_assign_mem(etr_buf->paddr, etr_buf->size,
					&src_perms, &dst_perms, 1);
	return ret;
}

/*
 *secure_etr_unmap_mem_permission - unmap the reserved memory region
 */
static int secure_etr_unmap_mem_permission(struct secure_etr_buf *etr_buf)
{
	struct qcom_scm_vmperm dst_perms;
	u64 src_perms;
	int ret;

	src_perms = BIT(QCOM_SCM_VMID_MSS_MSA);

	dst_perms.vmid = QCOM_SCM_VMID_HLOS;
	dst_perms.perm = QCOM_SCM_PERM_RWX;

	ret = qcom_scm_assign_mem(etr_buf->paddr, etr_buf->size,
				&src_perms, &dst_perms, 1);
	return ret;
}

static int secure_etr_allocate_mem(struct secure_etr_drvdata *drvdata)
{
	struct secure_etr_buf *buf;
	struct sg_table sgt;
	int ret;

	buf = kzalloc(sizeof(*buf), GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	buf->size = drvdata->mem_size;
	buf->base = dma_alloc_coherent(drvdata->dev, buf->size, &buf->dma, GFP_KERNEL);
	if (!buf->base) {
		kfree(buf);
		return -ENOMEM;
	}
	ret = dma_get_sgtable(drvdata->dev, &sgt, (void *)buf->base, buf->dma, buf->size);
	if (ret)
		goto fail;
	if (sgt.nents != 1 || sgt.sgl->length < buf->size) {
		sg_free_table(&sgt);
		ret = -EINVAL;
		goto fail;
	}
	buf->paddr = sg_phys(sgt.sgl);
	sg_free_table(&sgt);
	memset((void *)buf->base, 0, buf->size);
	drvdata->etr_buf = buf;
	return 0;
fail:
	dma_free_coherent(drvdata->dev, buf->size, (void *)buf->base, buf->dma);
	kfree(buf);
	return ret;
}

static void secure_etr_free_mem(struct secure_etr_drvdata *drvdata)
{
	struct secure_etr_buf *buf = drvdata->etr_buf;

	dma_free_coherent(drvdata->dev, buf->size, (void *)buf->base, buf->dma);
	kfree(buf);
	drvdata->etr_buf = NULL;
}

static int secure_etr_open(struct inode *inode, struct file *file)
{
	int ret = 0;
	struct secure_etr_drvdata *drvdata = container_of(inode->i_cdev,
				struct secure_etr_drvdata, sram_dev);
	mutex_lock(&drvdata->mem_lock);
	if (drvdata->reading) {
		ret = -EBUSY;
		goto out;
	}

	if (coresight_get_mode(drvdata->csdev) != CS_MODE_SYSFS) {
		ret = -EINVAL;
		goto out;
	}
	/*
	 * reclaim ownership of ETR.
	 * assign the reserved memory region to apss.
	 */
	ret = secure_etr_assign_to_apss(drvdata);
	if (ret)
		goto out;

	ret = secure_etr_unmap_mem_permission(drvdata->etr_buf);
	if (ret)
		goto out;
	drvdata->remote_owned = false;
	drvdata->reading = true;
	file->private_data = drvdata;
out:
	mutex_unlock(&drvdata->mem_lock);
	if (!ret)
		nonseekable_open(inode, file);
	return ret;
}

static ssize_t secure_etr_read(struct file *file, char __user *data,
			size_t len, loff_t *ppos)
{
	struct secure_etr_drvdata *drvdata = file->private_data;
	struct secure_etr_buf *etr_buf = drvdata->etr_buf;

	mutex_lock(&drvdata->mem_lock);

	if ((*ppos + len) > etr_buf->size || (*ppos + len) < len)
		len = etr_buf->size - *ppos;
	if (len <= 0) {
		mutex_unlock(&drvdata->mem_lock);
		return len;
	}

	if (copy_to_user(data, (etr_buf->base + *ppos), len)) {
		dev_dbg(drvdata->dev,
			"%s: copy_to_user failed\n", __func__);
		mutex_unlock(&drvdata->mem_lock);
		return -EFAULT;
	}

	*ppos += len;

	dev_dbg(drvdata->dev, "%zu bytes copied\n", len);

	mutex_unlock(&drvdata->mem_lock);
	return len;
}
static int secure_etr_release(struct inode *inode, struct file *file)
{
	struct secure_etr_drvdata *drvdata = file->private_data;
	int ret;

	mutex_lock(&drvdata->mem_lock);
	ret = secure_etr_map_mem_permission(drvdata->etr_buf);
	if (!ret) {
		drvdata->remote_owned = true;
		ret = secure_etr_assign_to_mpss(drvdata);
		if (!ret)
			ret = secure_etr_reenable_remote_source(drvdata);
	}
	drvdata->reading = false;
	mutex_unlock(&drvdata->mem_lock);
	return ret;
}

static const struct file_operations secure_etr_fops = {
	.owner		= THIS_MODULE,
	.open		= secure_etr_open,
	.read		= secure_etr_read,
	.release	= secure_etr_release,
};

static int sec_etr_sram_dev_register(struct secure_etr_drvdata *drvdata)
{
	int ret;
	struct device *device;
	dev_t dev;

	ret = alloc_chrdev_region(&dev, 0, 1, drvdata->sram_node);
	if (ret)
		goto err_alloc;

	cdev_init(&drvdata->sram_dev, &secure_etr_fops);

	drvdata->sram_dev.owner = THIS_MODULE;
	ret = cdev_add(&drvdata->sram_dev, dev, 1);
	if (ret)
		goto err_cdev_add;

	drvdata->sram_class = class_create(drvdata->sram_node);
	if (IS_ERR(drvdata->sram_class)) {
		ret = PTR_ERR(drvdata->sram_class);
		goto err_class_create;
	}

	device = device_create(drvdata->sram_class, NULL,
			       drvdata->sram_dev.dev, drvdata,
			       drvdata->sram_node);
	if (IS_ERR(device)) {
		ret = PTR_ERR(device);
		goto err_dev_create;
	}

	return 0;
err_dev_create:
	class_destroy(drvdata->sram_class);
err_class_create:
	cdev_del(&drvdata->sram_dev);
err_cdev_add:
	unregister_chrdev_region(drvdata->sram_dev.dev, 1);
err_alloc:
	return ret;
}

static void sec_etr_sram_dev_deregister(struct secure_etr_drvdata *drvdata)
{
	device_destroy(drvdata->sram_class, drvdata->sram_dev.dev);
	class_destroy(drvdata->sram_class);
	cdev_del(&drvdata->sram_dev);
	unregister_chrdev_region(drvdata->sram_dev.dev, 1);
}

static void secure_etr_release_sink(struct secure_etr_drvdata *drvdata)
{
	unsigned long flags;

	if (!drvdata->real_sink)
		return;
	raw_spin_lock_irqsave(&drvdata->real_sink->spinlock, flags);
	drvdata->real_sink->secure_busy = false;
	raw_spin_unlock_irqrestore(&drvdata->real_sink->spinlock, flags);
	put_device(&drvdata->real_csdev->dev);
	drvdata->real_sink = NULL;
	drvdata->real_csdev = NULL;
}

static int enable_secure_etr_sink(struct coresight_device *csdev,
				  enum cs_mode mode, void *data)
{
	struct secure_etr_drvdata *drvdata = dev_get_drvdata(csdev->dev.parent);
	struct coresight_device *real;
	struct tmc_drvdata *sink;
	unsigned long flags;
	u32 hash;
	int ret;

	if (mode != CS_MODE_SYSFS)
		return -EINVAL;
	mutex_lock(&drvdata->mem_lock);
	if (drvdata->reading) {
		ret = -EBUSY;
		goto out;
	}
	if (coresight_get_mode(csdev) == CS_MODE_SYSFS) {
		csdev->refcnt++;
		ret = 0;
		goto out;
	}
	hash = hashlen_hash(hashlen_string(NULL, drvdata->real_name));
	real = coresight_get_sink_by_id(hash);
	if (!real) {
		ret = -ENODEV;
		goto out;
	}
	if (!real->dev.parent->driver ||
	    strcmp(real->dev.parent->driver->name, "coresight-tmc")) {
		put_device(&real->dev);
		ret = -EINVAL;
		goto out;
	}
	sink = dev_get_drvdata(real->dev.parent);
	if (!sink || sink->config_type != TMC_CONFIG_TYPE_ETR) {
		put_device(&real->dev);
		ret = -EINVAL;
		goto out;
	}
	raw_spin_lock_irqsave(&sink->spinlock, flags);
	if (sink->secure_busy || coresight_get_mode(real) != CS_MODE_DISABLED) {
		raw_spin_unlock_irqrestore(&sink->spinlock, flags);
		put_device(&real->dev);
		ret = -EBUSY;
		goto out;
	}
	sink->secure_busy = true;
	raw_spin_unlock_irqrestore(&sink->spinlock, flags);
	drvdata->real_sink = sink;
	drvdata->real_csdev = real;

	ret = clk_prepare_enable(drvdata->clk);
	if (ret)
		goto release_sink;
	ret = secure_etr_allocate_mem(drvdata);
	if (ret)
		goto disable_clk;
	ret = secure_etr_map_mem_permission(drvdata->etr_buf);
	if (ret)
		goto free_mem;
	drvdata->remote_owned = true;
	ret = secure_etr_assign_to_mpss(drvdata);
	if (ret) {
		if (secure_etr_unmap_mem_permission(drvdata->etr_buf)) {
			/* Keep the buffer reserved if the secure world still owns it. */
			dev_err(drvdata->dev, "failed to reclaim secure buffer\n");
			goto out;
		}
		drvdata->remote_owned = false;
		goto free_mem;
	}
	coresight_set_mode(csdev, CS_MODE_SYSFS);
	csdev->refcnt++;
	goto out;
free_mem:
	secure_etr_free_mem(drvdata);
disable_clk:
	clk_disable_unprepare(drvdata->clk);
release_sink:
	secure_etr_release_sink(drvdata);
out:
	mutex_unlock(&drvdata->mem_lock);
	return ret;
}

static int disable_secure_etr_sink(struct coresight_device *csdev)
{
	struct secure_etr_drvdata *drvdata = dev_get_drvdata(csdev->dev.parent);
	int ret = 0;

	mutex_lock(&drvdata->mem_lock);
	if (drvdata->reading || !drvdata->etr_buf) {
		ret = -EBUSY;
		goto out;
	}
	if (csdev->refcnt > 1) {
		csdev->refcnt--;
		ret = -EBUSY;
		goto out;
	}
	ret = secure_etr_assign_to_apss(drvdata);
	if (ret)
		goto out;
	if (drvdata->remote_owned) {
		ret = secure_etr_unmap_mem_permission(drvdata->etr_buf);
		if (ret)
			goto out;
		drvdata->remote_owned = false;
	}
	secure_etr_free_mem(drvdata);
	coresight_set_mode(csdev, CS_MODE_DISABLED);
	csdev->refcnt = 0;
	clk_disable_unprepare(drvdata->clk);
	secure_etr_release_sink(drvdata);
out:
	mutex_unlock(&drvdata->mem_lock);
	return ret;
}

static const struct coresight_ops_sink secure_etr_sink_ops = {
	.enable		= enable_secure_etr_sink,
	.disable	= disable_secure_etr_sink,
};

const struct coresight_ops secure_etr_cs_ops = {
	.sink_ops	= &secure_etr_sink_ops,
};

/*
 * secure_etr_map_memory - initialize reserved memory region.
 */

static void secure_etr_release_reserved(void *data)
{
	of_reserved_mem_device_release(data);
}

static int secure_etr_map_memory(struct secure_etr_drvdata *drvdata)
{
	struct device_node *node;
	int ret;

	node = of_parse_phandle(drvdata->dev->of_node, "memory-region", 0);
	if (!node)
		return 0;
	of_node_put(node);
	ret = of_reserved_mem_device_init_by_idx(drvdata->dev, drvdata->dev->of_node, 0);
	if (!ret)
		ret = devm_add_action_or_reset(drvdata->dev,
				secure_etr_release_reserved, drvdata->dev);
	return ret;
}

static int secure_etr_probe(struct platform_device *pdev)
{
	int ret;
	struct device *dev = &pdev->dev;
	struct coresight_platform_data *pdata;
	struct secure_etr_drvdata *drvdata;
	struct coresight_desc desc = { 0 };

	drvdata = devm_kzalloc(dev, sizeof(*drvdata), GFP_KERNEL);
	if (!drvdata)
		return -ENOMEM;

	drvdata->dev = dev;
	platform_set_drvdata(pdev, drvdata);
	pdata = coresight_get_platform_data(dev);

	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(64));
	if (ret < 0)
		return ret;

	if (IS_ERR(pdata))
		return PTR_ERR(pdata);
	dev->platform_data = pdata;

	spin_lock_init(&drvdata->spinlock);
	mutex_init(&drvdata->mem_lock);

	drvdata->clk = devm_clk_get(dev, "apb_pclk");

	if (IS_ERR(drvdata->clk))
		return PTR_ERR(drvdata->clk);

	ret = of_property_read_string(dev->of_node, "real-name",
							&drvdata->real_name);
	if (ret)
		return ret;

	ret = of_property_read_u32(dev->of_node, "qdss,buffer-size",
							&drvdata->mem_size);
	if (ret)
		return ret;

	ret = secure_etr_map_memory(drvdata);
	if (ret)
		return ret;

	desc.name = coresight_alloc_device_name(&secure_etr_devs, dev);
	if (!desc.name)
		return -ENOMEM;

	desc.dev = dev;
	desc.pdata = pdata;
	desc.type = CORESIGHT_DEV_TYPE_SINK;
	desc.subtype.sink_subtype = CORESIGHT_DEV_SUBTYPE_SINK_SYSMEM;
	desc.ops = &secure_etr_cs_ops;
	desc.groups = coresight_secure_etr_groups;

	drvdata->csdev = coresight_register(&desc);
	if (IS_ERR(drvdata->csdev)) {
		ret = PTR_ERR(drvdata->csdev);
		return ret;
	}

	drvdata->sram_node = desc.name;
	ret = sec_etr_sram_dev_register(drvdata);
	if (ret) {
		coresight_unregister(drvdata->csdev);
		return ret;
	}

	pm_runtime_enable(dev);
	return 0;
}

static void secure_etr_remove(struct platform_device *pdev)
{
	struct secure_etr_drvdata *drvdata = platform_get_drvdata(pdev);

	pm_runtime_disable(&pdev->dev);
	sec_etr_sram_dev_deregister(drvdata);
	coresight_unregister(drvdata->csdev);
}

static const struct of_device_id secure_etr_match[] = {
	{.compatible = "qcom,coresight-secure-etr"},
	{}
};

static struct platform_driver secure_etr_driver = {
	.probe          = secure_etr_probe,
	.remove         = secure_etr_remove,
	.driver         = {
		.name   = "coresight-secure-etr",
		.of_match_table = secure_etr_match,
		.suppress_bind_attrs = true,
	},
};

module_platform_driver(secure_etr_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("CoreSight Secure ETR driver");

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Qualcomm secure CoreSight ETR");
