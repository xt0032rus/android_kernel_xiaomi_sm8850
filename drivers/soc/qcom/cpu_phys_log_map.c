// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>

#define NUM_CLUSTER_CPUS NR_CPUS

#ifndef topology_cluster_id
#define topology_cluster_id(cpu) topology_physical_package_id(cpu)
#endif

static int cpu_phys_log_map_client_inited = -EPROBE_DEFER;
static int physical_cpus[NR_CPUS];
static int logical_cpus[NR_CPUS];

/*
 * calling site needs to handle error condition
 * return >=0 for valid cpu, -1 for error
 */
int cpu_logical_to_phys(int cpu)
{
	if (cpu >= NUM_CLUSTER_CPUS || cpu < 0)
		return -EINVAL;

	if (likely(smp_load_acquire(&cpu_phys_log_map_client_inited) > 0 && physical_cpus[cpu] >= 0))
		return physical_cpus[cpu];

	pr_warn("cpu_phys_log_map invalid inited=%d map=%d\n", cpu_phys_log_map_client_inited,
			physical_cpus[cpu]);
	return -EINVAL;
}
EXPORT_SYMBOL_GPL(cpu_logical_to_phys);

/*
 * calling site needs to handle error condition
 * return >=0 for valid cpu, -1 for error
 */
int cpu_phys_to_logical(int cpu)
{
	if (cpu >= NUM_CLUSTER_CPUS || cpu < 0)
		return -EINVAL;

	if (likely(smp_load_acquire(&cpu_phys_log_map_client_inited) > 0 && logical_cpus[cpu] >= 0))
		return logical_cpus[cpu];

	pr_warn("cpu_phys_log_map invalid inited=%d map=%d\n", cpu_phys_log_map_client_inited,
			logical_cpus[cpu]);
	return -EINVAL;
}
EXPORT_SYMBOL_GPL(cpu_phys_to_logical);

static int qcom_cpu_logical_map(void)
{
	struct device_node *cpus, *map, *child;
	u32 offsets[NUM_CLUSTER_CPUS] = { 0 };
	u32 count = 0;
	int cluster, clusters = 0, cpu, physical, ret = 0;
	char name[20];

	cpus = of_find_node_by_path("/cpus");
	if (!cpus)
		return -ENODEV;
	map = of_get_child_by_name(cpus, "cpu-map");
	of_node_put(cpus);
	if (!map)
		return -ENODEV;

	for (cluster = 0; cluster < NUM_CLUSTER_CPUS; cluster++) {
		snprintf(name, sizeof(name), "cluster%d", cluster);
		child = of_get_child_by_name(map, name);
		if (!child)
			break;
		offsets[cluster] = count;
		clusters++;
		count += of_get_child_count(child);
		of_node_put(child);
		if (count > NUM_CLUSTER_CPUS) {
			ret = -EINVAL;
			goto out;
		}
	}
	for (cpu = 0; cpu < NUM_CLUSTER_CPUS; cpu++)
		physical_cpus[cpu] = logical_cpus[cpu] = -1;
	for_each_possible_cpu(cpu) {
		cluster = topology_cluster_id(cpu);
		if (cluster < 0 || cluster >= clusters ||
		    topology_core_id(cpu) < 0) {
			ret = -EINVAL;
			goto out;
		}
		physical = offsets[cluster] + topology_core_id(cpu);
		if (physical < 0 || physical >= count ||
		    logical_cpus[physical] != -1) {
			ret = -EINVAL;
			goto out;
		}
		physical_cpus[cpu] = physical;
		logical_cpus[physical] = cpu;
	}
	smp_store_release(&cpu_phys_log_map_client_inited, 1);
out:
	of_node_put(map);
	return ret;
}

module_init(qcom_cpu_logical_map);
MODULE_DESCRIPTION("Qualcomm Technologies, Inc. CPU Logical Map Module");
MODULE_LICENSE("GPL");
