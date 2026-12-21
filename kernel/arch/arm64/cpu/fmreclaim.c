/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * fmreclaim: take back the pages a kexec hand-over kept out of /memory.
 *
 * kexec-lkm (probe_list=1) supplies version 1 candidate runs through
 * /chosen "kexec-lkm,probe-version" (u32), "kexec-lkm,probe-entry-size"
 * (u32, 16), "kexec-lkm,probe-list" (u64 physical address), and
 * "kexec-lkm,probe-count" (u32). Each 16-byte
 * big-endian entry has address, page count, and kind; kind[7:0] is the page
 * kind and kind[15:8] is its source class. Only CPU-exclusive source class 1
 * is eligible; unknown, DMA, IOMMU, and firmware classes fail closed.
 * With fmreclaim=1, in one go at boot:
 *
 *  1. mm_fmreclaim_early(), at the end of mm_phy_init() (before any allocator
 *     is built from the map), reads and writes back the first word of every
 *     listed page through a Device alias with the exception fixup: a page
 *     lent to another VM is gone from our stage-2 and aborts recoverably
 *     (ESR 0x96000010), a read-only share aborts the write. Accessible runs
 *     are registered as MEM_RESERVED before an address pattern is written
 *     through a Normal non-cacheable alias covering only them (no speculative
 *     access can reach a lent neighbour). Page metadata covers those PFNs,
 *     but the boot pool and heap never consume them before verification.
 *  2. mm_fmreclaim_hold(), right after mm_mem_init(), leaves the reservations
 *     in place; no allocator claim is possible for them.
 *  3. At PROBE_INIT (the boot so far is the window) the pattern is checked
 *     through the linear map: every clean run is released to the allocator, a
 *     run a device still wrote to across the jump stays claimed for good.
 *
 * Inert unless fmreclaim=1 is on the command line and the list is present.
 */
#define TAG "fmreclaim"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/core/boot-info.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/tlb.h>
#include<kernel/mm/page.h>
#include<kernel/mm/page-range.h>
#include<kernel/mm/unusable.h>
#include<probe-access.h>
#include<arch/arm64/mmu.h>
#include"mmu/mmu-private.h"
#include"fmreclaim-internal.h"

#define FMP_PAGE      UINT64_C(4096)
#define FMP_SEED      UINT64_C(0x9e3779b97f4a7c15)
#define FMP_MAX_LINES 32
#define FMP_MAP_MAX   (UINT64_C(64)<<20)
/* The boot metadata table is shared by ordinary RAM and recovered runs. */
#define FMP_MAX_RUNS  MM_PAGE_BOOT_MAX_RANGES

static const char*const fmp_kind_name[FMP_KINDS]={
	"invalid","reserved","ref0","typed","compound","file","anon","kernel","pinned","safe",
};

static const char*const fmp_stat_name[FMP_STATS]={"total","skipped","lent","read-only","device-written","clean"};

static uint32_t fmreclaim_on;

REGISTER_CMDLINE(fmreclaim){
	.key="fmreclaim=",.type=cmd_cb_unsigned,
	.target.uint32=&fmreclaim_on,.val_len=sizeof(fmreclaim_on),
	.min.uint32=0,.max.uint32=1,
};

/*
 * Before mm_mem_init() there is no vmalloc: scratch windows at the top of the
 * vmalloc range, mapped and unmapped around each use (vmalloc hands out from
 * the bottom and finds them unmapped later).  Three, used LIFO: the list,
 * the probe alias, and the pattern alias inside it.
 */
#define FMP_SLOTS 3
#define FMP_SCRATCH(slot) (VIRT_VMALLOC_END-(uintn_t)((slot)+1)*FMP_MAP_MAX)
static unsigned fmp_slots_used;

static memory_map_flags fmp_map_flags(mem_type type){
	return (memory_map_flags){
		.num=MEM_FLAG_RW|((type==MEM_FIRMWARE||type==MEM_RESERVED)?
			MEM_FLAG_UNCACHED:0),
	};
}

static void*fmp_map(uint64_t addr,uint64_t len,mem_type type){
	memory_map_flags f=fmp_map_flags(type);
	uintn_t va;
	if(len>FMP_MAP_MAX||fmp_slots_used==FMP_SLOTS)return NULL;
	va=FMP_SCRATCH(fmp_slots_used);
	if(mm_map_virt_to_phy(va,addr,len,type,f)!=0){
		(void)mm_unmap_virt(va,len);
		arch_flush_tlb_all();
		return NULL;
	}
	fmp_slots_used++;
	return (void*)va;
}

static void fmp_unmap(void*va,uint64_t len){
	(void)mm_unmap_virt((uintn_t)va,len);
	arch_flush_tlb_all();
	fmp_slots_used--;
}

static bool fmp_conflicts(uint64_t addr,uint64_t len){
	return mm_phy_range_conflicts(addr,(size_t)len);
}

static int fmp_add_memory(uint64_t addr,uint64_t len,mem_type type){
	if(type!=MEM_RESERVED)return EINVAL;
	return mm_add_phy_mem_simple("fmreclaim",MEM_RESERVED,addr,len,MEM_FLAG_RW);
}

static bool fmp_fdt_has_iommu(void){
	int depth=0,node=-1;
	if(!fdt_address||fdt_check_header(fdt_address))return true;
	while((node=fdt_next_node(fdt_address,node,&depth))>=0){
		int len;
		const void*prop=fdt_getprop(fdt_address,node,"iommus",&len);
		if(prop||(len<0&&len!=-FDT_ERR_NOTFOUND))return true;
		prop=fdt_getprop(fdt_address,node,"iommu-map",&len);
		if(prop||(len<0&&len!=-FDT_ERR_NOTFOUND))return true;
		const char*compatible=fdt_getprop(fdt_address,node,"compatible",&len);
		if(!compatible&&len<0&&len!=-FDT_ERR_NOTFOUND)return true;
		for(int off=0;compatible&&off<len;){
			const char*end=memchr(compatible+off,0,(size_t)(len-off));
			if(!end)return true;
			if(strstr(compatible+off,"smmu")||strstr(compatible+off,"iommu"))return true;
			off=(int)(end-compatible)+1;
		}
	}
	return node==-FDT_ERR_NOTFOUND?false:true;
}

static int fmp_smmu_check(uint64_t addr,uint64_t len){
	(void)addr;
	(void)len;
	if(boot_info.source==BOOT_SOURCE_ACPI)return ENOTSUP;
	if(fmp_fdt_has_iommu())return ENOTSUP;
	return 0;
}

static void fmp_clean_invalidate(void*alias,uint64_t len){
	cache_wb_inv_data(alias,len);
}

static const fmp_ops fmp_hardware={
	.map=fmp_map,
	.unmap=fmp_unmap,
	.clean_invalidate=fmp_clean_invalidate,
	.read=arm64_probe_read64,
	.write=arm64_probe_write64,
	.conflicts=fmp_conflicts,
	.chunk=FMP_MAP_MAX,
	.add=fmp_add_memory,
	.smmu_check=fmp_smmu_check,
};
static const fmp_ops*fmp_hw=&fmp_hardware;

static uint64_t fmp_stat[FMP_STATS][FMP_KINDS];
static struct fmp_run*fmp_runs;
static size_t fmp_nruns,fmp_capruns;
static bool fmp_capacity_overflow;
static memory_map fmp_projected_map[MEM_MAP_MAX];
static const struct fmp_ent*fmp_test_entries;
static size_t fmp_test_count;
static mm_page_range*(*fmp_claim)(const mm_page_range_request*)=mm_page_range_alloc;
static size_t(*fmp_quarantine)(uintn_t,size_t)=mm_page_range_quarantine;

static inline uint64_t fmp_word(uint64_t phys){
	return phys*FMP_SEED^UINT64_C(0x3c3c3c3cc3c3c3c3);
}

uint64_t fmreclaim_pattern(uint64_t phys){
	return fmp_word(phys);
}

unsigned fmreclaim_pattern_mair_for_test(uint64_t phys){
	uint8_t level=0;
	table_desc*item;
	unsigned mair=UINT32_MAX;
	void*alias=fmp_map(phys,FMP_PAGE,MEM_RESERVED);
	if(!alias)return mair;
	item=mmu_lookup_map((uintn_t)alias,&level);
	if(item&&item->valid&&level==3&&item->type==TABLE_DESC_BLOCK_L3)
		mair=item->block.mair_index;
	fmp_unmap(alias,FMP_PAGE);
	return mair;
}

int fmreclaim_add_reserved_for_test(uint64_t addr,uint64_t len){
	return fmp_add_memory(addr,len,MEM_RESERVED);
}

static unsigned long long fmp_mib(uint64_t pages){
	return (unsigned long long)(pages*FMP_PAGE>>20);
}

/* A run of pages with one outcome: log it (bounded) for the record. */
static void fmp_log_run(const char*what,unsigned*lines,uint64_t addr,uint64_t pages,uint32_t kind){
	if(!pages||*lines>=FMP_MAX_LINES)return;
	(*lines)++;
	log_debug("%s: %#llx +%llu pages (%s)",what,
		(unsigned long long)addr,(unsigned long long)pages,fmp_kind_name[kind]);
}

/* Normal non-cacheable alias: device writes are seen, nothing is speculated past it. */
static bool fmp_fill(uint64_t addr,uint32_t pages){
	bool complete=true;
	for(uint64_t off=0;off<(uint64_t)pages*FMP_PAGE;off+=fmp_hw->chunk){
		uint64_t len=MIN(fmp_hw->chunk,(uint64_t)pages*FMP_PAGE-off);
		volatile uint64_t*w=fmp_hw->map(addr+off,len,MEM_RESERVED);
		if(!w){
			log_error("cannot map %#llx for the pattern",(unsigned long long)(addr+off));
			complete=false;
			continue;
		}
		/* The range may be absent from the linear map until registration. */
		if(!fmp_hw->clean_invalidate){
			fmp_hw->unmap((void*)w,len);
			complete=false;
			continue;
		}
		/* Clean old cacheable aliases through this mapped PA before the pattern write. */
		fmp_hw->clean_invalidate((void*)w,len);
		for(uint64_t i=0;i<len/8;i++)w[i]=fmp_word(addr+off+i*8);
		__asm__ volatile("dsb sy":::"memory");
		fmp_hw->unmap((void*)w,len);
	}
	return complete;
}

bool fmreclaim_pattern_fill_for_test(uint64_t phys){
	return fmp_fill(phys,1);
}

bool fmreclaim_pattern_check_for_test(uint64_t phys){
	volatile uint64_t*w=(volatile uint64_t*)(uintn_t)(phys+VIRT_MEMORY_START);
	fmp_check_clean((void*)w,FMP_PAGE);
	for(size_t i=0;i<FMP_PAGE/sizeof(*w);i++)
		if(w[i]!=fmp_word(phys+i*sizeof(*w)))return false;
	return true;
}

/*
 * Record each accessible run without merging across a probe hole. Patterning
 * waits until the run is registered as MEM_RESERVED in mm_fmreclaim_early().
 */
static void fmp_add_run(uint64_t addr,uint32_t pages,uint32_t kind){
	if(fmp_nruns){
		struct fmp_run*last=&fmp_runs[fmp_nruns-1];
		if(last->kind==kind&&last->pages<=UINT32_MAX-pages&&
			last->addr+(uint64_t)last->pages*FMP_PAGE==addr){
			last->pages+=pages;
			return;
		}
	}
	if(fmp_nruns==fmp_capruns){
		fmp_stat[FMP_SKIP][kind]+=pages;
		fmp_capacity_overflow=true;
		return;
	}
	fmp_runs[fmp_nruns++]=(struct fmp_run){
		.addr=addr,.pages=pages,.kind=kind,.held=NULL,
		.unverified=false,.reserved=false,.metadata=false,
	};
}

/* Probe every page of one list entry. */
static void fmp_probe_ent(const struct fmp_ent*e,unsigned*lent_lines){
	uint64_t len=(uint64_t)e->pages*FMP_PAGE;
	uint64_t lent_start=0,lent_pages=0,run_start=0;
	uint32_t run_pages=0,kind=FMP_ENTRY_KIND(e->kind);
	uint32_t source=FMP_ENTRY_SOURCE(e->kind);
	if(kind>=FMP_KINDS)kind=0;
	fmp_stat[FMP_TOTAL][kind]+=e->pages;
	if(source!=FMP_SOURCE_CPU_EXCLUSIVE){
		fmp_stat[FMP_SKIP][kind]+=e->pages;
		return;
	}
	if(!fmp_hw->smmu_check||fmp_hw->smmu_check(e->addr,len)!=0){
		fmp_stat[FMP_SKIP][kind]+=e->pages;
		return;
	}
	if(fmp_hw->conflicts(e->addr,len)){
		fmp_stat[FMP_SKIP][kind]+=e->pages;
		return;
	}
	for(uint64_t off=0;off<len;off+=fmp_hw->chunk){
		uint64_t mlen=MIN(fmp_hw->chunk,len-off);
		uint8_t*va=fmp_hw->map(e->addr+off,mlen,MEM_MMIO);
		if(!va){
			/* Nothing here was probed: no run, lent or accessible, may reach across it. */
			fmp_stat[FMP_SKIP][kind]+=mlen/FMP_PAGE;
			fmp_log_run("lent",lent_lines,lent_start,lent_pages,kind);
			lent_pages=0;
			if(run_pages)fmp_add_run(run_start,run_pages,kind);
			run_pages=0;
			continue;
		}
		for(uint64_t pg=0;pg<mlen/FMP_PAGE;pg++){
			uint64_t phys=e->addr+off+pg*FMP_PAGE,v=0;
			volatile uint64_t*p=(volatile uint64_t*)(va+pg*FMP_PAGE);
			int st=fmp_hw->read(p,&v)?FMP_LENT:fmp_hw->write(p,v)?FMP_RO:-1;
			if(st>=0){
				fmp_stat[st][kind]++;
				if(st==FMP_LENT){
					if(!lent_pages)lent_start=phys;
					lent_pages++;
				}
				if(run_pages)fmp_add_run(run_start,run_pages,kind);
				run_pages=0;
				continue;
			}
			fmp_log_run("lent",lent_lines,lent_start,lent_pages,kind);
			lent_pages=0;
			if(!run_pages)run_start=phys;
			run_pages++;
		}
		fmp_hw->unmap(va,mlen);
	}
	fmp_log_run("lent",lent_lines,lent_start,lent_pages,kind);
	if(run_pages)fmp_add_run(run_start,run_pages,kind);
}

static bool fmp_probe_begin(struct fmp_run*storage,size_t cap){
	if(!cap)return false;
	fmp_nruns=0;
	fmp_capruns=cap;
	fmp_capacity_overflow=false;
	memset(fmp_stat,0,sizeof(fmp_stat));
	if(storage){
		fmp_runs=storage;
		memset(fmp_runs,0,cap*sizeof(*fmp_runs));
		return true;
	}
	if(fmp_runs)free(fmp_runs);
	if(!(fmp_runs=malloc(cap*sizeof(*fmp_runs)))){
		log_error("no room for %zu runs",cap);
		fmp_capruns=0;
		return false;
	}
	memset(fmp_runs,0,cap*sizeof(*fmp_runs));
	return true;
}

static size_t fmp_run_capacity(void){
	memory_map item;
	size_t available=0,map_count=mm_get_phy_map_count();
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_AVAILABLE,i);i++)
		if(item.flags.bits.readable&&item.flags.bits.writable)available++;
	if(map_count+MM_PHY_MAP_POST_UEFI_FREE_SLOTS>=MEM_MAP_MAX||
		available>=MM_PAGE_BOOT_MAX_RANGES)return 0;
	return MIN((size_t)FMP_MAX_RUNS,
		MIN((size_t)MEM_MAP_MAX-map_count-MM_PHY_MAP_POST_UEFI_FREE_SLOTS,
		(size_t)MM_PAGE_BOOT_MAX_RANGES-available));
}

static size_t fmp_capacity_limit(void){
	size_t map_count=0,accepted=0,available;
	memory_map item;
	while(map_count<MEM_MAP_MAX&&mm_get_phy_map_item(&item,MEM_UNKNOWN,map_count))
		fmp_projected_map[map_count++]=item;
	for(size_t i=0;i<fmp_nruns;i++){
		struct fmp_run*r=&fmp_runs[i];
		memory_map incoming={
			.base=r->addr,.size=(uint64_t)r->pages*FMP_PAGE,
			.type=MEM_RESERVED,.flags={.num=MEM_FLAG_RW},
		};
		strlcpy(incoming.name,"fmreclaim",sizeof(incoming.name));
		if(!r->pages||mm_phy_map_try_insert(fmp_projected_map,&map_count,
			MEM_MAP_MAX,&incoming,false))break;
		available=0;
		for(size_t j=0;j<map_count;j++)
			if(fmp_projected_map[j].type==MEM_AVAILABLE)available++;
		if(available+accepted+1U>MM_PAGE_BOOT_MAX_RANGES)break;
		accepted++;
	}
	return accepted;
}

static bool fmp_capacity_preflight(void){
	size_t cap=fmp_capacity_limit();
	if(fmp_nruns<=cap)return true;
	fmp_nruns=cap;
	fmp_capacity_overflow=true;
	return false;
}

size_t fmreclaim_capacity_for_test(struct fmp_run*runs,size_t count){
	struct fmp_run*saved_runs=fmp_runs;
	size_t saved_n=fmp_nruns,saved_cap=fmp_capruns,result;
	bool saved_overflow=fmp_capacity_overflow;
	if(!runs||!count)return 0;
	fmp_runs=runs,fmp_nruns=count,fmp_capruns=count;
	fmp_capacity_overflow=false;
	(void)fmp_capacity_preflight();
	result=fmp_nruns;
	fmp_runs=saved_runs,fmp_nruns=saved_n,fmp_capruns=saved_cap;
	fmp_capacity_overflow=saved_overflow;
	return result;
}

/* Probe a list of entries; capacity-map preflight must not probe or pattern pages. */
static uint32_t fmp_wire_u32(const volatile uint8_t*p){
	return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];
}

static uint64_t fmp_wire_u64(const volatile uint8_t*p){
	return (uint64_t)fmp_wire_u32(p)<<32|fmp_wire_u32(p+4);
}

static bool fmp_probe_entries(const volatile struct fmp_ent*entries,size_t count,
	struct fmp_run*storage,size_t cap,bool wire){
	uint64_t done=0,mark=0;
	unsigned lent_lines=0;
	if(!entries||!count)return false;
	if(!fmp_probe_begin(storage,cap))return false;
	for(uint32_t i=0;i<count;i++){
		struct fmp_ent e;
		if(wire){
			const volatile uint8_t*p=(const volatile uint8_t*)&entries[i];
			e=(struct fmp_ent){
				.addr=fmp_wire_u64(p),
				.pages=fmp_wire_u32(p+8),
				.kind=fmp_wire_u32(p+12),
			};
		}else e=entries[i];
		if(done>=mark){
			log_debug("probe: %llu MiB, now %#llx +%u pages (%s)",
				(unsigned long long)(done>>20),(unsigned long long)e.addr,
				e.pages,fmp_kind_name[FMP_ENTRY_KIND(e.kind)<FMP_KINDS?
					FMP_ENTRY_KIND(e.kind):0]);
			mark+=UINT64_C(1)<<30;
		}
		fmp_probe_ent(&e,&lent_lines);
		done+=(uint64_t)e.pages*FMP_PAGE;
	}
	if(fmp_capacity_overflow)
		log_warn("run limit %zu reached; additional candidate pages stay quarantined",fmp_capruns);
	log_debug("probed %llu MiB, %zu accessible runs patterned%s",
		(unsigned long long)(done>>20),fmp_nruns,
		fmp_nruns==fmp_capruns?" (run table full, the rest stays out)":"");
	return true;
}

static bool fmp_early_ready(void){
	return !mm_phy_map_capacity_active();
}

/* Probe every listed page; accessible runs are recorded and get the pattern. */
static bool fmp_probe_all(void){
	const void*prop;
	uint64_t list_phys;
	uint32_t count;
	uint32_t entry_size;
	size_t list_len;
	volatile struct fmp_ent*list;
	bool result;
	int chosen,len;
	if(fmp_test_entries){
		size_t cap=fmp_run_capacity();
		if(!cap)log_warn("no run metadata capacity; candidate pages stay quarantined");
		return fmp_probe_entries(fmp_test_entries,fmp_test_count,NULL,
			MIN(fmp_test_count,cap),false);
	}
	if(!fdt_address)return false;
	if((chosen=fdt_path_offset(fdt_address,"/chosen"))<0)return false;
	if(!(prop=fdt_getprop(fdt_address,chosen,FMP_PROBE_VERSION_PROP,&len))||len!=4||
		fdt32_to_cpu(*(const fdt32_t*)prop)!=FMP_PROBE_VERSION)return false;
	if(!(prop=fdt_getprop(fdt_address,chosen,FMP_PROBE_LIST_PROP,&len))||len!=8)return false;
	list_phys=fdt64_to_cpu(*(const fdt64_t*)prop);
	if(!(prop=fdt_getprop(fdt_address,chosen,FMP_PROBE_COUNT_PROP,&len))||len!=4)return false;
	count=fdt32_to_cpu(*(const fdt32_t*)prop);
	if(!(prop=fdt_getprop(fdt_address,chosen,FMP_PROBE_ENTRY_SIZE_PROP,&len))||
		len!=4||fdt32_to_cpu(*(const fdt32_t*)prop)!=sizeof(*list))return false;
	entry_size=fdt32_to_cpu(*(const fdt32_t*)prop);
	list_len=round_up((size_t)count*entry_size,FMP_PAGE);
	log_debug("list %u entries at %#llx",count,(unsigned long long)list_phys);
	if(!count||list_len>FMP_MAP_MAX)return false;
	size_t cap=fmp_run_capacity();
	if(!cap){
		log_warn("no run metadata capacity; candidate pages stay quarantined");
		return false;
	}
	/* The list sits outside our memory map: read it in place through Device memory. */
	if(!(list=fmp_hw->map(list_phys,list_len,MEM_MMIO))){
		log_error("cannot map the list");
		return false;
	}
	result=fmp_probe_entries(list,count,NULL,MIN((size_t)count,cap),true);
	fmp_hw->unmap((void*)list,list_len);
	__asm__ volatile("dsb sy":::"memory");
	return result;
}

static void fmp_report(void){
	uint64_t sum[FMP_STATS]={0};
	for(unsigned k=0;k<FMP_KINDS;k++){
		if(!fmp_stat[FMP_TOTAL][k])continue;
		log_debug("%-8s total %llu MiB: skipped %llu, lent %llu, read-only %llu, device-written %llu, clean %llu MiB",
			fmp_kind_name[k],fmp_mib(fmp_stat[FMP_TOTAL][k]),
			fmp_mib(fmp_stat[FMP_SKIP][k]),fmp_mib(fmp_stat[FMP_LENT][k]),
			fmp_mib(fmp_stat[FMP_RO][k]),fmp_mib(fmp_stat[FMP_DIRTY][k]),
			fmp_mib(fmp_stat[FMP_CLEAN][k]));
	}
	for(unsigned s=0;s<FMP_STATS;s++)for(unsigned k=0;k<FMP_KINDS;k++)sum[s]+=fmp_stat[s][k];
	log_debug("total %llu MiB: %s %llu, %s %llu, %s %llu, %s %llu, %s %llu MiB",
		fmp_mib(sum[FMP_TOTAL]),
		fmp_stat_name[FMP_SKIP],fmp_mib(sum[FMP_SKIP]),fmp_stat_name[FMP_LENT],fmp_mib(sum[FMP_LENT]),
		fmp_stat_name[FMP_RO],fmp_mib(sum[FMP_RO]),fmp_stat_name[FMP_DIRTY],fmp_mib(sum[FMP_DIRTY]),
		fmp_stat_name[FMP_CLEAN],fmp_mib(sum[FMP_CLEAN]));
}

/* Called at the end of mm_phy_init(): the map has every reservation, nothing is built from it yet. */
void mm_fmreclaim_early(void){
	uint64_t added=0;
	if(!fmreclaim_on||!fmp_early_ready()||!fmp_probe_all())return;
	if(!fmp_capacity_preflight())
		log_warn("probe metadata capacity reached; additional candidate pages stay quarantined");
	for(size_t i=0;i<fmp_nruns;i++){
		struct fmp_run*r=&fmp_runs[i];
		int result=fmp_hw->add?
			fmp_hw->add(r->addr,(uint64_t)r->pages*FMP_PAGE,MEM_RESERVED):
			fmp_add_memory(r->addr,(uint64_t)r->pages*FMP_PAGE,MEM_RESERVED);
		if(result){
			r->pages=0;	/* not in the map: nothing to hold or release */
			continue;
		}
		r->reserved=true;
		r->metadata=false;
		added+=r->pages;
		(void)fmp_fill(r->addr,r->pages);
	}
	log_debug("%llu MiB in %zu runs added to the memory map",fmp_mib(added),fmp_nruns);
}

size_t mm_fmreclaim_metadata_ranges(mm_fmreclaim_range*ranges,size_t cap){
	size_t count=0;
	if(!ranges||!cap){
		for(size_t i=0;i<fmp_nruns;i++)fmp_runs[i].metadata=false;
		return 0;
	}
	for(size_t i=0;i<fmp_nruns;i++){
		struct fmp_run*r=&fmp_runs[i];
		r->metadata=false;
		if(!r->reserved||!r->pages)continue;
		if(count&&ranges[count-1].base+ranges[count-1].size==r->addr){
			ranges[count-1].size+=(size_t)r->pages*FMP_PAGE;
			r->metadata=true;
			continue;
		}
		if(count==cap){
			fmp_capacity_overflow=true;
			log_warn("boot metadata capacity reached; recovered pages stay quarantined");
			continue;
		}
		ranges[count++]=(mm_fmreclaim_range){
			.base=r->addr,.size=(size_t)r->pages*FMP_PAGE,
		};
		r->metadata=true;
	}
	return count;
}

size_t fmreclaim_metadata_for_test(struct fmp_run*run,
	mm_fmreclaim_range*ranges,size_t cap){
	struct fmp_run*saved_runs=fmp_runs;
	size_t saved_n=fmp_nruns,saved_cap=fmp_capruns,count;
	if(!run||!ranges||!cap)return 0;
	fmp_runs=run,fmp_nruns=1,fmp_capruns=1;
	count=mm_fmreclaim_metadata_ranges(ranges,cap);
	fmp_runs=saved_runs,fmp_nruns=saved_n,fmp_capruns=saved_cap;
	return count;
}

/* Claim every run, quarantining free pages when an exact claim cannot be made. */
static void fmp_hold_runs(void){
	uint64_t held=0,missed=0;
	for(size_t i=0;i<fmp_nruns;i++){
		struct fmp_run*r=&fmp_runs[i];
		mm_page_range_request req={
			.pages=r->pages,.minimum=r->addr,
			.maximum=r->addr+(uint64_t)r->pages*FMP_PAGE-1,
			.alignment_pages=1,.policy=MM_PAGE_RANGE_EXACT,
		};
		if(!r->pages||r->held)continue;
		if((r->held=fmp_claim(&req)))held+=r->pages;
		else {
			r->unverified=true;
			missed+=r->pages;
			(void)fmp_quarantine(r->addr,r->pages);
		}
	}
	log_debug("holding %llu MiB until checked, %llu MiB pending verification",
		fmp_mib(held),fmp_mib(missed));
}

/* Called right after mm_mem_init(): MEM_RESERVED already keeps the runs out of use. */
void mm_fmreclaim_hold(void){
	if(fmreclaim_on)log_debug("fmreclaim runs remain reserved until PROBE_INIT");
}

static bool fmp_promote_run(struct fmp_run*r){
	uint64_t len=(uint64_t)r->pages*FMP_PAGE;
	if(mm_unusable_release(r->addr,(size_t)len))return false;
	if(mm_phy_promote_reserved(r->addr,(size_t)len,"fmreclaim",MEM_HEAP,MEM_FLAG_RW))
		return false;
	/* Metadata for this range was reserved before mm_page_init(). */
	mm_page_add_range(r->addr,(size_t)len);
	r->reserved=false;
	return true;
}

/* The boot so far was the window: release every run whose pattern held. */
static int fmp_reclaim_check(void){
	uint64_t freed=0,kept=0;
	unsigned lines=0;
	if(!fmreclaim_on||!fmp_nruns)return 0;
	for(size_t i=0;i<fmp_nruns;i++){
		struct fmp_run*r=&fmp_runs[i];
		uint64_t len=(uint64_t)r->pages*FMP_PAGE,bad=0;
		uint64_t clean_start=0;
		uint64_t checked;
		size_t clean_pages=0,quarantined=0,released=0;
		bool unverified=r->unverified;
		volatile uint64_t*w;
		if(!r->held&&!r->unverified&&!r->reserved)continue;
		if(r->reserved&&!r->metadata)continue;
		w=(volatile uint64_t*)(uintn_t)(r->addr+VIRT_MEMORY_START);
		/* Claimed runs are safe to inspect as a whole. Unverified runs may
		 * contain live boot allocations, so only inspect quarantined pages. */
		if(r->held||r->reserved)fmp_check_clean((void*)w,len);
		if(r->reserved&&(!fmp_hw->smmu_check||fmp_hw->smmu_check(r->addr,len)!=0)){
			fmp_stat[FMP_SKIP][r->kind]+=r->pages;
			kept+=r->pages;
			continue;
		}
		for(uint64_t pg=0;pg<r->pages;pg++){
			uint64_t phys=r->addr+pg*FMP_PAGE;
			bool changed=false;
			bool quarantined_page=false;
			if(r->unverified){
				quarantined_page=mm_page_range_is_quarantined(phys);
				if(!quarantined_page){
					if(clean_pages){
						released+=mm_page_range_release_quarantine(clean_start,clean_pages);
						clean_pages=0;
					}
					continue;
				}
				/* Preserve any dirty coherent write before reading DRAM. */
				fmp_check_clean((void*)(w+pg*FMP_PAGE/8),FMP_PAGE);
				quarantined++;
			}
			for(uint64_t j=0;j<FMP_PAGE/8;j++)if(w[pg*FMP_PAGE/8+j]!=fmp_word(phys+j*8)){
				if(!bad&&lines<FMP_MAX_LINES){
					lines++;
					log_debug("%#llx +%u pages (%s) changed at %#llx, kept out",
						(unsigned long long)r->addr,r->pages,fmp_kind_name[r->kind],
						(unsigned long long)(phys+j*8));
				}
				bad++;
				changed=true;
				break;
			}
			if(r->unverified){
				if(quarantined_page&&!changed){
					if(!clean_pages)clean_start=phys;
					clean_pages++;
					continue;
				}
				if(clean_pages){
					released+=mm_page_range_release_quarantine(clean_start,clean_pages);
					clean_pages=0;
				}
			}
		}
		if(clean_pages)
			released+=mm_page_range_release_quarantine(clean_start,clean_pages);
		checked=unverified?quarantined:r->pages;
		fmp_stat[bad?FMP_DIRTY:FMP_CLEAN][r->kind]+=checked;
		if(unverified&&released>=quarantined)
			r->unverified=false;
		if(bad){
			if(unverified)freed+=released;
			kept+=unverified?bad:r->pages;
			continue;	/* changed pages stay quarantined or claimed */
		}
		if(r->reserved){
			if(!fmp_promote_run(r)){
				kept+=r->pages;
				continue;
			}
			freed+=r->pages;
			continue;
		}
		if(r->held){
			mm_page_range_unref(r->held);
			r->held=NULL;
		}
		freed+=unverified?released:r->pages;
	}
	fmp_report();
	/* The one line at the board's loglevel; a device that wrote across the jump is worth a warning. */
	if(kept)log_warn("reclaimed %llu MiB of a kexec hand-over; %llu MiB a device wrote stay out",
		fmp_mib(freed),fmp_mib(kept));
	else log_info("reclaimed %llu MiB of a kexec hand-over",fmp_mib(freed));
	return 0;
}

size_t fmreclaim_probe_for_test(const fmp_ops*ops,const struct fmp_ent*entry,
	struct fmp_run*runs,size_t cap,uint64_t stat[FMP_STATS][FMP_KINDS]){
	const fmp_ops*hw=fmp_hw;
	struct fmp_run*saved_runs=fmp_runs;
	size_t saved_n=fmp_nruns,saved_cap=fmp_capruns,n;
	uint64_t saved_stat[FMP_STATS][FMP_KINDS];
	if(!ops||!entry||!runs||!stat||!ops->chunk||ops->chunk%FMP_PAGE)return 0;
	memcpy(saved_stat,fmp_stat,sizeof(saved_stat));
	memset(stat,0,sizeof(fmp_stat));
	fmp_hw=ops;
	if(fmp_early_ready()&&fmp_probe_entries(entry,1,runs,cap,false)){
		n=fmp_nruns;
		for(size_t i=0;i<n;i++)
			(void)fmp_fill(fmp_runs[i].addr,fmp_runs[i].pages);
		memcpy(stat,fmp_stat,sizeof(fmp_stat));
	}else n=0;
	memcpy(fmp_stat,saved_stat,sizeof(saved_stat));
	fmp_hw=hw,fmp_runs=saved_runs,fmp_nruns=saved_n,fmp_capruns=saved_cap;
	return n;
}

int fmreclaim_hold_for_test(const fmp_ops*ops,struct fmp_run*runs,size_t count){
	mm_page_range*(*saved_claim)(const mm_page_range_request*)=fmp_claim;
	size_t(*saved_quarantine)(uintn_t,size_t)=fmp_quarantine;
	struct fmp_run*saved_runs=fmp_runs;
	size_t saved_n=fmp_nruns,saved_cap=fmp_capruns;
	if(!ops||!runs||!count||!ops->claim||!ops->quarantine)return EINVAL;
	fmp_claim=ops->claim;
	fmp_quarantine=ops->quarantine;
	fmp_runs=runs;
	fmp_nruns=count;
	fmp_capruns=count;
	fmp_hold_runs();
	fmp_claim=saved_claim;
	fmp_quarantine=saved_quarantine;
	fmp_runs=saved_runs;
	fmp_nruns=saved_n;
	fmp_capruns=saved_cap;
	return 0;
}

size_t fmreclaim_early_for_test(const fmp_ops*ops,
	const struct fmp_ent*entries,size_t count,struct fmp_run*runs,size_t cap,
	uint64_t stat[FMP_STATS][FMP_KINDS]){
	const fmp_ops*saved_hw=fmp_hw;
	struct fmp_run*saved_runs=fmp_runs;
	size_t saved_n=fmp_nruns,saved_cap=fmp_capruns,n;
	const struct fmp_ent*saved_entries=fmp_test_entries;
	size_t saved_count=fmp_test_count;
	uint64_t saved_stat[FMP_STATS][FMP_KINDS];
	uint32_t saved_on=fmreclaim_on;
	if(!ops||!entries||!count||!runs||!cap||!stat)return 0;
	memcpy(saved_stat,fmp_stat,sizeof(saved_stat));
	fmp_hw=ops;
	fmp_runs=NULL,fmp_nruns=0,fmp_capruns=0;
	fmp_test_entries=entries,fmp_test_count=count;
	memzero(fmp_stat,sizeof(fmp_stat));
	fmreclaim_on=1;
	mm_fmreclaim_early();
	n=MIN(fmp_nruns,cap);
	memzero(runs,cap*sizeof(*runs));
	if(n)memcpy(runs,fmp_runs,n*sizeof(*runs));
	memcpy(stat,fmp_stat,sizeof(fmp_stat));
	if(fmp_runs)free(fmp_runs);
	fmp_hw=saved_hw;
	fmp_runs=saved_runs,fmp_nruns=saved_n,fmp_capruns=saved_cap;
	fmp_test_entries=saved_entries,fmp_test_count=saved_count;
	memcpy(fmp_stat,saved_stat,sizeof(fmp_stat));
	fmreclaim_on=saved_on;
	return n;
}

size_t fmreclaim_fdt_for_test(const fmp_ops*ops,const void*tree,
	struct fmp_run*runs,size_t cap,uint64_t stat[FMP_STATS][FMP_KINDS]){
	const fmp_ops*saved_hw=fmp_hw;
	struct fmp_run*saved_runs=fmp_runs;
	size_t saved_n=fmp_nruns,saved_cap=fmp_capruns,n;
	const struct fmp_ent*saved_entries=fmp_test_entries;
	size_t saved_count=fmp_test_count;
	void*saved_tree=fdt_address;
	uint64_t saved_stat[FMP_STATS][FMP_KINDS];
	uint32_t saved_on=fmreclaim_on;
	if(!ops||!tree||!runs||!cap||!stat)return 0;
	memcpy(saved_stat,fmp_stat,sizeof(saved_stat));
	fmp_hw=ops;
	fmp_runs=NULL,fmp_nruns=0,fmp_capruns=0;
	fmp_test_entries=NULL,fmp_test_count=0;
	fdt_address=(void*)tree;
	memzero(fmp_stat,sizeof(fmp_stat));
	fmreclaim_on=1;
	mm_fmreclaim_early();
	n=MIN(fmp_nruns,cap);
	memzero(runs,cap*sizeof(*runs));
	if(n)memcpy(runs,fmp_runs,n*sizeof(*runs));
	memcpy(stat,fmp_stat,sizeof(fmp_stat));
	if(fmp_runs)free(fmp_runs);
	fmp_hw=saved_hw;
	fmp_runs=saved_runs,fmp_nruns=saved_n,fmp_capruns=saved_cap;
	fmp_test_entries=saved_entries,fmp_test_count=saved_count;
	fdt_address=saved_tree;
	memcpy(fmp_stat,saved_stat,sizeof(saved_stat));
	fmreclaim_on=saved_on;
	return n;
}

int fmreclaim_probe_repeat_for_test(const fmp_ops*ops,
	const struct fmp_ent*entries,size_t count,struct fmp_run*runs,size_t cap,
	size_t counts[4]){
	const fmp_ops*saved_hw=fmp_hw;
	struct fmp_run*saved_runs=fmp_runs;
	size_t saved_n=fmp_nruns,saved_cap=fmp_capruns;
	const struct fmp_ent*saved_entries=fmp_test_entries;
	size_t saved_count=fmp_test_count;
	uint64_t saved_stat[FMP_STATS][FMP_KINDS];
	uint32_t saved_on=fmreclaim_on;
	if(!ops||!entries||!count||!runs||!cap||!counts)return EINVAL;
	memcpy(saved_stat,fmp_stat,sizeof(saved_stat));
	fmp_hw=ops;
	fmp_test_entries=entries,fmp_test_count=count;
	fmreclaim_on=1;
	fmp_runs=malloc(cap*sizeof(*fmp_runs));
	if(!fmp_runs){
		fmp_hw=saved_hw,fmp_runs=saved_runs,fmp_nruns=saved_n,fmp_capruns=saved_cap;
		fmp_test_entries=saved_entries,fmp_test_count=saved_count;
		memcpy(fmp_stat,saved_stat,sizeof(saved_stat));
		fmreclaim_on=saved_on;
		return ENOMEM;
	}
	memset(fmp_runs,0xa5,cap*sizeof(*fmp_runs));
	fmp_nruns=1,fmp_capruns=1;
	memzero(fmp_stat,sizeof(fmp_stat));
	fmp_stat[FMP_TOTAL][7]=3;
	mm_fmreclaim_early();
	counts[0]=fmp_nruns;
	counts[2]=(size_t)fmp_stat[FMP_TOTAL][7];
	mm_fmreclaim_early();
	counts[1]=fmp_nruns;
	counts[3]=(size_t)fmp_stat[FMP_TOTAL][7];
	memzero(runs,cap*sizeof(*runs));
	if(fmp_nruns)memcpy(runs,fmp_runs,MIN(fmp_nruns,cap)*sizeof(*runs));
	free(fmp_runs);
	fmp_hw=saved_hw,fmp_runs=saved_runs,fmp_nruns=saved_n,fmp_capruns=saved_cap;
	fmp_test_entries=saved_entries,fmp_test_count=saved_count;
	memcpy(fmp_stat,saved_stat,sizeof(saved_stat));
	fmreclaim_on=saved_on;
	return 0;
}

REGISTER_PROBE_INIT(fmp_reclaim_check);
