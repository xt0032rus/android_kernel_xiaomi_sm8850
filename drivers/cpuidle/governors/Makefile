# SPDX-License-Identifier: GPL-2.0-only
#
# Makefile for cpuidle governors.
#

obj-$(CONFIG_CPU_IDLE_GOV_LADDER) += ladder.o
obj-$(CONFIG_CPU_IDLE_GOV_MENU) += menu.o
obj-$(CONFIG_CPU_IDLE_GOV_TEO) += teo.o
obj-$(CONFIG_CPU_IDLE_GOV_HALTPOLL) += haltpoll.o

# Myron vendor and recovery modules
obj-$(CONFIG_MYRON_VENDOR_PORTS) += qcom_lpm.o
qcom_lpm-y := qcom-cluster-lpm.o qcom-lpm-sysfs.o qcom-lpm.o
