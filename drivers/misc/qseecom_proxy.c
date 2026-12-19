// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2022-2023, Qualcomm Innovation Center, Inc.
 * Myron adaptation of the Android MSM QSEE proxy.
 */
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/qseecom_kernel.h>
#include <linux/srcu.h>

static DEFINE_MUTEX(ops_lock);
DEFINE_STATIC_SRCU(ops_srcu);
static const struct qseecom_drv_ops __rcu *registered_ops;

int provide_qseecom_kernel_fun_ops(const struct qseecom_drv_ops *ops)
{
	int ret = 0;

	if (!ops)
		return -EINVAL;
	mutex_lock(&ops_lock);
	if (rcu_access_pointer(registered_ops))
		ret = -EBUSY;
	else
		rcu_assign_pointer(registered_ops, ops);
	mutex_unlock(&ops_lock);
	return ret;
}
EXPORT_SYMBOL(provide_qseecom_kernel_fun_ops);

void remove_qseecom_kernel_fun_ops(const struct qseecom_drv_ops *ops)
{
	mutex_lock(&ops_lock);
	if (rcu_access_pointer(registered_ops) == ops) {
		RCU_INIT_POINTER(registered_ops, NULL);
		synchronize_srcu(&ops_srcu);
	}
	mutex_unlock(&ops_lock);
}
EXPORT_SYMBOL_GPL(remove_qseecom_kernel_fun_ops);

int qseecom_start_app(struct qseecom_handle **handle, char *name, uint32_t size)
{
	const struct qseecom_drv_ops *ops;
	int idx, ret = -EAGAIN;

	idx = srcu_read_lock(&ops_srcu);
	ops = srcu_dereference(registered_ops, &ops_srcu);
	if (ops && ops->qseecom_start_app)
		ret = ops->qseecom_start_app(handle, name, size);
	srcu_read_unlock(&ops_srcu, idx);
	return ret;
}
EXPORT_SYMBOL(qseecom_start_app);

int qseecom_shutdown_app(struct qseecom_handle **handle)
{
	const struct qseecom_drv_ops *ops;
	int idx, ret = -EAGAIN;

	idx = srcu_read_lock(&ops_srcu);
	ops = srcu_dereference(registered_ops, &ops_srcu);
	if (ops && ops->qseecom_shutdown_app)
		ret = ops->qseecom_shutdown_app(handle);
	srcu_read_unlock(&ops_srcu, idx);
	return ret;
}
EXPORT_SYMBOL(qseecom_shutdown_app);

int qseecom_send_command(struct qseecom_handle *handle, void *send, uint32_t send_len,
			void *resp, uint32_t resp_len)
{
	const struct qseecom_drv_ops *ops;
	int idx, ret = -EAGAIN;

	idx = srcu_read_lock(&ops_srcu);
	ops = srcu_dereference(registered_ops, &ops_srcu);
	if (ops && ops->qseecom_send_command)
		ret = ops->qseecom_send_command(handle, send, send_len, resp, resp_len);
	srcu_read_unlock(&ops_srcu, idx);
	return ret;
}
EXPORT_SYMBOL(qseecom_send_command);

int qseecom_process_listener_from_smcinvoke(uint32_t *result, u64 *type,
					    unsigned int *data)
{
	const struct qseecom_drv_ops *ops;
	int idx, ret = -EAGAIN;

	idx = srcu_read_lock(&ops_srcu);
	ops = srcu_dereference(registered_ops, &ops_srcu);
	if (ops && ops->qseecom_process_listener_from_smcinvoke)
		ret = ops->qseecom_process_listener_from_smcinvoke(result, type, data);
	srcu_read_unlock(&ops_srcu, idx);
	return ret;
}
EXPORT_SYMBOL(qseecom_process_listener_from_smcinvoke);

MODULE_DESCRIPTION("QSEE command proxy");
MODULE_LICENSE("GPL");
