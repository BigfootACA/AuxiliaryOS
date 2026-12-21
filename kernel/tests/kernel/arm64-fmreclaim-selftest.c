/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "fmreclaim-test"
#include<defines.h>
#include<errno.h>
#include<crc.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/page.h>
#include<kernel/mm/page-range.h>
#include<kernel/mm/unusable.h>
#include"../../arch/arm64/cpu/fmreclaim-internal.h"
#include"../../arch/arm64/cpu/mmu/mmu-private.h"
#include"../../mm/page_alloc/page-allocator-private.h"

/*
 * fmreclaim's probe of one hand-over entry, over twelve fake pages mapped
 * four at a time. Accessible pages become runs and get the pattern; lent and
 * read-only pages, and pages whose chunk could not be mapped, never do.
 */
#define FAKE_BASE  UINT64_C(0x880000000)
#define FAKE_PAGES 12U
#define FAKE_WORDS (FAKE_PAGES*4096U/8U)
#define SENTINEL   UINT64_C(0x5a5a5a5a5a5a5a5a)

static uint64_t fake_mem[FAKE_WORDS] __attribute__((aligned(4096)));
static uint8_t fake_tree[4096] __attribute__((aligned(8)));
static bool fake_lent[FAKE_PAGES],fake_ro[FAKE_PAGES],fake_conflict,fake_any_map;
static uint64_t fake_fail_chunk;	/* the address of a chunk whose map fails, 0: none */
static unsigned fake_mapped;
static unsigned fake_probe_maps,fake_pattern_maps;
static unsigned fake_adds;
static mem_type fake_add_type;
static int fake_smmu;
static bool fake_claim_fail,fake_quarantined,fake_available;

static unsigned page_of(const volatile void*p){
	return (unsigned)(((uintptr_t)p-(uintptr_t)fake_mem)/4096U);
}

static void*fake_map(uint64_t addr,uint64_t len,mem_type type){
	if(fake_any_map){
		if(type==MEM_MMIO)fake_probe_maps++;
		if(type==MEM_RESERVED)fake_pattern_maps++;
		fake_mapped++;
		return fake_mem;
	}
	if(addr<FAKE_BASE||addr+len>FAKE_BASE+FAKE_PAGES*4096U)return NULL;
	if(fake_fail_chunk&&addr<=fake_fail_chunk&&fake_fail_chunk<addr+len)return NULL;
	if(type==MEM_MMIO)fake_probe_maps++;
	if(type==MEM_RESERVED)fake_pattern_maps++;
	fake_mapped++;
	return (uint8_t*)fake_mem+(addr-FAKE_BASE);
}

static void fake_unmap(void*va,uint64_t len){
	(void)va,(void)len;
	fake_mapped--;
}

static void fake_clean_invalidate(void*alias,uint64_t len){
	(void)alias,(void)len;
}

static int fake_read(const volatile uint64_t*p,uint64_t*out){
	if(fake_lent[page_of(p)])return 1;
	*out=*p;
	return 0;
}

static int fake_write(volatile uint64_t*p,uint64_t value){
	if(fake_ro[page_of(p)])return 1;
	*p=value;
	return 0;
}

static bool fake_conflicts(uint64_t addr,uint64_t len){
	(void)addr,(void)len;
	return fake_conflict;
}

static int fake_add(uint64_t addr,uint64_t len,mem_type type){
	(void)addr,(void)len;
	fake_adds++;
	fake_add_type=type;
	return 0;
}

static int fake_smmu_check(uint64_t addr,uint64_t len){
	(void)addr,(void)len;
	return fake_smmu;
}

static mm_page_range*fake_claim(const mm_page_range_request*request){
	(void)request;
	return fake_claim_fail?NULL:(mm_page_range*)(uintptr_t)1;
}

static size_t fake_quarantine(uintn_t start,size_t pages){
	(void)start;
	fake_quarantined=true;
	fake_available=false;
	return pages;
}

static const fmp_ops fake_ops={
	.map=fake_map,.unmap=fake_unmap,.clean_invalidate=fake_clean_invalidate,
	.read=fake_read,.write=fake_write,
	.conflicts=fake_conflicts,.chunk=4*4096,
	.add=fake_add,
	.claim=fake_claim,.quarantine=fake_quarantine,
	.smmu_check=fake_smmu_check,
};

static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static void reset(void){
	for(unsigned i=0;i<FAKE_WORDS;i++)fake_mem[i]=SENTINEL;
	memset(fake_lent,0,sizeof(fake_lent));
	memset(fake_ro,0,sizeof(fake_ro));
	fake_conflict=false;
	fake_any_map=false;
	fake_fail_chunk=0;
	fake_mapped=0;
	fake_probe_maps=0;
	fake_pattern_maps=0;
	fake_adds=0;
	fake_add_type=MEM_UNKNOWN;
	fake_smmu=0;
	fake_claim_fail=false;
	fake_quarantined=false;
	fake_available=true;
}

static bool range_overlaps(uint64_t first,size_t first_len,uint64_t second,size_t second_len){
	return first<second+second_len&&second<first+first_len;
}

/* Whether page pg carries the pattern (true) or was left alone (false); NULL-safe for mixed pages. */
static bool patterned(unsigned pg){
	for(unsigned j=0;j<512;j++)
		if(fake_mem[pg*512+j]!=fmreclaim_pattern(FAKE_BASE+pg*4096U+j*8U))return false;
	return true;
}

static bool untouched(unsigned pg){
	for(unsigned j=1;j<512;j++)if(fake_mem[pg*512+j]!=SENTINEL)return false;
	return true;
}

static bool run_is(const struct fmp_run*r,unsigned first,unsigned pages){
	return r->addr==FAKE_BASE+first*4096U&&r->pages==pages&&!r->held;
}

static bool real_patterned(uint64_t phys){
	volatile uint64_t*words=(volatile uint64_t*)mm_phys_to_virt((uintn_t)phys);
	for(unsigned i=0;i<PAGE_SIZE/sizeof(*words);i++)
		if(words[i]!=fmreclaim_pattern(phys+i*sizeof(*words)))return false;
	return true;
}

static void fmreclaim_real_alias_case(void){
	page*owner=alloc_pages(0);
	if(!owner){
		check(false,"allocate a live page for the pattern alias fixture");
		return;
	}
	uint64_t phys=page_to_phys(owner);
	volatile uint64_t*linear=(volatile uint64_t*)mm_phys_to_virt((uintn_t)phys);
	for(unsigned i=0;i<PAGE_SIZE/sizeof(*linear);i++)linear[i]=SENTINEL;
	check(fmreclaim_pattern_mair_for_test(phys)==MAIR_INDEX_NON_CACHE,
		"the live fmp_map() leaf uses the Normal non-cacheable MAIR index");
	bool written=fmreclaim_pattern_fill_for_test(phys);
	/* A later eviction must not write an old linear-map line over the NC pattern. */
	cache_wb_inv_data((void*)linear,PAGE_SIZE);
	check(written&&real_patterned(phys),
		"the pattern survives writeback of an older linear-map alias");
	linear[0]=SENTINEL;
	check(!fmreclaim_pattern_check_for_test(phys),
		"the final probe preserves a dirty coherent write instead of discarding it");
	free_pages(owner,0);
}

static void fmreclaim_reserved_boot_alloc_case(void){
	enum{FIXTURE_PAGES=32,RESERVED_FIRST=4,RESERVED_PAGES=4,ALLOC_PAGES=6};
	memory_map capacity[16]={0},item;
	mm_page_boot_range metadata[16];
	mm_page_boot_plan plan;
	struct fmp_run recovered_run={0};
	mm_fmreclaim_range recovered_metadata[1];
	size_t metadata_count=0,capacity_count=0,span=0;
	uint64_t reserved=FAKE_BASE+RESERVED_FIRST*PAGE_SIZE;
	uintn_t boot_pool,dense_metadata,chunked_metadata;
	bool active;
	capacity[0]=(memory_map){
		.base=FAKE_BASE,.size=FIXTURE_PAGES*PAGE_SIZE,.type=MEM_AVAILABLE,
		.flags={.num=MEM_FLAG_RW},
	};
	strlcpy(capacity[0].name,"fmreclaim fixture",sizeof(capacity[0].name));
	active=mm_phy_map_capacity_begin(capacity,1);
	check(active,"reserved-range fixture activates an isolated memory map");
	if(!active)return;
	int add=fmreclaim_add_reserved_for_test(reserved,RESERVED_PAGES*PAGE_SIZE);
	check(!add,"the production early path records a recovered run as MEM_RESERVED");
	if(add){
		mm_phy_map_capacity_end(&capacity_count);
		return;
	}
	bool reserved_entry=false;
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_UNKNOWN,i);i++)
		if(item.type==MEM_RESERVED&&item.base<=reserved&&
			item.base+item.size>=reserved+RESERVED_PAGES*PAGE_SIZE)
			reserved_entry=true;
	check(reserved_entry,"the physical map contains the complete fmreclaim reservation");
	boot_pool=mm_early_try_reserve_phys("page tables fixture",
		ALLOC_PAGES*PAGE_SIZE,PAGE_SIZE);
	check(boot_pool&&!range_overlaps(boot_pool,ALLOC_PAGES*PAGE_SIZE,
		reserved,RESERVED_PAGES*PAGE_SIZE),
		"the boot page-table pool is allocated outside the recovered run");
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_AVAILABLE,i);i++){
		if(metadata_count>=ARRAYLEN(metadata))break;
		metadata[metadata_count++]=(mm_page_boot_range){item.base,item.size};
	}
	recovered_run=(struct fmp_run){
		.addr=reserved,.pages=RESERVED_PAGES,.reserved=true,
	};
	size_t recovered_count=fmreclaim_metadata_for_test(
		&recovered_run,recovered_metadata,ARRAYLEN(recovered_metadata));
	check(recovered_count==1&&recovered_metadata[0].base==reserved&&
		recovered_metadata[0].size==RESERVED_PAGES*PAGE_SIZE,
		"the production metadata list includes only registered recovered PFNs");
	if(recovered_count)
		metadata[metadata_count++]=(mm_page_boot_range){
			recovered_metadata[0].base,recovered_metadata[0].size,
		};
	int planned=mm_page_boot_metadata_plan(metadata,metadata_count,&plan);
	check(!planned&&plan.total_pages==FIXTURE_PAGES-ALLOC_PAGES&&
		plan.range_count==metadata_count,
		"page metadata covers the recovered PFNs while excluding its reserved storage pages");
	dense_metadata=mm_early_try_reserve_phys("page metadata fixture",
		ALLOC_PAGES*PAGE_SIZE,PAGE_SIZE);
	check(dense_metadata&&!range_overlaps(dense_metadata,ALLOC_PAGES*PAGE_SIZE,
		reserved,RESERVED_PAGES*PAGE_SIZE),
		"dense page-metadata storage is allocated outside the recovered run");
	chunked_metadata=mm_early_reserve_stretch("page metadata chunks fixture",
		ALLOC_PAGES*PAGE_SIZE,PAGE_SIZE,&span);
	check(chunked_metadata&&span>=ALLOC_PAGES*PAGE_SIZE&&
		!range_overlaps(chunked_metadata,span,reserved,RESERVED_PAGES*PAGE_SIZE),
		"chunked page-metadata storage is allocated outside the recovered run");
	check(mm_phy_map_capacity_end(&capacity_count)&&capacity_count,
		"reserved-range fixture closes its isolated memory map");
}

static void fake_put_be32(uint8_t*p,uint32_t value){
	p[0]=(uint8_t)(value>>24),p[1]=(uint8_t)(value>>16);
	p[2]=(uint8_t)(value>>8),p[3]=(uint8_t)value;
}

static void fake_put_be64(uint8_t*p,uint64_t value){
	fake_put_be32(p,(uint32_t)(value>>32));
	fake_put_be32(p+4,(uint32_t)value);
}

static void fmreclaim_released_unusable_case(void){
	static const uint8_t zero[4];
	uint8_t bitmap[64]={0};
	page*block=alloc_pages(3);
	mm_page_range*claimed=NULL;
	void*alias=NULL;
	uintn_t phys,at;
	size_t run,len=MM_UNUSABLE_HEADER+16U+1U;
	if(!block){
		check(false,"allocate an aligned block for the released unusable fixture");
		return;
	}
	phys=page_to_phys(block);
	free_pages(block,3);
	check(mm_page_range_quarantine(phys,8)==8,
		"quarantine the all-unusable aligned run before release");
	fake_put_be32(bitmap,MM_UNUSABLE_MAGIC);
	fake_put_be32(bitmap+4,MM_UNUSABLE_VERSION);
	fake_put_be32(bitmap+8,PAGE_SIZE);
	fake_put_be32(bitmap+12,1);
	fake_put_be64(bitmap+MM_UNUSABLE_HEADER,phys);
	fake_put_be64(bitmap+MM_UNUSABLE_HEADER+8,8);
	bitmap[MM_UNUSABLE_HEADER+16]=0xff;
	uint32_t crc=crc32_update(0,bitmap,16);
	crc=crc32_update(crc,zero,4);
	crc=crc32_update(crc,bitmap+20,len-20U);
	fake_put_be32(bitmap+16,crc);
	if(mm_unusable_test_set(bitmap,len)){
		check(false,"adopt the all-unusable aligned run fixture");
		(void)mm_page_range_release_quarantine(phys,8);
		return;
	}
	check(!mm_unusable_release(phys,8*PAGE_SIZE),
		"release the verified all-unusable aligned run");
	at=phys;
	run=mm_usable_next(&at,phys+8*PAGE_SIZE);
	check(!mm_page_unusable(phys>>PAGE_SIZE_BITS)&&at==phys&&run==8*PAGE_SIZE&&
		!mm_range_marked(phys,8*PAGE_SIZE),
		"released pages are visible to the scanner and mapping guard");
	check(mm_page_range_release_quarantine(phys,8)==8,
		"return released pages from quarantine to the allocator");
	mm_page_range_request request={
		.pages=8,.minimum=phys,.maximum=phys+8*PAGE_SIZE-1,
		.alignment_pages=8,.policy=MM_PAGE_RANGE_EXACT,
	};
	claimed=mm_page_range_alloc(&request);
	if(claimed)
		alias=vmap_phys(phys,8*PAGE_SIZE,MEM_KERNEL,(memory_map_flags){.num=MEM_FLAG_RW});
	check(claimed&&alias&&mm_virt_to_phys((uintn_t)alias)==phys,
		"a released run can be allocated and mapped as normal memory");
	if(alias)vfree(alias);
	if(claimed)mm_page_range_unref(claimed);
	mm_unusable_test_set(NULL,0);
}

static bool fake_fdt_init(bool list,uint32_t source,uint32_t version,bool unusable){
	int chosen;
	fdt64_t list_phys=cpu_to_fdt64(FAKE_BASE+(FAKE_PAGES-1U)*PAGE_SIZE);
	uint8_t*entry=(uint8_t*)fake_mem+(FAKE_PAGES-1U)*PAGE_SIZE;
	if(fdt_create_empty_tree(fake_tree,sizeof(fake_tree))||
		(chosen=fdt_add_subnode(fake_tree,0,"chosen"))<0)return false;
	if(unusable){
		static const uint8_t marker[1]={0};
		if(fdt_setprop(fake_tree,chosen,"auxiliaryos,unusable-memory",
			marker,sizeof(marker)))return false;
	}
	if(!list)return true;
	if(fdt_setprop_u32(fake_tree,chosen,FMP_PROBE_VERSION_PROP,version)||
		fdt_setprop(fake_tree,chosen,FMP_PROBE_LIST_PROP,&list_phys,sizeof(list_phys))||
		fdt_setprop_u32(fake_tree,chosen,FMP_PROBE_COUNT_PROP,1)||
		fdt_setprop_u32(fake_tree,chosen,FMP_PROBE_ENTRY_SIZE_PROP,16))return false;
	fake_put_be64(entry,FAKE_BASE);
	fake_put_be32(entry+8,FAKE_PAGES);
	fake_put_be32(entry+12,FMP_ENT_KIND(7,source));
	return true;
}

static void fmreclaim_fdt_source_cases(struct fmp_run*runs,
	uint64_t stat[FMP_STATS][FMP_KINDS]){
	const uint32_t rejected[]={FMP_SOURCE_DMA_BUF,FMP_SOURCE_DMA_PINNED,
		FMP_SOURCE_IOMMU,FMP_SOURCE_UNKNOWN,FMP_SOURCE_FIRMWARE};
	for(size_t i=0;i<ARRAYLEN(rejected);i++){
		reset();
		bool built=fake_fdt_init(true,rejected[i],FMP_PROBE_VERSION,false);
		if(rejected[i]==FMP_SOURCE_DMA_BUF)
			for(unsigned w=0;w<PAGE_SIZE/sizeof(uint64_t);w++)
				fake_mem[w]=fmreclaim_pattern(FAKE_BASE+w*sizeof(uint64_t));
		size_t n=built?fmreclaim_fdt_for_test(&fake_ops,fake_tree,runs,8,stat):0;
		bool readable_dma=rejected[i]==FMP_SOURCE_DMA_BUF;
		check(built&&!n&&!fake_pattern_maps&&!fake_adds&&
			(readable_dma?patterned(0):!patterned(0)),
			"DMA, IOMMU, firmware, and unknown classes do not enter the reclaim list");
	}
	reset();
	bool built=fake_fdt_init(true,FMP_SOURCE_CPU_EXCLUSIVE,FMP_PROBE_VERSION,false);
	size_t n=built?fmreclaim_fdt_for_test(&fake_ops,fake_tree,runs,8,stat):0;
	check(built&&n==1&&runs[0].reserved&&runs[0].addr==FAKE_BASE&&
		fake_add_type==MEM_RESERVED&&fake_pattern_maps==3,
		"a versioned CPU-exclusive class reaches the production reclaim path");

	reset();
	fake_smmu=EBUSY;
	built=fake_fdt_init(true,FMP_SOURCE_CPU_EXCLUSIVE,FMP_PROBE_VERSION,false);
	n=built?fmreclaim_fdt_for_test(&fake_ops,fake_tree,runs,8,stat):0;
	check(built&&!n&&fake_probe_maps==1&&!fake_pattern_maps&&!fake_adds,
		"a retained or unconfirmed SMMU mapping is rejected before page probing");

	reset();
	fmp_ops no_smmu=fake_ops;
	no_smmu.smmu_check=NULL;
	built=fake_fdt_init(true,FMP_SOURCE_CPU_EXCLUSIVE,FMP_PROBE_VERSION,false);
	n=built?fmreclaim_fdt_for_test(&no_smmu,fake_tree,runs,8,stat):0;
	check(built&&!n&&fake_probe_maps==1&&!fake_pattern_maps&&!fake_adds,
		"missing SMMU verification is treated as an unconfirmed mapping");

	reset();
	built=fake_fdt_init(true,FMP_SOURCE_CPU_EXCLUSIVE,FMP_PROBE_VERSION+1,false);
	n=built?fmreclaim_fdt_for_test(&fake_ops,fake_tree,runs,8,stat):0;
	check(built&&!n&&!fake_probe_maps&&!fake_adds,
		"an unsupported probe-list version fails closed");

	reset();
	built=fake_fdt_init(false,FMP_SOURCE_UNKNOWN,0,true);
	n=built?fmreclaim_fdt_for_test(&fake_ops,fake_tree,runs,8,stat):0;
	check(built&&!n&&!fake_probe_maps&&!fake_pattern_maps&&!fake_adds,
		"an unusable-memory-only handover keeps its existing no-probe behavior");
}

static void fmreclaim_capacity_overflow_case(void){
	size_t total=MM_PAGE_BOOT_MAX_RANGES*4U+1U,capacity,n,capacity_count=0;
	uint64_t base=FAKE_BASE+UINT64_C(0x1000000);
	memory_map map={
		.base=base,.size=(MM_PAGE_BOOT_MAX_RANGES*2U+2U)*PAGE_SIZE,
		.type=MEM_AVAILABLE,.flags={.num=MEM_FLAG_RW},
	};
	struct fmp_ent*entries=NULL;
	struct fmp_run*runs=NULL;
	uint64_t(*stat)[FMP_KINDS]=NULL;
	strlcpy(map.name,"fmreclaim capacity",sizeof(map.name));
	bool active=mm_phy_map_capacity_begin(&map,1);
	check(active,"activate the over-capacity physical-map fixture");
	if(!active)return;
	capacity=fmreclaim_run_capacity_for_test();
	entries=malloc(total*sizeof(*entries));
	runs=malloc(total*sizeof(*runs));
	stat=malloc(sizeof(uint64_t)*FMP_STATS*FMP_KINDS);
	if(!entries||!runs||!stat){
		check(false,"allocate the over-capacity probe-list fixture");
		goto done;
	}
	for(size_t i=0;i<total;i++)entries[i]=(struct fmp_ent){
		.addr=FAKE_BASE+(uint64_t)(i*2U)*PAGE_SIZE,.pages=1,
		.kind=FMP_ENT_KIND(7,FMP_SOURCE_CPU_EXCLUSIVE),
	};
	reset();
	fake_any_map=true;
	n=fmreclaim_early_for_test(&fake_ops,entries,total,runs,total,stat);
	check(capacity<total&&capacity<=MM_PAGE_BOOT_MAX_RANGES&&n==capacity&&
		fake_adds==capacity&&fake_pattern_maps==capacity&&
		stat[FMP_SKIP][7]==total-capacity,
		"the run-capacity boundary keeps every excess page quarantined");
	done:
	free(entries);
	free(runs);
	free(stat);
	check(mm_phy_map_capacity_end(&capacity_count)&&capacity_count==1,
		"close the over-capacity physical-map fixture");
}

static void fmreclaim_capacity_preflight_case(const struct fmp_ent*entry,
	struct fmp_run*runs,uint64_t stat[FMP_STATS][FMP_KINDS]){
	struct fmp_ent list[1]={*entry};
	memory_map capacity[1]={0};
	size_t n,capacity_count=0;
	bool active;
	check(list[0].addr==FAKE_BASE&&list[0].pages==FAKE_PAGES&&
		list[0].kind==entry->kind,"probe-list fixture contains the expected run");
	memset(runs,0xa5,8*sizeof(*runs));
	reset();
	active=mm_phy_map_capacity_begin(capacity,0);
	check(active,"capacity preflight fixture activates the temporary map");
	if(!active)return;
	n=fmreclaim_early_for_test(&fake_ops,list,ARRAYLEN(list),runs,8,stat);
	check(!n&&!fake_probe_maps&&!fake_pattern_maps,
		"the production early hook skips fmreclaim probes and pattern writes during capacity preflight");
	check(mm_phy_map_capacity_end(&capacity_count)&&!capacity_count,
		"capacity preflight fixture closes the temporary map");
	n=fmreclaim_early_for_test(&fake_ops,list,ARRAYLEN(list),runs,8,stat);
	bool initialized=n==1&&runs[0].addr==FAKE_BASE&&runs[0].pages==FAKE_PAGES&&
		runs[0].kind==FMP_ENTRY_KIND(entry->kind)&&!runs[0].held&&
		!runs[0].unverified&&runs[0].reserved&&
		!runs[1].addr&&!runs[1].pages&&!runs[1].kind&&!runs[1].held&&
		!runs[1].unverified;
	if(!initialized)log_error("early run state: n=%zu addr=%#llx pages=%u kind=%u maps=%u pattern=%u adds=%u",
		n,(unsigned long long)runs[0].addr,runs[0].pages,runs[0].kind,
		fake_probe_maps,fake_pattern_maps,fake_adds);
	check(initialized,"post-UEFI probe resets and initializes every run entry");
	for(unsigned pg=0;pg<FAKE_PAGES;pg++)initialized=initialized&&patterned(pg);
	check(initialized&&stat[FMP_TOTAL][FMP_ENTRY_KIND(entry->kind)]==FAKE_PAGES,
		"post-UEFI probe records one complete run with initialized patterns");
	check(fake_probe_maps==3&&fake_pattern_maps==3&&fake_adds==1,
		"the production early hook probes the list, patterns, and adds runs exactly once after preflight");
	check(fake_add_type==MEM_RESERVED,
		"the production early hook registers recovered runs as reserved before verification");
}

static void fmreclaim_live_claim_failure_case(void);

static int fmreclaim_selftest(void){
	const struct fmp_ent entry={FAKE_BASE,FAKE_PAGES,
		FMP_ENT_KIND(7,FMP_SOURCE_CPU_EXCLUSIVE)};
	struct fmp_run runs[8];
	uint64_t stat[FMP_STATS][FMP_KINDS];
	size_t n;
	bool ok;
	passed=failed=0;
	fmreclaim_real_alias_case();
	fmreclaim_released_unusable_case();
	fmreclaim_reserved_boot_alloc_case();
	fmreclaim_fdt_source_cases(runs,stat);

	fmreclaim_capacity_preflight_case(&entry,runs,stat);
	fmreclaim_capacity_overflow_case();

	reset();
	n=fmreclaim_probe_for_test(&fake_ops,&entry,runs,8,stat);
	ok=n==1&&run_is(&runs[0],0,12)&&fake_mapped==0;
	for(unsigned pg=0;pg<FAKE_PAGES;pg++)ok=ok&&patterned(pg);
	check(ok,"twelve accessible pages over three chunks are one run, all patterned, every map undone");
	check(stat[FMP_TOTAL][7]==12&&!stat[FMP_LENT][7]&&!stat[FMP_RO][7]&&!stat[FMP_SKIP][7],"and counted as probed");

	reset();
	struct fmp_ent dma_entry={FAKE_BASE,FAKE_PAGES,FMP_ENT_KIND(7,FMP_SOURCE_DMA_PINNED)};
	n=fmreclaim_probe_for_test(&fake_ops,&dma_entry,runs,8,stat);
	check(!n&&!patterned(0)&&stat[FMP_SKIP][7]==FAKE_PAGES,
		"a read-only DMA-owned run stays out even when its bytes keep the pattern");

	reset();
	struct fmp_ent unknown_entry={FAKE_BASE,FAKE_PAGES,FMP_ENT_KIND(7,FMP_SOURCE_UNKNOWN)};
	n=fmreclaim_probe_for_test(&fake_ops,&unknown_entry,runs,8,stat);
	check(!n&&!patterned(0)&&stat[FMP_SKIP][7]==FAKE_PAGES,
		"an unclassified hand-over run fails closed");

	reset();
	fake_smmu=ENOTSUP;
	n=fmreclaim_probe_for_test(&fake_ops,&entry,runs,8,stat);
	check(!n&&!patterned(0)&&stat[FMP_SKIP][7]==FAKE_PAGES,
		"a run with an unconfirmed SMMU mapping stays reserved");

	reset();
	size_t repeat_counts[4]={0};
	check(!fmreclaim_probe_repeat_for_test(&fake_ops,&entry,1,runs,8,repeat_counts)&&
		repeat_counts[0]==1&&repeat_counts[1]==1&&runs[0].addr==FAKE_BASE&&
		repeat_counts[2]==FAKE_PAGES&&repeat_counts[3]==FAKE_PAGES&&
		!runs[1].addr&&fake_adds==2,
		"two probes reset stale run state without the test helper doing it");

	reset();
	fake_lent[2]=true;
	fake_ro[5]=true;
	n=fmreclaim_probe_for_test(&fake_ops,&entry,runs,8,stat);
	check(n==3&&run_is(&runs[0],0,2)&&run_is(&runs[1],3,2)&&run_is(&runs[2],6,6),
		"a lent and a read-only page split the runs around themselves");
	check(untouched(2)&&untouched(5)&&patterned(0)&&patterned(4)&&patterned(6)&&patterned(11),
		"neither the lent nor the read-only page gets the pattern");
	check(stat[FMP_LENT][7]==1&&stat[FMP_RO][7]==1,"they are counted by outcome");

	/* Review: a chunk that cannot be mapped is a hole no run may cross. */
	reset();
	fake_fail_chunk=FAKE_BASE+4*4096U;
	n=fmreclaim_probe_for_test(&fake_ops,&entry,runs,8,stat);
	check(n==2&&run_is(&runs[0],0,4)&&run_is(&runs[1],8,4),"runs stop at an unmapped chunk and start again after it");
	check(untouched(4)&&untouched(5)&&untouched(6)&&untouched(7)&&patterned(3)&&patterned(8),
		"no page of the unmapped chunk is patterned");
	check(stat[FMP_SKIP][7]==4&&fake_mapped==0,"its pages count as skipped");
	reset();
	fake_fail_chunk=FAKE_BASE+4*4096U;
	fake_lent[3]=true;
	fake_lent[8]=true;
	n=fmreclaim_probe_for_test(&fake_ops,&entry,runs,8,stat);
	check(n==2&&run_is(&runs[0],0,3)&&run_is(&runs[1],9,3)&&stat[FMP_LENT][7]==2,
		"lent pages on both sides of the hole stay out, the runs beside them are kept");

	reset();
	fake_conflict=true;
	n=fmreclaim_probe_for_test(&fake_ops,&entry,runs,8,stat);
	check(!n&&stat[FMP_SKIP][7]==12&&untouched(0),"an entry that conflicts with the map is not probed at all");

	reset();
	fake_lent[2]=true;
	fake_ro[5]=true;
	n=fmreclaim_probe_for_test(&fake_ops,&entry,runs,1,stat);
	check(n==1&&run_is(&runs[0],0,2)&&stat[FMP_SKIP][7]==8&&untouched(3)&&untouched(6),
		"once the run table is full the rest stays out unpatterned");

	reset();
	n=fmreclaim_probe_for_test(&fake_ops,&entry,runs,8,stat);
	fake_claim_fail=true;
	check(!fmreclaim_hold_for_test(&fake_ops,runs,n)&&!runs[0].held&&runs[0].unverified&&
		fake_quarantined&&!fake_available,
		"a failed claim quarantines the run so no unchecked page remains allocatable");
	fmreclaim_live_claim_failure_case();

	log_info("fmreclaim probe: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static void fmreclaim_live_claim_failure_case(void){
	const fmp_ops hold_ops={.claim=mm_page_range_alloc,.quarantine=mm_page_range_quarantine};
	page*owner=alloc_pages(0);
	mm_page_range*probe=NULL;
	struct fmp_run run={0};
	uintn_t busy,candidate=0;
	bool available=false;
	if(!owner){
		check(false,"allocate a live page for the claim-failure fixture");
		return;
	}
	busy=page_to_phys(owner);
	for(unsigned distance=1;distance<=256&&!candidate;distance++){
		uintn_t phys[2]={
			busy<=UINTN_MAX-distance*PAGE_SIZE?busy+distance*PAGE_SIZE:0,
			busy>=distance*PAGE_SIZE?busy-distance*PAGE_SIZE:0,
		};
		for(unsigned side=0;side<ARRAYLEN(phys);side++){
			mm_page_range_request req={
				.pages=1,.minimum=phys[side],.maximum=phys[side]+PAGE_SIZE-1,
				.alignment_pages=1,.policy=MM_PAGE_RANGE_EXACT,
			};
			if(!phys[side]||!(probe=mm_page_range_alloc(&req)))continue;
			mm_page_range_unref(probe);
			probe=NULL;
			candidate=phys[side];
			break;
		}
	}
	if(!candidate){
		check(false,"find a free page near the live page for the claim-failure fixture");
		free_pages(owner,0);
		return;
	}
	run.addr=MIN(busy,candidate);
	run.pages=(uint32_t)((MAX(busy,candidate)-run.addr)/PAGE_SIZE+1);
	check(!fmreclaim_hold_for_test(&hold_ops,&run,1)&&run.unverified&&!run.held&&
		mm_page_range_is_quarantined(candidate),
		"a failed real claim quarantines a previously free page in the run");
	mm_page_range_request req={
		.pages=1,.minimum=candidate,.maximum=candidate+PAGE_SIZE-1,
		.alignment_pages=1,.policy=MM_PAGE_RANGE_EXACT,
	};
	probe=mm_page_range_alloc(&req);
	check(!probe,"the unchecked quarantined page cannot be allocated");
	if(probe)mm_page_range_unref(probe);
	available=mm_page_range_release_quarantine(run.addr,run.pages)>0;
	check(available,"clean pages from the failed-claim run can be returned after verification");
	free_pages(owner,0);
}

REGISTER_DRIVER_SELFTEST(fmreclaim,"fmreclaim","probe of a kexec hand-over's kept-out pages",
	fmreclaim_selftest,SELFTEST_DEFAULT);
