/* SPDX-License-Identifier: GPL-2.0-only */
#include"a6xx.h"
#include<libfdt.h>

typedef struct hwcg_data{
	const fdt32_t*registers,*gmu;
	unsigned count;
	uint32_t clock;
}hwcg_data;

static int parse(const adreno_hwcg_data*data,hwcg_data*out){
	int length;
	if(!data||!data->start||!data->end||(uintptr_t)data->end<(uintptr_t)data->start)return ENOTSUP;
	size_t size=(uintptr_t)data->end-(uintptr_t)data->start;
	if(size<sizeof(struct fdt_header)||size>16384U||fdt_check_full(data->start,size)||
		fdt_node_check_compatible(data->start,0,"aux,adreno-hwcg"))return EINVAL;
	const fdt32_t*values=fdt_getprop(data->start,0,"gmu-cgc",&length);
	if(!values||length!=12)return EINVAL;
	out->gmu=values;
	values=fdt_getprop(data->start,0,"clock-control",&length);
	if(!values||length!=4||!(out->clock=fdt32_to_cpu(*values)))return EINVAL;
	values=fdt_getprop(data->start,0,"register-values",&length);
	if(!values||length<=0||(length&7)||length>256*8)return EINVAL;
	out->registers=values,out->count=length/8U;
	for(unsigned i=0;i<out->count;i++){
		uint32_t reg=fdt32_to_cpu(values[i*2U]);
		if(reg<0xb0U||reg>0x12fU)return ERANGE;
		for(unsigned j=0;j<i;j++)if(reg==fdt32_to_cpu(values[j*2U]))return EINVAL;
	}
	return 0;
}
int adreno_gen6_hwcg_validate(const adreno_hwcg_data*data){
	hwcg_data parsed;
	return parse(data,&parsed);
}
int adreno_gen6_hwcg(adreno_exec*exec,bool enable){
	hwcg_data data;
	uint32_t value;
	int error,restore;
	if(!exec||!exec->config)return EINVAL;
	if((error=parse(exec->config->info->hwcg_data,&data)))return error;
	for(unsigned i=0;i<3U;i++)
		if((error=adreno_write(exec,0x23b09U+i,enable?fdt32_to_cpu(data.gmu[i]):0U)))return error;
	if((error=adreno_read(exec,0xaeU,&value)))return error;
	if(value==(enable?data.clock:0U))return 0;
	if((error=adreno_read(exec,0x1a880U,&value))||
		(error=adreno_write(exec,0x1a880U,value&~1U)))return error;
	for(unsigned i=0;i<data.count;i++){
		error=adreno_write(exec,fdt32_to_cpu(data.registers[i*2U]),
			enable?fdt32_to_cpu(data.registers[i*2U+1U]):0U);
		if(error)break;
	}
	restore=adreno_read(exec,0x1a880U,&value);
	if(!restore)restore=adreno_write(exec,0x1a880U,value|1U);
	if(error||restore)return error?:restore;
	return adreno_write(exec,0xaeU,enable?data.clock:0U);
}
