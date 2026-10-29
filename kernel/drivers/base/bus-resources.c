/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include"bus-private.h"

typedef struct supplier_snapshot{device**devices;size_t count;}supplier_snapshot;

static device*find_supplier(of_node*node,void*data){
	supplier_snapshot*s=data;
	fdt tree=of_node_get_fdt(node);
	if(!tree)return NULL;
	for(int off=node->node;off>=0;off=fdt_parent_offset(tree,off))
		for(size_t i=0;i<s->count;i++)if(of_node_get_fdt(&s->devices[i]->of)==tree&&s->devices[i]->of.node==off)return s->devices[i];
	return NULL;
}

void device_for_each_supplier(device*dev,device_supplier_resolve resolve,void*resolve_data,device_supplier_fn fn,void*data){
	static const struct{const char*list,*cells;} refs[]={
		{"clocks","#clock-cells"},{"assigned-clocks","#clock-cells"},
		{"resets","#reset-cells"},{"power-domains","#power-domain-cells"},
		{"iommus","#iommu-cells"},{"interconnects","#interconnect-cells"},
		{"dmas","#dma-cells"},{"phys","#phy-cells"},
		{"pwms","#pwm-cells"},{"io-channels","#io-channel-cells"},
		{"interrupts-extended","#interrupt-cells"},
	};
	if(!of_node_get_fdt(&dev->of))return;
	for(unsigned i=0;i<ARRAY_SIZE(refs);i++)for(int n=0;;n++){
		of_phandle_args args;
		if(of_parse_phandle_with_args(&dev->of,refs[i].list,refs[i].cells,n,&args))break;
		bool duplicate=false;
		for(int old=0;old<n;old++){
			of_phandle_args prev;
			if(of_parse_phandle_with_args(&dev->of,refs[i].list,refs[i].cells,old,&prev))break;
			if(prev.node.node==args.node.node&&of_node_get_fdt(&prev.node)==of_node_get_fdt(&args.node)){
				duplicate=true;
				break;
			}
		}
		if(duplicate)continue;
		device*supplier=resolve(&args.node,resolve_data);
		if(supplier!=dev)fn(dev,supplier,&args.node,refs[i].list,data);
	}
	fdt tree=of_node_get_fdt(&dev->of);
	int off;
	fdt_for_each_property_offset(off,tree,dev->of.node){
		int len;
		const char*name;
		const void*value=fdt_getprop_by_offset(tree,off,&name,&len);
		if(!value||!name)continue;
		size_t n=strlen(name);
		bool supply=n>7&&!strcmp(name+n-7,"-supply");
		bool gpio=!strcmp(name,"gpios")||(n>6&&!strcmp(name+n-6,"-gpios"));
		bool pin=!strncmp(name,"pinctrl-",8)&&name[8]>='0'&&name[8]<='9';
		bool single=supply||!strcmp(name,"msi-parent")||!strcmp(name,"qcom,gmu");
		if(gpio){
			for(int index=0;;index++){
				of_phandle_args args;
				if(of_parse_phandle_with_args(&dev->of,name,"#gpio-cells",index,&args))break;
				device*supplier=resolve(&args.node,resolve_data);
				if(supplier!=dev)fn(dev,supplier,&args.node,name,data);
			}
		}else if(single||pin){
			for(int index=0;index<(single?1:len/4);index++){
				of_phandle_args args;
				if(of_parse_phandle_with_fixed_args(&dev->of,name,0,index,&args))break;
				device*supplier=resolve(&args.node,resolve_data);
				if(supplier!=dev)fn(dev,supplier,&args.node,name,data);
			}
		}
	}
	of_node parent;
	int len;
	const fdt32_t*irqs=fdt_getprop(tree,dev->of.node,"interrupts",&len);
	uint32_t cells;
	if(!of_read_bool(&dev->of,"interrupts-extended")&&irqs&&len>0&&
	   !of_irq_get_parent(&dev->of,&parent)&&!of_read_u32(&parent,"#interrupt-cells",&cells)&&
	   cells&&cells<=IRQ_FWSPEC_CELLS&&(unsigned)len>=cells*4){
		device*supplier=resolve(&parent,resolve_data);
		if(supplier!=dev)fn(dev,supplier,&parent,"interrupt-parent",data);
	}
}

void device_bus_suppliers(device*dev,device**devices,size_t count,device_supplier_fn fn,void*data){
	supplier_snapshot snapshot={devices,count};
	device_for_each_supplier(dev,find_supplier,&snapshot,fn,data);
}

static device*match_supplier(of_node*node,void*data){
	device*target=data;
	fdt tree=of_node_get_fdt(node);
	if(!tree||tree!=of_node_get_fdt(&target->of))return NULL;
	/* A reference may name a child of the supplier device's node. */
	for(int off=node->node;off>=0;off=fdt_parent_offset(tree,off))
		if(target->of.node==off)return target;
	return NULL;
}

static void found_supplier(device*consumer,device*supplier,of_node*node,const char*property,void*data){
	(void)consumer;(void)node;(void)property;
	if(supplier)*(bool*)data=true;
}

static bool single_supplier_ref(const char*name){
	size_t n=strlen(name);
	return (n>7&&!strcmp(name+n-7,"-supply"))||!strcmp(name,"msi-parent")||!strcmp(name,"qcom,gmu")?
		1:!strncmp(name,"pinctrl-",8)&&name[8]>='0'&&name[8]<='9'?2:0;
}

bool device_bus_has_supplier(device*consumer,device*supplier){
	fdt tree;
	int len;
	const fdt32_t*phandle;
	if(!consumer||!supplier||of_node_get_fdt(&consumer->of)!=of_node_get_fdt(&supplier->of))return false;
	tree=of_node_get_fdt(&supplier->of);
	if(!tree)return false;
	phandle=fdt_getprop(tree,supplier->of.node,"phandle",&len);
	if(!phandle||len!=4)phandle=fdt_getprop(tree,supplier->of.node,"linux,phandle",&len);
	if(phandle&&len==4){
		uint32_t target=fdt32_to_cpu(*phandle);
		int off;
		fdt_for_each_property_offset(off,tree,consumer->of.node){
			const char*name;
			const fdt32_t*value=fdt_getprop_by_offset(tree,off,&name,&len);
			if(!value||!name)continue;
			int kind=single_supplier_ref(name);
			if(!kind)continue;
			if(kind==1&&len>=4&&fdt32_to_cpu(value[0])==target)return true;
			if(kind==2)for(int i=0;i<len/4;i++)if(fdt32_to_cpu(value[i])==target)return true;
		}
	}
	bool found=false;
	if(consumer&&supplier)device_for_each_supplier(consumer,match_supplier,supplier,found_supplier,&found);
	return found;
}

typedef struct dt_sync_node{int offset;size_t first;bool enabled,bound,seen;}dt_sync_node;
typedef struct dt_sync_edge{size_t consumer,next;}dt_sync_edge;
struct device_dt_sync{
	fdt tree;
	dt_sync_node*nodes;
	dt_sync_edge*edges;
	size_t*queue;
	size_t count,edge_count,edge_capacity;
	bool failed;
};

static size_t dt_sync_index(device_dt_sync*state,int offset){
	size_t low=0,high=state->count;
	while(low<high){
		size_t mid=low+(high-low)/2;
		if(state->nodes[mid].offset<offset)low=mid+1;
		else high=mid;
	}
	return low<state->count&&state->nodes[low].offset==offset?low:SIZE_MAX;
}

static device*dt_sync_resolve(of_node*node,void*data){
	(void)node;(void)data;
	return NULL;
}

static void dt_sync_reference(device*consumer,device*supplier,of_node*node,const char*property,void*data){
	device_dt_sync*state=data;
	(void)supplier;(void)property;
	size_t index=dt_sync_index(state,consumer->of.node);
	if(index==SIZE_MAX){state->failed=true;return;}
	for(int off=node->node;off>=0&&!state->failed;off=fdt_parent_offset(state->tree,off)){
		size_t target=dt_sync_index(state,off);
		if(target==SIZE_MAX){state->failed=true;return;}
		if(state->edge_count==state->edge_capacity){
			size_t capacity=state->edge_capacity?state->edge_capacity*2:64;
			if(capacity<state->edge_capacity||capacity>SIZE_MAX/sizeof(*state->edges)){
				state->failed=true;
				return;
			}
			dt_sync_edge*edges=realloc(state->edges,capacity*sizeof(*edges));
			if(!edges){state->failed=true;return;}
			state->edges=edges,state->edge_capacity=capacity;
		}
		state->edges[state->edge_count]=(dt_sync_edge){index,state->nodes[target].first};
		state->nodes[target].first=state->edge_count++;
	}
}

void device_dt_sync_put(device_dt_sync*state){
	if(!state)return;
	free(state->queue);
	free(state->edges);
	free(state->nodes);
	free(state);
}

device_dt_sync*device_dt_sync_snapshot(of_node*node){
	fdt tree=of_node_get_fdt(node);
	device_dt_sync*state;
	device**snapshot;
	device consumer={0};
	size_t count,capacity=0;
	int off=-1;
	if(!tree)return NULL;
	while((off=fdt_next_node(tree,off,NULL))>=0)capacity++;
	if(!capacity||capacity>SIZE_MAX/sizeof(dt_sync_node)||capacity>SIZE_MAX/sizeof(size_t))return NULL;
	state=zalloc(sizeof(*state));
	if(!state)return NULL;
	state->tree=tree;
	state->nodes=zalloc(capacity*sizeof(*state->nodes));
	state->queue=malloc(capacity*sizeof(*state->queue));
	if(!state->nodes||!state->queue)goto fail;
	snapshot=device_bus_snapshot(&count);
	if(!snapshot)goto fail;
	off=-1;
	while((off=fdt_next_node(tree,off,NULL))>=0){
		dt_sync_node*n=&state->nodes[state->count++];
		n->offset=off,n->enabled=true,n->first=SIZE_MAX;
		for(int parent=off;parent>=0;parent=fdt_parent_offset(tree,parent))
			if(!fdt_is_enabled(tree,parent)){n->enabled=false;break;}
		if(!n->enabled)continue;
		for(size_t i=0;i<count;i++){
			device*dev=snapshot[i];
			if(of_node_get_fdt(&dev->of)!=tree||dev->of.node!=off)continue;
			n->bound=dev->status==DEVICE_STARTED&&!dev->probe_running&&!dev->remove_running&&!dev->bus_unbound;
			break;
		}
	}
	device_bus_snapshot_put(snapshot,count);
	for(size_t i=0;i<state->count&&!state->failed;i++){
		if(!state->nodes[i].enabled)continue;
		consumer.of=(of_node){.fdt=&state->tree,.node=state->nodes[i].offset};
		device_for_each_supplier(&consumer,dt_sync_resolve,NULL,dt_sync_reference,state);
	}
	if(state->failed)goto fail;
	return state;
fail:
	device_dt_sync_put(state);
	return NULL;
}

bool device_dt_consumers_bound(device_dt_sync*state,of_node*node){
	if(!state||of_node_get_fdt(node)!=state->tree)return false;
	size_t index=dt_sync_index(state,node->node),used=1;
	if(index==SIZE_MAX)return false;
	for(size_t i=0;i<state->count;i++)state->nodes[i].seen=false;
	state->queue[0]=index;
	state->nodes[index].seen=true;
	for(size_t at=0;at<used;at++){
		index=state->queue[at];
		if(!state->nodes[index].bound)return false;
		for(size_t i=state->nodes[index].first;i!=SIZE_MAX;i=state->edges[i].next){
			size_t consumer=state->edges[i].consumer;
			if(state->nodes[consumer].seen)continue;
			state->nodes[consumer].seen=true;
			state->queue[used++]=consumer;
		}
	}
	return true;
}

static void write_irq(ipcbus_writer*w,of_node*parent,const fdt32_t*cells,unsigned count){
	char path[512];
	fdt tree=of_node_get_fdt(parent);
	if(!tree||fdt_get_path(tree,parent->node,path,sizeof(path)))path[0]=0;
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
	if((declared||!dev->features.physical_resources)&&of_node_get_fdt(&dev->of))r=of_translate_address(&dev->of,&base);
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
	fdt tree=of_node_get_fdt(&dev->of);
	if(tree){
		int len;
		const fdt32_t*extended=fdt_getprop(tree,dev->of.node,"interrupts-extended",&len);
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
			const fdt32_t*cells=fdt_getprop(tree,dev->of.node,"interrupts",&len);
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
