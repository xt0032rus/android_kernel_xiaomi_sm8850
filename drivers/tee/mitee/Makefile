# SPDX-License-Identifier: GPL-2.0-only
ccflags-y += -I$(src)/mitee -I$(src)/mitee/tee -I$(src)/tui
obj-$(CONFIG_MITEE) += mitee_dlkm.o
mitee_dlkm-y := mitee/bench.o mitee/call.o mitee/core.o mitee/device.o \
	mitee/dynamic_mem.o mitee/mitee_memlog.o mitee/mitee_smc_notify.o \
	mitee/mitee_task.o mitee/msgq_abi.o mitee/rpc.o mitee/supp.o \
	mitee/tee/tee_core.o mitee/tee/tee_shm.o mitee/tee/tee_shm_pool.o \
	tui/mitee_tui.o tui/tui_shm.o
