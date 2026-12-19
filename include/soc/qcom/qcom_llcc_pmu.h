/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __SOC_QCOM_LLCC_PMU_H
#define __SOC_QCOM_LLCC_PMU_H

#include <linux/types.h>
#define QCOM_LLCC_PMU_RD_EV 0x1000

int qcom_llcc_pmu_hw_type(u32 *type);

#endif
