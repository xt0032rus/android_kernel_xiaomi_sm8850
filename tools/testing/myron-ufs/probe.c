// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <linux/fs.h>
#include <linux/if_alg.h>
#include <linux/reboot.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DT "/sys/firmware/devicetree/base"
#define READ_SIZE 65536
#define GEOMETRY_SIZE 4096
#define PROBE_SECONDS 70
#define REBOOT_PROVIDER_SECONDS 15
#define RETURN_DELAY_SECONDS 5

static char boot_id[40] = "unknown";
static const char *target = "unknown";
/* Only the isolated screen probe child sends records to PID 1. */
static int screen_pipe = -1;

static void report(const char *fmt, ...)
{
	char detail[512], line[768];
	va_list ap;
	int kmsg, pmsg, len;

	va_start(ap, fmt);
	vsnprintf(detail, sizeof(detail), fmt, ap);
	va_end(ap);
	len = snprintf(line, sizeof(line), "MYRON_UFS_V1 boot=%s target=%s %s\n",
		       boot_id, target, detail);
	if (len < 0 || (size_t)len >= sizeof(line))
		return;
	if (screen_pipe >= 0) {
		ssize_t n;

		do {
			n = write(screen_pipe, line, len);
		} while (n < 0 && errno == EINTR);
		return;
	}
	kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
	if (kmsg >= 0) {
		dprintf(kmsg, "<4>%s", line);
		close(kmsg);
	} else {
		dprintf(STDERR_FILENO, "%s", line);
	}
	pmsg = open("/dev/pmsg0", O_WRONLY | O_CLOEXEC);
	if (pmsg >= 0) {
		(void)write(pmsg, line, len);
		close(pmsg);
	}
}

static ssize_t read_attr(const char *dir, const char *name, char *buf, size_t cap)
{
	char path[PATH_MAX];
	ssize_t len;
	int fd;

	if (snprintf(path, sizeof(path), "%s/%s", dir, name) >= (int)sizeof(path))
		return -1;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	len = read(fd, buf, cap - 1);
	close(fd);
	if (len >= 0)
		buf[len] = 0;
	return len;
}

static bool stringlist_has(const char *dir, const char *name, const char *word)
{
	char data[512];
	ssize_t off = 0, n = read_attr(dir, name, data, sizeof(data));

	while (off < n) {
		size_t span = strnlen(data + off, n - off);
		if (off + (ssize_t)span >= n)
			return false;
		if (!strcmp(data + off, word))
			return true;
		off += span + 1;
	}
	return false;
}

static uint32_t be_cell(const char *p)
{
	uint32_t n;
	memcpy(&n, p, sizeof(n));
	return ntohl(n);
}

static uint32_t le_cell(const unsigned char *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool find_host(bool virt, char *host, size_t size)
{
	const char *bus = virt ? "/sys/bus/pci/devices" : "/sys/bus/platform/devices";
	DIR *dir = opendir(bus);
	struct dirent *e;
	bool found = false;

	if (!dir)
		return false;
	while ((e = readdir(dir))) {
		char path[PATH_MAX], data[32];
		if (e->d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "%s/%s", bus, e->d_name);
		if (virt) {
			if (read_attr(path, "vendor", data, sizeof(data)) <= 0 ||
			    strcmp(data, "0x1b36\n") ||
			    read_attr(path, "device", data, sizeof(data)) <= 0 ||
			    strcmp(data, "0x0013\n"))
				continue;
		} else {
			if (!stringlist_has(path, "of_node/compatible", "qcom,canoe-ufshc") ||
			    read_attr(path, "of_node/reg", data, sizeof(data)) < 16 ||
			    be_cell(data) != 0 || be_cell(data + 4) != 0x1d84000)
				continue;
		}
		char resolved[PATH_MAX];
		if (found || !realpath(path, resolved) || strlen(resolved) >= size) {
			found = false;
			break;
		}
		strcpy(host, resolved);
		found = true;
	}
	closedir(dir);
	return found;
}

static bool exact_stream(const char *host)
{
	char iommus[20], ph[8];
	if (read_attr(host, "of_node/iommus", iommus, sizeof(iommus)) != 12 ||
	    read_attr(DT "/soc/apps-smmu@15000000", "phandle", ph, sizeof(ph)) != 4)
		return false;
	return be_cell(iommus) == be_cell(ph) && be_cell(iommus + 4) == 0x60 &&
	       be_cell(iommus + 8) == 0;
}

static bool driver_bound(const char *host, const char *expected)
{
	char path[PATH_MAX], link[PATH_MAX];
	if (snprintf(path, sizeof(path), "%s/driver", host) >= (int)sizeof(path) ||
	    !realpath(path, link))
		return false;
	const char *name = strrchr(link, '/');
	return name && !strcmp(name + 1, expected);
}

/* These regulator-name values are the eight distinct suppliers referenced
 * by the host and PHY across the eight myron test DTs. VCCQ and its proxy
 * vote both reference pmh0110_d_l4. The class name proves registration only.
 */
static void report_screen_bind(const char *host)
{
	static const char *const names[] = {
		"pmh0110_d_l3", "pmh0110_d_l1", "pmh0110_g_l4", "pmh0110_i_l3",
		"pmh0101_l17", "pmh0110_d_l4", "pmh0110_f_s7", "pmh0110_g_l1",
	};
	const char *state[sizeof(names) / sizeof(names[0])] = {};
	const char *phy = "/sys/bus/platform/devices/1d80000.ufsphy_mem";
	const char *phy_state = "unseen";
	const char *class = "/sys/class/regulator";
	char path[PATH_MAX], name[128];
	struct dirent *entry;
	bool complete = true;
	DIR *dir;

	if (stringlist_has(phy, "of_node/compatible", "qcom,ufs-phy-qmp-v4-canoe"))
		phy_state = driver_bound(phy, "ufs_qcom_phy_qmp_v4_canoe") ? "yes" : "no";
	report("stage=BIND host_driver=%s phy_driver=%s",
	       driver_bound(host, "ufshcd-qcom") ? "yes" : "no", phy_state);

	dir = opendir(class);
	if (!dir) {
		report("stage=RAILS class_errno=%d", errno);
		return;
	}
	for (;;) {
		errno = 0;
		entry = readdir(dir);
		if (!entry) {
			if (errno)
				complete = false;
			break;
		}
		if (strncmp(entry->d_name, "regulator.", 10))
			continue;
		if (snprintf(path, sizeof(path), "%s/%s", class, entry->d_name) >= (int)sizeof(path) ||
		    read_attr(path, "name", name, sizeof(name)) <= 0) {
			complete = false;
			continue;
		}
		name[strcspn(name, "\n")] = 0;
		for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
			if (!strcmp(name, names[i]))
				state[i] = "yes";
	}
	closedir(dir);
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		if (!state[i])
			state[i] = complete ? "no" : "?";
	report("stage=RAILS phy qref:L3D=%s pll:L1D=%s analog:L4G=%s refgen:L3I=%s",
	       state[0], state[1], state[2], state[3]);
	report("stage=RAILS host vcc:L17B=%s vccq:L4D=%s parent:S7F=%s refclk:L1G=%s",
	       state[4], state[5], state[6], state[7]);
}

/* Each open of /dev/kmsg starts at the oldest retained record. Collect before
 * printing the result so the screen's periodic replay never feeds into it.
 */
struct bind_log {
	unsigned int attempts, count;
	long long first_seq;
	bool overrun, returned, usb;
	int rc, step_rc;
	char step[48];
	char clock_error[144];
	char errors[4][176];
};

static bool usb_component(const char *name)
{
	return strstr(name, "a600000.dwc3") || strstr(name, "88e3000.hsphy") ||
	       strstr(name, "eusb2-repeater") || strstr(name, "c400000.arbiter") ||
	       strstr(name, "pmic-spmi 1-07") || !strcmp(name, "1-07");
}

static void remember_error(struct bind_log *log, const char *msg)
{
	/* Keep the first three distinct messages and the latest one. */
	char text[sizeof(log->errors[0])];
	snprintf(text, sizeof(text), "%.*s", (int)sizeof(text) - 1, msg);
	for (char *p = text; *p; p++)
		if (!isalnum((unsigned char)*p) && !strchr(".,:/+-", *p))
			*p = '_';
	for (unsigned int i = 0; i < log->count; i++)
		if (!strcmp(log->errors[i], text))
			return;
	unsigned int slot = log->count < 4 ? log->count++ : 3;
	strcpy(log->errors[slot], text);
}

static void bind_record(struct bind_log *log, char *record)
{
	unsigned long long seq;
	unsigned int priority;
	char *msg, *mark;
	char step[48];
	int rc;

	if (sscanf(record, "%u,%llu,", &priority, &seq) != 2 ||
	    !(msg = strchr(record, ';')))
		return;
	if (log->first_seq < 0)
		log->first_seq = seq;
	msg++;
	msg[strcspn(msg, "\n")] = 0;
	/* Userspace uses LOG_USER. The probes and screen also write to kmsg. */
	if (priority > 7)
		return;
	if (log->usb) {
		if (priority <= 4 && usb_component(msg) && !strstr(msg, "sync_state() pending") &&
		    !strstr(msg, "Fixed dependency cycle"))
			remember_error(log, msg);
		return;
	}
	/* GCC reports independently of the host device. Keep only a vote
	 * failure logged during this probe attempt.
	 */
	if (priority <= 4 && log->attempts && !log->returned &&
	    !strncmp(msg, "canoe-gcc: clock=", sizeof("canoe-gcc: clock=") - 1)) {
		snprintf(log->clock_error, sizeof(log->clock_error), "%.*s",
			 (int)sizeof(log->clock_error) - 1, msg + sizeof("canoe-gcc: ") - 1);
		return;
	}
	if (!strstr(msg, "1d84000.ufshc") && !strstr(msg, "1d80000.ufsphy_mem"))
		return;

	mark = strstr(msg, "Canoe probe step=");
	if (mark && sscanf(mark, "Canoe probe step=%47[a-z_] rc=%d", step, &rc) == 2) {
		if (!strcmp(step, "enter")) {
			log->attempts++;
			log->returned = false;
			log->step[0] = 0;
			log->clock_error[0] = 0;
			log->count = 0;
		} else if (!strcmp(step, "platform_return") || !strcmp(step, "dma_domain")) {
			log->returned = true;
			log->rc = rc;
			if (!strcmp(step, "dma_domain")) {
				strcpy(log->step, step);
				log->step_rc = rc;
			}
		} else {
			strcpy(log->step, step);
			log->step_rc = rc;
		}
		return;
	}
	if (priority > 4 || strstr(msg, "sync_state() pending") ||
	    strstr(msg, "Fixed dependency cycle"))
		return;

	mark = strstr(msg, "ufshcd_init_clocks: ");
	if (mark && log->attempts && !log->returned) {
		char name[48];
		unsigned long hz;

		if (sscanf(mark, "ufshcd_init_clocks: %47s clk set rate(%luHz) failed, %d",
			   name, &hz, &rc) == 3 && rc < 0) {
			strcpy(log->step, "init_clocks");
			log->step_rc = rc;
		}
	}

	remember_error(log, msg);
}

static void report_driver_log(bool usb)
{
	struct bind_log log = { .first_seq = -1, .usb = usb };
	char buf[32768], tracer[8], rc[20] = "unknown", step_rc[20] = "unknown";
	int fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	int err = fd < 0 ? errno : 0;

	if (fd >= 0) {
		for (unsigned int i = 0; ; i++) {
			if (i == 131072) {
				err = EOVERFLOW;
				break;
			}
			ssize_t n = read(fd, buf, sizeof(buf) - 1);
			if (n < 0 && errno == EPIPE) {
				log.overrun = true;
				continue;
			}
			if (n < 0 && errno == EINTR)
				continue;
			if (n <= 0) {
				if (n < 0 && errno != EAGAIN)
					err = errno;
				break;
			}
			buf[n] = 0;
			bind_record(&log, buf);
		}
		close(fd);
	}
	if (usb) {
		report("stage=USB_KMSG stored=%u overrun=%u read_errno=%d", log.count, log.overrun, err);
		for (unsigned int i = 0; i < log.count; i++)
			report("stage=USB_ERR msg=%s", log.errors[i]);
		return;
	}
	if (read_attr("/sys/module/ufs_qcom/parameters", "trace_canoe_probe",
		      tracer, sizeof(tracer)) <= 0)
		strcpy(tracer, "?");
	tracer[strcspn(tracer, "\n")] = 0;
	if (log.returned)
		snprintf(rc, sizeof(rc), "%d", log.rc);
	if (log.step[0])
		snprintf(step_rc, sizeof(step_rc), "%d", log.step_rc);
	report("stage=PROBE trace=%s entries=%u return=%s step=%s step_rc=%s",
	       tracer, log.attempts, rc, log.step[0] ? log.step : "unseen", step_rc);
	report("stage=KMSG first_seq=%lld overrun=%u read_errno=%d stored=%u",
	       log.first_seq, log.overrun, err, log.count);
	if (*log.clock_error)
		report("stage=CLKERR %s", log.clock_error);
	for (unsigned int i = 0; i < log.count; i++)
		report("stage=KERR msg=%s", log.errors[i]);
}

static const char *sysfs_attr(const char *dir, const char *attr, char *buf, size_t size)
{
	if (read_attr(dir, attr, buf, size) <= 0)
		return "?";
	buf[strcspn(buf, "\n")] = 0;
	return buf;
}

static void report_ufs_clocks(void)
{
	static const char *const names[] = {
		"gcc_gpll4", "gcc_ufs_phy_axi_clk_src", "gcc_ufs_phy_axi_clk",
		"gcc_ufs_phy_unipro_core_clk_src", "gcc_ufs_phy_ice_core_clk_src",
	};
	char path[128], hz[32], parent[80], protected[16];
	unsigned int seen = 0;

	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		snprintf(path, sizeof(path), "/sys/kernel/debug/clk/%s", names[i]);
		if (access(path, F_OK))
			continue;
		seen++;
		report("stage=CLOCK name=%s hz=%s parent=%s protected=%s", names[i],
		       sysfs_attr(path, "clk_rate", hz, sizeof(hz)),
		       sysfs_attr(path, "clk_parent", parent, sizeof(parent)),
		       sysfs_attr(path, "clk_protect_count", protected, sizeof(protected)));
	}
	if (!seen)
		report("stage=CLOCK available=0");
}

static void report_host_suppliers(const char *host)
{
	char waiting[24], domain[32], path[PATH_MAX], attr[32];
	unsigned int blocked = 0, unread = 0;
	struct dirent *entry;
	DIR *dir;

	if (read_attr(host, "waiting_for_supplier", waiting, sizeof(waiting)) <= 0)
		strcpy(waiting, "unknown");
	if (read_attr(host, "iommu_group/type", domain, sizeof(domain)) <= 0)
		strcpy(domain, "unseen");
	waiting[strcspn(waiting, "\n")] = 0;
	domain[strcspn(domain, "\n")] = 0;
	report("stage=GATE driver_registered=%s waiting_for_supplier=%s iommu_group_type=%s",
	       access("/sys/bus/platform/drivers/ufshcd-qcom", F_OK) ? "no" : "yes",
	       waiting, domain);

	dir = opendir(host);
	if (!dir) {
		report("stage=LINKS scan_errno=%d", errno);
		return;
	}
	for (;;) {
		errno = 0;
		entry = readdir(dir);
		if (!entry) {
			if (errno)
				unread++;
			break;
		}
		if (strncmp(entry->d_name, "supplier:", 9))
			continue;
		if (snprintf(path, sizeof(path), "%s/%s", host, entry->d_name) >= (int)sizeof(path) ||
		    read_attr(path, "sync_state_only", attr, sizeof(attr)) <= 0) {
			unread++;
			continue;
		}
		if (!strcmp(attr, "1\n"))
			continue;
		if (read_attr(path, "status", attr, sizeof(attr)) <= 0) {
			unread++;
			continue;
		}
		if (!strcmp(attr, "dormant\n") || !strcmp(attr, "supplier unbinding\n")) {
			if (++blocked <= 3)
				report("stage=SUPPLIER name=%s state=%s", entry->d_name + 9,
				       attr[0] == 'd' ? "dormant" : "unbinding");
		}
	}
	closedir(dir);
	report("stage=LINKS blocking=%u unread=%u", blocked, unread);
}

struct block_inventory {
	unsigned int partitions, uevent_errors;
	int scan_errno;
	char first_lun[32], misc[32], metadata[32], super[32];
};

static void remember_block(char node[32], const char *name)
{
	const char *value = node[0] ? "multiple" : strlen(name) < 32 ? name : "present";
	strcpy(node, value);
}

static bool storage_partition(const char *host, char *name, size_t cap,
			      unsigned int *luns, dev_t *devnum, struct block_inventory *inventory)
{
	DIR *dir = opendir("/sys/class/block");
	struct dirent *e;
	size_t hostlen = strlen(host);
	unsigned int matches = 0;

	*luns = 0;
	if (!dir) {
		if (inventory)
			inventory->scan_errno = errno;
		return false;
	}
	while ((e = readdir(dir))) {
		char path[PATH_MAX], link[PATH_MAX], buf[2048];
		unsigned int maj, min;
		if (e->d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "/sys/class/block/%s", e->d_name);
		if (!realpath(path, link) || strncmp(link, host, hostlen) || link[hostlen] != '/')
			continue;
		if (read_attr(path, "partition", buf, sizeof(buf)) < 0) {
			if (read_attr(path, "device/type", buf, sizeof(buf)) > 0 &&
			    !strcmp(buf, "0\n")) {
				if (inventory && !*luns)
					remember_block(inventory->first_lun, e->d_name);
				(*luns)++;
			}
			continue;
		}
		if (inventory)
			inventory->partitions++;
		if (read_attr(path, "uevent", buf, sizeof(buf)) <= 0) {
			if (inventory)
				inventory->uevent_errors++;
			continue;
		}
		if (inventory) {
			if (strstr(buf, "\nPARTNAME=misc\n"))
				remember_block(inventory->misc, e->d_name);
			if (strstr(buf, "\nPARTNAME=metadata\n"))
				remember_block(inventory->metadata, e->d_name);
		}
		if (!strstr(buf, "\nPARTNAME=super\n"))
			continue;
		if (inventory)
			remember_block(inventory->super, e->d_name);
		matches++;
		if (strlen(e->d_name) >= cap || read_attr(path, "dev", buf, sizeof(buf)) < 0 ||
		    sscanf(buf, "%u:%u", &maj, &min) != 2)
			continue;
		strcpy(name, e->d_name);
		*devnum = makedev(maj, min);
	}
	closedir(dir);
	return matches == 1 && *luns && *devnum;
}

/* Scan sysfs under the physical host even when validating its DMA domain fails.
 * Only the active screen test uses this snapshot. "-" means not observed.
 */
static void report_screen_blocks(const char *host)
{
	struct block_inventory inv = {0};
	char name[NAME_MAX + 1];
	unsigned int luns = 0;
	dev_t num = 0;

	if (screen_pipe < 0)
		return;
	if (!*host) {
		report("stage=BLOCKS host=not_identified");
		return;
	}
	(void)storage_partition(host, name, sizeof(name), &luns, &num, &inv);
	if (inv.scan_errno) {
		report("stage=BLOCKS scan_errno=%d", inv.scan_errno);
		return;
	}
	report("stage=BLOCKS luns=%u first=%s parts=%u misc=%s metadata=%s super=%s uevent_errors=%u",
	       luns, *inv.first_lun ? inv.first_lun : "-", inv.partitions,
	       *inv.misc ? inv.misc : "-", *inv.metadata ? inv.metadata : "-",
	       *inv.super ? inv.super : "-", inv.uevent_errors);
}

static bool sha256(const void *bytes, size_t len, unsigned char out[32])
{
	struct sockaddr_alg sa = { .salg_family = AF_ALG, .salg_type = "hash",
				   .salg_name = "sha256" };
	int fd = socket(AF_ALG, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	int op = -1, saved_errno;
	bool ok = false;
	ssize_t n;

	if (fd < 0)
		return false;
	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) ||
	    (op = accept4(fd, NULL, NULL, SOCK_CLOEXEC)) < 0)
		goto out;
	n = send(op, bytes, len, MSG_NOSIGNAL);
	if (n == (ssize_t)len) {
		n = read(op, out, 32);
		if (n == 32)
			ok = true;
	}
	if (!ok && n >= 0)
		errno = EIO;
out:
	saved_errno = errno;
	if (op >= 0)
		close(op);
	close(fd);
	errno = saved_errno;
	return ok;
}

/* Android liblp LpMetadataGeometry. Check its self-described checksum and bounds. */
static const char *geometry_error(const unsigned char *page, uint64_t disk)
{
	unsigned char copy[GEOMETRY_SIZE], sum[32];
	uint32_t size = le_cell(page + 4), max_size = le_cell(page + 40);
	uint32_t slots = le_cell(page + 44), block = le_cell(page + 48);
	if (le_cell(page) != 0x616c4467 || size < 52 || size > sizeof(copy) ||
	    !slots || max_size < 512 || max_size % 512 || block < 512 || (block & (block - 1)) ||
	    disk <= 3 * GEOMETRY_SIZE || slots > (disk - 3 * GEOMETRY_SIZE) / 2 / max_size)
		return "HEADER";
	memcpy(copy, page, size);
	memset(copy + 8, 0, 32);
	if (!sha256(copy, size, sum))
		return "HASH";
	return memcmp(sum, page + 8, 32) ? "CHECKSUM" : NULL;
}

static bool read_super(const char *name, dev_t expect, unsigned int luns)
{
	static unsigned char bytes[READ_SIZE];
	char path[PATH_MAX], hex[65];
	unsigned char sum[32];
	struct stat st;
	uint64_t disk = 0;
	const char *op = "OPEN", *primary, *backup;
	int fd, err = 0;
	size_t done = 0;

	snprintf(path, sizeof(path), "/dev/%s", name);
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0) {
		err = errno;
		goto fail;
	}
	op = "FSTAT";
	if (fstat(fd, &st)) {
		err = errno;
		goto fail;
	}
	op = "NODE_ID";
	if (!S_ISBLK(st.st_mode) || st.st_rdev != expect)
		goto fail;
	op = "BLKGETSIZE64";
	if (ioctl(fd, BLKGETSIZE64, &disk) < 0) {
		err = errno;
		goto fail;
	}
	op = "SHORT_DEVICE";
	if (disk < sizeof(bytes))
		goto fail;
	while (done < sizeof(bytes)) {
		ssize_t n = pread(fd, bytes + done, sizeof(bytes) - done, done);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			op = n < 0 ? "PREAD" : "EOF";
			err = n < 0 ? errno : 0;
			goto fail;
		}
		done += n;
	}
	op = "SHA256";
	if (!sha256(bytes, sizeof(bytes), sum)) {
		err = errno;
		goto fail;
	}
	for (size_t i = 0; i < sizeof(sum); i++)
		snprintf(hex + 2 * i, 3, "%02x", sum[i]);
	primary = geometry_error(bytes + GEOMETRY_SIZE, disk);
	backup = geometry_error(bytes + 2 * GEOMETRY_SIZE, disk);
	report("stage=READ block=%s dev=%u:%u luns=%u bytes=%zu size=%llu sha256=%s geometry=%u,%u",
	       name, major(expect), minor(expect), luns, done, (unsigned long long)disk,
	       hex, !primary, !backup);
	close(fd);
	if (primary && backup && screen_pipe >= 0)
		report("stage=READ_ERROR op=GEOMETRY primary=%s backup=%s", primary, backup);
	return !primary || !backup;
fail:
	if (fd >= 0)
		close(fd);
	if (screen_pipe >= 0)
		report("stage=READ_ERROR op=%s block=%s dev=%u:%u bytes=%zu errno=%d",
		       op, name, major(expect), minor(expect), done, err);
	return false;
}

static void report_deferred(bool usb)
{
	static const char *const address[] = { "1d84000", "1d80000", "15000000", "18920000" };
	static const char *const component[] = { "ufs", "phy", "smmu", "rpmh" };
	char line[384];
	FILE *f;
	unsigned int matches = 0;

	/* This mount exists only inside the probe's private mount namespace. */
	if (mount("debugfs", "/sys/kernel/debug", "debugfs",
		  MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) && errno != EBUSY) {
		if (screen_pipe >= 0)
			report("stage=DEFERRED_SCAN mount_errno=%d", errno);
		return;
	}
	f = fopen("/sys/kernel/debug/devices_deferred", "r");
	if (!f) {
		if (screen_pipe >= 0)
			report("stage=DEFERRED_SCAN open_errno=%d", errno);
		return;
	}
	while (fgets(line, sizeof(line), f)) {
		char *why = strpbrk(line, " \t\n");
		if (!why)
			continue;
		*why++ = 0;
		why += strspn(why, " \t");
		why[strcspn(why, "\n")] = 0;
		for (char *p = why; *p; p++)
			if (!isalnum((unsigned char)*p) && !strchr(".,:/+-", *p))
				*p = '_';
		if (usb) {
			if (usb_component(line)) {
				matches++;
				report("stage=USB_DEFERRED device=%s reason=%s", line, *why ? why : "unknown");
			}
			continue;
		}
		for (size_t i = 0; i < sizeof(address) / sizeof(address[0]); i++)
			if (!strncmp(line, address[i], strlen(address[i])) && line[strlen(address[i])] == '.') {
				matches++;
				report("stage=DEFERRED component=%s reason=%s", component[i], *why ? why : "unknown");
			}
	}
	if (screen_pipe >= 0)
		report("stage=%s matched=%u read_error=%u", usb ? "USB_DEFERRED_SCAN" : "DEFERRED_SCAN",
		       matches, !!ferror(f));
	fclose(f);
}

/* Use the board reboot reason only after its PMIC NVMEM consumer has probed. */
static bool bootloader_reason_ready(void)
{
	const char *bus = "/sys/bus/platform/drivers/qcom-reboot-reason";
	char path[PATH_MAX];
	struct dirent *entry;
	bool ready = false;
	DIR *dir = opendir(bus);

	if (!dir)
		return false;
	while ((entry = readdir(dir))) {
		if (entry->d_name[0] == '.' ||
		    snprintf(path, sizeof(path), "%s/%s/of_node", bus,
			     entry->d_name) >= (int)sizeof(path))
			continue;
		if (stringlist_has(path, "compatible", "qcom,reboot-reason")) {
			ready = true;
			break;
		}
	}
	closedir(dir);
	return ready;
}

static bool recovery_flag(const char *path)
{
	struct stat st;
	return !lstat(path, &st) && S_ISREG(st.st_mode) &&
		(st.st_mode & 07777) == 0644 && !st.st_uid && !st.st_gid &&
		st.st_nlink == 1 && !st.st_size;
}

static void request_bootloader(void)
{
	for (int i = 0; i < REBOOT_PROVIDER_SECONDS; i++) {
		if (bootloader_reason_ready()) {
			sleep(RETURN_DELAY_SECONDS);
			if (syscall(SYS_reboot, LINUX_REBOOT_MAGIC1,
				    LINUX_REBOOT_MAGIC2, LINUX_REBOOT_CMD_RESTART2,
				    "bootloader") < 0)
				perror("myron-ufs bootloader return");
			return;
		}
		sleep(1);
	}
	fprintf(stderr, "myron-ufs: no bound reboot-reason provider\n");
}

#define USB_PMIC_DT DT "/soc/arbiter@c400000/spmi@c437000/qcom,pmih010x@7"
#define USB_REPEATER_DT USB_PMIC_DT "/eusb2-repeater@fd00"

/* Follow of_node instead of assuming a Linux bus number or the desired compatible. */
static const char *of_driver_state(const char *bus, const char *node, const char *driver)
{
	struct stat wanted, actual;
	struct dirent *entry;
	const char *state = "unseen";
	DIR *dir;

	if (stat(node, &wanted))
		return "dt_missing";
	dir = opendir(bus);
	if (!dir)
		return "no_bus";
	while ((entry = readdir(dir))) {
		char path[PATH_MAX], of_path[PATH_MAX];
		if (entry->d_name[0] == '.')
			continue;
		if (snprintf(path, sizeof(path), "%s/%s", bus, entry->d_name) >= (int)sizeof(path) ||
		    snprintf(of_path, sizeof(of_path), "%s/of_node", path) >= (int)sizeof(of_path))
			continue;
		if (!stat(of_path, &actual) && actual.st_dev == wanted.st_dev &&
		    actual.st_ino == wanted.st_ino) {
			state = driver_bound(path, driver) ? "bound" : "unbound";
			break;
		}
	}
	closedir(dir);
	return state;
}

static void report_recovery_usb(void)
{
	const char *core = "/sys/bus/platform/devices/a600000.dwc3";
	const char *hsphy = "/sys/bus/platform/devices/88e3000.hsphy";
	const char *udc = "/sys/class/udc/a600000.dwc3";
	char group[32], state[48], compat[96];
	bool registered = access(udc, F_OK) == 0;
	const char *repeater = of_driver_state("/sys/bus/platform/devices", USB_REPEATER_DT,
					      "qcom-eusb2-repeater");
	const char *us = sysfs_attr(udc, "state", state, sizeof(state));
	for (char *p = state; us == state && *p; p++)
		if (*p == ' ')
			*p = '_';
	report("stage=USB_CORE node=a600000.dwc3 driver=%s domain=%s udc=%s state=%s",
	       driver_bound(core, "dwc3-qcom") ? "bound" : "unbound",
	       sysfs_attr(core, "iommu_group/type", group, sizeof(group)),
	       registered ? "present" : "absent", us);
	report("stage=USB_PHY m31=%s repeater=%s",
	       driver_bound(hsphy, "qcom-m31eusb2-phy") ? "bound" : "unbound", repeater);
	report("stage=USB_SPMI sid7=%s repeater_compat=%s",
	       of_driver_state("/sys/bus/spmi/devices", USB_PMIC_DT, "pmic-spmi"),
	       sysfs_attr(USB_REPEATER_DT, "compatible", compat, sizeof(compat)));
	if (!registered) {
		report_deferred(true);
		report_driver_log(true);
	}
}

/* Android's first-stage init uses this explicit request to leave the recovery root. */
static bool force_normal_boot(void)
{
	FILE *f = fopen("/proc/bootconfig", "r");
	char *line = NULL, *save = NULL;
	size_t cap = 0;
	bool normal = false;

	if (f) {
		while (getline(&line, &cap, f) >= 0) {
			char key[96], val[16];
			if (sscanf(line, " %95[^ \t=] = %15s", key, val) == 2 &&
			    !strcmp(key, "androidboot.force_normal_boot") &&
			    (!strcmp(val, "\"1\"") || !strcmp(val, "1"))) {
				normal = true;
				break;
			}
		}
		fclose(f);
	}
	f = fopen("/proc/cmdline", "r");
	if (f) {
		if (!normal && getline(&line, &cap, f) >= 0) {
			for (char *word = strtok_r(line, " \t\r\n", &save); word;
			     word = strtok_r(NULL, " \t\r\n", &save))
				if (!strcmp(word, "androidboot.force_normal_boot=1") ||
				    !strcmp(word, "androidboot.force_normal_boot=\"1\"")) {
					normal = true;
					break;
				}
		}
		fclose(f);
	}
	free(line);
	return normal;
}

static int run_probe(bool booted_as_init, bool recovery_usb)
{
	char host[PATH_MAX] = "", group[32], part[NAME_MAX + 1] = "";
	struct utsname uts;
	const char *stage = "HOST", *previous = NULL;
	bool virt;
	unsigned int luns = 0;
	if (unshare(CLONE_NEWNS) || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) ||
	    mount("devtmpfs", "/dev", "devtmpfs", MS_NOSUID, "mode=0755") ||
	    mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) ||
	    mount("sysfs", "/sys", "sysfs", MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL)) {
		report("result=FAIL reason=MOUNTS errno=%d", errno);
		return 1;
	}
	if (read_attr("/proc/sys/kernel/random", "boot_id", boot_id, sizeof(boot_id)) > 0)
		boot_id[strcspn(boot_id, "\n")] = 0;
	virt = stringlist_has(DT, "compatible", "linux,dummy-virt");
	if (virt)
		target = "qemu";
	else if (stringlist_has(DT, "compatible", "qcom,canoe") ||
		 stringlist_has(DT, "compatible", "qcom,canoep"))
		target = "canoe";
	else {
		report("result=FAIL reason=BOARD");
		return 1;
	}
	if (uname(&uts) || strncmp(uts.release, "6.18.", 5) || !strstr(uts.release, "-myron-ufsrec")) {
		report("result=FAIL reason=RELEASE");
		return 1;
	}
	/* The optional control image tests the PID1/PMIC path independently of UFS. */
	if (booted_as_init && !virt && recovery_flag("/myron-ufs-entry-control")) {
		if (!recovery_flag("/myron-ufs-return-to-bootloader"))
			request_bootloader();
		return 1;
	}
	report("stage=START release=%s", uts.release);
	for (int n = 0; n < PROBE_SECONDS; n++) {
		dev_t devnum = 0;
		if (!find_host(virt, host, sizeof(host)))
			stage = "HOST";
		else if (!virt && !exact_stream(host)) {
			report_screen_blocks(host);
			report("result=FAIL reason=STREAM");
			return 1;
		} else if (!driver_bound(host, virt ? "ufshcd" : "ufshcd-qcom"))
			stage = "BIND";
		else if (read_attr(host, "iommu_group/type", group, sizeof(group)) <= 0)
			stage = "GROUP";
		else if (strcmp(group, "DMA\n") && strcmp(group, "DMA-FQ\n")) {
			group[strcspn(group, "\n")] = 0;
			report_screen_blocks(host);
			report("result=FAIL reason=DOMAIN type=%s", group);
			return 1;
		} else if (!storage_partition(host, part, sizeof(part), &luns, &devnum, NULL))
			stage = luns ? "SUPER" : "LUN";
		else {
			group[strcspn(group, "\n")] = 0;
			report_screen_blocks(host);
			report("stage=ATTACHED driver=%s sid=%s domain=%s luns=%u",
			       virt ? "ufshcd" : "ufshcd-qcom", virt ? "pci" : "0x60/0", group, luns);
			if (!read_super(part, devnum, luns)) {
				report("result=FAIL reason=READ_OR_GEOMETRY");
				return 1;
			}
			if (recovery_usb && !virt)
				report_recovery_usb();
			if (recovery_usb && force_normal_boot()) {
				report("result=FAIL reason=NORMAL_BOOT");
				return 1;
			}
			report("result=%s", virt ? "QEMU_PASS" : "PHONE_PASS");
			if (booted_as_init && !virt && recovery_flag("/myron-ufs-return-to-bootloader"))
				request_bootloader();
			return 0;
		}
		if (!previous || strcmp(stage, previous)) {
			report("stage=WAIT waiting=%s luns=%u", stage, luns);
			previous = stage;
		}
		sleep(1);
	}
	report_screen_blocks(!strcmp(stage, "HOST") ? "" : host);
	report_deferred(false);
	if (screen_pipe >= 0 && !virt && strcmp(stage, "HOST")) {
		report_screen_bind(host);
		if (!strcmp(stage, "BIND"))
			report_host_suppliers(host);
		report_ufs_clocks();
		report_driver_log(false);
	}
	report("result=FAIL reason=TIMEOUT waiting=%s luns=%u", stage, luns);
	return 1;
}

/* In the standalone profile PID 1 owns the console even if the reader hangs
 * in the block layer, or cannot mount devtmpfs to open its own /dev/kmsg.
 */
#define SCREEN_REFRESH 12
#define SCREEN_TIMEOUT (PROBE_SECONDS + 20)
#define SCREEN_ROWS 24

struct screen_view {
	char rows[SCREEN_ROWS][512];
	unsigned int count;
	char result[512];
	bool usb_absent;
};

static void screen_line(const char *prefix, const char *text)
{
	char line[848];
	int len, fd;
	ssize_t written = -1;

	len = snprintf(line, sizeof(line), "<4>%s%s\n", prefix, text);
	if (len <= 3 || (size_t)len >= sizeof(line))
		return;
	fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC | O_NONBLOCK);
	if (fd >= 0) {
		do {
			written = write(fd, line, len);
		} while (written < 0 && errno == EINTR);
		close(fd);
	}
	if (written == len)
		return;
	fd = open("/dev/console", O_WRONLY | O_CLOEXEC | O_NONBLOCK);
	if (fd >= 0) {
		(void)write(fd, line + 3, len - 3);
		close(fd);
	}
}

static void screen_record(struct screen_view *view, char *line)
{
	char *text;

	line[strcspn(line, "\n")] = 0;
	screen_line("", line);
	text = strstr(line, " target=");
	if (!text || !(text = strchr(text + 1, ' ')))
		return;
	text++;
	if (!strncmp(text, "stage=USB_CORE ", 15))
		view->usb_absent = strstr(text, " udc=absent ") != NULL;
	if (!strncmp(text, "result=", 7)) {
		snprintf(view->result, sizeof(view->result), "%s", text);
		return;
	}
	/* A held screen needs only the most recent copy of a repeated WAIT. */
	for (unsigned int i = 0; i < view->count; i++) {
		if (!strcmp(view->rows[i], text)) {
			memmove(view->rows + i, view->rows + i + 1,
				(view->count - i - 1) * sizeof(view->rows[0]));
			view->count--;
			break;
		}
	}
	if (view->count == SCREEN_ROWS) {
		memmove(view->rows, view->rows + 1,
			(SCREEN_ROWS - 1) * sizeof(view->rows[0]));
		view->count--;
	}
	snprintf(view->rows[view->count++], sizeof(view->rows[0]), "%s", text);
}

static void screen_show(const struct screen_view *view)
{
	for (unsigned int i = 0; i < view->count; i++)
		screen_line("MYRON UFS SCREEN ", view->rows[i]);
	if (*view->result)
		screen_line("MYRON UFS SCREEN ", view->result);
}

static int64_t monotonic_seconds(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now))
		return -1;
	return now.tv_sec;
}

static int executable_errno(const char *path)
{
	return access(path, X_OK) == 0 ? 0 : errno;
}

static void screen_hold(bool handoff)
{
	struct screen_view view = { 0 };
	struct pollfd input = { .fd = -1, .events = POLLIN };
	int64_t start, next;
	int channel[2], status;
	pid_t child;

	screen_line("MYRON UFS SCREEN: ", handoff ? "read-only preflight (recovery-usb v5)" :
		    "read-only PID1 active (core-clk v3)");
	/* One record per write, always below PIPE_BUF. O_DIRECT gives pipe
	 * reads packet boundaries even when several records arrive at once.
	 */
	if (pipe2(channel, O_CLOEXEC | O_DIRECT)) {
		snprintf(view.result, sizeof(view.result), "result=FAIL reason=PIPE errno=%d", errno);
		goto hold;
	}
	child = fork();
	if (child == 0) {
		close(channel[0]);
		screen_pipe = channel[1];
		_exit(run_probe(false, handoff));
	}
	if (child < 0) {
		snprintf(view.result, sizeof(view.result), "result=FAIL reason=FORK errno=%d", errno);
		close(channel[0]);
		close(channel[1]);
		goto hold;
	}
	close(channel[1]);
	input.fd = channel[0];
	start = monotonic_seconds();
	next = start + SCREEN_REFRESH;
	for (;;) {
		int64_t now = monotonic_seconds();
		char line[768];
		ssize_t n;
		pid_t done;

		if (start < 0 || now < 0 || now - start >= SCREEN_TIMEOUT) {
			kill(child, SIGKILL);
			strcpy(view.result, now < 0 || start < 0 ? "result=FAIL reason=CLOCK" :
			       "result=FAIL reason=WATCHDOG");
			break;
		}
		if (now >= next) {
			screen_show(&view);
			next = now + SCREEN_REFRESH;
		}
		if (poll(&input, 1, 1000) < 0) {
			if (errno == EINTR)
				continue;
			snprintf(view.result, sizeof(view.result),
				 "result=FAIL reason=POLL errno=%d", errno);
			kill(child, SIGKILL);
			break;
		}
		if (input.revents & POLLIN) {
			n = read(input.fd, line, sizeof(line) - 1);
			if (n > 0) {
				line[n] = 0;
				screen_record(&view, line);
				continue; /* Drain every packet before accepting child exit. */
			}
			if (n < 0 && errno == EINTR)
				continue;
		}
		/* EOF proves all records were drained, even across an exit race. */
		if (!(input.revents & (POLLHUP | POLLERR)))
			continue;
		done = waitpid(child, &status, WNOHANG);
		if (done == 0 || (done < 0 && errno == EINTR))
			continue;
		if (done < 0 || !WIFEXITED(status)) {
			strcpy(view.result, "result=FAIL reason=CHILD_EXIT");
		} else {
			bool passed = !strcmp(view.result, "result=PHONE_PASS") ||
				      !strcmp(view.result, "result=QEMU_PASS");
			bool failed = !strncmp(view.result, "result=FAIL ", 12);

			if (!(WEXITSTATUS(status) == 0 ? passed : failed))
				snprintf(view.result, sizeof(view.result),
					 "result=FAIL reason=CHILD_STATUS status=%d",
					 WEXITSTATUS(status));
		}
		break;
	}
hold:
	if (input.fd >= 0)
		close(input.fd);
	if (handoff && (!strcmp(view.result, "result=PHONE_PASS") ||
			!strcmp(view.result, "result=QEMU_PASS"))) {
		char *const init_argv[] = { "/init", NULL };
		int init_err = executable_errno("/system/bin/init");
		int recovery_err = executable_errno("/system/bin/recovery");
		int adb_err = executable_errno("/system/bin/adbd");
		char paths[128];

		screen_show(&view);
		snprintf(paths, sizeof(paths), "stage=RAMDISK init_errno=%d recovery_errno=%d adbd_errno=%d",
			 init_err, recovery_err, adb_err);
		screen_line("MYRON RECOVERY ", paths);
		if (!recovery_err && !init_err) {
			if (view.usb_absent) {
				for (int i = 0; i < 5; i++) {
					screen_line("MYRON RECOVERY ", "stage=USB_REPORT hold_seconds=60");
					sleep(SCREEN_REFRESH);
					screen_show(&view);
				}
			}
			screen_line("MYRON RECOVERY ", "stage=EXEC_INIT");
			execv("/system/bin/init", init_argv);
			snprintf(view.result, sizeof(view.result),
				 "result=FAIL reason=RECOVERY_EXEC errno=%d", errno);
		} else {
			snprintf(view.result, sizeof(view.result),
				 "result=FAIL reason=RECOVERY_RAMDISK init_errno=%d recovery_errno=%d adbd_errno=%d",
				 init_err, recovery_err, adb_err);
		}
	}
	for (;;) {
		screen_show(&view);
		sleep(SCREEN_REFRESH);
		/* A blocked reader may finish after the parent watchdog fired. */
		while (waitpid(-1, NULL, WNOHANG) > 0)
			;
	}
}

int main(int argc, char **argv)
{
	if (getpid() == 1 && argc > 0 && !strcmp(argv[0], "/myron-ufs-screen-init"))
		screen_hold(false);
	if (getpid() == 1 && argc > 0 && !strcmp(argv[0], "/myron-recovery-init"))
		screen_hold(true);
	if (getpid() != 1)
		return (argc == 2 && !strcmp(argv[1], "--probe")) ? run_probe(false, false) : 2;
	pid_t child = fork();
	if (child == 0)
		_exit(run_probe(true, false));
	if (child > 0) {
		int status;
		int timeout = PROBE_SECONDS + REBOOT_PROVIDER_SECONDS + RETURN_DELAY_SECONDS + 20;
		for (int i = 0; i < timeout; i++) {
			pid_t done = waitpid(child, &status, WNOHANG);
			if (done == child || (done == -1 && errno != EINTR))
				break;
			sleep(1);
			if (i == timeout - 1)
				kill(child, SIGKILL);
		}
	}
	/* Preserve the original recovery init, argv[0] and its mount namespace. */
	execv("/system/bin/init", argv);
	perror("myron-ufs: /system/bin/init");
	for (;;)
		pause();
}
