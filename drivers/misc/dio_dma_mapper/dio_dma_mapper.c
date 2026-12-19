// SPDX-License-Identifier: GPL-2.0
/*
 * DMA-BUF page mapping misc device, based on the Qualcomm SM8850
 * dio_dma_mapper driver. Keep the attachment alive for the lifetime of the
 * file, including its VMAs. An attached file cannot be rebound.
 */
#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#define IOCTL_ATTACH_DMABUF _IOW('d', 1, int)

struct dio_dma_data {
	struct mutex lock;
	struct dma_buf *buf;
	struct dma_buf_attachment *attachment;
	struct sg_table *sgt;
	struct page **pages;
	unsigned long count;
};

static struct miscdevice dio_device;

static long dio_attach(struct dio_dma_data *data, int fd)
{
	struct dma_buf_attachment *attachment;
	struct dma_buf *buf;
	struct sg_table *sgt;
	struct sg_page_iter iter;
	struct scatterlist *sg;
	struct page **pages;
	unsigned long count, i = 0;
	unsigned int n;
	long ret;

	if (data->buf)
		return -EBUSY;
	buf = dma_buf_get(fd);
	if (IS_ERR(buf))
		return PTR_ERR(buf);
	count = buf->size / PAGE_SIZE + !!(buf->size % PAGE_SIZE);
	if (!count) {
		ret = -EINVAL;
		goto put;
	}
	attachment = dma_buf_attach(buf, dio_device.this_device);
	if (IS_ERR(attachment)) {
		ret = PTR_ERR(attachment);
		goto put;
	}
	sgt = dma_buf_map_attachment_unlocked(attachment, DMA_BIDIRECTIONAL);
	if (IS_ERR(sgt)) {
		ret = PTR_ERR(sgt);
		goto detach;
	}
	for_each_sgtable_sg(sgt, sg, n) {
		if (!sg_page(sg)) {
			ret = -EOPNOTSUPP;
			goto unmap;
		}
	}
	pages = kvmalloc_array(count, sizeof(*pages), GFP_KERNEL);
	if (!pages) {
		ret = -ENOMEM;
		goto unmap;
	}
	for_each_sgtable_page(sgt, &iter, 0) {
		if (i >= count) {
			ret = -EINVAL;
			goto free_pages;
		}
		pages[i++] = sg_page_iter_page(&iter);
	}
	if (i != count) {
		ret = -EINVAL;
		goto free_pages;
	}
	data->buf = buf;
	data->attachment = attachment;
	data->sgt = sgt;
	data->pages = pages;
	data->count = count;
	return 0;

free_pages:
	kvfree(pages);
unmap:
	dma_buf_unmap_attachment_unlocked(attachment, sgt, DMA_BIDIRECTIONAL);
detach:
	dma_buf_detach(buf, attachment);
put:
	dma_buf_put(buf);
	return ret;
}

static long dio_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct dio_dma_data *data = file->private_data;
	int fd;
	long ret;

	if (cmd != IOCTL_ATTACH_DMABUF)
		return -ENOTTY;
	if (copy_from_user(&fd, (int __user *)arg, sizeof(fd)))
		return -EFAULT;
	mutex_lock(&data->lock);
	ret = dio_attach(data, fd);
	mutex_unlock(&data->lock);
	return ret;
}

static int dio_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct dio_dma_data *data = file->private_data;
	int ret = -EINVAL;

	mutex_lock(&data->lock);
	if (data->buf && vma->vm_pgoff < data->count &&
	    vma_pages(vma) <= data->count - vma->vm_pgoff) {
		vm_flags_set(vma, VM_DONTEXPAND | VM_DONTDUMP);
		ret = vm_map_pages(vma, data->pages, data->count);
	}
	mutex_unlock(&data->lock);
	return ret;
}

static int dio_open(struct inode *inode, struct file *file)
{
	struct dio_dma_data *data = kzalloc(sizeof(*data), GFP_KERNEL);

	if (!data)
		return -ENOMEM;
	mutex_init(&data->lock);
	file->private_data = data;
	return 0;
}

static int dio_release(struct inode *inode, struct file *file)
{
	struct dio_dma_data *data = file->private_data;

	if (data->buf) {
		dma_buf_unmap_attachment_unlocked(data->attachment, data->sgt,
						 DMA_BIDIRECTIONAL);
		dma_buf_detach(data->buf, data->attachment);
		dma_buf_put(data->buf);
		kvfree(data->pages);
	}
	kfree(data);
	return 0;
}

static const struct file_operations dio_fops = {
	.owner = THIS_MODULE,
	.open = dio_open,
	.release = dio_release,
	.unlocked_ioctl = dio_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
	.mmap = dio_mmap,
};

static struct miscdevice dio_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "dio_dma_mapper_misc",
	.fops = &dio_fops,
	.mode = 0660,
};

static int __init dio_init(void)
{
	int ret = misc_register(&dio_device);

	if (ret)
		return ret;
	ret = dma_coerce_mask_and_coherent(dio_device.this_device, DMA_BIT_MASK(64));
	if (ret)
		misc_deregister(&dio_device);
	return ret;
}

static void __exit dio_exit(void)
{
	misc_deregister(&dio_device);
}
module_init(dio_init);
module_exit(dio_exit);
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("DMA_BUF");
MODULE_DESCRIPTION("A misc driver to attach to DMA-BUF and get pages to match gup requirement");
