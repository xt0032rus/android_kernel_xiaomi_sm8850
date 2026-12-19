/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __SOC_QCOM_QCOM_STATS_H__
#define __SOC_QCOM_QCOM_STATS_H__
#include <linux/kconfig.h>
#if IS_REACHABLE(CONFIG_QCOM_STATS)
bool has_system_slept(bool *debug_aoss);
bool has_subsystem_slept(void);
void subsystem_sleep_debug_enable(bool enable);
#else
static inline bool has_system_slept(bool *debug_aoss) { return false; }
static inline bool has_subsystem_slept(void) { return false; }
static inline void subsystem_sleep_debug_enable(bool enable) { }
#endif
#endif
