// SPDX-License-Identifier: GPL-2.0-only
/*
 * Myron boot profiling. The record layout is based on inspection of the
 * ROM's boottime and bootmonitor modules. Validate against the target ROM.
 */
#include <linux/init.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/sched/clock.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/tracepoint.h>
#include <linux/uaccess.h>

#define BOOT_BLOCK_ENTRIES 80
#define BOOT_BLOCKS 12
#define BOOT_NAME_MAX 256

struct boot_data {
	u64 start_time;
	u64 boot_time;
	char name[];
};

struct boot_entry {
	struct boot_data *data;
	pid_t pid;
	u64 timestamp;
};

static_assert(sizeof(struct boot_entry) == 24);
static_assert(offsetof(struct boot_entry, timestamp) == 16);
static_assert(offsetof(struct boot_data, name) == 16);

static struct boot_entry *bootprof[BOOT_BLOCKS];
static unsigned long log_count;
unsigned long boottime_ok;
EXPORT_SYMBOL(boottime_ok);
DEFINE_RAW_SPINLOCK(bootprof_lock);
EXPORT_SYMBOL(bootprof_lock);

static bool enabled = true;
static bool finished;
static struct proc_dir_entry *boot_proc;
static struct tracepoint *start_tp, *finish_tp;

unsigned long get_log_count(void)
{
	return smp_load_acquire(&log_count);
}
EXPORT_SYMBOL(get_log_count);

void *get_bootprof_pointer(void)
{
	return bootprof;
}
EXPORT_SYMBOL(get_bootprof_pointer);

bool mt_boot_finish(void)
{
	return READ_ONCE(finished);
}
EXPORT_SYMBOL(mt_boot_finish);

void bootprof_log_boot(const char *name)
{
	struct boot_entry *entry;
	struct boot_data *data;
	unsigned long flags, index;
	size_t len;
	u64 timestamp;

	if (!name || !READ_ONCE(enabled))
		return;
	len = strnlen(name, BOOT_NAME_MAX - 1);
	timestamp = sched_clock();
	data = kmalloc(struct_size(data, name, len + 1), GFP_ATOMIC);
	if (!data)
		return;
	data->start_time = current->start_time;
	data->boot_time = current->start_boottime;
	memcpy(data->name, name, len);
	data->name[len] = '\0';

	raw_spin_lock_irqsave(&bootprof_lock, flags);
	index = log_count;
	if (!enabled || index >= BOOT_BLOCKS * BOOT_BLOCK_ENTRIES)
		goto discard;
	if (!bootprof[index / BOOT_BLOCK_ENTRIES]) {
		bootprof[index / BOOT_BLOCK_ENTRIES] =
			kcalloc(BOOT_BLOCK_ENTRIES, sizeof(*entry), GFP_ATOMIC);
		if (!bootprof[index / BOOT_BLOCK_ENTRIES])
			goto discard;
	}
	entry = &bootprof[index / BOOT_BLOCK_ENTRIES][index % BOOT_BLOCK_ENTRIES];
	entry->data = data;
	entry->pid = task_pid_nr(current);
	entry->timestamp = timestamp;
	smp_store_release(&log_count, index + 1);
	raw_spin_unlock_irqrestore(&bootprof_lock, flags);
	return;
discard:
	raw_spin_unlock_irqrestore(&bootprof_lock, flags);
	kfree(data);
}
EXPORT_SYMBOL(bootprof_log_boot);

static void boot_start(void *unused, initcall_t func)
{
	char name[BOOT_NAME_MAX];

	scnprintf(name, sizeof(name), "initcall: %pS start", func);
	bootprof_log_boot(name);
}

static void boot_finish(void *unused, initcall_t func, int ret)
{
	char name[BOOT_NAME_MAX];

	scnprintf(name, sizeof(name), "initcall: %pS ret=%d", func, ret);
	bootprof_log_boot(name);
}

static void find_boot_tracepoint(struct tracepoint *tp, void *unused)
{
	if (!strcmp(tp->name, "initcall_start"))
		start_tp = tp;
	else if (!strcmp(tp->name, "initcall_finish"))
		finish_tp = tp;
}

static int boot_show(struct seq_file *m, void *unused)
{
	unsigned long i, count = get_log_count();

	for (i = 0; i < count; i++) {
		struct boot_entry *entry =
			&bootprof[i / BOOT_BLOCK_ENTRIES][i % BOOT_BLOCK_ENTRIES];

		seq_printf(m, "%llu %d %s\n", entry->timestamp, entry->pid,
			   entry->data->name);
	}
	return 0;
}

static int boot_open(struct inode *inode, struct file *file)
{
	return single_open(file, boot_show, NULL);
}

static ssize_t boot_write(struct file *file, const char __user *buf,
			  size_t count, loff_t *pos)
{
	char name[BOOT_NAME_MAX];
	unsigned long flags;
	size_t len = min(count, sizeof(name) - 1);

	if (!len)
		return 0;
	if (copy_from_user(name, buf, len))
		return -EFAULT;
	name[len] = '\0';
	if (len == 1 && (name[0] == '0' || name[0] == '1')) {
		raw_spin_lock_irqsave(&bootprof_lock, flags);
		WRITE_ONCE(enabled, name[0] == '1');
		if (!enabled)
			finished = true;
		raw_spin_unlock_irqrestore(&bootprof_lock, flags);
	} else {
		bootprof_log_boot(name);
	}
	return count;
}

static const struct proc_ops boot_ops = {
	.proc_open = boot_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
	.proc_write = boot_write,
};

static int __init boottime_init(void)
{
	int ret;

	for_each_kernel_tracepoint(find_boot_tracepoint, NULL);
	if (!start_tp || !finish_tp)
		return -ENOENT;
	boot_proc = proc_create("bootprof", 0600, NULL, &boot_ops);
	if (!boot_proc)
		return -ENOMEM;
	ret = tracepoint_probe_register(start_tp, boot_start, NULL);
	if (ret)
		goto remove_proc;
	ret = tracepoint_probe_register(finish_tp, boot_finish, NULL);
	if (ret) {
		tracepoint_probe_unregister(start_tp, boot_start, NULL);
		tracepoint_synchronize_unregister();
		goto remove_proc;
	}
	WRITE_ONCE(boottime_ok, 1);
	return 0;

remove_proc:
	proc_remove(boot_proc);
	return ret;
}

static void __exit boottime_exit(void)
{
	int i, j;

	WRITE_ONCE(boottime_ok, 0);
	proc_remove(boot_proc);
	tracepoint_probe_unregister(start_tp, boot_start, NULL);
	tracepoint_probe_unregister(finish_tp, boot_finish, NULL);
	tracepoint_synchronize_unregister();
	for (i = 0; i < BOOT_BLOCKS; i++) {
		if (!bootprof[i])
			continue;
		for (j = 0; j < BOOT_BLOCK_ENTRIES; j++)
			kfree(bootprof[i][j].data);
		kfree(bootprof[i]);
	}
}

module_init(boottime_init);
module_exit(boottime_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Experimental Myron boot profiling");
