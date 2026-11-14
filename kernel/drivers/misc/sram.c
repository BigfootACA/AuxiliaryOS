/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Generic on-chip SRAM allocator, based on Linux drivers/misc/sram.c. */

#define TAG "mmio-sram"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/genalloc.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/clock.h>

#define SRAM_GRANULARITY       32U
#define SRAM_MIN_ALLOC_ORDER   5
#define AT91_SECUMOD_RAMRDY    0x14U
#define AT91_SECUMOD_RAM_READY BIT(0)
#define AT91_SECUMOD_POLLS     50U
#define AT91_SECUMOD_POLL_MS   10U

typedef struct sram_device sram_device;
typedef struct sram_partition sram_partition;

typedef struct sram_config{
	bool map_only_reserved;
	int(*init)(sram_device*sram);
}sram_config;

typedef struct sram_mapping{
	void*alias;
	uint8_t*base;
	size_t mapped_size;
}sram_mapping;

struct sram_partition{
	of_node node;
	uint64_t physical;
	size_t offset;
	size_t size;
	char*name;
	gen_pool*pool;
	sram_mapping mapping;
	bool create_pool;
	bool exported;
	bool protect_exec;
	bool registered;
	bool removed;
};

struct sram_device{
	device*dev;
	const sram_config*config;
	uint64_t physical;
	size_t size;
	sram_mapping mapping;
	sram_partition*partitions;
	size_t partition_count;
	gen_pool*pool;
	clk*clock;
	bool pool_registered;
	bool pool_removed;
	bool clock_enabled;
};

static int sram_map(uint64_t physical,size_t size,sram_mapping*mapping){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	uint64_t aligned;
	size_t offset,span;
	void*alias;
	if(unlikely(!mapping||!size||physical>UINTN_MAX))return EINVAL;
	offset=(size_t)(physical&(PAGE_SIZE-1U)),aligned=physical-offset;
	if(size>SIZE_MAX-offset||size+offset>SIZE_MAX-(PAGE_SIZE-1U))
		return EOVERFLOW;
	span=round_up(size+offset,PAGE_SIZE);
	if(unlikely(!(alias=vmap_phys(
		(uintn_t)aligned,span,MEM_MMIO,flags
	)))){
		if(errno)return errno;
		return ENOMEM;
	}
	mapping->alias=alias,mapping->base=(uint8_t*)alias+offset;
	mapping->mapped_size=span;
	return 0;
}

static void sram_unmap(sram_mapping*mapping){
	if(!mapping)return;
	if(mapping->alias)vfree(mapping->alias);
	memzero(mapping,sizeof(*mapping));
}

static int sram_count_partitions(sram_device*sram,size_t*count){
	fdt tree=of_node_get_fdt(&sram->dev->of);
	of_node child={.fdt=sram->dev->of.fdt};
	int node;
	size_t total=0;
	if(unlikely(!tree||!count))return EINVAL;
	fdt_for_each_subnode(node,tree,sram->dev->of.node){
		child.node=node;
		if(of_is_enabled(&child)){
			if(total==SIZE_MAX)return EOVERFLOW;
			total++;
		}
	}
	*count=total;
	return 0;
}

static int sram_partition_name(fdt tree,int node,char**name){
	const char*label;
	char*path;
	int len;
	if(unlikely(!tree||node<0||!name))return EINVAL;
	label=fdt_getprop(tree,node,"label",&len);
	if(label){
		if(len<=0||label[len-1]!=0)return EINVAL;
		*name=strdup(label);
		if(!*name)return ENOMEM;
		return 0;
	}
	if(len!=-FDT_ERR_NOTFOUND)return EINVAL;
	if(unlikely(!(path=zalloc(PAGE_SIZE*2U))))return ENOMEM;
	of_node path_node={.fdt=&tree,.node=node};
	if(of_node_full_name(&path_node,path,PAGE_SIZE*2U)!=0){
		free(path);
		return EINVAL;
	}
	*name=path;
	return 0;
}

static int sram_read_partitions(sram_device*sram){
	fdt tree=of_node_get_fdt(&sram->dev->of);
	of_node child={.fdt=sram->dev->of.fdt};
	sram_partition*part;
	uint64_t physical,size;
	int node,r;
	size_t index=0;
	if(unlikely(!tree))return EINVAL;
	fdt_for_each_subnode(node,tree,sram->dev->of.node){
		child.node=node;
		if(!of_is_enabled(&child))continue;
		if(unlikely(index>=sram->partition_count))return EOVERFLOW;
		part=&sram->partitions[index++];
		part->node=child;
		if((r=of_address_to_resource(&child,0,&physical,&size))!=0)
			return r;
		if(!size||size>SIZE_MAX||physical<sram->physical||physical-sram->physical>sram->size)return ERANGE;
		if(size>sram->size-(size_t)(physical-sram->physical))return ERANGE;
		part->physical=physical;
		part->offset=(size_t)(physical-sram->physical);
		part->size=(size_t)size;
		part->create_pool=fdt_getprop(tree,node,"pool",NULL)!=NULL;
		part->exported=fdt_getprop(tree,node,"export",NULL)!=NULL;
		part->protect_exec=fdt_getprop(tree,node,"protect-exec",NULL)!=NULL;
		if(part->create_pool||part->exported||part->protect_exec)
			if((r=sram_partition_name(tree,node,&part->name))!=0)return r;
	}
	if(index==sram->partition_count)return 0;
	return EIO;
}

static void sram_sort_partitions(sram_device*sram){
	for(size_t i=1;i<sram->partition_count;i++){
		sram_partition value=sram->partitions[i];
		size_t at=i;
		while(at&&sram->partitions[at-1U].offset>value.offset){
			sram->partitions[at]=sram->partitions[at-1U];
			at--;
		}
		sram->partitions[at]=value;
	}
}

static int sram_validate_partitions(sram_device*sram){
	size_t end=0;
	for(size_t i=0;i<sram->partition_count;i++){
		sram_partition*part=&sram->partitions[i];
		if(part->offset<end)return EINVAL;
		if(part->size>sram->size-part->offset)return ERANGE;
		end=part->offset+part->size;
		if(sram->config&&sram->config->map_only_reserved&&(part->create_pool||part->exported||part->protect_exec))
			if((part->physical&(PAGE_SIZE-1U))||(part->size&(PAGE_SIZE-1U)))return EINVAL;
		if(part->protect_exec&&((part->physical&(PAGE_SIZE-1U))||(part->size&(PAGE_SIZE-1U))))return EINVAL;
	}
	return 0;
}

static int sram_add_parent_chunk(sram_device*sram,size_t start,size_t size){
	size_t aligned_start,end;
	uintptr_t virt;
	if(!size)return 0;
	if(start>SIZE_MAX-(SRAM_GRANULARITY-1U))return EOVERFLOW;
	aligned_start=round_up(start,SRAM_GRANULARITY);
	end=round_down(start+size,SRAM_GRANULARITY);
	if(end<=aligned_start)return 0;
	if((uintptr_t)sram->mapping.base>UINTPTR_MAX-aligned_start||sram->physical>UINT64_MAX-aligned_start)return EOVERFLOW;
	virt=(uintptr_t)sram->mapping.base+aligned_start;
	return gen_pool_add_virt(sram->pool,virt,sram->physical+aligned_start,end-aligned_start,-1);
}

static int sram_create_parent_pool(sram_device*sram){
	size_t cursor=0;
	int r;
	if(sram->config&&sram->config->map_only_reserved)return 0;
	if(unlikely(!(sram->pool=gen_pool_create(
		SRAM_MIN_ALLOC_ORDER,-1
	)))){
		if(errno)return errno;
		return ENOMEM;
	}
	for(size_t i=0;i<sram->partition_count;i++){
		sram_partition*part=&sram->partitions[i];
		if(part->offset>cursor&&(r=sram_add_parent_chunk(sram,cursor,part->offset-cursor))!=0)return r;
		cursor=part->offset+part->size;
	}
	if(cursor<sram->size&&(r=sram_add_parent_chunk(sram,cursor,sram->size-cursor))!=0)return r;
	return 0;
}

static int sram_create_partition_pool(sram_device*sram,sram_partition*part){
	uint8_t*base;
	int r;
	if(!part->create_pool&&!part->protect_exec)return 0;
	/* This kernel has no set_memory_rox()/set_memory_rw() transition yet.
	 * Refuse protect-exec rather than leaving executable SRAM writable. */
	if(part->protect_exec)return ENOTSUP;
	if(sram->config&&sram->config->map_only_reserved){
		if((r=sram_map(part->physical,part->size,&part->mapping))!=0)return r;
		base=part->mapping.base;
	}else{
		if(unlikely((uintptr_t)sram->mapping.base>UINTPTR_MAX-part->offset))
			return EOVERFLOW;
		base=sram->mapping.base+part->offset;
	}
	if(unlikely(!(part->pool=gen_pool_create(
		SRAM_MIN_ALLOC_ORDER,-1
	)))){
		if(errno)return errno;
		return ENOMEM;
	}
	return gen_pool_add_virt(part->pool,(uintptr_t)base,part->physical,part->size,-1);
}

static int sram_create_partitions(sram_device*sram){
	int r;
	for(size_t i=0;i<sram->partition_count;i++){
		sram_partition*part=&sram->partitions[i];
		if((r=sram_create_partition_pool(sram,part))!=0)return r;
		if(part->exported){
			if(sram->config&&sram->config->map_only_reserved&&!part->mapping.alias)
				if((r=sram_map(part->physical,part->size,&part->mapping))!=0)return r;
			dev_warn(sram->dev,"SRAM export '%s' reserved; no userspace sysfs ABI is available",part->name?:"unnamed");
		}
	}
	return 0;
}

static int atmel_securam_wait(sram_device*sram){
	fdt tree=of_node_get_fdt(&sram->dev->of);
	regmap*map=NULL;
	of_node node={.fdt=sram->dev->of.fdt};
	uint32_t value;
	int offset=-1,r=ENODEV;
	if(unlikely(!tree))return EINVAL;
	while((offset=of_node_offset_by_compatible(
		tree,offset,"atmel,sama5d2-secumod"
	))>=0){
		node.node=offset;
		if(!of_is_enabled(&node))continue;
		map=syscon_node_to_regmap(&node);
		if(map)break;
		r=errno?:EPROBE_DEFER;
		if(r==EPROBE_DEFER)return r;
	}
	if(!map)return r;
	for(unsigned poll=0;poll<AT91_SECUMOD_POLLS;poll++){
		if((r=regmap_read(map,AT91_SECUMOD_RAMRDY,&value))!=0)return r;
		if(value&AT91_SECUMOD_RAM_READY)return 0;
		msleep(AT91_SECUMOD_POLL_MS);
	}
	return ETIMEDOUT;
}

static int sram_publish(sram_device*sram){
	int r;
	if(sram->pool){
		if((r=gen_pool_register(
			sram->pool,sram->dev,&sram->dev->of,NULL
		))!=0)return r;
		sram->pool_registered=true;
	}
	for(size_t i=0;i<sram->partition_count;i++){
		sram_partition*part=&sram->partitions[i];
		if(!part->pool)continue;
		if((r=gen_pool_register(
			part->pool,sram->dev,&part->node,part->name
		))!=0)return r;
		part->registered=true;
	}
	return 0;
}

static int sram_restore_removed_pools(sram_device*sram){
	int r,status=0;
	if(sram->pool_removed){
		r=gen_pool_register(sram->pool,sram->dev,&sram->dev->of,NULL);
		if(r&&!status)status=r;
		else if(!r)sram->pool_registered=true,sram->pool_removed=false;
	}
	for(size_t i=0;i<sram->partition_count;i++){
		sram_partition*part=&sram->partitions[i];
		if(!part->removed)continue;
		r=gen_pool_register(part->pool,sram->dev,&part->node,part->name);
		if(r&&!status)status=r;
		else if(!r)part->registered=true,part->removed=false;
	}
	return status;
}

static int sram_unpublish(sram_device*sram,bool restore_on_failure){
	int r,restore;
	for(size_t i=sram->partition_count;i;i--){
		sram_partition*part=&sram->partitions[i-1U];
		if(!part->registered)continue;
		if((r=gen_pool_unregister(part->pool))!=0)goto fail;
		part->registered=false,part->removed=true;
	}
	if(sram->pool_registered){
		if((r=gen_pool_unregister(sram->pool))!=0)goto fail;
		sram->pool_registered=false,sram->pool_removed=true;
	}
	for(size_t i=0;i<sram->partition_count;i++)
		sram->partitions[i].removed=false;
	sram->pool_removed=false;
	return 0;
fail:
	if(restore_on_failure&&(restore=sram_restore_removed_pools(sram))!=0)
		dev_err(sram->dev,"failed to restore SRAM providers: %s",strerror(restore));
	return r;
}

static int sram_destroy_pools(sram_device*sram){
	int r;
	for(size_t i=0;i<sram->partition_count;i++){
		sram_partition*part=&sram->partitions[i];
		if(!part->pool)continue;
		if((r=gen_pool_destroy(part->pool))!=0)return r;
		part->pool=NULL;
	}
	if(sram->pool){
		if((r=gen_pool_destroy(sram->pool))!=0)return r;
		sram->pool=NULL;
	}
	return 0;
}

static void sram_release_resources(sram_device*sram){
	if(!sram)return;
	for(size_t i=0;i<sram->partition_count;i++){
		sram_unmap(&sram->partitions[i].mapping);
		free(sram->partitions[i].name);
	}
	sram_unmap(&sram->mapping);
	free(sram->partitions),sram->partitions=NULL;
	if(sram->clock){
		if(sram->clock_enabled)clk_disable_unprepare(sram->clock);
		clk_put(sram->clock);
	}
	memzero(sram,sizeof(*sram));
}

/* Whether every enabled child lies inside [physical, physical+size). */
static bool sram_holds_children(device*dev,uint64_t physical,uint64_t size){
	fdt tree=of_node_get_fdt(&dev->of);
	of_node child={.fdt=dev->of.fdt};
	uint64_t base,length;
	int node;
	fdt_for_each_subnode(node,tree,dev->of.node){
		child.node=node;
		if(!of_is_enabled(&child))continue;
		if(of_address_to_resource(&child,0,&base,&length)!=0||base<physical||base-physical>size||length>size-(base-physical))
			return false;
	}
	return true;
}

/*
 * Some vendor DTs write an SRAM's reg in its own #address-cells and
 * #size-cells instead of its parent's. When the region read the standard
 * way cannot hold the partitions but the one read in the node's own cells
 * holds them all, that is the region meant.
 */
static void sram_own_cells_region(device*dev,uint64_t*physical,uint64_t*size){
	fdt tree=of_node_get_fdt(&dev->of);
	const fdt32_t*reg;
	uint64_t base=0,length=0;
	int ac,sc,len;
	if(sram_holds_children(dev,*physical,*size))return;
	ac=fdt_address_cells(tree,dev->of.node);
	sc=fdt_size_cells(tree,dev->of.node);
	reg=fdt_getprop(tree,dev->of.node,"reg",&len);
	if(!reg||ac<1||ac>2||sc<1||sc>2||len!=(ac+sc)*(int)sizeof(*reg))return;
	for(int i=0;i<ac;i++)base=(base<<32)|fdt32_to_cpu(reg[i]);
	for(int i=0;i<sc;i++)length=(length<<32)|fdt32_to_cpu(reg[ac+i]);
	if(!length||of_translate_address(&dev->of,&base)!=0||!sram_holds_children(dev,base,length))return;
	dev_debug(dev,"reg is written in the node's own cells: %#"FMT_H64" size %#"FMT_H64,base,length);
	*physical=base,*size=length;
}

static int sram_probe(device*dev){
	sram_device*sram;
	const sram_config*config;
	uint64_t physical,size;
	fdt tree;
	size_t partitions;
	int r;
	if(unlikely(!dev||!(sram=dev->data)))return EINVAL;
	tree=of_node_get_fdt(&dev->of);
	if(unlikely(!tree))return EINVAL;
	memzero(sram,sizeof(*sram)),sram->dev=dev;
	config=dev->of.match?(const sram_config*)dev->of.match->data:NULL;
	sram->config=config;
	if((r=of_address_to_resource(&dev->of,0,&physical,&size))!=0)return r;
	sram_own_cells_region(dev,&physical,&size);
	if(!size||size>SIZE_MAX||physical>UINTN_MAX||size-1U>UINTN_MAX-physical)return ERANGE;
	sram->physical=physical,sram->size=(size_t)size;
	errno=0,sram->clock=clk_get_optional(dev,NULL);
	if(!sram->clock&&errno)return errno;
	if(sram->clock){
		if((r=clk_prepare_enable(sram->clock))!=0)goto fail;
		sram->clock_enabled=true;
	}
	if(!config||!config->map_only_reserved)
		if((r=sram_map(physical,(size_t)size,&sram->mapping))!=0)goto fail;
	if((r=sram_count_partitions(sram,&partitions))!=0)goto fail;
	sram->partition_count=partitions;
	if(partitions){
		if(partitions>SIZE_MAX/sizeof(*sram->partitions)){
			r=EOVERFLOW;
			goto fail;
		}
		sram->partitions=calloc(partitions,sizeof(*sram->partitions));
		if(unlikely(!sram->partitions)){
			r=ENOMEM;
			goto fail;
		}
		if((r=sram_read_partitions(sram))!=0)goto fail;
		sram_sort_partitions(sram);
		if((r=sram_validate_partitions(sram))!=0)goto fail;
	}
	if((r=sram_create_parent_pool(sram))!=0)goto fail;
	if((r=sram_create_partitions(sram))!=0)goto fail;
	if(config&&config->init&&(r=config->init(sram))!=0)goto fail;
	if((r=sram_publish(sram))!=0)goto fail;
	dev_info(
		dev,"SRAM 0x%"FMT_H64"-0x%"FMT_H64": %zu partitions, %zu bytes left to allocate",
		physical,physical+size-1U,sram->partition_count,sram->pool?gen_pool_size(sram->pool):0
	);
	return 0;
	fail:
	(void)sram_unpublish(sram,false);
	if((sram->pool||sram->partition_count)&&sram_destroy_pools(sram)!=0)
		dev_err(dev,"failed to destroy incomplete SRAM pools");
	sram_release_resources(sram);
	return r;
}

static int sram_remove(device*dev){
	sram_device*sram;
	int r;
	if(unlikely(!dev||!(sram=dev->data)||sram->dev!=dev))return EINVAL;
	if((r=sram_unpublish(sram,true))!=0)return r;
	if((r=sram_destroy_pools(sram))!=0)return r;
	sram_release_resources(sram);
	return 0;
}

static const sram_config atmel_securam_config={.init=atmel_securam_wait};
static const sram_config tegra_sysram_config={.map_only_reserved=true};

static of_match sram_matches[]={
	{"mmio-sram",NULL},
	{"atmel,sama5d2-securam",&atmel_securam_config},
	{"nvidia,tegra186-sysram",&tegra_sysram_config},
	{"nvidia,tegra194-sysram",&tegra_sysram_config},
	{"nvidia,tegra234-sysram",&tegra_sysram_config},
	{NULL,NULL},
};

static driver sram_driver={
	.id="mmio-sram",
	.name="Generic on-chip SRAM allocator",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sram_device),
	.of=sram_matches,
	.probe=sram_probe,
	.remove=sram_remove,
};

REGISTER_DRIVER(sram_driver);
