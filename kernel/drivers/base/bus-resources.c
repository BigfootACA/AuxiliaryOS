/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of-tree.h>
#include"bus-private.h"

typedef struct supplier_snapshot{device**devices;size_t count;}supplier_snapshot;

enum supplier_reference_kind{SUPPLIER_REF_NONE,SUPPLIER_REF_FIXED_ONE,SUPPLIER_REF_FIXED_LIST};

static enum supplier_reference_kind supplier_reference_kind(const char*name){
	size_t n=strlen(name);
	if((n>7&&!strcmp(name+n-7,"-supply"))||!strcmp(name,"msi-parent"))
		return SUPPLIER_REF_FIXED_ONE;
	if(!strncmp(name,"pinctrl-",8)&&name[8]>='0'&&name[8]<='9')
		return SUPPLIER_REF_FIXED_LIST;
	if(!strcmp(name,"extcon"))return SUPPLIER_REF_FIXED_LIST;
	/* A cell of an NVMEM provider, or a reserved region a driver owns. */
	if(!strcmp(name,"nvmem-cells")||!strcmp(name,"memory-region"))return SUPPLIER_REF_FIXED_LIST;
	if(!strcmp(name,"qcom,gmu"))return SUPPLIER_REF_FIXED_ONE;
	return SUPPLIER_REF_NONE;
}

static device*find_supplier(of_node*node,void*data){
	supplier_snapshot*s=data;
	if(!of_node_is_valid(node))return NULL;
	of_node current=*node;
	do{
		for(size_t i=0;i<s->count;i++)if(of_node_equal(&s->devices[i]->of,&current))return s->devices[i];
	}while(!of_get_parent(&current,&current));
	return NULL;
}

static int reference_budget(size_t*budget,size_t index,int length){
	if(!budget)return 0;
	if(length<0||length%4)return EINVAL;
	if(length>1024||index>=*budget)return E2BIG;
	*budget-=index+1;
	return 0;
}

static int for_each_reference(of_node*node,device_reference_fn fn,void*data,bool unique,size_t*budget){
	static const struct{const char*list,*cells;} refs[]={
		{"clocks","#clock-cells"},{"assigned-clocks","#clock-cells"},
		{"resets","#reset-cells"},{"power-domains","#power-domain-cells"},
		{"iommus","#iommu-cells"},{"interconnects","#interconnect-cells"},
		{"dmas","#dma-cells"},{"phys","#phy-cells"},
		{"pwms","#pwm-cells"},{"io-channels","#io-channel-cells"},
		{"interrupts-extended","#interrupt-cells"},
		{"mboxes","#mbox-cells"},{"qcom,smem-states","#qcom,smem-state-cells"},
	};
	if(!of_node_is_valid(node))return ENODEV;
	for(unsigned i=0;i<ARRAY_SIZE(refs);i++){
		int length=0;
		if(budget&&!of_get_property(node,refs[i].list,&length))continue;
		for(int n=0;;n++){
			of_phandle_args args;
			int r=reference_budget(budget,n,length);
			if(r)return r;
			r=of_parse_phandle_with_args(node,refs[i].list,refs[i].cells,n,&args);
			if(r){if(budget&&r!=ENOENT)return r;break;}
			bool duplicate=false;
			if(unique)for(int old=0;old<n;old++){
				of_phandle_args previous;
				if(of_parse_phandle_with_args(node,refs[i].list,refs[i].cells,old,&previous))break;
				if(of_node_equal(&previous.node,&args.node)){
					duplicate=true;
					break;
				}
			}
			if(!duplicate)fn(&args,refs[i].list,data);
		}
	}
	of_prop_iter iter={0};
	while(!of_next_property(node,&iter)){
		int len=iter.length;
		const char*name=iter.name;
		const void*value=iter.value;
		if(!value||!name)continue;
		size_t n=strlen(name);
		bool gpio=!strcmp(name,"gpios")||(n>6&&!strcmp(name+n-6,"-gpios"));
		enum supplier_reference_kind kind=supplier_reference_kind(name);
		bool single=kind==SUPPLIER_REF_FIXED_ONE;
		bool pin=kind==SUPPLIER_REF_FIXED_LIST;
		if(gpio){
			for(int index=0;;index++){
				of_phandle_args args;
				int r=reference_budget(budget,index,len);
				if(r)return r;
				r=of_parse_phandle_with_args(node,name,"#gpio-cells",index,&args);
				if(r){if(budget&&r!=ENOENT)return r;break;}
				fn(&args,name,data);
			}
		}else if(single||pin){
			for(int index=0;index<(single?1:len/4);index++){
				of_phandle_args args;
				int r=reference_budget(budget,index,len);
				if(r)return r;
				r=of_parse_phandle_with_fixed_args(node,name,0,index,&args);
				if(r){if(budget&&r!=ENOENT)return r;break;}
				fn(&args,name,data);
			}
		}
	}
	of_node parent;
	int len;
	const fdt32_t*irqs=of_get_property(node,"interrupts",&len);
	uint32_t cells;
	if(!of_read_bool(node,"interrupts-extended")&&irqs&&len>0&&
	   !of_irq_get_parent(node,&parent)&&!of_read_u32(&parent,"#interrupt-cells",&cells)&&
	   cells&&cells<=IRQ_FWSPEC_CELLS&&(unsigned)len>=cells*4){
		of_phandle_args args={.node=parent};
		fn(&args,"interrupt-parent",data);
	}
	return 0;
}


void device_for_each_reference(of_node*node,device_reference_fn fn,void*data){
	(void)for_each_reference(node,fn,data,false,NULL);
}

int device_for_each_reference_bounded(of_node*node,device_reference_fn fn,void*data,size_t*budget){
	return for_each_reference(node,fn,data,false,budget);
}

typedef struct supplier_walk{
	device*dev;
	device_supplier_resolve resolve;
	void*resolve_data;
	device_supplier_fn fn;
	void*data;
}supplier_walk;

static void supplier_reference(const of_phandle_args*args,const char*property,void*data){
	supplier_walk*walk=data;
	of_node node=args->node;
	device*supplier=walk->resolve(&node,walk->resolve_data);
	if(supplier!=walk->dev)walk->fn(walk->dev,supplier,&node,property,walk->data);
}

void device_for_each_supplier(device*dev,device_supplier_resolve resolve,void*resolve_data,device_supplier_fn fn,void*data){
	supplier_walk walk={dev,resolve,resolve_data,fn,data};
	(void)for_each_reference(&dev->of,supplier_reference,&walk,true,NULL);
}

void device_bus_suppliers(device*dev,device**devices,size_t count,device_supplier_fn fn,void*data){
	supplier_snapshot snapshot={devices,count};
	device_for_each_supplier(dev,find_supplier,&snapshot,fn,data);
}

static device*match_supplier(of_node*node,void*data){
	device*target=data;
	if(!of_node_same_tree(node,&target->of))return NULL;
	/* A reference may name a child of the supplier device's node. */
	of_node current=*node;
	do{
		if(of_node_equal(&target->of,&current))return target;
	}while(!of_get_parent(&current,&current));
	return NULL;
}

static void found_supplier(device*consumer,device*supplier,of_node*node,const char*property,void*data){
	(void)consumer;(void)node;(void)property;
	if(supplier)*(bool*)data=true;
}

bool device_bus_has_supplier(device*consumer,device*supplier){
	int len;
	const fdt32_t*phandle;
	if(!consumer||!supplier||!of_node_same_tree(&consumer->of,&supplier->of))return false;
	phandle=of_get_property(&supplier->of,"phandle",&len);
	if(!phandle||len!=4)phandle=of_get_property(&supplier->of,"linux,phandle",&len);
	if(phandle&&len==4){
		uint32_t target=fdt32_to_cpu(*phandle);
		of_prop_iter iter={0};
		while(!of_next_property(&consumer->of,&iter)){
			const char*name=iter.name;
			const fdt32_t*value=iter.value;
			len=iter.length;
			if(!value||!name)continue;
			enum supplier_reference_kind kind=supplier_reference_kind(name);
			if(!kind)continue;
			if(kind==SUPPLIER_REF_FIXED_ONE&&len>=4&&fdt32_to_cpu(value[0])==target)return true;
			if(kind==SUPPLIER_REF_FIXED_LIST)
				for(int i=0;i<len/4;i++)if(fdt32_to_cpu(value[i])==target)return true;
		}
	}
	bool found=false;
	if(consumer&&supplier)device_for_each_supplier(consumer,match_supplier,supplier,found_supplier,&found);
	return found;
}

static void write_irq(ipcbus_writer*w,of_node*parent,const fdt32_t*cells,unsigned count){
	char path[512];
	if(of_node_full_name(parent,path,sizeof(path)))path[0]=0;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"Controller");ipcbus_write_string(w,path);
	ipcbus_write_key(w,"Cells");ipcbus_write_array_begin(w);
	for(unsigned i=0;i<count;i++)ipcbus_write_int(w,fdt32_to_cpu(cells[i]));
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
}

static void write_mmio(ipcbus_writer*w,device*dev,uint64_t address,uint64_t size,bool declared){
	uint64_t base=address;
	int r=0;
	if((declared||!dev->features.physical_resources)&&of_node_is_valid(&dev->of))r=of_translate_address(&dev->of,&base);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"Base");
	if(r)ipcbus_write_null(w);else ipcbus_write_int(w,base);
	ipcbus_write_key(w,"BusAddress");ipcbus_write_int(w,address);
	ipcbus_write_key(w,"Size");ipcbus_write_int(w,size);
	ipcbus_write_key(w,"Source");ipcbus_write_string(w,declared?"firmware":"device");
	ipcbus_write_key(w,"TranslationError");ipcbus_write_int(w,r);
	ipcbus_write_map_end(w);
}

int device_bus_resources(ipcbus_writer*w,device*dev){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"MMIO");ipcbus_write_array_begin(w);
	spinlock_lock(&dev->lock);
	if(dev->probe_running||dev->remove_running||dev->status==DEVICE_PROBING||dev->status==DEVICE_REMOVING){
		spinlock_unlock(&dev->lock);
		return EBUSY;
	}
	for(device_mem*m=dev->res;m;m=m->next)write_mmio(w,dev,m->real,m->length,false);
	if(!dev->res){
		uint64_t address,size;
		for(int i=0;of_get_reg(&dev->of,i,&address,&size);i++)
			write_mmio(w,dev,address,size,true);
	}
	spinlock_unlock(&dev->lock);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"IRQs");ipcbus_write_array_begin(w);
	/* of_irq_get() creates mappings; inspection only decodes firmware cells. */
	if(of_node_is_valid(&dev->of)){
		int len;
		const fdt32_t*extended=of_get_property(&dev->of,"interrupts-extended",&len);
		if(extended){
			for(int i=0;i<256;i++){
				of_phandle_args args;
				fdt32_t cells[OF_MAX_PHANDLE_ARGS];
				if(of_parse_phandle_with_args(&dev->of,"interrupts-extended","#interrupt-cells",i,&args))break;
				for(int j=0;j<args.args_count;j++)cells[j]=cpu_to_fdt32(args.args[j]);
				write_irq(w,&args.node,cells,args.args_count);
			}
		}else{
			of_node parent;
			uint32_t count;
			const fdt32_t*cells=of_get_property(&dev->of,"interrupts",&len);
			if(cells&&!of_irq_get_parent(&dev->of,&parent)&&!of_read_u32(&parent,"#interrupt-cells",&count)&&count&&count<=IRQ_FWSPEC_CELLS)
				for(unsigned i=0;i+count<=(unsigned)len/4;i+=count)write_irq(w,&parent,cells+i,count);
		}
	}
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"DMA");ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"Owner");ipcbus_write_string(w,dev->id);
	ipcbus_write_key(w,"Mask");ipcbus_write_int(w,dev->dma_mask);
	ipcbus_write_key(w,"CoherentMask");ipcbus_write_int(w,dev->coherent_dma_mask);
	ipcbus_write_key(w,"RequesterID");
	if(dev->dma_requester_valid)ipcbus_write_int(w,dev->dma_requester_id);
	else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
	ipcbus_write_map_end(w);
	return w->error;
}
