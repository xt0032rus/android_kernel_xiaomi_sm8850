# SPDX-License-Identifier: GPL-2.0-only
obj-$(CONFIG_QCOM_TSENS)	+= qcom_tsens.o

qcom_tsens-y			+= tsens.o tsens-v2.o tsens-v1.o tsens-v0_1.o \
				   tsens-8960.o
obj-$(CONFIG_QCOM_SPMI_ADC_TM5)	+= qcom-spmi-adc-tm5.o
obj-$(CONFIG_QCOM_SPMI_TEMP_ALARM)	+= qcom-spmi-temp-alarm.o
obj-$(CONFIG_QCOM_LMH)		+= lmh.o

obj-$(CONFIG_QTI_BCL_PMIC5) += bcl_pmic5.o
bcl_pmic5-y := qti_bcl_pmic5.o qti_bcl_stats.o
obj-$(CONFIG_QCOM_DYNAMIC_HW_THERMAL_TRIP) += qti_dynamic_hw_trip.o
obj-$(CONFIG_QCOM_BCL_SOC_MYRON) += bcl_soc.o
obj-$(CONFIG_QCOM_CPU_HOTPLUG_MYRON) += cpu_hotplug.o

obj-$(CONFIG_QCOM_THERMAL_PAUSE_MYRON) += thermal_pause.o
obj-$(CONFIG_QTI_CPUFREQ_CDEV) += qti_cpufreq_cdev.o
obj-$(CONFIG_QTI_DEVFREQ_CDEV) += qti_devfreq_cdev.o
obj-$(CONFIG_QTI_USERSPACE_CDEV) += qti_userspace_cdev.o

# Myron SM8850 vendor ports
obj-$(CONFIG_MYRON_VENDOR_PORTS) += ddr_cdev.o

# Myron SM8850 vendor ports
obj-$(CONFIG_MYRON_VENDOR_PORTS) += thermal_config.o

obj-$(CONFIG_MYRON_VENDOR_PORTS) += qti_qmi_cdev.o qti_qmi_sensor_v2.o
qti_qmi_cdev-y := qmi_cooling.o thermal_mitigation_device_service_v01.o
qti_qmi_sensor_v2-y := qmi_sensors_v2.o thermal_sensor_service_v02.o

# Myron vendor and recovery modules
obj-$(CONFIG_MYRON_VENDOR_PORTS) += lmh_stats.o

obj-$(CONFIG_MYRON_VENDOR_PORTS) += qti_thermal_vendor_hooks.o
