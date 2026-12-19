// SPDX-License-Identifier: GPL-2.0-only
#include <linux/atomic.h>
#include <linux/firmware/qcom/smcinvoke.h>
#include "si_core.h"

static atomic_t calls = ATOMIC_INIT(0);
static atomic_t replies = ATOMIC_INIT(0);
static atomic_t callbacks = ATOMIC_INIT(0);
static atomic_t last_scm_error = ATOMIC_INIT(0);
static atomic_t last_object_error = ATOMIC_INIT(0);

void qcom_smcinvoke_report_status(void)
{
	pr_notice("MYRON BOOT QTEE calls=%d replies=%d callbacks=%d last_scm_err=%d last_obj_err=%d\n",
		  atomic_read(&calls), atomic_read(&replies), atomic_read(&callbacks),
		  atomic_read(&last_scm_error), atomic_read(&last_object_error));
}

int si_object_invoke_ctx_invoke(struct si_object_invoke_ctx *oic, int *result,
			       u64 *response_type)
{
	u64 status;
	int ret;

	atomic_inc(&calls);
	if (oic->flags & OIC_FLAG_BUSY)
		ret = qcom_scm_qtee_callback_response(oic->out.paddr,
			oic->out.msg.size, &status, response_type);
	else
		ret = qcom_scm_qtee_invoke_smc(oic->in.paddr, oic->in.msg.size,
			oic->out.paddr, oic->out.msg.size, &status, response_type);
	if (ret) {
		atomic_set(&last_scm_error, ret);
	} else {
		atomic_inc(&replies);
		*result = (s32)status;
		if (*response_type == QTEE_RESULT_INBOUND_REQ_NEEDED)
			atomic_inc(&callbacks);
		else if (*result)
			atomic_set(&last_object_error, *result);
	}
	return ret;
}
