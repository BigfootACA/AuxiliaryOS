/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Downstream "qcom,*-supply-entries": the consumer node, not the regulator
 * node, carries the voltage a rail must be set to.
 */
#ifndef KERNEL_POWER_QCOM_SUPPLY_ENTRIES_H
#define KERNEL_POWER_QCOM_SUPPLY_ENTRIES_H
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/power/regulator.h>

/* Vote the voltage the <entries>/<entry> child of the consumer names for supply name. */
static inline int qcom_supply_entry_set_voltage(device*dev,const char*entries,const char*name,regulator*reg){
	fdt tree=of_node_get_fdt(&dev->of);
	int parent,node,length,r;
	if(!tree||!reg)return 0;
	if((parent=fdt_subnode_offset(tree,dev->of.node,entries))<0)return 0;
	fdt_for_each_subnode(node,tree,parent){
		const char*supply=fdt_getprop(tree,node,"qcom,supply-name",&length);
		const fdt32_t*min,*max;
		uint32_t min_uv,max_uv;
		if(!supply||length<=0||strnlen(supply,(size_t)length)>=(size_t)length)continue;
		if(strcmp(supply,name))continue;
		min=fdt_getprop(tree,node,"qcom,supply-min-voltage",&length);
		if(!min||length!=(int)sizeof(*min))return 0;
		max=fdt_getprop(tree,node,"qcom,supply-max-voltage",&length);
		if(!max||length!=(int)sizeof(*max))max=min;
		min_uv=fdt32_to_cpu(*min);
		max_uv=fdt32_to_cpu(*max);
		/* As the DSI panel supplies: a fixed rail has no voltage to choose. */
		if(!min_uv||!regulator_count_voltages(reg))return 0;
		if(min_uv>max_uv||max_uv>INT_MAX)return ERANGE;
		r=regulator_set_voltage(reg,(int)min_uv,(int)max_uv);
		dev_dbg(dev,"supply %s: %u..%u uV from %s: %d",name,min_uv,max_uv,entries,r);
		return r;
	}
	return 0;
}
#endif
