#include <linux/of.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/seq_file.h>

#define BOOT_STR_SIZE 256
#define BUF_COUNT 12
#define LOGS_PER_BUF 80
#define MSG_SIZE 128

#ifdef CONFIG_BOOTPROF_THRESHOLD_MS
#define BOOTPROF_THRESHOLD (CONFIG_BOOTPROF_THRESHOLD_MS*1000000)
#else
#define BOOTPROF_THRESHOLD 15000000
#endif

/* Layout shared with the Myron boottime provider. */
struct boot_data {
	u64 start_time;
	u64 boot_time;
	char name[];
};
struct log_t {
	struct boot_data *data;
	pid_t pid;
	u64 timestamp;
};
