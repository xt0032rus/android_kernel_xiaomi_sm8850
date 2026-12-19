/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2012-2023, Qualcomm Technologies, Inc. */
#ifndef _LINUX_QSEECOM_KERNEL_H
#define _LINUX_QSEECOM_KERNEL_H

#include <linux/types.h>

struct qseecom_handle {
	void *dev;
	unsigned char *sbuf;
	uint32_t sbuf_len;
};

/* Providers must unregister before their callbacks or storage go away. */
struct qseecom_drv_ops {
	int (*qseecom_send_command)(struct qseecom_handle *, void *, uint32_t, void *, uint32_t);
	int (*qseecom_start_app)(struct qseecom_handle **, char *, uint32_t);
	int (*qseecom_shutdown_app)(struct qseecom_handle **);
	int (*qseecom_process_listener_from_smcinvoke)(uint32_t *, u64 *, unsigned int *);
};

int provide_qseecom_kernel_fun_ops(const struct qseecom_drv_ops *ops);
void remove_qseecom_kernel_fun_ops(const struct qseecom_drv_ops *ops);
int qseecom_start_app(struct qseecom_handle **handle, char *name, uint32_t size);
int qseecom_shutdown_app(struct qseecom_handle **handle);
int qseecom_send_command(struct qseecom_handle *handle, void *send, uint32_t send_len,
			void *resp, uint32_t resp_len);
int qseecom_process_listener_from_smcinvoke(uint32_t *result, u64 *type,
					    unsigned int *data);
#endif
