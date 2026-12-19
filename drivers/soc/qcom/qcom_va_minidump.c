// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2022 Qualcomm Innovation Center, Inc. All rights reserved.
 */

#define pr_fmt(fmt) "va-minidump: %s: " fmt, __func__

#include <linux/init.h>
#include <linux/export.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/of_reserved_mem.h>
#include <linux/overflow.h>
#include <linux/rculist.h>
#include <linux/sched.h>
#include <linux/dma-mapping.h>
#include <linux/dma-direct.h>
#include <linux/elf.h>
#include <linux/slab.h>
#include <linux/panic_notifier.h>
#include <soc/qcom/minidump.h>
#include "qcom_va_minidump_elf.h"

struct va_md_tree_node {
	struct va_md_entry entry;
	int lindex;
	int rindex;
};

struct va_md_elf_info {
	unsigned long ehdr;
	unsigned long shdr_cnt;
	unsigned long phdr_cnt;
	unsigned long pload_size;
	unsigned long str_tbl_size;
};

#define VA_MD_VADDR_MARKER	-1
#define VA_MD_CB_MARKER		-2
#define MAX_ELF_SECTION		0xFFFFU

struct va_minidump_data {
	phys_addr_t mem_phys_addr;
	unsigned int total_mem_size;
	unsigned long elf_mem;
	unsigned int num_sections;
	unsigned long str_tbl_idx;
	struct va_md_elf_info elf;
	struct md_region md_entry;
	struct task_struct *panic_task;
	bool va_md_minidump_reg;
	bool va_md_init;
	struct list_head va_md_list;
	struct kset *va_md_kset;
};

/*
 * Incase, client uses stack memory to allocate
 * notifier block, we have to make a copy.
 */
struct notifier_block_list {
	struct notifier_block nb;
	struct list_head nb_list;
};

struct va_md_s_data {
	struct kobject s_kobj;
	struct atomic_notifier_head va_md_s_notif_list;
	struct list_head va_md_s_list;
	struct list_head va_md_s_nb_list;
	bool enable;
};

struct va_minidump_data va_md_data;
static DEFINE_MUTEX(va_md_lock);
static atomic_t va_md_bound = ATOMIC_INIT(0);
static dma_addr_t va_md_dma;

#define to_va_md_attr(_attr) container_of(_attr, struct va_md_attribute, attr)
#define to_va_md_s_data(obj) container_of(obj, struct va_md_s_data, s_kobj)

struct va_md_attribute {
	struct attribute attr;
	ssize_t (*show)(struct kobject *kobj, struct attribute *attr,
					char *buf);
	ssize_t (*store)(struct kobject *kobj, struct attribute *attr,
					const char *buf, size_t count);
};

static ssize_t attr_show(struct kobject *kobj, struct attribute *attr,
							char *buf)
{
	struct va_md_attribute *va_md_attr = to_va_md_attr(attr);
	ssize_t ret = -EIO;

	if (va_md_attr->show)
		ret = va_md_attr->show(kobj, attr, buf);

	return ret;
}

static ssize_t attr_store(struct kobject *kobj, struct attribute *attr,
				const char *buf, size_t count)
{
	struct va_md_attribute *va_md_attr = to_va_md_attr(attr);
	ssize_t ret = -EIO;

	if (va_md_attr->store)
		ret = va_md_attr->store(kobj, attr, buf, count);

	return ret;
}

static const struct sysfs_ops va_md_sysfs_ops = {
	.show   = attr_show,
	.store  = attr_store,
};

static void va_md_kobj_release(struct kobject *kobj)
{
	kfree(to_va_md_s_data(kobj));
}

static const struct kobj_type va_md_kobj_type = {
	.release = va_md_kobj_release,
	.sysfs_ops      = &va_md_sysfs_ops,
};

static ssize_t enable_show(struct kobject *kobj, struct attribute *this, char *buf)
{
	struct va_md_s_data *vamd_sdata = to_va_md_s_data(kobj);

	return scnprintf(buf, PAGE_SIZE, "enable: %u\n", vamd_sdata->enable);
}

static ssize_t enable_store(struct kobject *kobj, struct attribute *this,
				const char *buf, size_t count)
{
	struct va_md_s_data *vamd_sdata = to_va_md_s_data(kobj);
	bool val;
	int ret;

	ret = kstrtobool(buf, &val);
	if (ret) {
		pr_err("Invalid value passed\n");
		return ret;
	}

	WRITE_ONCE(vamd_sdata->enable, val);
	return count;
}

static struct va_md_attribute va_md_s_attr = __ATTR_RW(enable);
static struct attribute *va_md_s_attrs[] = {
	&va_md_s_attr.attr,
	NULL
};

static struct attribute_group va_md_s_attr_group = {
	.attrs = va_md_s_attrs,
};

bool qcom_va_md_enabled(void)
{
	/*
	 * Ensure that minidump is enabled and va-minidump is initialized
	 * before we start registration.
	 */
	return msm_minidump_enabled() && smp_load_acquire(&va_md_data.va_md_init);
}
EXPORT_SYMBOL(qcom_va_md_enabled);

int qcom_va_md_register(const char *name, struct notifier_block *nb)
{
	struct va_md_s_data *data;
	struct notifier_block_list *entry, *other;
	struct kobject *obj;
	int ret = 0;

	if (!name || !*name || !nb || !nb->notifier_call)
		return -EINVAL;
	entry = kzalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry)
		return -ENOMEM;
	entry->nb = *nb;

	mutex_lock(&va_md_lock);
	if (!va_md_data.va_md_init || !msm_minidump_enabled()) {
		ret = -ENODEV;
		goto free_entry;
	}
	obj = kset_find_obj(va_md_data.va_md_kset, name);
	if (obj) {
		data = to_va_md_s_data(obj);
		kobject_put(obj);
	} else {
		data = kzalloc(sizeof(*data), GFP_KERNEL);
		if (!data) {
			ret = -ENOMEM;
			goto free_entry;
		}
		ATOMIC_INIT_NOTIFIER_HEAD(&data->va_md_s_notif_list);
		INIT_LIST_HEAD(&data->va_md_s_nb_list);
		data->s_kobj.kset = va_md_data.va_md_kset;
		ret = kobject_init_and_add(&data->s_kobj, &va_md_kobj_type,
				&va_md_data.va_md_kset->kobj, "%s", name);
		if (ret) {
			kobject_put(&data->s_kobj);
			goto free_entry;
		}
		ret = sysfs_create_group(&data->s_kobj, &va_md_s_attr_group);
		if (ret) {
			kobject_put(&data->s_kobj);
			goto free_entry;
		}
		list_add_tail_rcu(&data->va_md_s_list, &va_md_data.va_md_list);
	}
	list_for_each_entry(other, &data->va_md_s_nb_list, nb_list) {
		if (other->nb.notifier_call == nb->notifier_call) {
			ret = -EEXIST;
			goto free_entry;
		}
	}
	ret = atomic_notifier_chain_register(&data->va_md_s_notif_list, &entry->nb);
	if (ret)
		goto free_entry;
	list_add_tail(&entry->nb_list, &data->va_md_s_nb_list);
	mutex_unlock(&va_md_lock);
	return 0;

free_entry:
	mutex_unlock(&va_md_lock);
	kfree(entry);
	return ret;
}
EXPORT_SYMBOL(qcom_va_md_register);

int qcom_va_md_unregister(const char *name, struct notifier_block *nb)
{
	struct va_md_s_data *data;
	struct notifier_block_list *entry, *tmp;
	struct kobject *obj;
	int ret = -EINVAL;

	if (!name || !nb)
		return -EINVAL;
	mutex_lock(&va_md_lock);
	if (!va_md_data.va_md_init) {
		ret = -ENODEV;
		goto out;
	}
	obj = kset_find_obj(va_md_data.va_md_kset, name);
	if (!obj)
		goto out;
	data = to_va_md_s_data(obj);
	kobject_put(obj);
	list_for_each_entry_safe(entry, tmp, &data->va_md_s_nb_list, nb_list) {
		if (entry->nb.notifier_call != nb->notifier_call)
			continue;
		atomic_notifier_chain_unregister(&data->va_md_s_notif_list, &entry->nb);
		list_del(&entry->nb_list);
		kfree(entry);
		ret = 0;
		break;
	}
	if (!ret && list_empty(&data->va_md_s_nb_list)) {
		list_del_rcu(&data->va_md_s_list);
		synchronize_rcu();
		sysfs_remove_group(&data->s_kobj, &va_md_s_attr_group);
		kobject_put(&data->s_kobj);
	}
out:
	mutex_unlock(&va_md_lock);
	return ret;
}
EXPORT_SYMBOL(qcom_va_md_unregister);

static void va_md_add_entry(struct va_md_entry *entry)
{
	struct va_md_tree_node *dst = ((struct va_md_tree_node *)va_md_data.elf_mem) +
					va_md_data.num_sections;
	unsigned int len = strnlen(entry->owner, MAX_OWNER_STRING);

	dst->entry = *entry;
	WARN_ONCE(len > MAX_OWNER_STRING - 1,
		"Client entry name %s (len = %u) is greater than expected %u\n",
		entry->owner, len, MAX_OWNER_STRING - 1);
	dst->entry.owner[MAX_OWNER_STRING - 1] = '\0';

	if (entry->vaddr) {
		dst->lindex = VA_MD_VADDR_MARKER;
		dst->rindex = VA_MD_VADDR_MARKER;
	} else {
		dst->lindex = VA_MD_CB_MARKER;
		dst->rindex = VA_MD_CB_MARKER;
	}

	va_md_data.num_sections++;
}

static int va_md_tree_insert(struct va_md_entry *entry)
{
	struct va_md_tree_node *tree = (struct va_md_tree_node *)va_md_data.elf_mem;
	unsigned long end, other_end;
	unsigned int i;

	if (entry->vaddr) {
		if (check_add_overflow(entry->vaddr, (unsigned long)entry->size, &end))
			return -EINVAL;
		for (i = 0; i < va_md_data.num_sections; i++) {
			if (!tree[i].entry.vaddr)
				continue;
			if (check_add_overflow(tree[i].entry.vaddr,
					(unsigned long)tree[i].entry.size, &other_end))
				return -EINVAL;
			if (entry->vaddr < other_end && tree[i].entry.vaddr < end)
				return -EINVAL;
		}
	}
	va_md_add_entry(entry);
	return 0;
}

static bool va_md_overflow_check(void)
{
	unsigned long end_addr;
	unsigned long start_addr = va_md_data.elf_mem;

	start_addr += sizeof(struct va_md_tree_node) * va_md_data.num_sections;
	end_addr = start_addr + sizeof(struct va_md_tree_node) - 1;

	if (end_addr > va_md_data.elf_mem + va_md_data.total_mem_size - 1)
		return true;
	else
		return false;
}

int qcom_va_md_add_region(struct va_md_entry *entry)
{
	if (!entry || READ_ONCE(va_md_data.panic_task) != current)
		return -EINVAL;
	if (strnlen(entry->owner, MAX_OWNER_STRING) == MAX_OWNER_STRING)
		return -EINVAL;

	if ((!entry->vaddr == !entry->cb) || (entry->size <= 0)) {
		entry->owner[MAX_OWNER_STRING - 1] = '\0';
		pr_err("Invalid entry from owner:%s\n", entry->owner);
		return -EINVAL;
	}

	if (va_md_data.num_sections >= MAX_ELF_SECTION - 2) {
		pr_err("MAX_ELF_SECTION reached\n");
		return -ENOSPC;
	}

	if (va_md_overflow_check()) {
		pr_err("Total CMA consumed for Qcom VA minidump\n");
		return -ENOMEM;
	}

	return va_md_tree_insert(entry);
}
EXPORT_SYMBOL(qcom_va_md_add_region);

static void qcom_va_md_minidump_registration(void)
{
	strscpy(va_md_data.md_entry.name, "KVA_DUMP", sizeof(va_md_data.md_entry.name));

	va_md_data.md_entry.virt_addr = va_md_data.elf.ehdr;
	va_md_data.md_entry.phys_addr =	va_md_data.mem_phys_addr +
		(sizeof(struct va_md_tree_node) * va_md_data.num_sections);
	va_md_data.md_entry.size = sizeof(struct elfhdr) +
		(sizeof(struct elf_shdr) * va_md_data.elf.shdr_cnt) +
		(sizeof(struct elf_phdr) * va_md_data.elf.phdr_cnt) +
		va_md_data.elf.pload_size + va_md_data.elf.str_tbl_size;
	va_md_data.md_entry.size = ALIGN(va_md_data.md_entry.size, 4);

	if (msm_minidump_add_region(&va_md_data.md_entry) < 0) {
		pr_err("Failed to register VA driver CMA region with minidump\n");
		va_md_data.va_md_minidump_reg = false;
		return;
	}

	va_md_data.va_md_minidump_reg = true;
}

static inline unsigned long set_sec_name(struct elfhdr *ehdr, const char *name)
{
	char *strtab = elf_str_table(ehdr);
	unsigned long idx = va_md_data.str_tbl_idx;
	unsigned long ret = 0;

	if ((strtab == NULL) || (name == NULL))
		return 0;

	ret = idx;
	idx += strscpy((strtab + idx), name, MAX_OWNER_STRING);
	va_md_data.str_tbl_idx = idx + 1;
	return ret;
}

static void qcom_va_add_elf_hdr(void)
{
	struct elfhdr *ehdr = (struct elfhdr *)va_md_data.elf.ehdr;
	unsigned long phdr_off;

	phdr_off = sizeof(*ehdr) + (sizeof(struct elf_shdr) * va_md_data.elf.shdr_cnt);

	memcpy(ehdr->e_ident, ELFMAG, SELFMAG);
	ehdr->e_ident[EI_CLASS] = ELF_CLASS;
	ehdr->e_ident[EI_DATA] = ELF_DATA;
	ehdr->e_ident[EI_VERSION] = EV_CURRENT;
	ehdr->e_ident[EI_OSABI] = ELF_OSABI;
	ehdr->e_type = ET_CORE;
	ehdr->e_machine  = ELF_ARCH;
	ehdr->e_version = EV_CURRENT;
	ehdr->e_ehsize = sizeof(*ehdr);
	ehdr->e_shoff = sizeof(*ehdr);
	ehdr->e_shentsize = sizeof(struct elf_shdr);
	ehdr->e_shstrndx = 1;
	ehdr->e_phentsize = sizeof(struct elf_phdr);
	ehdr->e_phoff = phdr_off;
}

static void qcom_va_add_hdrs(void)
{
	struct elf_shdr *shdr;
	struct elf_phdr *phdr;
	unsigned long strtbl_off, offset, i;
	struct elfhdr *ehdr = (struct elfhdr *)va_md_data.elf.ehdr;
	struct va_md_tree_node *arr = (struct va_md_tree_node *)va_md_data.elf_mem;

	strtbl_off = ehdr->e_phoff + (sizeof(*phdr) * va_md_data.elf.phdr_cnt);

	/* First section header is NULL */
	shdr = elf_section(ehdr, ehdr->e_shnum);
	ehdr->e_shnum++;

	/* String table section */
	va_md_data.str_tbl_idx = 1;
	shdr = elf_section(ehdr, ehdr->e_shnum);
	ehdr->e_shnum++;

	shdr->sh_type = SHT_STRTAB;
	shdr->sh_offset = strtbl_off;
	shdr->sh_name = set_sec_name(ehdr, "STR_TBL");
	shdr->sh_size = va_md_data.elf.str_tbl_size;

	offset = strtbl_off + va_md_data.elf.str_tbl_size;
	for (i = 0; i < (va_md_data.elf.shdr_cnt - 2); i++) {
		/* section header */
		shdr = elf_section(ehdr, ehdr->e_shnum);
		shdr->sh_type = SHT_PROGBITS;
		shdr->sh_name = set_sec_name(ehdr, arr[i].entry.owner);
		shdr->sh_size = arr[i].entry.size;
		shdr->sh_flags = SHF_WRITE;
		shdr->sh_offset = offset;

		/* program header */
		phdr = elf_program(ehdr, ehdr->e_phnum);
		phdr->p_type = PT_LOAD;
		phdr->p_offset = offset;
		phdr->p_filesz = phdr->p_memsz = arr[i].entry.size;
		phdr->p_flags = PF_R | PF_W;

		if (arr[i].entry.vaddr) {
			shdr->sh_addr =  phdr->p_vaddr = arr[i].entry.vaddr;
			memcpy((void *)(va_md_data.elf.ehdr + offset),
				(void *)shdr->sh_addr, shdr->sh_size);
		} else {
			shdr->sh_addr =  phdr->p_vaddr = va_md_data.elf.ehdr + offset;
			arr[i].entry.cb((void *)(va_md_data.elf.ehdr + offset),
				shdr->sh_size);
		}

		offset += shdr->sh_size;
		ehdr->e_shnum++;
		ehdr->e_phnum++;
	}
}

static int qcom_va_md_calc_elf_size(void)
{
	struct va_md_tree_node *entries = (void *)va_md_data.elf_mem;
	size_t total, extra;
	unsigned int i;

	/* Reserve the input records before the ELF header and its contents. */
	total = array_size(va_md_data.num_sections, sizeof(*entries));
	if (total > va_md_data.total_mem_size)
		return -ENOSPC;
	extra = sizeof(struct elfhdr) + 2 * sizeof(struct elf_shdr) +
		strlen("STR_TBL") + 2;
	if (check_add_overflow(total, extra, &total))
		return -ENOSPC;

	va_md_data.elf.ehdr = va_md_data.elf_mem +
		array_size(va_md_data.num_sections, sizeof(*entries));
	va_md_data.elf.shdr_cnt = 2;
	va_md_data.elf.phdr_cnt = 0;
	va_md_data.elf.pload_size = 0;
	va_md_data.elf.str_tbl_size = strlen("STR_TBL") + 2;

	for (i = 0; i < va_md_data.num_sections; i++) {
		size_t name_len = strlen(entries[i].entry.owner) + 1;

		extra = sizeof(struct elf_shdr) + sizeof(struct elf_phdr) +
			name_len;
		if (check_add_overflow(total, extra, &total) ||
		    check_add_overflow(total, (size_t)entries[i].entry.size, &total) ||
		    total > va_md_data.total_mem_size)
			return -ENOSPC;
		va_md_data.elf.shdr_cnt++;
		va_md_data.elf.phdr_cnt++;
		va_md_data.elf.pload_size += entries[i].entry.size;
		va_md_data.elf.str_tbl_size += name_len;
	}
	if (ALIGN(total, 4) > va_md_data.total_mem_size)
		return -ENOSPC;
	return 0;
}

static int qcom_va_md_panic_handler(struct notifier_block *this,
				    unsigned long event, void *ptr)
{
	unsigned long size;
	struct va_md_s_data *va_md_s_data;

	if (READ_ONCE(va_md_data.panic_task))
		return NOTIFY_DONE;

	WRITE_ONCE(va_md_data.panic_task, current);

	rcu_read_lock();
	list_for_each_entry_rcu(va_md_s_data, &va_md_data.va_md_list, va_md_s_list) {
		if (READ_ONCE(va_md_s_data->enable))
			atomic_notifier_call_chain(&va_md_s_data->va_md_s_notif_list,
							0, NULL);
	}
	rcu_read_unlock();

	if (!va_md_data.num_sections)
		goto out;

	if (qcom_va_md_calc_elf_size() < 0)
		goto out;

	size = sizeof(struct elfhdr) +
		(sizeof(struct elf_shdr) * va_md_data.elf.shdr_cnt) +
		(sizeof(struct elf_phdr) * va_md_data.elf.phdr_cnt) +
		va_md_data.elf.pload_size + va_md_data.elf.str_tbl_size;
	size = ALIGN(size, 4);
	memset((void *)va_md_data.elf.ehdr, 0, size);

	qcom_va_md_minidump_registration();
out:
	return NOTIFY_DONE;
}

static int qcom_va_md_elf_panic_handler(struct notifier_block *this,
				    unsigned long event, void *ptr)
{
	if (!va_md_data.num_sections || !va_md_data.va_md_minidump_reg)
		goto out;

	qcom_va_add_elf_hdr();
	qcom_va_add_hdrs();

out:
	WRITE_ONCE(va_md_data.panic_task, NULL);
	return NOTIFY_DONE;
}

static struct notifier_block qcom_va_md_panic_blk = {
	.notifier_call = qcom_va_md_panic_handler,
	.priority = INT_MAX - 3,
};

static struct notifier_block qcom_va_md_elf_panic_blk = {
	.notifier_call = qcom_va_md_elf_panic_handler,
	.priority = INT_MAX - 4,
};

static void qcom_va_md_driver_remove(struct platform_device *pdev)
{
	struct va_md_s_data *data, *tmp;
	struct notifier_block_list *entry, *next;

	mutex_lock(&va_md_lock);
	WRITE_ONCE(va_md_data.va_md_init, false);
	atomic_notifier_chain_unregister(&panic_notifier_list, &qcom_va_md_elf_panic_blk);
	atomic_notifier_chain_unregister(&panic_notifier_list, &qcom_va_md_panic_blk);
	list_for_each_entry_safe(data, tmp, &va_md_data.va_md_list, va_md_s_list) {
		list_del_rcu(&data->va_md_s_list);
		synchronize_rcu();
		list_for_each_entry_safe(entry, next, &data->va_md_s_nb_list, nb_list) {
			atomic_notifier_chain_unregister(&data->va_md_s_notif_list, &entry->nb);
			list_del(&entry->nb_list);
			kfree(entry);
		}
		sysfs_remove_group(&data->s_kobj, &va_md_s_attr_group);
		kobject_put(&data->s_kobj);
	}
	kset_unregister(va_md_data.va_md_kset);
	mutex_unlock(&va_md_lock);
	dma_free_coherent(&pdev->dev, va_md_data.total_mem_size,
			  (void *)va_md_data.elf_mem, va_md_dma);
	of_reserved_mem_device_release(&pdev->dev);
	memset(&va_md_data, 0, sizeof(va_md_data));
	atomic_set(&va_md_bound, 0);
}

static int qcom_va_md_driver_probe(struct platform_device *pdev)
{
	struct device_node *node;
	struct reserved_mem *rmem;
	void *vaddr;
	phys_addr_t phys;
	int ret;

	if (atomic_cmpxchg(&va_md_bound, 0, 1))
		return -EBUSY;
	node = of_parse_phandle(pdev->dev.of_node, "memory-region", 0);
	if (!node) {
		ret = -EINVAL;
		goto unbind;
	}
	rmem = of_reserved_mem_lookup(node);
	of_node_put(node);
	if (!rmem || !rmem->size || rmem->size > UINT_MAX ||
	    !PAGE_ALIGNED(rmem->size)) {
		ret = -EINVAL;
		goto unbind;
	}
	ret = of_reserved_mem_device_init_by_idx(&pdev->dev, pdev->dev.of_node, 0);
	if (ret)
		goto unbind;
	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(64));
	if (ret)
		goto release_mem;
	/* The minidump firmware needs a physical address in the reserved region. */
	if (device_iommu_mapped(&pdev->dev)) {
		ret = -EOPNOTSUPP;
		goto release_mem;
	}
	va_md_data.total_mem_size = rmem->size;
	vaddr = dma_alloc_coherent(&pdev->dev, rmem->size, &va_md_dma, GFP_KERNEL);
	if (!vaddr) {
		ret = -ENOMEM;
		goto release_mem;
	}
	phys = dma_to_phys(&pdev->dev, va_md_dma);
	if (phys < rmem->base || phys - rmem->base > rmem->size - va_md_data.total_mem_size) {
		ret = -ERANGE;
		goto free_dma;
	}
	va_md_data.mem_phys_addr = phys;
	va_md_data.elf_mem = (unsigned long)vaddr;
	INIT_LIST_HEAD(&va_md_data.va_md_list);
	va_md_data.va_md_kset = kset_create_and_add("va-minidump", NULL, kernel_kobj);
	if (!va_md_data.va_md_kset) {
		ret = -ENOMEM;
		goto free_dma;
	}
	atomic_notifier_chain_register(&panic_notifier_list, &qcom_va_md_panic_blk);
	atomic_notifier_chain_register(&panic_notifier_list, &qcom_va_md_elf_panic_blk);
	smp_store_release(&va_md_data.va_md_init, true);
	return 0;

free_dma:
	dma_free_coherent(&pdev->dev, va_md_data.total_mem_size, vaddr, va_md_dma);
release_mem:
	of_reserved_mem_device_release(&pdev->dev);
unbind:
	memset(&va_md_data, 0, sizeof(va_md_data));
	atomic_set(&va_md_bound, 0);
	return ret;
}

static const struct of_device_id qcom_va_md_of_match[] = {
	{.compatible = "qcom,va-minidump"},
	{}
};

MODULE_DEVICE_TABLE(of, qcom_va_md_of_match);

static struct platform_driver qcom_va_md_driver = {
	.driver = {
		   .name = "qcom-va-minidump",
		   .of_match_table = qcom_va_md_of_match,
		   .suppress_bind_attrs = true,
		   },
	.probe = qcom_va_md_driver_probe,
	.remove = qcom_va_md_driver_remove,
};

module_platform_driver(qcom_va_md_driver);

MODULE_DESCRIPTION("Qcom VA Minidump Driver");
MODULE_LICENSE("GPL v2");
