/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Scan physical memory from flatted device-tree blob
 *
 */

#define TAG "mm-fdt"
#include<assert.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/boot-memory.h>
#include<kernel/mm/hotplug.h>
#include<kernel/mm/unusable.h>
#include<kernel/core/sections.h>

static void mm_fdt_add_avail_mem(fdt fdt){
	int i,ret;
	uint64_t base,size;
	for(
		i=0,base=0,size=0;
		fdt_get_memory(fdt,i,&base,&size);
		i++,base=0,size=0
	){
		if(unlikely(size<=0))continue;
		ret=mm_add_phy_mem_simple(
			"memory",MEM_AVAILABLE,
			base,size,MEM_FLAG_RWX
		);
		bool e=unlikely(ret!=0);
		log_printf(
			e?LOG_WARNING:LOG_DEBUG,
			LOG_PREFIX"add memory %d "
			"base 0x%"FMT_H64" size 0x%"FMT_H64" "
			"from fdt%s%s",
			i,base,size,
			e?" failed: ":"",
			e?strerror(ret):""
		);
	}
}

static bool mm_fdt_initrd_overlap(uint64_t start,uint64_t end,uint64_t base,uint64_t size){
	return size&&base<end&&(base>=start||size>start-base);
}

static bool mm_fdt_is_initrd_reservation(uint64_t start,uint64_t end,uint64_t base,uint64_t size){
	uint64_t low,high;
	if(!size||start>=end||end>UINT64_MAX-(PAGE_SIZE-1))return false;
	low=round_down(start,PAGE_SIZE);
	high=round_up(end,PAGE_SIZE);
	return base>=low&&base<high&&size<=high-base;
}

int mm_fdt_check_initrd_range(fdt tree,uintn_t start,size_t size){
	uint64_t base,len,end,at,alloc_size,alignment;
	int parent,node,count,ret;
	bool has_ram,initrd_reserved=false;
	if(!start||!size)return EINVAL;
	if(start>PHY_ADDR_MAX||size-1>PHY_ADDR_MAX-start)return ERANGE;
	if(!tree||fdt_check_header(tree))return EINVAL;
	end=(uint64_t)start+size;
	/* Check raw bank ends as the physical map rounds its entries to pages. */
	has_ram=false;
	for(int i=0;fdt_get_memory(tree,i,&base,&len);i++)
		if(len>0){has_ram=true;break;}
	for(at=start;has_ram&&at<end;){
		uint64_t next=at;
		for(int i=0;fdt_get_memory(tree,i,&base,&len);i++)
			if(len>0&&base<=at&&len<=UINT64_MAX-base&&base+len>next)next=base+len;
		if(next==at)return ERANGE;
		at=next;
	}
	/* Transport-only EFI trees may have no banks; the live map is still required. */
	count=fdt_num_mem_rsv(tree);
	if(count<0)return EINVAL;
	for(int i=0;i<count;i++){
		if(fdt_get_mem_rsv(tree,i,&base,&len)<0)return EINVAL;
		if(!mm_fdt_initrd_overlap(start,end,base,len))continue;
		if(!mm_fdt_is_initrd_reservation(start,end,base,len)||initrd_reserved)return EACCES;
		initrd_reserved=true;
	}
	parent=of_path_offset(tree,"/reserved-memory");
	if(parent<0)return parent==-FDT_ERR_NOTFOUND?0:EINVAL;
	fdt_for_each_subnode(node,tree,parent){
		for(int i=0;!(ret=fdt_get_reserved_reg_with_parent(tree,parent,node,i,&base,&len));i++)
			if(mm_fdt_initrd_overlap(start,end,base,len))return EACCES;
		if(ret!=-FDT_ERR_NOTFOUND)return EINVAL;
		for(int i=0;fdt_get_reserved_alloc_with_parent(
			tree,parent,node,i,&base,&len,&alloc_size,&alignment
		);i++)
			if(len==alloc_size&&mm_fdt_initrd_overlap(start,end,base,len))return EACCES;
	}
	return node==-FDT_ERR_NOTFOUND?0:EINVAL;
}

static void mm_fdt_add_fdt_reserved(fdt fdt){
	int ret;
	uint64_t addr,size,initrd_start=0,initrd_end=0;
	void*initrd=NULL;
	size_t initrd_size=0;
	bool has_initrd=fdt_get_initrd(fdt,&initrd,&initrd_size);
	memory_map item;
	if(has_initrd){
		initrd_start=(uintptr_t)initrd;
		initrd_end=initrd_start+initrd_size;
	}
	for(int i=0;i<fdt_num_mem_rsv(fdt);i++){
		addr=0,size=0;
		if(fdt_get_mem_rsv(fdt,i,&addr,&size)<0)continue;
		/* Empty firmware reservations describe no memory. */
		if(unlikely(size==0))continue;
		/* The initrd is reserved explicitly after the FDT memory map is built. */
		if(has_initrd&&mm_fdt_is_initrd_reservation(initrd_start,initrd_end,addr,size))continue;
		if(
			mm_lookup_phy_map_item(&item,addr)&&
			item.type==MEM_KERNEL&&
			item.base<=addr&&addr-item.base<item.size&&size<=item.size-(addr-item.base)
		)continue;
		ret=mm_add_phy_mem_simple(
			"fdt-rsv",MEM_RESERVED,addr,size,
			MEM_FLAG_RW
		);
		bool e=unlikely(ret!=0);
		log_printf(
			e?LOG_WARNING:LOG_DEBUG,
			LOG_PREFIX"reserve memory %d "
			"base 0x%"FMT_H64" size 0x%"FMT_H64" "
			"from fdt%s%s",
			i,addr,size,
			e?" failed: ":"",
			e?strerror(ret):""
		);
	}
}

static uint32_t mm_fdt_reserved_flags(fdt tree,int node){
	uint32_t flags=MEM_FLAG_RW;
	const char*label=fdt_getprop(tree,node,"label",NULL);
	if(label&&!strcmp(label,"cont_splash_region"))flags|=MEM_FLAG_UNCACHED;
	if(fdt_node_check_compatible(tree,node,"ramoops")==0){
		int prop_len=0;
		uint32_t mem_type=fdt_getprop(tree,node,"unbuffered",NULL)?1U:0U;
		const fdt32_t*prop=fdt_getprop(tree,node,"mem-type",&prop_len);
		if(prop&&prop_len==(int)sizeof(*prop))mem_type=fdt32_to_cpu(*prop);
		if(mem_type==0U)flags|=MEM_FLAG_UNCACHED;
		else if(mem_type==1U)flags|=MEM_FLAG_UNBUFFERED;
		else if(mem_type==2U)flags|=MEM_FLAG_WRITE_THROUGH;
	}
	if(fdt_getprop(tree,node,"no-map",NULL))flags|=MEM_FLAG_NOMAP;
	return flags;
}

int mm_fdt_reserved_map_with_parent(fdt tree,int parent,int node,int index,memory_map*item){
	uint64_t addr,size;
	int ret;
	if(!item)return -FDT_ERR_BADVALUE;
	memzero(item,sizeof(*item));
	if((ret=fdt_get_reserved_reg_with_parent(tree,parent,node,index,&addr,&size))||!size)return ret;
	strlcpy(item->name,"fdt-rsv-reg",sizeof(item->name));
	item->type=MEM_RESERVED;
	item->base=round_down(addr,PAGE_SIZE);
	item->size=round_up(addr+size,PAGE_SIZE)-item->base;
	item->flags.num=mm_fdt_reserved_flags(tree,node);
	return 0;
}

int mm_fdt_reserved_map(fdt tree,int node,int index,memory_map*item){
	uint64_t addr,size;
	int ret;
	if(!item)return -FDT_ERR_BADVALUE;
	memzero(item,sizeof(*item));
	if((ret=fdt_get_reserved_reg(tree,node,index,&addr,&size))||!size)return ret;
	strlcpy(item->name,"fdt-rsv-reg",sizeof(item->name));
	item->type=MEM_RESERVED;
	item->base=round_down(addr,PAGE_SIZE);
	item->size=round_up(addr+size,PAGE_SIZE)-item->base;
	item->flags.num=mm_fdt_reserved_flags(tree,node);
	return 0;
}

bool mm_fdt_range_nomap(uint64_t base,size_t size){
	int parent,node;
	memory_map item;
	if(!size||base>PHY_ADDR_MAX||size-1>PHY_ADDR_MAX-base||!fdt_address||fdt_check_header(fdt_address))return false;
	if((parent=of_path_offset(fdt_address,"/reserved-memory"))<0)return false;
	fdt_for_each_subnode(node,fdt_address,parent){
		for(int index=0;!mm_fdt_reserved_map_with_parent(fdt_address,parent,node,index,&item);index++)
			if(item.flags.bits.nomap&&item.base<base+size&&item.base+item.size>base)return true;
		if(fdt_reserved_range_nomap(fdt_address,node,base,size))return true;
	}
	return false;
}

static int mm_fdt_reserve_region(int index,uint64_t addr,uint64_t size,uint32_t flags){
	memory_map item;
	int ret;
	if(unlikely(size<=0))return EINVAL;
	if(
		mm_lookup_phy_map_item(&item,addr)&&
		item.type==MEM_KERNEL&&
		item.base<=addr&&addr-item.base<item.size&&size<=item.size-(addr-item.base)
	)/* Already protected by a kernel reservation; no insertion was lost. */
		return EEXIST;
	ret=mm_add_phy_mem_simple(
		"fdt-rsv-reg",MEM_RESERVED,addr,size,
		flags
	);
	bool e=unlikely(ret!=0);
	log_printf(
		e?LOG_WARNING:LOG_DEBUG,
		LOG_PREFIX"reserve memory region %d "
		"base 0x%"FMT_H64" size 0x%"FMT_H64" "
		"from fdt%s%s",
		index,addr,size,
		e?" failed: ":"",
		e?strerror(ret):""
	);
	return ret;
}

static void mm_fdt_add_reserved_region(fdt fdt){
	int rsv,r,i,ret;
	memory_map item;
	rsv=of_path_offset(fdt,"/reserved-memory");
	if(rsv>=0){
		fdt_for_each_subnode(r,fdt,rsv){
			for(i=0;!(ret=mm_fdt_reserved_map_with_parent(fdt,rsv,r,i,&item));i++)
				if(item.size)(void)mm_fdt_reserve_region(i,item.base,item.size,item.flags.num);
			if(ret==-FDT_ERR_NOTFOUND)continue;
			log_warn("invalid reserved-memory node %d: %s",r,fdt_strerror(ret));
			(void)mm_phy_reservation_error(EINVAL);
		}
		ret=r;
	}else ret=rsv;
	if(ret!=-FDT_ERR_NOTFOUND){
		log_warn("cannot scan reserved-memory: %s",fdt_strerror(ret));
		(void)mm_phy_reservation_error(EINVAL);
	}
}

static bool mm_fdt_alloc_range(uint64_t start,uint64_t length,uint64_t size,uint64_t align,bool nomap,uint64_t*base){
	memory_map item;
	uint64_t end,low,high,candidate,selected=0,limit;
	bool found=false;
	if(!base||!length||!size||size>UINT64_MAX-(PAGE_SIZE-1U)||start>UINT64_MAX-length)return false;
	if(nomap&&!mm_phy_early_alias_complete())return false;
	if(align<PAGE_SIZE)align=PAGE_SIZE;
	size=round_up(size,PAGE_SIZE);
	end=start+length;
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_AVAILABLE,i);i++){
		uintn_t at;
		size_t run;
		low=item.base>start?item.base:start;
		high=item.base+item.size<end?item.base+item.size:end;
		if(high<=low||low>UINT64_MAX-(align-1))continue;
		/* only inside what a kexec handover left usable (all of it otherwise) */
		at=(uintn_t)low;
		for(;(run=mm_usable_next(&at,(uintn_t)high));at+=run){
			uint64_t run_low=round_up((uint64_t)at,align),run_high=(uint64_t)at+run;
			if(run_high<run_low||run_high-run_low<size)continue;
			candidate=round_down(run_high-size,align);
			while(candidate>=run_low){
				limit=nomap?mm_phy_early_alias_limit(candidate,size):UINT64_MAX;
				if(limit==UINT64_MAX){
					found=true;
					selected=candidate;
					break;
				}
				/* Fit the entire reservation below the first overlapping alias. */
				if(limit<size)break;
				candidate=round_down(limit-size,align);
			}
		}
	}
	if(found)*base=selected;
	return found;
}

static void mm_fdt_nomap_reservation_failed(int error){
	bool capacity=mm_phy_map_capacity_active();
	(void)mm_phy_reservation_error(error);
	if(capacity)panic("cannot fail-close dynamic reserved memory allocation (%d)",error);
	mm_phy_map_require_complete();
}

void mm_fdt_alloc_reserved_memory(void){
	int rsv,r;
	if(unlikely(!fdt_address))return;
	if(unlikely(fdt_check_header(fdt_address)!=0))return;
	if(!mm_phy_map_capacity_active())
		fdt_clear_reserved_allocs(fdt_address);
	log_debug("scan dynamic reserved memory");
	if((rsv=of_path_offset(fdt_address,"/reserved-memory"))<0){
		log_debug("no reserved memory node");
		return;
	}
	if((r=fdt_first_subnode(fdt_address,rsv))>=0)do{
		uint64_t start,length,size,alignment,base;
		bool nomap;
		if(!fdt_is_enabled(fdt_address,r))continue;
		if(!fdt_get_reserved_alloc_with_parent(fdt_address,rsv,r,0,&start,&length,&size,&alignment))continue;
		nomap=fdt_getprop(fdt_address,r,"no-map",NULL)!=NULL;
		log_debug("allocate dynamic reserved memory node %d",r);
		for(int i=0;fdt_get_reserved_alloc_with_parent(fdt_address,rsv,r,i,&start,&length,&size,&alignment);i++){
			if(!mm_fdt_alloc_range(start,length,size,alignment,nomap,&base)){
				if(!nomap){
					log_warn("no free range for dynamic reserved memory %d",r);
					continue;
				}
				log_error("no safe range for dynamic reserved memory node %d allocation %d",r,i);
				mm_fdt_nomap_reservation_failed(ENOMEM);
				return;
			}
			if(mm_fdt_reserve_region(i,base,size,mm_fdt_reserved_flags(fdt_address,r))!=0){
				if(!nomap){
					log_warn("cannot reserve dynamic memory node %d",r);
					continue;
				}
				log_error("cannot reserve dynamic memory at 0x%"FMT_H64,base);
				mm_fdt_nomap_reservation_failed(ENOMEM);
				return;
			}
			if(mm_phy_map_capacity_active()||fdt_set_reserved_alloc(fdt_address,r,base,size))
				log_debug("reserved dynamic memory at 0x%"FMT_H64" size 0x%"FMT_H64,base,size);
			else{
				if(!nomap){
					log_warn("cannot retain dynamic memory node %d",r);
					continue;
				}
				log_error("cannot retain dynamic reserved region %d at 0x%"FMT_H64,r,base);
				mm_fdt_nomap_reservation_failed(ENOMEM);
				return;
			}
			break;
		}
	}while((r=fdt_next_subnode(fdt_address,r))>=0);
}

static void mm_fdt_add_reserved_mem(fdt fdt){
	mm_fdt_add_fdt_reserved(fdt);
	mm_fdt_add_reserved_region(fdt);
}

static bool mm_fdt_firmware_memory(void){
	FOREACH_INITDATA(INITDATA_MM_BOOT_MEMORY_SOURCE,item){
		const mm_boot_memory_source*source=item.data->value;
		if(!source||!source->scan)continue;
		int error=source->scan();
		if(error==ENOENT)continue;
		PANIC_IF(error,"firmware RAM source %s failed: %s",source->name,strerror(error));
		return true;
	}
	return false;
}

void mm_scan_memory_fdt(void){
	if(unlikely(!fdt_address))return;
	if(unlikely(fdt_check_header(fdt_address)!=0))return;
	/*
	 * Adopted before the firmware source was chosen (kernel_check_fdt()),
	 * where a bad one only made every page unusable: the boot can say why now.
	 */
	mm_unusable_init(true);
	if(!mm_fdt_firmware_memory())mm_fdt_add_avail_mem(fdt_address);
	mm_fdt_add_reserved_mem(fdt_address);
}

/*
 * RAM added after boot in parts (reusable pools given back piece by piece).
 * Neighbouring parts share one hotplug range when the hole between them is
 * small and nothing in the physical map lies there; the holes keep unused
 * descriptors and are never mapped or touched.
 */
#define HOTPLUG_SPAN_GAP SIZE_2MB

static size_t hotplug_unlisted;
static bool hotplug_unlisted_warned;

/* Maps the parts and hands them to the allocator as one range; mapped gives how many stay in parts. */
static size_t mm_fdt_hotplug_online(uintn_t base,uintn_t end,mm_page_hotplug_part*parts,size_t count,size_t*online){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	mm_page_hotplug*range;
	size_t mapped=0;
	size_t bytes=0;
	int r;
	range=mm_page_hotplug_register(base,end-base);
	if(unlikely(!range)){
		log_debug("cannot register hotplug memory 0x%"FMT_HN" - 0x%"FMT_HN": %s",base,end,strerr);
		return 0;
	}
	for(size_t i=0;i<count;i++){
		if(!mm_map_kernel_phy_block(parts[i].phys,parts[i].len,MEM_HEAP,flags)){
			log_debug("cannot map hotplug memory 0x%"FMT_HN": %s",parts[i].phys,strerr);
			continue;
		}
		parts[mapped]=parts[i];
		bytes+=parts[i].len;
		mapped++;
	}
	r=mapped?mm_page_hotplug_online_parts(range,parts,mapped):ENOENT;
	if(unlikely(r!=0)){
		log_debug("cannot online hotplug memory 0x%"FMT_HN": %s",base,strerror(r));
		mm_page_hotplug_unregister(range);
		return 0;
	}
	*online=mapped;
	return bytes;
}

static size_t mm_fdt_hotplug_span(mm_page_hotplug_part*parts,size_t count){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	size_t mapped=0;
	size_t bytes=mm_fdt_hotplug_online(parts[0].phys,parts[count-1].phys+parts[count-1].len,parts,count,&mapped);
	int r;
	/*
	 * The allocator needs no physical map entry for this RAM (kexec checks
	 * mm_physical_managed()). Touching parts take one entry together; the
	 * list goes into the map only while it leaves the entries kept for
	 * what registers later, and the rest stays allocator-only.
	 */
	for(size_t i=0;i<mapped;){
		size_t j=i+1;
		size_t len=parts[i].len;
		while(j<mapped&&parts[j].phys==parts[j-1].phys+parts[j-1].len)len+=parts[j++].len;
		if(mm_phy_map_room()<=MM_PHY_MAP_POST_UEFI_FREE_SLOTS){
			hotplug_unlisted+=mapped-i;
			break;
		}
		r=mm_add_phy_mem_simple("hotplug",MEM_HEAP,parts[i].phys,len,flags.num);
		if(unlikely(r!=0))
			log_error("hotplug memory 0x%"FMT_HN" is RAM missing from the physical map: %s",parts[i].phys,strerror(r));
		i=j;
	}
	return bytes;
}

/*
 * Add a stretch of RAM that nothing in the physical map claims, less the
 * pages a kexec handover marked unusable: as with a RAM bank at boot, one
 * range and one map entry cover it however many runs it is cut into, and an
 * unusable page in it is never mapped, allocated or offered to the next OS.
 */
size_t mm_hotplug_add_bank(uintn_t base,size_t len){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	mm_page_hotplug_part*parts;
	size_t count=0,mapped=0,wanted=0,bytes,run;
	uintn_t at;
	int r;
	if(!len||base%PAGE_SIZE||len%PAGE_SIZE||len>UINTN_MAX-base)return 0;
	for(at=base;(run=mm_usable_next(&at,base+len));at+=run)count++;
	/* RAM this scattered may hold no block for a list this long */
	if(!count||!(parts=vzalloc(count*sizeof(*parts))))return 0;
	count=0;
	for(at=base;(run=mm_usable_next(&at,base+len));at+=run){
		parts[count++]=(mm_page_hotplug_part){.phys=at,.len=run};
		wanted+=run;
	}
	bytes=mm_fdt_hotplug_online(base,base+len,parts,count,&mapped);
	vfree(parts);
	if(!bytes)return 0;
	if(bytes<wanted)
		log_warn("hotplug memory 0x%"FMT_HN": %"FMT_S" of %"FMT_S" bytes could not be mapped and stay unused",base,wanted-bytes,wanted);
	if((r=mm_add_phy_mem_simple("hotplug",MEM_HEAP,base,len,flags.num)))
		log_error("hotplug memory 0x%"FMT_HN" is RAM missing from the physical map: %s",base,strerror(r));
	return bytes;
}

/*
 * Add RAM given as sorted, apart, page-aligned parts that nothing in the
 * physical map claims: neighbours share a hotplug range across holes the
 * map leaves free. The parts are reordered in place. Gives the bytes added.
 */
size_t mm_hotplug_add_parts(mm_page_hotplug_part*parts,size_t count,size_t*spans){
	size_t unlisted=hotplug_unlisted;
	size_t added=0;
	size_t ranges=0;
	for(size_t i=0;i<count;){
		size_t j=i+1;
		while(j<count){
			uintn_t gap=parts[j-1].phys+parts[j-1].len;
			if(parts[j].phys-gap>HOTPLUG_SPAN_GAP)break;
			if(parts[j].phys>gap&&mm_phy_range_conflicts(gap,parts[j].phys-gap))break;
			j++;
		}
		added+=mm_fdt_hotplug_span(parts+i,j-i);
		ranges++;
		i=j;
	}
	if(spans)*spans=ranges;
	/* Once: pools released piece by piece later would repeat it for every piece. */
	if(hotplug_unlisted>unlisted&&!hotplug_unlisted_warned){
		hotplug_unlisted_warned=true;
		log_warn("hotplug memory: %"FMT_S" parts in use but not in the physical map, which keeps room for devices",
			hotplug_unlisted-unlisted);
	}else if(hotplug_unlisted>unlisted)
		log_debug("hotplug memory: %"FMT_S" more parts kept out of the physical map",hotplug_unlisted-unlisted);
	return added;
}
