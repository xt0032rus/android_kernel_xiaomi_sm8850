// SPDX-License-Identifier: GPL-2.0-only
/* Bounded, read-only Android boot observations for the Canoe test kernel. */
#define pr_fmt(fmt) "MYRON BOOT " fmt

#include <linux/firmware/qcom/smcinvoke.h>
#include <linux/binfmts.h>
#include <linux/bootconfig.h>
#include <linux/ctype.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/init.h>
#include <linux/kmsg_dump.h>
#include <linux/of.h>
#include <linux/pid.h>
#include <linux/sched/task.h>
#include <linux/sched/debug.h>
#include <linux/rcupdate.h>
#include <asm/ptrace.h>
#include <linux/workqueue.h>
#include <trace/events/sched.h>

enum { SM, VOLD, KEYSTORE, KEYMINT, QSEECOMD, SURFACEFLINGER };
static struct {
	const char *name;
	struct pid *last_pid;
	unsigned int starts;
} services[] = {
	[SM] = { "servicemanager" },
	[VOLD] = { "vold" },
	[KEYSTORE] = { "keystore2" },
	[KEYMINT] = { "android.hardware.security.onekeymint-service-qti" },
	[QSEECOMD] = { "qseecomd" },
	[SURFACEFLINGER] = { "surfaceflinger" },
};
static DEFINE_SPINLOCK(services_lock);
static char vendor_sku[32], odm_sku[32];

/* Keep the first actionable diagnostic for each group after it scrolls away. */
static void show_errors(void)
{
	static const char * const labels[] = { "keystore2", "keymint", "vintf" };
	static char first[ARRAY_SIZE(labels)][168];
	static char early[3][168];
	static u64 cursor;
	struct kmsg_dump_iter iter;
	char line[512];
	size_t len;
	int i;

	kmsg_dump_rewind(&iter);
	iter.cur_seq = max(iter.cur_seq, cursor);
	while (iter.cur_seq < iter.next_seq &&
	       kmsg_dump_get_line(&iter, false, line, sizeof(line), &len)) {
		char *msg;
		int group;

		line[min(len, sizeof(line) - 1)] = '\0';
		if (strstr(line, "MYRON BOOT "))
			continue;
		if (strstr(line, "init: ") &&
		    (strstr(line, "Failed") || strstr(line, "failed") ||
		     strstr(line, "error") || strstr(line, "Error"))) {
			for (i = 0; i < ARRAY_SIZE(early); i++)
				if (!early[i][0]) {
					strscpy(early[i], strim(strstr(line, "init: ")),
						sizeof(early[i]));
					break;
				}
		}
		msg = strstr(line, "CANNOT LINK EXECUTABLE");
		if (!msg) {
			msg = strstr(line, "init: ");
			if (msg && !strstr(msg, "exited with status") &&
			    !strstr(msg, "received signal") && !strstr(msg, "cannot execv") &&
			    !strstr(msg, "Could not start service"))
				msg = NULL;
		}
		if (msg && strstr(msg, "keystore2")) {
			group = 0;
		} else if (msg && (strstr(msg, "keymint") || strstr(msg, "keymaster"))) {
			group = 1;
		} else {
			msg = strstr(line, "VINTF parse error:");
			if (!msg || (!strstr(msg, "/vendor/etc/vintf/") &&
				     !strstr(msg, "/odm/etc/vintf/")))
				continue;
			group = 2;
		}
		if (!first[group][0])
			strscpy(first[group], strim(msg), sizeof(first[group]));
	}
	cursor = iter.cur_seq;
	for (i = 0; i < ARRAY_SIZE(labels); i++)
		if (first[i][0])
			pr_notice("ERROR %s %s\n", labels[i], first[i]);
	for (i = 0; i < ARRAY_SIZE(early); i++)
		if (early[i][0])
			pr_notice("EARLY %s\n", early[i]);
}

/* This tracepoint fires after a successful exec, including very short-lived services. */
static void note_exec(void *unused, struct task_struct *task, pid_t old_pid,
		      struct linux_binprm *bprm)
{
	const char *name = kbasename(bprm->filename);
	int i;

	for (i = 0; i < ARRAY_SIZE(services); i++) {
		struct pid *old;

		if (strcmp(name, services[i].name))
			continue;
		spin_lock(&services_lock);
		old = services[i].last_pid;
		services[i].last_pid = get_pid(task_tgid(task));
		services[i].starts++;
		spin_unlock(&services_lock);
		put_pid(old);
		break;
	}
}

static bool task_root(struct task_struct *task, struct path *root)
{
	bool found = false;

	if (!task)
		return false;
	task_lock(task);
	if (task->fs) {
		get_fs_root(task->fs, root);
		found = true;
	}
	task_unlock(task);
	return found;
}

/* O_PATH follows the same mount tree, while leaving files and devices unopened for I/O. */
static int path_status(const struct path *root, const char *path)
{
	struct file *file = file_open_root(root, path, O_PATH, 0);

	if (IS_ERR(file))
		return PTR_ERR(file);
	fput(file);
	return 0;
}

static void mount_status(const struct path *root, const char *name, char *out,
			 size_t size)
{
	struct file *file = file_open_root(root, name, O_PATH | O_DIRECTORY, 0);
	struct super_block *sb;

	if (IS_ERR(file)) {
		snprintf(out, size, "%ld", PTR_ERR(file));
		return;
	}
	sb = file_inode(file)->i_sb;
	snprintf(out, size, "%s/%s%s", sb->s_type->name, sb->s_id,
		 root->mnt == file->f_path.mnt ? "(root)" : "");
	fput(file);
}

static int sku_manifest(const struct path *root, const char *part,
			const char *sku)
{
	char path[96];

	if (!sku[0])
		return -ENODATA;
	snprintf(path, sizeof(path), "%s/etc/vintf/manifest_%s.xml", part, sku);
	return path_status(root, path);
}

static void show_manifests(const struct path *root, const char *view)
{
	pr_notice("VINTF view=%s vendor=%d canoe=%d sku_file=%d legacy=%d\n", view,
		  path_status(root, "vendor/etc/vintf/manifest.xml"),
		  sku_manifest(root, "vendor", "canoe"),
		  sku_manifest(root, "vendor", vendor_sku),
		  path_status(root, "vendor/manifest.xml"));
	pr_notice("ODM view=%s base=%d canoe=%d sku_file=%d keymint_fragment=%d\n", view,
		  path_status(root, "odm/etc/vintf/manifest.xml"),
		  sku_manifest(root, "odm", "canoe"),
		  sku_manifest(root, "odm", odm_sku),
		  path_status(root, "vendor/etc/vintf/manifest/android.hardware.security.onekeymint-service-qti.xml"));
}

static void show_paths(struct task_struct *sm)
{
	struct task_struct *init = find_get_task_by_vpid(1);
	struct path root, sm_root;
	char vendor[48], odm[48], data[48], metadata[48];

	if (!task_root(init, &root)) {
		pr_notice("MOUNTS init_root=unavailable\n");
		goto put_init;
	}
	mount_status(&root, "vendor", vendor, sizeof(vendor));
	mount_status(&root, "odm", odm, sizeof(odm));
	mount_status(&root, "data", data, sizeof(data));
	mount_status(&root, "metadata", metadata, sizeof(metadata));
	pr_notice("MOUNTS vendor=%s odm=%s data=%s metadata=%s\n",
		  vendor, odm, data, metadata);
	pr_notice("STORAGE sys_sda=%d sys_sdb=%d dev_sda=%d super=%d super_a=%d\n",
		  path_status(&root, "sys/block/sda"),
		  path_status(&root, "sys/block/sdb"),
		  path_status(&root, "dev/block/sda"),
		  path_status(&root, "dev/block/by-name/super"),
		  path_status(&root, "dev/block/by-name/super_a"));
	show_manifests(&root, "init");
	if (task_root(sm, &sm_root)) {
		if (!path_equal(&root, &sm_root))
			show_manifests(&sm_root, "sm");
		else
			pr_notice("VINTF view=sm same_root_as_init\n");
		path_put(&sm_root);
	}
	pr_notice("FILES keystore=%d keymint=%d keymint_rc=%d\n",
		  path_status(&root, "system/bin/keystore2"),
		  path_status(&root, "vendor/bin/hw/android.hardware.security.onekeymint-service-qti"),
		  path_status(&root, "vendor/etc/init/android.hardware.security.onekeymint-service-qti.rc"));
	pr_notice("DEV smcinvoke=%d qseecom=%d tee0=%d ice_raw=%d ice_wrapped=%d\n",
		  path_status(&root, "dev/smcinvoke"), path_status(&root, "dev/qseecom"),
		  path_status(&root, "dev/tee0"),
		  path_status(&root, "sys/block/sda/queue/crypto/raw_keys"),
		  path_status(&root, "sys/block/sda/queue/crypto/hw_wrapped_keys"));
	if (IS_ENABLED(CONFIG_QCOM_CANOE_SMCINVOKE))
		qcom_smcinvoke_report_status();
	pr_notice("QTEE qsee_heap=%d ta_heap=%d\n",
		  path_status(&root, "dev/dma_heap/qcom,qseecom"),
		  path_status(&root, "dev/dma_heap/qcom,qseecom-ta"));
	path_put(&root);
put_init:
	if (init)
		put_task_struct(init);
}

static void sample(struct work_struct *work);
static DECLARE_DELAYED_WORK(boot_work, sample);

static void sample(struct work_struct *work)
{
	static unsigned int samples;
	struct task_struct *sm = NULL;
	unsigned int starts[ARRAY_SIZE(services)];
	pid_t live[ARRAY_SIZE(services)] = {};
	int i;

	for (i = 0; i < ARRAY_SIZE(services); i++) {
		struct task_struct *task;
		struct pid *pid;

		spin_lock(&services_lock);
		starts[i] = services[i].starts;
		pid = get_pid(services[i].last_pid);
		spin_unlock(&services_lock);
		task = get_pid_task(pid, PIDTYPE_TGID);
		put_pid(pid);
		if (!task)
			continue;
		if (!READ_ONCE(task->exit_state)) {
			live[i] = task_tgid_nr(task);
			if (i == SM) {
				sm = task;
				continue;
			}
		}
		put_task_struct(task);
	}

	pr_notice("V13 sample=%u bootconfig_vendor_sku=%s odm_sku=%s\n",
		  ++samples, vendor_sku[0] ? vendor_sku : "-",
		  odm_sku[0] ? odm_sku : "-");
	show_paths(sm);
	if (samples == 4) {
		struct task_struct *init = find_get_task_by_vpid(1);

		if (init) {
			struct task_struct *threads[12];
			struct task_struct *thread;
			int count = 0, j;

			pr_notice("PID1 comm=%s state=%u on_cpu=%d on_rq=%d cpu=%d\n",
				  init->comm, READ_ONCE(init->__state),
				  READ_ONCE(init->on_cpu), READ_ONCE(init->on_rq),
				  task_cpu(init));
			show_stack(init, NULL, KERN_NOTICE);
			rcu_read_lock();
			for_each_thread(init, thread) {
				if (count == ARRAY_SIZE(threads))
					break;
				get_task_struct(thread);
				threads[count++] = thread;
			}
			rcu_read_unlock();
			for (j = 0; j < count; j++) {
				thread = threads[j];
				{
					struct pt_regs *regs = task_pt_regs(thread);

					pr_notice("PID1 THREAD pid=%d comm=%s state=%u cpu=%d pc=%lx x0=%lx x1=%lx x2=%lx x3=%lx\n",
						  task_pid_nr(thread), thread->comm,
						  READ_ONCE(thread->__state), task_cpu(thread),
						  regs->pc, regs->regs[0], regs->regs[1],
						  regs->regs[2], regs->regs[3]);
				}
				show_stack(thread, NULL, KERN_NOTICE);
				put_task_struct(thread);
			}
			put_task_struct(init);
		}
	}
	if (sm)
		put_task_struct(sm);
	show_errors();
	pr_notice("SVC execs/livepid sm=%u/%d vold=%u/%d keystore2=%u/%d\n",
		  starts[SM], live[SM], starts[VOLD], live[VOLD],
		  starts[KEYSTORE], live[KEYSTORE]);
	pr_notice("SVC execs/livepid keymint=%u/%d qseecomd=%u/%d surfaceflinger=%u/%d\n",
		  starts[KEYMINT], live[KEYMINT], starts[QSEECOMD], live[QSEECOMD],
		  starts[SURFACEFLINGER], live[SURFACEFLINGER]);

	if (samples < 24) {
		queue_delayed_work(system_unbound_wq, &boot_work, 12 * HZ);
	} else {
		unregister_trace_sched_process_exec(note_exec, NULL);
		tracepoint_synchronize_unregister();
		for (i = 0; i < ARRAY_SIZE(services); i++) {
			put_pid(services[i].last_pid);
			services[i].last_pid = NULL;
		}
	}
}

static void __init copy_sku(char *out, size_t size, const char *prop)
{
	const char *value = xbc_find_value(prop, NULL);
	size_t i;

	if (!value || !value[0] || strnlen(value, size) >= size)
		return;
	for (i = 0; value[i]; i++)
		if (!isalnum(value[i]) && value[i] != '-' && value[i] != '_' && value[i] != '.')
			return;
	strscpy(out, value, size);
}

static int __init myron_boot_status_init(void)
{
	int ret;

	if (!of_machine_is_compatible("qcom,canoe"))
		return 0;
	copy_sku(vendor_sku, sizeof(vendor_sku), "androidboot.product.vendor.sku");
	copy_sku(odm_sku, sizeof(odm_sku), "androidboot.product.hardware.sku");
	ret = register_trace_sched_process_exec(note_exec, NULL);
	if (ret)
		return ret;
	queue_delayed_work(system_unbound_wq, &boot_work, 8 * HZ);
	return 0;
}
late_initcall(myron_boot_status_init);
