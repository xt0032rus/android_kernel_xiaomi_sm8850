# SPDX-License-Identifier: GPL-2.0
CFLAGS_rpmh-rsc.o := -I$(src)
CFLAGS_qcom_aoss.o := -I$(src)
obj-$(CONFIG_QCOM_AOSS_QMP) +=	qcom_aoss.o
obj-$(CONFIG_QCOM_GENI_SE) +=	qcom-geni-se.o
obj-$(CONFIG_QCOM_COMMAND_DB) += cmd-db.o
obj-$(CONFIG_QCOM_GSBI)	+=	qcom_gsbi.o
obj-$(CONFIG_QCOM_MDT_LOADER)	+= mdt_loader.o
obj-$(CONFIG_QCOM_OCMEM)	+= ocmem.o
obj-$(CONFIG_QCOM_PD_MAPPER)	+= qcom_pd_mapper.o
obj-$(CONFIG_QCOM_PDR_HELPERS)	+= pdr_interface.o
obj-$(CONFIG_QCOM_PDR_MSG)	+= qcom_pdr_msg.o
obj-$(CONFIG_QTI_PMIC_GLINK)	+= qti_pmic_glink.o
obj-$(CONFIG_QCOM_PMIC_GLINK)	+= pmic_glink.o
obj-$(CONFIG_QCOM_PMIC_GLINK)	+= pmic_glink_altmode.o
obj-$(CONFIG_QCOM_PMIC_PDCHARGER_ULOG)	+= pmic_pdcharger_ulog.o
CFLAGS_pmic_pdcharger_ulog.o	:=  -I$(src)
obj-$(CONFIG_QCOM_QMI_HELPERS)	+= qmi_helpers.o
qmi_helpers-y	+= qmi_encdec.o qmi_interface.o
obj-$(CONFIG_QCOM_RAMP_CTRL)	+= ramp_controller.o
obj-$(CONFIG_QCOM_RMTFS_MEM)	+= rmtfs_mem.o
obj-$(CONFIG_QCOM_RPM_MASTER_STATS)	+= rpm_master_stats.o
obj-$(CONFIG_QCOM_RPMH)		+= qcom_rpmh.o
qcom_rpmh-y			+= rpmh-rsc.o
qcom_rpmh-y			+= rpmh.o
obj-$(CONFIG_QCOM_SMD_RPM)	+= rpm-proc.o smd-rpm.o
obj-$(CONFIG_QCOM_SMEM) +=	smem.o
obj-$(CONFIG_QCOM_SMEM_STATE) += smem_state.o
CFLAGS_smp2p.o := -I$(src)
obj-$(CONFIG_QCOM_SMP2P)	+= smp2p.o
obj-$(CONFIG_QCOM_SMSM)	+= smsm.o
obj-$(CONFIG_QCOM_SOCINFO)	+= socinfo.o
obj-$(CONFIG_QCOM_SPM)		+= spm.o
obj-$(CONFIG_QCOM_STATS)	+= qcom_stats.o
obj-$(CONFIG_QCOM_WCNSS_CTRL) += wcnss_ctrl.o
obj-$(CONFIG_QCOM_APR) += apr.o
obj-$(CONFIG_QCOM_LLCC) += llcc-qcom.o
obj-$(CONFIG_QCOM_KRYO_L2_ACCESSORS) +=	kryo-l2-accessors.o
obj-$(CONFIG_QCOM_ICC_BWMON)	+= icc-bwmon.o
qcom_ice-objs			+= ice.o
obj-$(CONFIG_QCOM_MYRON_BOOT_STATUS)	+= myron-boot-status.o
obj-$(CONFIG_QCOM_INLINE_CRYPTO_ENGINE)	+= qcom_ice.o
obj-$(CONFIG_QCOM_PBS) +=	qcom-pbs.o
obj-$(CONFIG_QCOM_UBWC_CONFIG) += ubwc_config.o
obj-$(CONFIG_QCOM_PANEL_EVENT_NOTIFIER) += panel_event_notifier.o

obj-$(CONFIG_QCOM_CRM_V2) += crm-v2.o
CFLAGS_crm-v2.o += -I$(src)

obj-$(CONFIG_QCOM_SECURE_BUFFER) += secure_buffer.o

obj-y += mem_buf/

obj-$(CONFIG_MEM_PROT) += mem-prot.o

obj-$(CONFIG_QCOM_WCD_USBSS_I2C) += wcd_usbss_i2c.o
wcd_usbss_i2c-y := wcd-usbss-regmap.o wcd-usbss-tables.o wcd-usbss-utils.o wcd939x-i2c.o
obj-$(CONFIG_QCOM_FSA4480_I2C) += fsa4480_i2c.o
fsa4480_i2c-y := fsa4480-i2c.o
obj-$(CONFIG_QCOM_CPUCP) += qcom_cpucp.o
obj-$(CONFIG_QCOM_PANEL_EVENT_NOTIFIER) += panel_event_notifier.o

obj-$(CONFIG_QTI_PMIC_PON_LOG) += pmic-pon-log.o

obj-$(CONFIG_QCOM_SDEI) += qcom_sdei.o

obj-$(CONFIG_QCOM_PCIE_PDC) += pcie-pdc.o

obj-$(CONFIG_QCOM_PMIC_ECID) += qcom-pmic-ecid.o

obj-$(CONFIG_QCOM_VADJ) += qcom_voltage_adj.o

obj-$(CONFIG_QCOM_DEBUG_SYMBOL) += debug_symbol.o
obj-$(CONFIG_QCOM_CDSPRM) += cdsprm.o
obj-$(CONFIG_QCOM_VA_MINIDUMP) += qcom_va_minidump.o
obj-$(CONFIG_QCOM_MINIDUMP) += minidump.o
minidump-objs += minidump_log.o msm_minidump.o
minidump-$(CONFIG_QCOM_MINIDUMP_SMEM) += minidump_smem.o

# Vendor diagnostic drivers include internal kernel headers.
ccflags-y += -I$(srctree)

obj-$(CONFIG_QCOM_CPU_VENDOR_HOOKS) += qcom_cpu_vendor_hooks.o

obj-$(CONFIG_QCOM_LOGBUF_VENDOR_HOOKS) += qcom_logbuf_vendor_hooks.o

obj-$(CONFIG_QCOM_CPU_PHYS_LOG_MAP) += cpu_phys_log_map.o

obj-$(CONFIG_GIC_INTERRUPT_ROUTING) += gic_intr_routing.o
obj-$(CONFIG_QCOM_LLCC_HEURISTICS) += llcc_heuristics.o
obj-$(CONFIG_QCOM_MEMSHARE) += memshare/
obj-$(CONFIG_QCOM_RAMDUMP) += qcom_ramdump.o

obj-$(CONFIG_QTI_PMIC_GLINK_DEBUG) += pmic-glink-debug.o

obj-$(CONFIG_QCOM_LOGBUF_BOOTLOG) += qcom_logbuf_boot_log.o

obj-$(CONFIG_QCOM_MSM_EUD) += eud.o

obj-$(CONFIG_QCOM_SLC_PERFMON) += slc_perfmon.o

obj-y += mpam/
obj-$(CONFIG_QCOM_SWINFO_MYRON) += swinfo.o
obj-$(CONFIG_QCOM_DCVS_FP) += dcvs/
obj-$(CONFIG_QCOM_DCVS) += dcvs/

obj-$(CONFIG_QCOM_BOOTTIME_MYRON) += boottime.o

obj-$(CONFIG_QCOM_WDT_CORE_MYRON) += qcom_wdt_core.o
obj-$(CONFIG_QCOM_SOC_WDT_MYRON) += qcom_soc_wdt.o

obj-$(CONFIG_QCOM_CPUCP_FAST_MYRON) += cpucp_fast.o
obj-$(CONFIG_QCOM_PMU_LIB) += qcom_pmu_lib.o
qcom_pmu_lib-y := pmu_lib.o
obj-$(CONFIG_QCOM_MEMORY_DUMP_V2) += memory_dump_v2.o
obj-$(CONFIG_GH_TLMM_VM_MEM_ACCESS) += gh_tlmm_vm_mem_access.o
obj-$(CONFIG_QCOM_CACHE_ALLOCATION) += qcom_cache_allocation.o
CFLAGS_qcom_cache_allocation.o += -I$(src)
obj-$(CONFIG_QCOM_CPUSS_SLEEP_STATS) += qcom_cpuss_sleep_stats.o
obj-$(CONFIG_QCOM_CPUSS_SLEEP_STATS_V4) += qcom_cpuss_sleep_stats_v4.o
obj-$(CONFIG_QCOM_CPUSS_TELEMETRY) += cpuss_telemetry.o
obj-$(CONFIG_MSM_BOOT_STATS) += boot_stats.o
obj-$(CONFIG_QCOM_DCC_V2) += dcc_v2.o
obj-$(CONFIG_QTI_BATTERY_GLINK_DEBUG) += qti_battery_debug.o
obj-$(CONFIG_QCOM_SYSMON_SUBSYSTEM_STATS) += sysmon_subsystem_stats.o

# Experimental Myron ports from the SM8850 vendor kernel.
obj-$(CONFIG_MYRON_VENDOR_PORTS) += smp2p_sleepstate.o qcom_fdcvs.o
obj-$(CONFIG_MYRON_VENDOR_PORTS) += qcom_dynamic_ramoops.o altmode-glink.o

# Myron SM8850 vendor ports
obj-$(CONFIG_MYRON_VENDOR_PORTS) += core_hang_detect.o glink_probe.o hung_task_enh.o mem-hooks.o mem-offline.o microdump_collector.o msm_performance.o msm_show_epoch.o qsee_ipc_irq_bridge.o spmi-pmic-err-debug.o

# Myron SM8850 vendor ports
obj-$(CONFIG_MYRON_VENDOR_PORTS) += charger-ulog-glink.o cpucp_log.o dmesg_dumper.o

# Myron vendor and recovery modules
obj-$(CONFIG_MYRON_VENDOR_PORTS) += qcom_lpm_monitor.o qpace/ sps/
qcom_lpm_monitor-y := qcom_lpm_monitor_main.o qcom_lpm_monitor_service_v01.o
CFLAGS_qcom_lpm_monitor_main.o += -DCONFIG_QCOM_LPM_MONITOR_MODULE=1
obj-$(CONFIG_MYRON_VENDOR_PORTS) += qpnp-pbs.o
CFLAGS_qpnp-pbs.o += -DCONFIG_QPNP_PBS_MODULE=1
obj-$(CONFIG_MYRON_VENDOR_PORTS) += adsp_sleepmon.o

obj-$(CONFIG_MYRON_VENDOR_PORTS) += sys_pm_vx.o
