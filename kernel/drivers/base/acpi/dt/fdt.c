/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-dt.h"
#include<kernel/core/of.h>
#include<stdlib.h>

#define DT_GIC_SPI 0
#define DT_GIC_PPI 1
#define DT_GIC_ESPI 2
#define DT_GIC_EPPI 3
#define GIC_SPI_BASE 32
#define GIC_PPI_BASE 16
#define GIC_ESPI_BASE 4096
#define GIC_EPPI_BASE 1056
#define GIC_INTERRUPT_CELLS 3
#define PDC_INTERRUPT_CELLS 2

#define DT_INDEX_MAX_DEPTH 32
#define DT_INDEX_MAX_PHANDLE 4096

/*
 * Parent, phandle and compatible lookups walk the tree; resolving a device's
 * interrupts does so once per entry. One description builds an index first.
 */
static struct{
	const void*fdt;
	size_t count;
	int phandle[DT_INDEX_MAX_PHANDLE];
	int*node;
	int*parent;
	const char**compatible;
	int*compatible_length;
	/* Lists extended with the upstream compatibles a vendor tree implies, freed with the index. */
	char**extended;
}index_cache;

#define DT_INDEX_MAX_ALIASES 4

void acpi_dt_index_release(void){
	if(index_cache.extended)for(size_t slot=0;slot<index_cache.count;slot++)free(index_cache.extended[slot]);
	free(index_cache.node);
	free(index_cache.parent);
	free(index_cache.compatible);
	free(index_cache.compatible_length);
	free(index_cache.extended);
	memset(&index_cache,0,sizeof(index_cache));
}

/* The node's own list followed by the upstream compatibles it stands for. */
static void index_extend(const void*fdt,int node,size_t slot){
	const char*upstream[DT_INDEX_MAX_ALIASES];
	const char*list=index_cache.compatible[slot];
	int length=index_cache.compatible_length[slot];
	size_t count=acpi_dt_downstream_aliases(fdt,node,list,length,upstream,ARRAY_SIZE(upstream)),size=(size_t)length;
	char*extended;
	if(!count)return;
	for(size_t i=0;i<count;i++)size+=strlen(upstream[i])+1;
	if(!(extended=malloc(size)))return;
	memcpy(extended,list,(size_t)length);
	size=(size_t)length;
	for(size_t i=0;i<count;i++){
		memcpy(extended+size,upstream[i],strlen(upstream[i])+1);
		size+=strlen(upstream[i])+1;
	}
	index_cache.extended[slot]=extended;
	index_cache.compatible[slot]=extended;
	index_cache.compatible_length[slot]=(int)size;
}

int acpi_dt_index_build(const void*fdt){
	/* Starting below the root makes the root depth 0, its parent none. */
	int depth=-1,ancestors[DT_INDEX_MAX_DEPTH];
	size_t nodes=0;
	acpi_dt_index_release();
	for(int node=fdt_next_node(fdt,-1,NULL);node>=0;node=fdt_next_node(fdt,node,NULL))nodes++;
	index_cache.node=calloc(nodes?nodes:1,sizeof(int));
	index_cache.parent=calloc(nodes?nodes:1,sizeof(int));
	index_cache.compatible=calloc(nodes?nodes:1,sizeof(char*));
	index_cache.compatible_length=calloc(nodes?nodes:1,sizeof(int));
	index_cache.extended=calloc(nodes?nodes:1,sizeof(char*));
	if(!index_cache.node||!index_cache.parent||!index_cache.compatible||!index_cache.compatible_length||!index_cache.extended){
		acpi_dt_index_release();
		return ENOMEM;
	}
	memset(index_cache.phandle,0xff,sizeof(index_cache.phandle));
	for(int node=fdt_next_node(fdt,-1,&depth);node>=0&&index_cache.count<nodes;node=fdt_next_node(fdt,node,&depth)){
		if(depth<0||depth>=DT_INDEX_MAX_DEPTH)break;
		ancestors[depth]=node;
		uint32_t phandle=fdt_get_phandle(fdt,node);
		if(phandle>0&&phandle<DT_INDEX_MAX_PHANDLE)index_cache.phandle[phandle]=node;
		int length;
		const char*list=fdt_getprop(fdt,node,"compatible",&length);
		if(!list||length<=0){
			list=NULL;
			length=0;
		}
		size_t slot=index_cache.count++;
		index_cache.node[slot]=node;
		index_cache.parent[slot]=depth>0?ancestors[depth-1]:-1;
		index_cache.compatible[slot]=list;
		index_cache.compatible_length[slot]=length;
		if(list)index_extend(fdt,node,slot);
	}
	index_cache.fdt=fdt;
	return 0;
}

uint64_t acpi_dt_read_cells(const uint32_t*cells,int count){
	uint64_t value=0;
	for(int i=0;i<count;i++)value=(value<<32)|fdt32_to_cpu(cells[i]);
	return value;
}

static int index_of(const void*fdt,int node){
	if(node<0||index_cache.fdt!=fdt)return -1;
	size_t low=0,high=index_cache.count;
	while(low<high){
		size_t middle=low+(high-low)/2;
		if(index_cache.node[middle]==node)return (int)middle;
		if(index_cache.node[middle]<node)low=middle+1;
		else high=middle;
	}
	return -1;
}

int acpi_dt_parent(const void*fdt,int node){
	if(node<0)return -1;
	int slot=index_of(fdt,node);
	return slot>=0?index_cache.parent[slot]:of_parent_offset(fdt,node);
}

int acpi_dt_node_by_phandle(const void*fdt,uint32_t phandle){
	if(index_cache.fdt==fdt&&phandle>0&&phandle<DT_INDEX_MAX_PHANDLE&&index_cache.phandle[phandle]>=0)
		return index_cache.phandle[phandle];
	return of_node_offset_by_phandle(fdt,phandle);
}

const char*acpi_dt_compatible(const void*fdt,int node,int*length){
	int slot=index_of(fdt,node);
	if(slot>=0){
		*length=index_cache.compatible_length[slot];
		return index_cache.compatible[slot];
	}
	const char*list=node>=0?fdt_getprop(fdt,node,"compatible",length):NULL;
	if(!list||*length<=0){
		*length=0;
		return NULL;
	}
	return list;
}

int acpi_dt_find_compatible(const void*fdt,const char*compatible){
	if(index_cache.fdt==fdt){
		for(size_t slot=0;slot<index_cache.count;slot++){
			const char*list=index_cache.compatible[slot];
			for(int used=0;used<index_cache.compatible_length[slot];used+=(int)strlen(list+used)+1)
				if(!strcmp(list+used,compatible))return index_cache.node[slot];
		}
		return -FDT_ERR_NOTFOUND;
	}
	return of_node_offset_by_compatible(fdt,-1,compatible);
}

/*
 * One <phandle pin flags> GPIO by its upstream name, then as Linux's gpiod
 * lookup also takes it (name-gpio for name-gpios), then by a vendor
 * binding's name for the same line; NULL when none holds exactly one.
 */
const uint32_t*acpi_dt_gpio_cells(const void*fdt,int node,const char*name,const char*vendor){
	char singular[64];
	size_t length=strlen(name);
	const char*names[3]={name,NULL,vendor};
	int size;
	if(length>5&&length<sizeof(singular)&&!strcmp(name+length-5,"gpios")){
		memcpy(singular,name,length-1);
		singular[length-1]=0;
		names[1]=singular;
	}
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		const uint32_t*cells=names[i]?fdt_getprop(fdt,node,names[i],&size):NULL;
		if(cells&&size==(int)(3*sizeof(uint32_t)))return cells;
	}
	return NULL;
}

/* Walk phandle specifiers, including empty GPIO slots. Only return pins
 * whose controller describes them with a line number and flags. */
const uint32_t*acpi_dt_gpio_at(const void*fdt,int node,const char*name,uint32_t index){
	int length;
	const uint32_t*cells=fdt_getprop(fdt,node,name,&length);
	if(!cells||length<=0||length%sizeof(*cells))return NULL;
	size_t left=(size_t)length/sizeof(*cells);
	while(left){
		uint32_t handle=fdt32_to_cpu(*cells);
		uint64_t args=0;
		int controller=-1;
		if(handle){
			controller=acpi_dt_node_by_phandle(fdt,handle);
			if(controller<0||acpi_dt_get_integer(fdt,controller,"#gpio-cells",&args)||args>=left)
				return NULL;
		}
		if(!index)return controller>=0&&args==2&&acpi_dt_is_enabled(fdt,controller)?cells:NULL;
		cells+=args+1;
		left-=args+1;
		index--;
	}
	return NULL;
}

/* The next node after @after (-1 to start) compatible with @compatible, upstream compatibles lent included. */
int acpi_dt_next_compatible(const void*fdt,int after,const char*compatible){
	if(index_cache.fdt!=fdt)return of_node_offset_by_compatible(fdt,after,compatible);
	for(int node=fdt_next_node(fdt,after,NULL);node>=0;node=fdt_next_node(fdt,node,NULL))
		if(acpi_dt_is_compatible(fdt,node,compatible))return node;
	return -FDT_ERR_NOTFOUND;
}

bool acpi_dt_compatible_contains(const void*fdt,int node,const char*fragment){
	int length;
	const char*list=acpi_dt_compatible(fdt,node,&length);
	for(int used=0;list&&used<length;used+=(int)strlen(list+used)+1)
		if(strstr(list+used,fragment))return true;
	return false;
}

bool acpi_dt_is_compatible(const void*fdt,int node,const char*compatible){
	int length;
	const char*list=acpi_dt_compatible(fdt,node,&length);
	for(int used=0;list&&used<length;used+=(int)strlen(list+used)+1)
		if(!strcmp(list+used,compatible))return true;
	return false;
}

bool acpi_dt_is_coherent(const void*fdt,int node){
	return fdt_getprop(fdt,node,"dma-coherent",NULL)!=NULL;
}

static bool translate_across(const void*fdt,int bus,uint64_t*address){
	int length,parent=acpi_dt_parent(fdt,bus);
	if(parent<0)return false;
	const uint32_t*ranges=fdt_getprop(fdt,bus,"ranges",&length);
	if(!ranges)return false;
	if(!length)return true;
	int child_cells=fdt_address_cells(fdt,bus),parent_cells=fdt_address_cells(fdt,parent),size_cells=fdt_size_cells(fdt,bus);
	if(child_cells<1||parent_cells<1||size_cells<1)return false;
	int stride=child_cells+parent_cells+size_cells;
	for(int entry=0;(entry+stride)*(int)sizeof(uint32_t)<=length;entry+=stride){
		uint64_t child=acpi_dt_read_cells(ranges+entry,child_cells);
		uint64_t target=acpi_dt_read_cells(ranges+entry+child_cells,parent_cells);
		uint64_t span=acpi_dt_read_cells(ranges+entry+child_cells+parent_cells,size_cells);
		if(*address>=child&&*address-child<span){
			*address=target+(*address-child);
			return true;
		}
	}
	return false;
}

int acpi_dt_get_reg(const void*fdt,int node,size_t index,uint64_t*base,uint64_t*size){
	int length,parent=acpi_dt_parent(fdt,node);
	if(parent<0)return ENOENT;
	int address_cells=fdt_address_cells(fdt,parent),size_cells=fdt_size_cells(fdt,parent);
	if(address_cells<1||size_cells<0)return ENOTSUP;
	const uint32_t*reg=fdt_getprop(fdt,node,"reg",&length);
	if(!reg)return ENOENT;
	size_t entry=(size_t)(address_cells+size_cells),offset=index*entry;
	if((offset+entry)*sizeof(uint32_t)>(size_t)length)return ENOENT;
	*base=acpi_dt_read_cells(reg+offset,address_cells);
	if(size)*size=size_cells>0?acpi_dt_read_cells(reg+offset+address_cells,size_cells):0;
	for(int bus=parent;bus>0;bus=acpi_dt_parent(fdt,bus))if(!translate_across(fdt,bus,base))break;
	acpi_dt_downstream_reg(fdt,node,index,base,size);
	return 0;
}

bool acpi_dt_find_reserved_region(
	const void*fdt,const char*name,const char*compatible,struct acpi_dt_reserved_region*region
){
	int parent=fdt_path_offset(fdt,"/reserved-memory"),node;
	if(parent<0)return false;
	int address_cells=fdt_address_cells(fdt,parent),size_cells=fdt_size_cells(fdt,parent);
	if(address_cells<1||address_cells>2||size_cells<1||size_cells>2)return false;
	int stride=(address_cells+size_cells)*(int)sizeof(uint32_t);
	size_t name_length=name?strlen(name):0;
	fdt_for_each_subnode(node,fdt,parent){
		if(name){
			const char*node_name=fdt_get_name(fdt,node,NULL);
			if(!node_name||strcspn(node_name,"@")!=name_length||strncmp(node_name,name,name_length))continue;
		}else if(!compatible||fdt_node_check_compatible(fdt,node,compatible))continue;
		if(!acpi_dt_is_enabled(fdt,node))continue;
		int length;
		const uint32_t*reg=fdt_getprop(fdt,node,"reg",&length);
		if(!reg||!length||length%stride)continue;
		const uint32_t*align=fdt_getprop(fdt,node,"alignment",&length);
		if(align&&length!=size_cells*(int)sizeof(*align))continue;
		*region=(struct acpi_dt_reserved_region){
			.base=acpi_dt_read_cells(reg,address_cells),
			.size=acpi_dt_read_cells(reg+address_cells,size_cells),
			.align=align?acpi_dt_read_cells(align,size_cells):0,
		};
		return true;
	}
	return false;
}

/* SPMI, I2C and message-voted providers have a reg without a size, or none; neither is a register window. */
bool acpi_dt_is_mmio(const void*fdt,int node){
	int parent=acpi_dt_parent(fdt,node);
	return parent>=0&&fdt_size_cells(fdt,parent)>0&&fdt_getprop(fdt,node,"reg",NULL);
}

int acpi_dt_get_reg_by_name(const void*fdt,int node,const char*name,uint64_t*base,uint64_t*size){
	int length,offset=0;
	size_t index=0;
	const char*names=fdt_getprop(fdt,node,"reg-names",&length);
	if(!names)return ENOENT;
	while(offset<length){
		if(!strcmp(names+offset,name))return acpi_dt_get_reg(fdt,node,index,base,size);
		offset+=(int)strlen(names+offset)+1;
		index++;
	}
	return ENOENT;
}

static int interrupt_parent(const void*fdt,int node){
	while(node>=0){
		int length;
		const uint32_t*phandle=fdt_getprop(fdt,node,"interrupt-parent",&length);
		if(phandle&&length==sizeof(uint32_t))return acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(*phandle));
		node=acpi_dt_parent(fdt,node);
	}
	return -FDT_ERR_NOTFOUND;
}

static int interrupt_cells(const void*fdt,int controller){
	int length;
	if(controller<0)return -FDT_ERR_NOTFOUND;
	const uint32_t*cells=fdt_getprop(fdt,controller,"#interrupt-cells",&length);
	if(!cells||length!=sizeof(uint32_t))return -FDT_ERR_NOTFOUND;
	return (int)fdt32_to_cpu(*cells);
}

int acpi_dt_interrupt_entry(const void*fdt,int node,size_t index,int*controller,const uint32_t**cells,int*count){
	int length;
	const uint32_t*list=fdt_getprop(fdt,node,"interrupts-extended",&length);
	if(list){
		length/=(int)sizeof(uint32_t);
		size_t seen=0;
		for(int cursor=0;cursor<length;seen++){
			*controller=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(list[cursor]));
			int width=interrupt_cells(fdt,*controller);
			if(width<0||cursor+1+width>length)return ENOENT;
			if(seen==index){
				*cells=list+cursor+1;
				*count=width;
				return 0;
			}
			cursor+=1+width;
		}
		return ENOENT;
	}
	if(!(list=fdt_getprop(fdt,node,"interrupts",&length)))return ENOENT;
	length/=(int)sizeof(uint32_t);
	*controller=interrupt_parent(fdt,node);
	int width=interrupt_cells(fdt,*controller);
	if(width<=0)return ENOENT;
	int cursor=(int)index*width;
	if(cursor+width>length)return ENOENT;
	*cells=list+cursor;
	*count=width;
	return 0;
}

static int gic_interrupt(const uint32_t*cells,uint32_t*gsi,uint32_t*flags){
	uint32_t number=fdt32_to_cpu(cells[1]);
	switch(fdt32_to_cpu(cells[0])){
		case DT_GIC_SPI:*gsi=GIC_SPI_BASE+number;break;
		case DT_GIC_PPI:*gsi=GIC_PPI_BASE+number;break;
		case DT_GIC_ESPI:*gsi=GIC_ESPI_BASE+number;break;
		case DT_GIC_EPPI:*gsi=GIC_EPPI_BASE+number;break;
		default:return ENOTSUP;
	}
	if(flags)*flags=fdt32_to_cpu(cells[2]);
	return 0;
}

/* A PDC pin is a GIC SPI through qcom,pdc-ranges <pin parent count>. */
static int pdc_interrupt(const void*fdt,int controller,const uint32_t*cells,uint32_t*gsi,uint32_t*flags){
	int length;
	uint32_t pin=fdt32_to_cpu(cells[0]);
	const uint32_t*ranges=fdt_getprop(fdt,controller,"qcom,pdc-ranges",&length);
	if(!ranges)return ENOENT;
	length/=(int)sizeof(uint32_t);
	for(int i=0;i+3<=length;i+=3){
		uint32_t base=fdt32_to_cpu(ranges[i]),parent=fdt32_to_cpu(ranges[i+1]),count=fdt32_to_cpu(ranges[i+2]);
		if(pin>=base&&pin-base<count){
			*gsi=GIC_SPI_BASE+parent+(pin-base);
			if(flags)*flags=fdt32_to_cpu(cells[1]);
			return 0;
		}
	}
	return ENOENT;
}

int acpi_dt_resolve_interrupt(const void*fdt,int controller,const uint32_t*cells,int count,uint32_t*gsi,uint32_t*flags){
	if(count==GIC_INTERRUPT_CELLS&&acpi_dt_is_compatible(fdt,controller,"arm,gic-v3"))return gic_interrupt(cells,gsi,flags);
	if(count==PDC_INTERRUPT_CELLS&&acpi_dt_is_compatible(fdt,controller,"qcom,pdc"))
		return pdc_interrupt(fdt,controller,cells,gsi,flags);
	if(count==GIC_INTERRUPT_CELLS)return gic_interrupt(cells,gsi,flags);
	return ENOTSUP;
}

int acpi_dt_get_interrupt(const void*fdt,int node,size_t index,uint32_t*gsi,uint32_t*flags){
	const uint32_t*cells;
	int controller,count;
	int error=acpi_dt_interrupt_entry(fdt,node,index,&controller,&cells,&count);
	return error?error:acpi_dt_resolve_interrupt(fdt,controller,cells,count,gsi,flags);
}

size_t acpi_dt_interrupt_count(const void*fdt,int node){
	const uint32_t*cells;
	int controller,count;
	size_t entries=0;
	while(!acpi_dt_interrupt_entry(fdt,node,entries,&controller,&cells,&count))entries++;
	return entries;
}

static bool is_pci(const void*fdt,int node){
	const char*type=fdt_getprop(fdt,node,"device_type",NULL);
	return type&&!strcmp(type,"pci");
}

bool acpi_dt_is_pci_host_bridge(const void*fdt,int node){
	if(!is_pci(fdt,node))return false;
	int parent=acpi_dt_parent(fdt,node);
	return parent<0||!is_pci(fdt,parent);
}

bool acpi_dt_is_enabled(const void*fdt,int node){
	for(;node>=0;node=acpi_dt_parent(fdt,node)){
		const char*status=fdt_getprop(fdt,node,"status",NULL);
		if(status&&strcmp(status,"okay")&&strcmp(status,"ok"))return false;
	}
	return true;
}

int acpi_dt_get_integer(const void*fdt,int node,const char*name,uint64_t*value){
	int length;
	const uint32_t*property=acpi_dt_getprop(fdt,node,name,&length);
	if(!property)return ENOENT;
	if(length==sizeof(uint32_t))*value=fdt32_to_cpu(*property);
	else if(length==sizeof(uint64_t))*value=acpi_dt_read_cells(property,2);
	else return ENOTSUP;
	return 0;
}

int acpi_dt_node_by_alias(const void*fdt,const char*alias){
	const char*path=fdt_get_alias(fdt,alias);
	return path?of_path_offset(fdt,path):-FDT_ERR_NOTFOUND;
}

int acpi_dt_stdout_node(const void*fdt,const char**options){
	char name[64];
	int length;
	if(options)*options=NULL;
	int chosen=of_path_offset(fdt,"/chosen");
	if(chosen<0)return chosen;
	const char*path=fdt_getprop(fdt,chosen,"stdout-path",&length);
	if(!path)return -FDT_ERR_NOTFOUND;
	size_t used=strcspn(path,":");
	if(used>=sizeof(name))return -FDT_ERR_BADVALUE;
	memcpy(name,path,used);
	name[used]=0;
	if(options&&path[used]==':')*options=path+used+1;
	return name[0]=='/'?of_path_offset(fdt,name):acpi_dt_node_by_alias(fdt,name);
}
