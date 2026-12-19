# SPDX-License-Identifier: GPL-2.0
ccflags-y += -I$(src) -DCONFIG_SPS_MODULE=1
obj-$(CONFIG_MYRON_VENDOR_PORTS) += sps_drv.o
sps_drv-y := bam.o sps.o sps_bam.o sps_dma.o sps_map.o sps_mem.o sps_rm.o
ccflags-y += -DCONFIG_SPS_SUPPORT_NDP_BAM=1
