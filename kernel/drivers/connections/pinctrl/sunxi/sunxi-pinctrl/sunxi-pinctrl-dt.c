/* SPDX-License-Identifier: GPL-2.0-only */
/* Pin tables loaded from an internal pinctrl data blob. */
#include"sunxi-pinctrl.h"
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/time/timer.h>

static int dt_u32(const void*blob,int node,const char*name,uint32_t*value){
	int len;
	const fdt32_t*prop=fdt_getprop(blob,node,name,&len);
	if(!prop||len!=sizeof(*prop))return -1;
	*value=fdt32_to_cpu(*prop);
	return 0;
}

static int dt_pins(const void*blob,int node,sunxi_soc_data*soc,
	sunxi_pinctrl_dt_storage*store
){
	uint32_t pin,mux;
	const char*function;
	int child,len;
	size_t count=0;
	for(
		child=fdt_first_subnode(blob,node);child>=0;
		child=fdt_next_subnode(blob,child)
	){
		if(count>=SUNXI_DT_MAX_PINS)return -1;
		if(dt_u32(blob,child,"pin",&pin)||dt_u32(blob,child,"mux",&mux))return -1;
		function=fdt_getprop(blob,child,"function",&len);
		if(!function||len<2||function[len-1]!='\0')return -1;
		store->mux[count]=(sunxi_mux_entry){
			.pin=(uint16_t)pin,.mux=(uint8_t)mux,.function=function,
		};
		count++;
	}
	soc->mux=store->mux;
	soc->mux_count=count;
	return count?0:-1;
}

static int dt_irqs(const void*blob,int node,sunxi_soc_data*soc,
	sunxi_pinctrl_dt_storage*store
){
	uint32_t pin,bank,line,mux;
	int child;
	size_t count=0;
	for(
		child=fdt_first_subnode(blob,node);child>=0;
		child=fdt_next_subnode(blob,child)
	){
		if(count>=SUNXI_DT_MAX_IRQS)return -1;
		if(
			dt_u32(blob,child,"pin",&pin)||dt_u32(blob,child,"bank",&bank)||
			dt_u32(blob,child,"line",&line)||dt_u32(blob,child,"mux",&mux)
		)return -1;
		store->irq[count]=(sunxi_irq_entry){
			.pin=(uint16_t)pin,.bank=(uint8_t)bank,
			.line=(uint8_t)line,.mux=(uint8_t)mux,
		};
		count++;
	}
	soc->irq=store->irq;
	soc->irq_count=count;
	return 0;
}

static int sunxi_dt_parse(const void*blob,size_t size,sunxi_soc_data*soc,
	sunxi_pinctrl_dt_storage*store
){
	int root,pins,irqs,len,count;
	const fdt32_t*prop;
	uint32_t value;
	if(!blob||!soc||!store||fdt_check_header(blob))return -1;
	if((size_t)fdt_totalsize(blob)>size)return -1;
	root=of_path_offset(blob,"/");
	if(root<0||fdt_node_check_compatible(blob,root,"aux,pinctrl-data"))return -1;
	prop=fdt_getprop(blob,root,"valid",&len);
	if(!prop||len<4||len>(int)sizeof(store->valid)||len%4)return -1;
	count=len/4;
	for(int i=0;i<count;i++)store->valid[i]=fdt32_to_cpu(prop[i]);
	soc->valid=store->valid;
	soc->banks=(unsigned)count;
	prop=fdt_getprop(blob,root,"irq-bank-map",&len);
	if(prop){
		if(len<=0||len%4||(size_t)(len/4)>sizeof(store->irq_map))return -1;
		for(int i=0;i<len/4;i++){
			value=fdt32_to_cpu(prop[i]);
			if(value>UINT8_MAX)return -1;
			store->irq_map[i]=(uint8_t)value;
		}
		soc->irq_bank_map=store->irq_map;
		soc->irq_banks=(unsigned)(len/4);
	}
	count=fdt_stringlist_count(blob,root,"functions");
	if(count<0||count>(int)SUNXI_DT_MAX_FUNCTIONS)return -1;
	for(int i=0;i<count;i++){
		store->functions[i]=fdt_stringlist_get(blob,root,"functions",i,&len);
		if(!store->functions[i])return -1;
	}
	soc->functions=store->functions;
	soc->function_count=(unsigned)count;
	if(!dt_u32(blob,root,"base-bank",&value))soc->base_bank=value;
	if(!dt_u32(blob,root,"io-bias",&value))soc->io_bias=(sunxi_io_bias)value;
	if(!dt_u32(blob,root,"irq-read-needs-mux",&value))soc->irq_read_needs_mux=value;
	if((pins=of_path_offset(blob,"/pins"))<0)return -1;
	if(dt_pins(blob,pins,soc,store))return -1;
	if((irqs=of_path_offset(blob,"/irqs"))>=0&&dt_irqs(blob,irqs,soc,store))return -1;
	return 0;
}

/* Check the parsed fields against each other; no SoC knows its own numbers. */
static bool sunxi_dt_validate(const sunxi_soc_data*soc){
	size_t pins;
	if(!soc||!soc->valid||!soc->banks||!soc->mux||!soc->mux_count)return false;
	if(!soc->functions||!soc->function_count)return false;
	if(!soc->irq&&soc->irq_count)return false;
	pins=(size_t)soc->banks*32U;
	for(size_t i=0;i<soc->mux_count;i++){
		const sunxi_mux_entry*entry=&soc->mux[i];
		bool listed=false;
		if(entry->pin>=pins||entry->mux>7U||!entry->function||!entry->function[0])
			return false;
		for(unsigned f=0;f<soc->function_count&&!listed;f++)
			listed=!strcmp(entry->function,soc->functions[f]);
		if(!listed)return false;
	}
	for(size_t i=0;i<soc->irq_count;i++){
		const sunxi_irq_entry*entry=&soc->irq[i];
		if(entry->pin>=pins||entry->mux>7U)return false;
		if(soc->irq_banks&&entry->bank>=soc->irq_banks)return false;
	}
	for(unsigned f=0;f<soc->function_count;f++)
		if(!soc->functions[f]||!soc->functions[f][0])return false;
	return true;
}

int sunxi_pinctrl_dt_load(const void*blob,size_t size,sunxi_soc_data*soc,
	sunxi_pinctrl_dt_storage*store,const char*name
){
	uint64_t start=timer_read_tick(),freq=timer_read_freq();
	uint64_t ticks;
	if(sunxi_dt_parse(blob,size,soc,store)){
		log_warn("%s: internal blob rejected",name);
		return EINVAL;
	}
	if(!sunxi_dt_validate(soc)){
		log_warn("%s: parsed table validation failed",name);
		return EINVAL;
	}
	ticks=timer_read_tick()-start;
	log_info(
		"%s: %zu pins, %zu irqs, %u functions, %zu bytes, %llu ticks, %llu us",
		name,soc->mux_count,soc->irq_count,soc->function_count,size,ticks,
		freq?ticks*1000000U/freq:0
	);
	return 0;
}
