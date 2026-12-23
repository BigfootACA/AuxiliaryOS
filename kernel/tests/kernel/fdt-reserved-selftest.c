/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "fdt-reserved-test"
#include<kernel/tests/selftest.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<errno.h>
#include<kernel/core/fdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/boot.h>
#include<kernel/core/boot-info.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/hotplug.h>
#include<kernel/core/kexec.h>
#include<kernel/mm/fault.h>
#include<kernel/core/log.h>
#include<libfdt.h>
#ifdef __aarch64__
#include<mmu.h>
#endif
#include<efi/efi_spec.h>
#include<kernel/firmware/efi-rt.h>

static unsigned passed,failed;
static bool early_enabled;
#define EARLY_TARGETS 4
#define EARLY_ALIAS_PAGES 4
static bool early_policy[EARLY_TARGETS];
static uintn_t early_alias[EARLY_TARGETS][4],early_physical[EARLY_TARGETS];
static size_t early_span[EARLY_TARGETS];
static int reserved_tree(fdt tree,unsigned cells,size_t capacity);
static void check(bool success,const char*description);
#ifdef __aarch64__
#define PL011_PHYS 0x09000000ULL
static bool early_remap_owned,early_remap_sparse,early_remap_accounted,early_remap_released;
static bool pl011_policy,pl011_direct;
static bool efi_alias_mapped,efi_exact_policy,efi_fixture_ready;
static bool efi_pre_map_pending;
static uintn_t efi_exact_alias[4];
static efi_memory_descriptor efi_fixture_map[2];
static void early_fdt_remap(memory_map*item);
static const struct {
	const char*path;
	uintn_t expected;
	uintn_t alias;
	size_t span;
} direct_cases[]={
	{"/reserved-memory/alias-three",0x50000000,0x50002000,PAGE_SIZE},
	{"/reserved-memory/alias-disjoint",0x50013000,0x50014000,PAGE_SIZE},
	{"/reserved-memory/alias-large",0x5013f000,0x50140000,0xc0000},
};
static bool direct_mapped[ARRAYLEN(direct_cases)],disjoint_mapped;
#endif

static bool early_target(const char*path,memory_map*item){
	uint64_t base,length,size,alignment;
	int node;
	if((node=fdt_path_offset(fdt_address,path))<0)return false;
	if(!mm_fdt_reserved_map(fdt_address,node,0,item))
		return item->flags.bits.nomap;
	if(!fdt_getprop(fdt_address,node,"no-map",NULL)||
	   !fdt_get_reserved_alloc(fdt_address,node,0,&base,&length,&size,&alignment))
		return false;
	memzero(item,sizeof(*item));
	item->base=base,item->size=size,item->flags.num=MEM_FLAG_NOMAP;
	return true;
}

static uintn_t fixture_memory_end(void){
	uint64_t base,size,end=0;
	for(int i=0;fdt_get_memory(fdt_address,i,&base,&size);i++){
		if(!size||base>UINT64_MAX-size)continue;
		if(base+size>end)end=base+size;
	}
	return end>UINTN_MAX?0:(uintn_t)end;
}

#ifdef __aarch64__
static bool fixture_bank_overlap(uint64_t base,uint64_t size){
	uint64_t ram_base,ram_size;
	if(!size||base>UINT64_MAX-size)return false;
	for(int i=0;fdt_get_memory(fdt_address,i,&ram_base,&ram_size);i++)
		if(ram_size&&ram_base<base+size&&base<ram_base+ram_size)return true;
	return false;
}
#endif

#ifdef __aarch64__
static bool prepare_efi_ram_fixture(void){
	efi_memory_descriptor*m=efi_fixture_map;
	if(!fdt_phy_address)return false;
	uintn_t phys=(uintn_t)fdt_phy_address;
	size_t off=phys%PAGE_SIZE;
	size_t size=fdt_totalsize(fdt_address);
	void*alias=vmap_phys(round_down(phys,PAGE_SIZE),
		round_up(off+size,PAGE_SIZE),MEM_RESERVED,
		(memory_map_flags){.num=MEM_FLAG_RW});
	if(!alias)return false;
	fdt tree=(uint8_t*)alias+off;
	int node=fdt_path_offset(tree,"/memory@40000000");
	if(node<0)node=fdt_path_offset(tree,"/memory");
	fdt64_t mem[]={cpu_to_fdt64(0x40000000),cpu_to_fdt64(0xbfffd000)};
	bool ok=node>=0&&!fdt_setprop(tree,node,"reg",mem,sizeof(mem));
	vfree(alias);
	if(!ok)return false;
	memzero(m,ARRAYLEN(efi_fixture_map)*sizeof(*m));
	m[0].type=efi_mmio;
	m[0].physical_start.uintn=PL011_PHYS;
	m[0].pages=1;
	m[1].type=efi_conventional_memory;
	m[1].physical_start.uintn=0xffffd000ULL;
	m[1].pages=3;
	m[1].attribute=EFI_MEMORY_WB;
	efi_fixture_ready=true;
	return true;
}

static bool activate_efi_ram_fixture(void){
	efi_memory_descriptor*m=efi_fixture_map;
	efi_rt.map=(efi_boot_mem_map){
		.map=m,.map_size=2*sizeof(*m),
		.desc_size=sizeof(*m),.desc_ver=1,
	};
	efi_rt.map_valid=true;
	efi_rt.map_expected=false;
	return true;
}
#endif

static void early_mapping(cmdline_argument*argument){
	const char*paths[EARLY_TARGETS]={
		"/reserved-memory/nomap@70000001",
		"/reserved-memory/exact@74000000",
		"/reserved-memory/anywhere",
		"/reserved-memory/full",
	};
	(void)argument;
	memory_map item;
	if(early_enabled&&fdt_getprop(fdt_address,0,"auxiliaryos,reserved-memory-test",NULL)){
		/* a driver that claims its pool before the reclaim */
		of_node pool={.fdt=&fdt_address,.node=fdt_path_offset(fdt_address,"/reserved-memory/claimed@70020000")};
		(void)of_reserved_memory_claim(&pool);
		pool.node=fdt_path_offset(fdt_address,"/reserved-memory/dynamic-claimed");
		(void)of_reserved_memory_claim(&pool);
	}
	uintn_t end;
	if(!early_enabled||mm_phy_is_initialized()||
	   !fdt_getprop(fdt_address,0,"auxiliaryos,reserved-memory-test",NULL))return;
	end=fixture_memory_end();
	for(size_t target=0;target<EARLY_TARGETS;target++){
		if(!early_target(paths[target],&item))continue;
		early_physical[target]=round_down(item.base,PAGE_SIZE);
		early_span[target]=2*PAGE_SIZE;
		if(target>=2){
			if(end<EARLY_ALIAS_PAGES*PAGE_SIZE)continue;
			early_physical[target]=round_down(end-EARLY_ALIAS_PAGES*PAGE_SIZE,PAGE_SIZE);
			early_span[target]=EARLY_ALIAS_PAGES*PAGE_SIZE;
		}
		early_policy[target]=mm_fdt_range_nomap(early_physical[target],early_span[target]);
#ifdef __aarch64__
		if(target<2)early_fdt_remap(&item);
#endif
		mem_type types[]={MEM_MMIO,MEM_RESERVED,MEM_FIRMWARE,MEM_KERNEL};
		for(size_t i=0;i<ARRAYLEN(types);i++)
			early_alias[target][i]=mm_map_kernel_phy_mem(early_physical[target]+1,
				target<2?PAGE_SIZE:early_span[target]-1,types[i],
				(memory_map_flags){.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED});
	}
#ifdef __aarch64__
	memory_map_flags flags={.num=MEM_FLAG_RW};
	for(size_t i=0;i<ARRAYLEN(direct_cases);i++){
		uintn_t base=direct_cases[i].alias;
		direct_mapped[i]=mm_map_kernel_phy_block(base,direct_cases[i].span,MEM_RESERVED,flags)
			==mm_phys_to_virt(base);
	}
	disjoint_mapped=mm_map_kernel_phy_block(0x50011000,PAGE_SIZE,MEM_RESERVED,flags)
		==mm_phys_to_virt(0x50011000);
	/* No early console maps the UART unless the command line asks for one. */
	uint8_t pl011_level;
	pl011_policy=mm_fdt_range_nomap(PL011_PHYS,PAGE_SIZE);
	pl011_direct=mm_map_kernel_phy_mem(PL011_PHYS,PAGE_SIZE,MEM_MMIO,flags)==mm_phys_to_virt(PL011_PHYS)&&
		mmu_lookup_map(mm_phys_to_virt(PL011_PHYS),&pl011_level)!=NULL;
#endif
}

static void early_efi_mapping(cmdline_argument*argument){
	(void)argument;
#ifdef __aarch64__
	memory_map_flags flags={.num=MEM_FLAG_RW};
	mem_type efi_types[]={MEM_MMIO,MEM_RESERVED,MEM_FIRMWARE,MEM_KERNEL};
	if(!early_enabled||!fdt_getprop(fdt_address,0,"auxiliaryos,reserved-memory-test",NULL))return;
	if(!prepare_efi_ram_fixture())return;
	efi_rt.map_valid=false;
	efi_rt.map_expected=true;
	efi_pre_map_pending=efi_rt.map_expected&&!efi_rt.map_valid;
	efi_exact_policy=mm_fdt_range_nomap(0xffffd000ULL,PAGE_SIZE);
	for(size_t i=0;i<ARRAYLEN(efi_types);i++)
		efi_exact_alias[i]=mm_map_kernel_phy_mem(0xffffd000ULL,PAGE_SIZE,efi_types[i],flags);
	efi_alias_mapped=mm_map_kernel_phy_block(0xfffff000ULL,PAGE_SIZE,MEM_RESERVED,flags)
		==mm_phys_to_virt(0xfffff000ULL);
	(void)activate_efi_ram_fixture();
#endif
}

REGISTER_EARLY_CMDLINE(nomap_efi_early){
	.key="nomap_fixture",
	.type=cmd_cb_bool,
	.target.boolean=&early_enabled,
	.val_len=sizeof(early_enabled),
	.callback.func=early_efi_mapping,
};

REGISTER_CMDLINE(nomap_fixture){
	.key="nomap_fixture",
	.type=cmd_cb_bool,
	.target.boolean=&early_enabled,
	.val_len=sizeof(early_enabled),
	.callback.func=early_mapping,
};

static void check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
}

static int reserved_tree(fdt tree,unsigned cells,size_t capacity){
	int mem,parent,node;
	if(fdt_create_empty_tree(tree,capacity))return -1;
	if(fdt_setprop_u32(tree,0,"#address-cells",cells)||fdt_setprop_u32(tree,0,"#size-cells",cells))return -1;
	if((mem=fdt_add_subnode(tree,0,"memory"))<0||
	   fdt_setprop_string(tree,mem,"device_type","memory"))return -1;
	if(cells==1){
		fdt32_t reg[]={cpu_to_fdt32(0x80000000),cpu_to_fdt32(0x70000000)};
		if(fdt_setprop(tree,mem,"reg",reg,sizeof(reg)))return -1;
	}else{
		fdt64_t reg[]={cpu_to_fdt64(0x40000000),cpu_to_fdt64(0xc0000000)};
		if(fdt_setprop(tree,mem,"reg",reg,sizeof(reg)))return -1;
	}
	if((parent=fdt_add_subnode(tree,0,"reserved-memory"))<0)return -1;
	if(fdt_setprop_u32(tree,parent,"#address-cells",cells)||fdt_setprop_u32(tree,parent,"#size-cells",cells)||
	   fdt_setprop(tree,parent,"ranges",NULL,0))return -1;
	if((node=fdt_add_subnode(tree,parent,"console"))<0)return -1;
	return node;
}

#ifdef __aarch64__
static void early_fdt_remap(memory_map*item){
	if(item->size<2*PAGE_SIZE)return;
	void*writer=vmap_phys(item->base,2*PAGE_SIZE,MEM_RESERVED,
		(memory_map_flags){.num=MEM_FLAG_RW});
	if(!writer)return;
	size_t offset=PAGE_SIZE-16;
	fdt tree=(uint8_t*)writer+offset;
	int node=reserved_tree(tree,2,PAGE_SIZE);
	fdt64_t reg[]={cpu_to_fdt64(item->base),cpu_to_fdt64(2*PAGE_SIZE)};
	if(node>=0&&!fdt_setprop(tree,node,"reg",reg,sizeof(reg))&&
	   !fdt_setprop(tree,node,"no-map",NULL,0)){
		void*saved_physical=fdt_phy_address,*saved_virtual=fdt_virt_address;
		struct boot_info saved_info=boot_info;
		size_t before=vmalloc_reserved();
		uint8_t level;
		mm_mmu_update(item);
		fdt_phy_address=(void*)(item->base+offset);
		fdt_virt_address=NULL;
		kernel_check_fdt();
		uintn_t body=(uintn_t)fdt_virt_address;
		early_remap_owned=body>=VIRT_VMALLOC_START&&body<VIRT_VMALLOC_END;
		early_remap_sparse=!mmu_lookup_map(mm_phys_to_virt(item->base),&level)&&
			!mmu_lookup_map(mm_phys_to_virt(item->base+PAGE_SIZE),&level);
		early_remap_accounted=vmalloc_reserved()==before+2*PAGE_SIZE;
		if(early_remap_owned)vfree((void*)(uintptr_t)round_down(body,PAGE_SIZE));
		early_remap_released=vmalloc_reserved()==before;
		fdt_phy_address=saved_physical,fdt_virt_address=saved_virtual;
		boot_info=saved_info;
	}
	vfree(writer);
}
#endif

static int many_allocations(void){
	fdt tree=zalloc(16384);
	fdt64_t range[]={cpu_to_fdt64(0x80000000),cpu_to_fdt64(0x400000)};
	char name[32];
	uint64_t base,size;
	int parent,node,r=EIO;
	if(!tree)return ENOMEM;
	if((node=reserved_tree(tree,2,16384))<0)goto out;
	parent=of_parent_offset(tree,node);
	for(unsigned i=0;i<64;i++){
		snprintf(name,sizeof(name),"region-%u",i);
		if((node=fdt_add_subnode(tree,parent,name))<0||
		   fdt_setprop_u64(tree,node,"size",0x1000)||
		   fdt_setprop(tree,node,"alloc-ranges",range,sizeof(range)))goto out;
	}
	for(unsigned i=0;i<64;i++){
		snprintf(name,sizeof(name),"region-%u",i);
		node=of_subnode_offset(tree,parent,name);
		check(fdt_set_reserved_alloc(tree,node,0x80000000+i*0x2000,0x1000),
			"retain every placement beyond the early eight-entry limit");
	}
	for(unsigned i=0;i<64;i++){
		snprintf(name,sizeof(name),"region-%u",i);
		node=of_subnode_offset(tree,parent,name);
		check(!fdt_get_reserved_reg(tree,node,0,&base,&size)&&
		      base==0x80000000+i*0x2000&&size==0x1000,
			"resolve each independently retained dynamic reservation");
	}
	fdt_clear_reserved_allocs(tree);
	check(fdt_get_reserved_reg(tree,node,0,&base,&size)==-FDT_ERR_NOTFOUND,
		"clearing a tree releases its dynamic placements");
	r=0;
out:
	fdt_clear_reserved_allocs(tree);
	free(tree);
	return r;
}

static int reservation_mapping(void){
	fdt tree=zalloc(4096);
	memory_map item,entries[3];
	const fdt64_t reg[]={cpu_to_fdt64(0xc2000001),cpu_to_fdt64(4096)};
	const fdt64_t range[]={cpu_to_fdt64(0xc2000000),cpu_to_fdt64(0x400000)};
	int node,r=EIO;
	if(!tree)return ENOMEM;
	if((node=reserved_tree(tree,2,4096))<0||
	   fdt_setprop(tree,node,"reg",reg,sizeof(reg)))goto out;
	check(!mm_fdt_reserved_map(tree,node,0,&item)&&item.type==MEM_RESERVED&&
	      item.base==0xc2000000&&item.size==2*PAGE_SIZE&&
	      !(item.flags.num&MEM_FLAG_NOMAP),
	      "ordinary reservation retains a cacheable linear mapping");
	if(fdt_setprop(tree,node,"no-map",NULL,0))goto out;
	check(!mm_fdt_reserved_map(tree,node,0,&item)&&(item.flags.num&MEM_FLAG_NOMAP),
	      "static no-map reservation excludes both boundary pages");
	check(fdt_reserved_range_nomap(tree,node,0xc2000001,4096),
	      "static no-map policy covers the declared range");
	if(fdt_delprop(tree,node,"reg")||fdt_setprop_u64(tree,node,"size",PAGE_SIZE)||
	   fdt_setprop(tree,node,"alloc-ranges",range,sizeof(range)))goto out;
	check(fdt_reserved_range_nomap(tree,node,0xc2000000,PAGE_SIZE),
	      "unresolved dynamic no-map covers its alloc-ranges");
	check(!fdt_reserved_range_nomap(tree,node,0xc2400000,PAGE_SIZE),
	      "unresolved dynamic no-map stays within its alloc-ranges");
	if(!fdt_set_reserved_alloc(tree,node,0xc2200000,PAGE_SIZE))goto out;
	check(!fdt_reserved_range_nomap(tree,node,0xc2000000,PAGE_SIZE)&&
	      fdt_reserved_range_nomap(tree,node,0xc2200000,PAGE_SIZE),
	      "allocator placement narrows early no-map policy");
	check(!mm_fdt_reserved_map(tree,node,0,&item)&&item.base==0xc2200000&&
	      item.size==PAGE_SIZE&&(item.flags.num&MEM_FLAG_NOMAP),
	      "dynamic no-map reservation retains the allocator placement");
	if(fdt_delprop(tree,node,"alloc-ranges"))goto out;
	fdt_clear_reserved_allocs(tree);
	uint64_t base,length,size,alignment;
	check(fdt_get_reserved_alloc(tree,node,0,&base,&length,&size,&alignment)&&
	      !base&&length==UINT64_MAX&&size==PAGE_SIZE&&
	      !fdt_get_reserved_alloc(tree,node,1,NULL,NULL,NULL,NULL),
	      "a size-only reservation can allocate from any available RAM");
	check(fdt_set_reserved_alloc(tree,node,0xc2200000,PAGE_SIZE)&&
	      !mm_fdt_reserved_map(tree,node,0,&item)&&(item.flags.num&MEM_FLAG_NOMAP),
	      "size-only dynamic no-map allocations retain their mapping policy");
	entries[0]=(memory_map){.base=0xc2000000,.size=4*PAGE_SIZE,.type=MEM_AVAILABLE,.flags.num=MEM_FLAG_RW};
	entries[1]=(memory_map){.base=0xc2001000,.size=PAGE_SIZE,.type=MEM_RESERVED,.flags.num=MEM_FLAG_RW|MEM_FLAG_NOMAP};
	entries[2]=(memory_map){.base=0xc2001000,.size=PAGE_SIZE,.type=MEM_RESERVED,.flags.num=MEM_FLAG_RW};
	check(mm_phy_map_normalize(entries,3,3)==3&&(entries[1].flags.num&MEM_FLAG_NOMAP),
	      "overlapping ordinary reservations cannot restore a no-map alias");
	for(unsigned page=0;page<4;page++){
		memory_map bank[3]={
			{.base=0xc2000000,.size=4*PAGE_SIZE,.type=MEM_AVAILABLE,.flags.num=MEM_FLAG_RW},
			{.base=0xc2000000+page*PAGE_SIZE,.size=PAGE_SIZE,.type=MEM_RESERVED,
			 .flags.num=MEM_FLAG_RW|MEM_FLAG_NOMAP},
		};
		size_t count=mm_phy_map_normalize(bank,2,ARRAYLEN(bank)),available=0;
		bool excluded=true;
		for(size_t i=0;i<count;i++)if(bank[i].type==MEM_AVAILABLE){
			available+=bank[i].size;
			if(bank[i].base<0xc2000000+(page+1)*PAGE_SIZE&&
			   bank[i].base+bank[i].size>0xc2000000+page*PAGE_SIZE)excluded=false;
		}
		check(excluded&&available==3*PAGE_SIZE,
		      "normalized available banks exclude leading, middle and trailing no-map pages");
	}
	{
		int parent=fdt_parent_offset(tree,node),wide;
		const fdt64_t wide_range[]={cpu_to_fdt64(0),cpu_to_fdt64(0x100000000)};
		/* Adding a sibling can reuse the old node offset in libfdt. */
		fdt_clear_reserved_allocs(tree);
		if(parent<0||(wide=fdt_add_subnode(tree,parent,"wide"))<0||
		   fdt_setprop_u64(tree,wide,"size",PAGE_SIZE)||
		   fdt_setprop(tree,wide,"alloc-ranges",wide_range,sizeof(wide_range))||
		   fdt_setprop(tree,wide,"no-map",NULL,0))goto out;
		check(!fdt_reserved_range_nomap(tree,wide,0x09000000,PAGE_SIZE),
		      "a wide no-map window does not claim MMIO outside RAM");
		check(fdt_reserved_range_nomap(tree,wide,0xc2000000,PAGE_SIZE),
		      "a wide no-map window still covers RAM inside its range");
	}
	r=0;
out:
	fdt_clear_reserved_allocs(tree);
	free(tree);
	return r;
}

static void early_alias_table(void){
	struct mm_early_alias_range aliases[64],one[1];
	bool incomplete=false,one_incomplete=false,overflow=false,merged_range=false;
	size_t count=0,one_count=0;
	fdt tree=zalloc(4096);
	if(!tree){
		check(false,"allocate FDT tree for early alias table checks");
		return;
	}
	if(reserved_tree(tree,2,4096)<0){
		check(false,"build FDT RAM banks for early alias table checks");
		goto out;
	}
	check(!mm_phy_early_alias_test_record(tree,aliases,&count,ARRAYLEN(aliases),
	      &incomplete,0x09000000,PAGE_SIZE)&&!count&&!incomplete,
	      "early aliases outside FDT RAM banks are not recorded");
	check(!mm_phy_early_alias_test_record(tree,aliases,&count,ARRAYLEN(aliases),
	      &incomplete,0x50000000,PAGE_SIZE)&&count==1&&
	      aliases[0].base==0x50000000&&aliases[0].end==0x50001000,
	      "early direct RAM aliases enter the table");
	check(!mm_phy_early_alias_test_record(tree,aliases,&count,ARRAYLEN(aliases),
	      &incomplete,0x50001000,PAGE_SIZE)&&count==1&&
	      aliases[0].base==0x50000000&&aliases[0].end==0x50002000,
	      "adjacent early aliases merge into one entry");
	check(!mm_phy_early_alias_test_record(tree,aliases,&count,ARRAYLEN(aliases),
	      &incomplete,0x50004000,PAGE_SIZE)&&count==2,
	      "disjoint early aliases keep separate entries");
	check(!mm_phy_early_alias_test_record(tree,aliases,&count,ARRAYLEN(aliases),
	      &incomplete,0x50002000,2*PAGE_SIZE)&&count==1&&
	      aliases[0].base==0x50000000&&aliases[0].end==0x50005000,
	      "an early alias bridging two entries merges both");
	count=0;
	incomplete=false;
	for(size_t i=0;i<ARRAYLEN(aliases);i++)
		if(mm_phy_early_alias_test_record(tree,aliases,&count,ARRAYLEN(aliases),
		   &incomplete,0x40000000+i*2*PAGE_SIZE,PAGE_SIZE))overflow=true;
	check(!overflow&&count==ARRAYLEN(aliases)&&!incomplete,
	      "the early alias table holds its full capacity of disjoint ranges");
	overflow=mm_phy_early_alias_test_record(tree,aliases,&count,ARRAYLEN(aliases),
		&incomplete,0x40000000+ARRAYLEN(aliases)*2*PAGE_SIZE,PAGE_SIZE);
	for(size_t i=0;i<count;i++)if(aliases[i].base==0x40000000&&aliases[i].end==0x40003000)
		merged_range=true;
	check(overflow&&merged_range&&!incomplete&&count==ARRAYLEN(aliases),
	      "a full early alias table merges the closest pair conservatively");
	memzero(one,sizeof(one));
	check(!mm_phy_early_alias_test_record(tree,one,&one_count,ARRAYLEN(one),
	      &one_incomplete,0x50000000,PAGE_SIZE),
	      "a one-slot early alias table accepts its first range");
	overflow=mm_phy_early_alias_test_record(tree,one,&one_count,ARRAYLEN(one),
		&one_incomplete,0x50002000,PAGE_SIZE);
	check(overflow&&one_incomplete&&one_count==ARRAYLEN(one),
	      "an early alias table with no merge slot reports an explicit error");
out:
	free(tree);
}

static void early_alias_efi_map(void){
	const struct mm_early_alias_range recorded[]={
		{.base=0x09000000,.end=0x09001000},
		{.base=0x50000000,.end=0x50001000},
	};
	efi_memory_descriptor descriptors[]={
		{.type=efi_mmio,.physical_start.uintn=0x09000000,.pages=1},
		{.type=efi_conventional_memory,.physical_start.uintn=0x50000000,.pages=16},
	};
	const efi_boot_mem_map map={
		.map=descriptors,.map_size=sizeof(descriptors),
		.desc_size=sizeof(*descriptors),.desc_ver=1,
	};
	struct mm_early_alias_range aliases[ARRAYLEN(recorded)];
	struct mm_early_alias_ram ram={.efi_pending=true};
	size_t count=ARRAYLEN(aliases);
	fdt tree=zalloc(4096);
	if(!tree||fdt_create_empty_tree(tree,4096)){
		check(false,"build a tree without a memory node for early alias checks");
		goto out;
	}
	ram.tree=tree;
	memcpy(aliases,recorded,sizeof(aliases));
	check(mm_phy_early_alias_test_classify(&ram,aliases,&count)&&count==2,
	      "early aliases stay undecided until the EFI map is imported");
	ram.efi_pending=false;
	check(mm_phy_early_alias_test_classify(&ram,aliases,&count)&&count==2,
	      "early aliases stay undecided while nothing describes RAM");
	ram.efi=&map;
	check(!mm_phy_early_alias_test_classify(&ram,aliases,&count)&&count==1&&
	      aliases[0].base==0x50000000&&aliases[0].end==0x50001000,
	      "an imported EFI map drops device aliases without an FDT memory node");
out:
	free(tree);
}

static void linear_mapping(void){
#ifdef __aarch64__
	const uintn_t physical=0x100000000000ULL;
	memory_map item={.base=physical,.size=PAGE_SIZE,.type=MEM_RESERVED,.flags.num=MEM_FLAG_RW|MEM_FLAG_NOMAP};
	memory_map neighbours[]={
		{.base=physical-PAGE_SIZE,.size=PAGE_SIZE,.type=MEM_RESERVED,
		 .flags.num=MEM_FLAG_RW},
		{.base=physical+PAGE_SIZE,.size=PAGE_SIZE,.type=MEM_RESERVED,
		 .flags.num=MEM_FLAG_RW},
	};
	uint8_t level;
	mm_mmu_update(&neighbours[0]);
	mm_mmu_update(&neighbours[1]);
	mm_mmu_update(&item);
	check(!mmu_lookup_map(mm_phys_to_virt(physical),&level),
	      "no-map removes the kernel linear alias");
	check(!mmu_lookup_map_in((void*)mm_phys_to_virt((uintn_t)mmu_linear_table),physical,&level),
	      "no-map removes the identity alias");
	check(mmu_lookup_map(mm_phys_to_virt(physical-PAGE_SIZE),&level)&&
	      mmu_lookup_map(mm_phys_to_virt(physical+PAGE_SIZE),&level),
	      "excluding a page preserves its mapped neighbours");
	void*alias=vmap_phys(physical,PAGE_SIZE,MEM_RESERVED,(memory_map_flags){.num=MEM_FLAG_RW});
	check(alias&&mmu_lookup_map((uintn_t)alias,&level),
	      "a driver can explicitly map no-map RAM outside the linear window");
	if(alias)vfree(alias);
	mm_mmu_update(&item);
	check(!mmu_lookup_map(mm_phys_to_virt(physical),&level),
	      "excluding an already unmapped page tolerates sparse holes");
	item.flags.num=MEM_FLAG_RW;
	mm_mmu_update(&item);
	table_desc*entry=mmu_lookup_map(mm_phys_to_virt(physical),&level);
	check(entry&&entry->block.mair_index==MAIR_INDEX_WRITE_BACK,
	      "ordinary reserved RAM uses normal write-back memory");
#endif
}

static void boot_reservations(void){
	if(!fdt_getprop(fdt_address,0,"auxiliaryos,reserved-memory-test",NULL))return;
#ifdef __aarch64__
	uint8_t early_level;
	check(early_remap_owned,"early FDT remap retains an owned body alias");
	check(early_remap_sparse,"FDT header probing leaves no direct alias of no-map RAM");
	check(early_remap_accounted,"FDT remap retains only the full body mapping");
	check(early_remap_released,"releasing the FDT body restores alias accounting");
	check(early_policy[0]&&early_policy[1],"early no-map policy covers static and exact dynamic ranges");
	check(!early_policy[2]&&!early_policy[3],
	      "unrestricted no-map requests keep direct mappings for allocator exclusion");
	check(!pl011_policy,"a wide no-map window does not cover MMIO addresses");
	check(pl011_direct&&mmu_lookup_map(mm_phys_to_virt(PL011_PHYS),&early_level),
	      "early PL011 MMIO mapping remains direct under a wide no-map window");
	check(efi_fixture_ready&&!fixture_bank_overlap(0xffffd000ULL,PAGE_SIZE)&&
	      !fixture_bank_overlap(0xfffff000ULL,PAGE_SIZE),
	      "EFI-only RAM pages are absent from DT memory banks");
	check(efi_alias_mapped,"establish an early direct alias on EFI-only RAM");
	int efi_exact=fdt_path_offset(fdt_address,"/reserved-memory/efi-exact@ffffd000");
	memory_map placement;
	check(efi_pre_map_pending&&efi_exact_policy,
	      "EFI conventional RAM enables exact no-map policy before map import");
	check(efi_exact>=0&&!mm_fdt_reserved_map(fdt_address,efi_exact,0,&placement)&&
	      placement.base==0xffffd000ULL&&placement.size==PAGE_SIZE&&
	      placement.flags.bits.nomap,
	      "the EFI exact no-map window resolves at its allocator placement");
	bool efi_exact_kept=efi_exact_policy;
	for(size_t i=0;i<ARRAYLEN(efi_exact_alias);i++){
		uintn_t va=efi_exact_alias[i];
		if(va<VIRT_VMALLOC_START||va>=VIRT_VMALLOC_END||
		   !mmu_lookup_map(va,&early_level))efi_exact_kept=false;
		else vfree((void*)(uintptr_t)round_down(va,PAGE_SIZE));
		efi_exact_alias[i]=0;
	}
	check(efi_exact_kept,"an exact alloc-ranges window keeps the early caller's alias on EFI RAM");
	check(!mmu_lookup_map(mm_phys_to_virt(0xffffd000ULL),&early_level),
	      "the EFI exact no-map reservation removes the linear alias");
	int exact=fdt_path_offset(fdt_address,"/reserved-memory/exact@74000000");
	check(!mm_fdt_reserved_map(fdt_address,exact,0,&placement)&&placement.base==0x74000000&&
	      placement.size==0x400000&&placement.flags.bits.nomap,
	      "explicit early aliases leave the exact no-map window available");
	bool exact_kept=early_policy[1];
	for(size_t i=0;i<ARRAYLEN(early_alias[1]);i++){
		uintn_t va=early_alias[1][i];
		if(va<VIRT_VMALLOC_START||va>=VIRT_VMALLOC_END||
		   !mmu_lookup_map(va,&early_level))exact_kept=false;
	}
	check(exact_kept,"an exact alloc-ranges window keeps the early caller's alias");
	exact = fdt_path_offset(fdt_address, "/reserved-memory/exact@c2000000");
	check(!mm_fdt_reserved_map(fdt_address, exact, 0, &placement) &&
	      placement.base == 0xc2000000 && placement.size == 0x400000 &&
	      placement.flags.bits.nomap,
	      "the fixed dynamic window resolves at its allocator placement");
	check(disjoint_mapped,"establish the second disjoint early direct alias");
	for(size_t i=0;i<ARRAYLEN(direct_cases);i++){
		int node=fdt_path_offset(fdt_address,direct_cases[i].path);
		check(direct_mapped[i]&&!mm_fdt_reserved_map(fdt_address,node,0,&placement)&&
		      placement.base==direct_cases[i].expected,
		      "dynamic no-map placement skips early direct aliases");
	}
	int efi_node=fdt_path_offset(fdt_address,"/reserved-memory/efi-anywhere");
	check(efi_node>=0&&!mm_fdt_reserved_map(fdt_address,efi_node,0,&placement)&&
	      placement.base==0xffffe000ULL&&placement.size==PAGE_SIZE&&
	      placement.flags.bits.nomap,
	      "an unrestricted no-map reservation skips an EFI-only direct alias");
	check(mmu_lookup_map(mm_phys_to_virt(0xfffff000ULL),&early_level),
	      "the EFI-only early direct alias stays mapped after an unrestricted no-map reservation");
	for(size_t target=0;target<EARLY_TARGETS;target++){
		for(size_t i=0;i<ARRAYLEN(early_alias[target]);i++){
			uintn_t alias_va=early_alias[target][i];
			bool alias=alias_va>=VIRT_VMALLOC_START&&alias_va<VIRT_VMALLOC_END;
			if(early_policy[target])check(alias&&mmu_lookup_map(alias_va,&early_level)&&
			      !mmu_lookup_map(mm_phys_to_virt(early_physical[target]),&early_level),
			      "bounded no-map candidates retain explicit aliases for every caller type");
			else check(!alias&&mmu_lookup_map(alias_va,&early_level),
			      "unrestricted no-map requests retain the early direct alias");
			if(alias)vfree((void*)(uintptr_t)round_down(alias_va,PAGE_SIZE));
			early_alias[target][i]=0;
		}
	}
#endif
	memory_map dynamic[8]={0};
	size_t dynamic_count=0;
	int parent=of_path_offset(fdt_address,"/reserved-memory"),node;
	if(parent<0){check(false,"find boot reservation fixture");return;}
	fdt_for_each_subnode(node,fdt_address,parent){
		memory_map expected,actual;
		int ret;
		int length;
		bool is_dynamic=!fdt_getprop(fdt_address,node,"reg",&length);
		/* reclaimable pools may be given back already: reusable_claims() checks them */
		const char*rname=fdt_get_name(fdt_address,node,NULL);
		if(fdt_getprop(fdt_address,node,"reusable",NULL)||
		   !strcmp(rname,"dynamic-unused")||!strncmp(rname,"dynamic-bulk-",13))continue;
		ret=mm_fdt_reserved_map(fdt_address,node,0,&expected);
		if(ret==-FDT_ERR_NOTFOUND&&
		   fdt_getprop(fdt_address,node,"iommu-addresses",NULL))continue;
		if(ret||!expected.size){
			check(false,"resolve boot reservation fixture placement");
			continue;
		}
		if(is_dynamic&&expected.flags.bits.nomap&&dynamic_count<ARRAYLEN(dynamic)){
			for(size_t i=0;i<dynamic_count;i++)
				check(expected.base+expected.size<=dynamic[i].base||
				      expected.base>=dynamic[i].base+dynamic[i].size,
				      "dynamic no-map allocations do not overlap each other");
			dynamic[dynamic_count++]=expected;
		}
		check(mm_lookup_phy_map_item(&actual,expected.base)&&actual.type==MEM_RESERVED&&
		      actual.flags.bits.nomap==expected.flags.bits.nomap&&
		      !mm_physical_managed(expected.base,expected.size),
		      "boot scanner reserves fixture RAM with its no-map policy");
		const char*label=fdt_getprop(fdt_address,node,"label",NULL);
		bool splash=label&&!strcmp(label,"cont_splash_region");
		check(actual.flags.bits.uncached==splash,
		      "firmware framebuffer reservation carries Normal-NC");
		if(expected.flags.bits.nomap&&!early_policy[2]){
			for(size_t target=2;target<EARLY_TARGETS;target++)
				check(expected.base+expected.size<=early_physical[target]||
				      expected.base>=early_physical[target]+early_span[target],
				      "dynamic no-map allocation avoids early direct-alias pages");
		}
#ifdef __aarch64__
		uint8_t level;
		for(uint64_t at=expected.base;at<expected.base+expected.size;at+=PAGE_SIZE){
			table_desc*entry=mmu_lookup_map(mm_phys_to_virt(at),&level);
			unsigned mair=expected.flags.bits.uncached?
				MAIR_INDEX_NON_CACHE:MAIR_INDEX_WRITE_BACK;
			check(expected.flags.bits.nomap?!entry:entry&&entry->block.mair_index==mair,
			      "boot page tables match every reserved fixture page");
		}
		if(!expected.flags.bits.nomap)continue;
		check(!mm_map_kernel_phy_block(expected.base,PAGE_SIZE,MEM_RESERVED,
		      (memory_map_flags){.num=MEM_FLAG_RW})&&errno==EACCES,
		      "direct-map requests cannot recreate a no-map alias");
		if(splash)continue;
		driver drv={.features.translatable=true},bus_driver={.type=DRIVER_BUS};
		device bus={.driver=&bus_driver,.status=DEVICE_STARTED};
		device dev={.id="nomap-test",.driver=&drv,.parent=&bus};
		device_mem*resource=device_mem_add_locked(&dev,expected.base+1,expected.size-2);
		check(resource&&resource->mapping&&
		      !mmu_lookup_map(mm_phys_to_virt(expected.base),&level),
		      "device resources map no-map RAM without recreating a linear alias");
		if(resource){
			uintn_t alias=resource->base;
			device_retranslate_locked(&dev);
			check(resource->base==alias&&mmu_lookup_map(alias,&level),
			      "unchanged bus translation preserves a driver's cached alias");
			alias=resource->base;
			check(!device_mem_remove_locked(&dev,alias)&&!mmu_lookup_map(alias,&level),
			      "removing a device resource releases its explicit alias");
		}
#endif
	}
}

/*
 * Releasing a reusable pool's piece: another reservation is never freed, a
 * piece the allocator refuses is reserved again, and a piece is given once.
 * Uses the fixture's mapped page; runs after the boot checks need it.
 */
static void reusable_release(void){
	const uintn_t base=0x70004000;
	const size_t len=PAGE_SIZE;
	mm_page_hotplug_part part={.phys=base,.len=len};
	memory_map item;
	bool reserved;
	if(!fdt_getprop(fdt_address,0,"auxiliaryos,reserved-memory-test",NULL))return;
	check(mm_phy_release_reserved(base,len,"other")==EBUSY,
	      "a release names the reservation it frees");
	check(of_reserved_memory_release(base-PAGE_SIZE,2*len)==EBUSY,
	      "a release refuses RAM outside the reservation");
	of_reserved_memory_test_fail_add(true);
	check(of_reserved_memory_release(base,len)==ENOSPC,
	      "a piece the allocator refuses reports the failure");
	of_reserved_memory_test_fail_add(false);
	reserved=mm_lookup_phy_map_item(&item,base)&&item.type==MEM_RESERVED;
	check(reserved&&!mm_physical_managed(base,len),
	      "a refused piece is reserved again, not lost");
	check(!kexec_physical_ram(base,len),
	      "a machine handoff does not take a reserved piece for RAM");
	check(of_reserved_memory_release(base,len)==0&&mm_physical_managed(base,len),
	      "a released piece goes to the allocator");
	check(kexec_physical_ram(base,len),
	      "a machine handoff takes a released piece for RAM it may preserve");
	check(mm_lookup_phy_map_item(&item,base)&&item.type==MEM_HEAP&&
	      item.base<=base&&item.base+item.size>=base+len,
	      "a released piece is RAM in the physical map a loader's memory map is made from");
	check(of_reserved_memory_release(base,len)==EBUSY,
	      "a released piece is not released twice");
	check(mm_hotplug_add_parts(&part,1,NULL)==0,
	      "an online piece is not onlined twice");
}

/*
 * A kexec's free RAM as a hotplug list longer than the physical map, imported
 * into the fixture's released 32 MiB: three touching parts, then single pages
 * one page apart. All of it reaches the allocator and a handoff, the touching
 * parts share an entry, and devices registering after it still find room in
 * the map.
 */
#define FRAGMENTED_BASE 0x72000000U
#define FRAGMENTED_SINGLES (MEM_MAP_MAX-2U)
static void fragmented_hotplug(void){
	const uint64_t mmio=UINT64_C(0x5000000000);
	const uintn_t singles=FRAGMENTED_BASE+4U*PAGE_SIZE;
	mm_page_hotplug_part*parts;
	memory_map item;
	size_t count=3U+FRAGMENTED_SINGLES,bytes=0,managed=0,windows=0;
	if(!fdt_getprop(fdt_address,0,"auxiliaryos,reserved-memory-test",NULL))return;
	parts=malloc(count*sizeof(*parts));
	check(parts!=NULL,"allocate a kexec-sized hotplug list");
	if(!parts)return;
	parts[0]=(mm_page_hotplug_part){.phys=FRAGMENTED_BASE,.len=PAGE_SIZE};
	parts[1]=(mm_page_hotplug_part){.phys=FRAGMENTED_BASE+PAGE_SIZE,.len=PAGE_SIZE};
	parts[2]=(mm_page_hotplug_part){.phys=FRAGMENTED_BASE+2U*PAGE_SIZE,.len=2U*PAGE_SIZE};
	for(size_t i=0;i<FRAGMENTED_SINGLES;i++)
		parts[3+i]=(mm_page_hotplug_part){.phys=singles+i*2U*PAGE_SIZE,.len=PAGE_SIZE};
	for(size_t i=0;i<count;i++)bytes+=parts[i].len;
	check(mm_phy_release_reserved(FRAGMENTED_BASE,0x2000000U,"fdt-rsv-reg")==0,
	      "release the fixture's room for the hotplug list");
	check(mm_hotplug_add_parts(parts,count,NULL)==bytes,
	      "a hotplug list longer than the physical map is added whole");
	for(size_t i=0;i<count;i++)
		if(mm_physical_managed(parts[i].phys,parts[i].len)&&kexec_physical_ram(parts[i].phys,parts[i].len))
			managed++;
	check(count>MEM_MAP_MAX&&managed==count,"every part reaches the allocator and a handoff");
	check(!mm_physical_managed(singles+PAGE_SIZE,PAGE_SIZE),"the holes between the parts stay out");
	check(mm_lookup_phy_map_item(&item,FRAGMENTED_BASE)&&item.type==MEM_HEAP&&
	      item.base<=FRAGMENTED_BASE&&item.base+item.size>=FRAGMENTED_BASE+4U*PAGE_SIZE,
	      "touching hotplug parts share one physical map entry");
	check(!mm_get_phy_map_item(&item,MEM_AVAILABLE,0),"every boot RAM bank became heap");
	for(unsigned i=0;i<8;i++)
		if(!mm_add_phy_mem_simple("hotplug-test-window",MEM_MMIO,mmio+i*2U*PAGE_SIZE,PAGE_SIZE,MEM_FLAG_RW))
			windows++;
	check(windows==8,"device windows still register after the hotplug list");
	free(parts);
}

static int pending_consumer_probe(device*dev){
	(void)dev;
	return EPROBE_DEFER;
}

static of_match pending_consumer_match[]={
	{"auxiliaryos,reserved-memory-pending-test",NULL},
	{NULL,NULL},
};

static driver pending_consumer_driver={
	.id="fdt-reserved-pending-test",
	.name="Reserved memory pending consumer test",
	.type=DRIVER_GENERIC,
	.of=pending_consumer_match,
	.probe=pending_consumer_probe,
};
REGISTER_DRIVER(pending_consumer_driver);

static int driver_owned_pool_probe(device*dev){
	(void)dev;
	return 0;
}

static of_match driver_owned_pool_match[]={
	{"auxiliaryos,reserved-memory-driver-test",NULL},
	{NULL,NULL},
};

static driver driver_owned_pool_driver={
	.id="fdt-reserved-driver-owned-test",
	.name="Reserved memory driver-owned test",
	.type=DRIVER_GENERIC,
	.of=driver_owned_pool_match,
	.probe=driver_owned_pool_probe,
};
REGISTER_DRIVER(driver_owned_pool_driver);

/*
 * The reclaim keeps a pool claimed before it and gives back one nobody
 * claims; a claim coming after that (a module loaded late) is refused.
 */
static void reusable_claims(void){
	of_node unused={.fdt=&fdt_address};
	of_node claimed={.fdt=&fdt_address};
	of_node fixed={.fdt=&fdt_address};
	of_node disabled_pool={.fdt=&fdt_address};
	of_node ancestor_disabled={.fdt=&fdt_address};
	of_node walk_kept={.fdt=&fdt_address};
	of_node chosen_fb={.fdt=&fdt_address};
	of_node multi_a={.fdt=&fdt_address};
	of_node multi_b={.fdt=&fdt_address};
	of_node nophandle={.fdt=&fdt_address};
	of_node dyn_unused={.fdt=&fdt_address};
	of_node dyn_claimed={.fdt=&fdt_address};
	of_node dyn_pending={.fdt=&fdt_address};
	of_node fixed_alloc={.fdt=&fdt_address};
	of_node driver_owned={.fdt=&fdt_address};
	memory_map dyn_unused_map,dyn_claimed_map,dyn_pending_map,fixed_alloc_map;
	if(!fdt_getprop(fdt_address,0,"auxiliaryos,reserved-memory-test",NULL))return;
	unused.node=fdt_path_offset(fdt_address,"/reserved-memory/reusable@70010000");
	claimed.node=fdt_path_offset(fdt_address,"/reserved-memory/claimed@70020000");
	fixed.node=fdt_path_offset(fdt_address,"/reserved-memory/mapped@70004000");
	disabled_pool.node=fdt_path_offset(fdt_address,"/reserved-memory/reusable-disabled@700a0000");
	ancestor_disabled.node=fdt_path_offset(fdt_address,"/reserved-memory/reusable-ancestor-disabled@70040000");
	walk_kept.node=fdt_path_offset(fdt_address,"/reserved-memory/reusable-walk-kept@70050000");
	chosen_fb.node=fdt_path_offset(fdt_address,"/reserved-memory/reusable-chosen-fb@70060000");
	multi_a.node=fdt_path_offset(fdt_address,"/reserved-memory/reusable-multi-a@70070000");
	multi_b.node=fdt_path_offset(fdt_address,"/reserved-memory/reusable-multi-b@70080000");
	nophandle.node=fdt_path_offset(fdt_address,"/reserved-memory/reusable-nophandle@70090000");
	dyn_unused.node=fdt_path_offset(fdt_address,"/reserved-memory/dynamic-unused");
	dyn_claimed.node=fdt_path_offset(fdt_address,"/reserved-memory/dynamic-claimed");
	dyn_pending.node=fdt_path_offset(fdt_address,"/reserved-memory/dynamic-pending");
	fixed_alloc.node=fdt_path_offset(fdt_address,"/reserved-memory/fixed-alloc");
	driver_owned.node=fdt_path_offset(fdt_address,"/reserved-memory/driver-owned@700b0000");
	check(unused.node>=0&&claimed.node>=0&&fixed.node>=0&&disabled_pool.node>=0&&
	      ancestor_disabled.node>=0&&walk_kept.node>=0&&chosen_fb.node>=0&&
	      multi_a.node>=0&&multi_b.node>=0&&nophandle.node>=0&&
	      dyn_unused.node>=0&&dyn_claimed.node>=0&&dyn_pending.node>=0&&fixed_alloc.node>=0&&
	      driver_owned.node>=0,
	      "find the reusable pool fixtures");
	if(unused.node<0||claimed.node<0||fixed.node<0||disabled_pool.node<0||
	   ancestor_disabled.node<0||walk_kept.node<0||chosen_fb.node<0||
	   multi_a.node<0||multi_b.node<0||nophandle.node<0||
	   dyn_unused.node<0||dyn_claimed.node<0||dyn_pending.node<0||fixed_alloc.node<0||
	   driver_owned.node<0)return;
	of_reserved_memory_reclaim();
	check(!mm_physical_managed(0x70020000,0x2000)&&
	      !mm_physical_managed(0x700b0000,0x2000)&&
	      of_reserved_memory_held_pages()==12,
	      "only kept reusable pools stay reserved and count as held");
	check(mm_physical_managed(0x70010000,0x2000),
	      "a pool nobody claims goes to the allocator");
	check(mm_physical_managed(0x700a0000,0x2000),
	      "a disabled-consumer reusable pool with colliding non-region prop is reclaimed");
	check(!mm_physical_managed(0x700b0000,0x2000),
	      "a reserved-memory child with its own compatible and driver stays reserved");
	check(mm_physical_managed(0x70040000,0x2000),
	      "a reusable pool under a disabled ancestor container is reclaimed");
	check(!mm_physical_managed(0x70050000,0x2000),
	      "an active consumer keeps its fixed reusable pool via the walk");
	check(!mm_physical_managed(0x70060000,0x2000),
	      "a /chosen framebuffer consumer keeps its reusable pool via the walk");
	check(!mm_physical_managed(0x70070000,0x2000)&&!mm_physical_managed(0x70080000,0x2000),
	      "a multi-region consumer keeps every named pool past a zero entry");
	check(mm_physical_managed(0x70090000,0x2000),
	      "a zero memory-region entry does not pin a phandle-less pool");
	check(!mm_fdt_reserved_map(fdt_address,dyn_unused.node,0,&dyn_unused_map)&&
	      mm_physical_managed(dyn_unused_map.base,dyn_unused_map.size),
	      "an unclaimed flexible dynamic non-no-map pool goes to the allocator");
	check(!mm_fdt_reserved_map(fdt_address,dyn_claimed.node,0,&dyn_claimed_map)&&
	      !mm_physical_managed(dyn_claimed_map.base,dyn_claimed_map.size),
	      "a claimed flexible dynamic allocation stays reserved");
	check(!mm_fdt_reserved_map(fdt_address,fixed_alloc.node,0,&fixed_alloc_map)&&
	      !mm_physical_managed(fixed_alloc_map.base,fixed_alloc_map.size),
	      "a fixed-address alloc-ranges reservation without reusable stays reserved");
	check(of_reserved_memory_claim(&unused)==EBUSY,
	      "a claim after the pool was given back is refused");
	check(of_reserved_memory_claim(&disabled_pool)==EBUSY,
	      "a late claim on a reclaimed disabled-consumer pool is refused");
	check(of_reserved_memory_claim(&ancestor_disabled)==EBUSY,
	      "a late claim on a reclaimed ancestor-disabled pool is refused");
	check(of_reserved_memory_claim(&nophandle)==EBUSY,
	      "a late claim on a reclaimed phandle-less control pool is refused");
	check(of_reserved_memory_claim(&dyn_unused)==EBUSY,
	      "a late claim on a reclaimed dynamic allocation is refused");
	check(of_reserved_memory_claim(&walk_kept)==0,
	      "a late claim on a walk-kept consumer pool succeeds");
	check(of_reserved_memory_claim(&chosen_fb)==0,
	      "a late claim on a /chosen framebuffer pool succeeds");
	check(of_reserved_memory_claim(&multi_a)==0&&of_reserved_memory_claim(&multi_b)==0,
	      "late claims on both multi-region pools succeed");
	check(of_reserved_memory_claim(&claimed)==0,
	      "a kept pool can be claimed again");
	check(of_reserved_memory_claim(&dyn_claimed)==0,
	      "a kept dynamic allocation can be claimed again");
	check(of_reserved_memory_claim(&fixed)==0,
	      "a pool that is not reusable is never refused");
	check(of_reserved_memory_claim(&fixed_alloc)==0,
	      "a fixed alloc-ranges reservation is never refused");
	check(!mm_fdt_reserved_map(fdt_address,dyn_pending.node,0,&dyn_pending_map)&&
	      !mm_physical_managed(dyn_pending_map.base,dyn_pending_map.size),
	      "a pending matched driver keeps its flexible dynamic pool via the walk");
	check(of_reserved_memory_claim(&dyn_pending)==0,
	      "a pending matched driver claims its retained pool after >64 pools are reclaimed");
	unsigned bulk_reclaimed=0,bulk_refused=0;
	for(unsigned i=0;i<65;i++){
		char path[48];
		of_node bulk={.fdt=&fdt_address};
		memory_map bm;
		snprintf(path,sizeof(path),"/reserved-memory/dynamic-bulk-%02u",i);
		bulk.node=fdt_path_offset(fdt_address,path);
		if(bulk.node>=0&&!mm_fdt_reserved_map(fdt_address,bulk.node,0,&bm)&&
		   mm_physical_managed(bm.base,bm.size))bulk_reclaimed++;
		if(bulk.node>=0&&of_reserved_memory_claim(&bulk)==EBUSY)bulk_refused++;
	}
	check(bulk_reclaimed==65,
	      "all 65 unused flexible dynamic pools are reclaimed into the allocator");
	check(bulk_refused==65,
	      "late claims on all 65 reclaimed flexible dynamic pools are refused");
}

static int reserved_selftest(void){
	fdt tree=zalloc(4096);
	memory_map item;
	uint64_t base,size;
	int node,r=EIO;
	passed=failed=0;
	if(!tree)return ENOMEM;
	for(unsigned cells=1;cells<=2;cells++){
		fdt32_t ranges[]={0,cpu_to_fdt32(0xc2000000),0,cpu_to_fdt32(0x400000)};
		fdt32_t requested[]={0,cpu_to_fdt32(0x400000)};
		fdt32_t tuple[4];
		uint64_t length,alignment,allocated;
		fdt_clear_reserved_allocs(tree);
		if((node=reserved_tree(tree,cells,4096))<0)goto out;
		if(cells==1)tuple[0]=ranges[1],tuple[1]=ranges[3];
		else memcpy(tuple,ranges,sizeof(tuple));
		#define SET(_name,_data,_length) do{if(fdt_setprop(tree,node,_name,_data,_length))goto out;}while(0)
		SET("size",requested+2-cells,cells*sizeof(fdt32_t));
		SET("alloc-ranges",tuple,2*cells*sizeof(fdt32_t));
		check(fdt_get_reserved_reg(tree,node,0,&base,&size)==-FDT_ERR_NOTFOUND&&!base&&!size,
			"an exact alloc-ranges request waits for the allocator");
		check(fdt_get_reserved_alloc(tree,node,0,&base,&length,&size,&alignment)&&
		      base==0xc2000000&&length==0x400000&&size==0x400000&&!alignment,
			"report an exact allocation request with the parent's cell widths");
		SET("no-map",NULL,0);
		check(mm_fdt_check_initrd_range(tree,0xc2000000,PAGE_SIZE)==EACCES,
			"reject an initrd that overlaps an exact no-map allocation window");
		if(fdt_delprop(tree,node,"no-map"))goto out;
		check(fdt_get_reserved_reg(tree,node,1,&base,&size)==-FDT_ERR_NOTFOUND&&!base&&!size,
			"a single allocation has no second resource");
		SET("alignment",requested+2-cells,cells*sizeof(fdt32_t));
		check(fdt_get_reserved_alloc(tree,node,0,&base,&length,&size,&alignment)&&
		      alignment==0x400000,"report an aligned allocation request");
		requested[1]=cpu_to_fdt32(0x400001);
		SET("alignment",requested+2-cells,cells*sizeof(fdt32_t));
		check(!fdt_get_reserved_alloc(tree,node,0,&base,&length,&size,&alignment),
			"reject non-power-of-two alignment");
		requested[1]=cpu_to_fdt32(0x4000000);
		SET("alignment",requested+2-cells,cells*sizeof(fdt32_t));
		check(fdt_get_reserved_alloc(tree,node,0,&base,&length,&size,&alignment),
			"accept an allocation range whose start needs alignment");
		check(!fdt_set_reserved_alloc(tree,node,0xc2000000,0x400000),
			"reject an unaligned allocator placement");
		if(fdt_delprop(tree,node,"alignment"))goto out;
		requested[1]=cpu_to_fdt32(0x200000);
		SET("size",requested+2-cells,cells*sizeof(fdt32_t));
		check(fdt_get_reserved_reg(tree,node,0,&base,&size)==-FDT_ERR_NOTFOUND,"flexible allocations require an allocator");
		check(fdt_get_reserved_alloc(tree,node,0,&base,&length,&size,&alignment)&&
		      base==0xc2000000&&length==0x400000&&size==0x200000&&!alignment,
		      "report a flexible allocation request and its containing range");
		check(!fdt_get_reserved_alloc(tree,node,1,&base,&length,&size,&alignment),
		      "a single alloc-ranges tuple has no second range");
		check(fdt_set_reserved_alloc(tree,node,0xc2200000,0x200000),
		      "record an allocator-chosen placement");
		check(!fdt_get_reserved_reg(tree,node,0,&allocated,&size)&&
		      allocated==0xc2200000&&size==0x200000,
		      "reserved-memory resolution returns the allocator's placement");
		check(!fdt_set_reserved_alloc(tree,node,0xc2f00000,0x200000),
		      "reject a placement outside alloc-ranges");
		SET("reg",tuple,2*cells*sizeof(fdt32_t));
		check(!fdt_get_reserved_reg(tree,node,0,&base,&size)&&base==0xc2000000&&size==0x400000,
			"static reg takes precedence over allocation properties");
		SET("reg",tuple,sizeof(fdt32_t));
		check(fdt_get_reserved_reg(tree,node,0,&base,&size)==-FDT_ERR_BADVALUE,"malformed reg cannot fall back to allocation properties");
		SET("reg",tuple,2*cells*sizeof(fdt32_t));
		SET("status","disabled",sizeof("disabled"));
		check(fdt_get_reserved_reg(tree,node,0,&base,&size)==-FDT_ERR_NOTFOUND,"disabled reserved regions are ignored");
		#undef SET
	}
	if((node=reserved_tree(tree,2,4096))<0)goto out;
	check(fdt_get_reserved_reg(tree,node,0,&base,&size)==-FDT_ERR_BADVALUE,
	      "reject reserved-memory nodes without a physical or IOVA descriptor");
	{
		int parent,provider=fdt_add_subnode(tree,0,"iommu-provider");
		fdt32_t iommu[]={cpu_to_fdt32(1),0,0,0,cpu_to_fdt32(PAGE_SIZE)};
		if(provider<0||fdt_setprop_u32(tree,provider,"phandle",1)||
		   fdt_setprop_u32(tree,provider,"#address-cells",2)||
		   fdt_setprop_u32(tree,provider,"#size-cells",2))
			goto out;
		parent=fdt_path_offset(tree,"/reserved-memory");
		if(parent<0)goto out;
		node=fdt_subnode_offset(tree,parent,"console");
		if(node<0||
		   fdt_setprop(tree,node,"iommu-addresses",iommu,sizeof(iommu)))
			goto out;
	}
	check(fdt_get_reserved_reg(tree,node,0,&base,&size)==-FDT_ERR_NOTFOUND&&
	      !base&&!size,
	      "ignore IOMMU-only reserved-memory nodes without physical backing");
	check(mm_fdt_reserved_map(tree,node,0,&item)==-FDT_ERR_NOTFOUND,
	      "physical reservation mapping skips IOMMU-only nodes");
	check(!mm_fdt_check_initrd_range(tree,0xc2000000,PAGE_SIZE),
	      "initrd reservation checks skip IOMMU-only nodes");
	{
		const fdt64_t range[]={cpu_to_fdt64(0xc2000000),cpu_to_fdt64(PAGE_SIZE)};
		if(fdt_setprop(tree,node,"alloc-ranges",range,sizeof(range)))goto out;
		check(fdt_get_reserved_reg(tree,node,0,&base,&size)==-FDT_ERR_BADVALUE,
		      "reject allocation ranges without a size");
	}
	if((node=reserved_tree(tree,2,4096))<0)goto out;
	{
		fdt64_t overflow[] = {
			cpu_to_fdt64(PHY_ADDR_MAX + 1ULL), cpu_to_fdt64(PAGE_SIZE),
		};
		if (fdt_setprop(tree, node, "reg", overflow, sizeof(overflow)))
			goto out;
		r = fdt_get_reserved_reg(tree, node, 0, &base, &size);
		check(r == -FDT_ERR_BADVALUE, "reject a base above physical memory");
		overflow[0] = cpu_to_fdt64(PHY_ADDR_MAX - PAGE_SIZE + 1);
		overflow[1] = cpu_to_fdt64(UINT64_MAX);
		if (fdt_setprop(tree, node, "reg", overflow, sizeof(overflow)))
			goto out;
		r = fdt_get_reserved_reg(tree, node, 0, &base, &size);
		check(r == -FDT_ERR_BADVALUE, "reject a fixed range whose end overflows");
		overflow[0] = cpu_to_fdt64(UINT64_MAX - 4095);
		overflow[1] = cpu_to_fdt64(4096);
		if (fdt_setprop_u64(tree, node, "size", 4096) ||
		    fdt_setprop(tree, node, "alloc-ranges", overflow, sizeof(overflow)) ||
		    fdt_delprop(tree, node, "reg"))
			goto out;
		r = fdt_get_reserved_reg(tree, node, 0, &base, &size);
		check(r == -FDT_ERR_BADVALUE, "reject overflowing fixed allocations");
	}
	if((node=reserved_tree(tree,2,4096))<0)goto out;
	{
		fdt64_t reg[]={cpu_to_fdt64(0xc2000000),cpu_to_fdt64(PAGE_SIZE)};
		int parent=fdt_path_offset(tree,"/reserved-memory");
		memory_map fast={0};
		if(parent<0||fdt_setprop(tree,node,"reg",reg,sizeof(reg))||
		   fdt_setprop_string(tree,node,"compatible","ramoops"))
			goto out;
		r=mm_fdt_reserved_map(tree,node,0,&item);
		check(!r&&item.flags.bits.uncached&&!item.flags.bits.unbuffered&&
		      !item.flags.bits.write_through,
		      "ramoops default mem-type uses uncached flags");
		r=mm_fdt_reserved_map_with_parent(tree,parent,node,0,&fast);
		check(!r&&fast.base==item.base&&fast.size==item.size&&
		      fast.flags.num==item.flags.num,
		      "parent-cached reserved-memory map matches standard lookup");
		if(fdt_setprop(tree,node,"unbuffered",NULL,0))goto out;
		r=mm_fdt_reserved_map(tree,node,0,&item);
		check(!r&&!item.flags.bits.uncached&&item.flags.bits.unbuffered&&
		      !item.flags.bits.write_through,
		      "ramoops unbuffered uses unbuffered flags");
		if(fdt_setprop_u32(tree,node,"mem-type",2))goto out;
		r=mm_fdt_reserved_map(tree,node,0,&item);
		check(!r&&!item.flags.bits.uncached&&!item.flags.bits.unbuffered&&
		      item.flags.bits.write_through,
		      "ramoops mem-type=2 uses write-through flags");
	}
	r=many_allocations();
	if(!r)r=reservation_mapping();
	if(!r)early_alias_table();
	if(!r)early_alias_efi_map();
	if(!r)linear_mapping();
	if(!r)boot_reservations();
	if(!r)reusable_claims();
	if(!r)reusable_release();
	if(!r)fragmented_hotplug();
	if(!r&&failed)r=EIO;
out:
	if(r&&!failed)failed++,log_error("FAIL: construct reserved-memory fixture");
	fdt_clear_reserved_allocs(tree);
	free(tree);
	log_info("reserved memory self test done: %u passed, %u failed",passed,failed);
	return r;
}

REGISTER_DRIVER_SELFTEST(fdt_reserved,"fdt-reserved","Reserved-memory resource resolution",reserved_selftest,SELFTEST_DEFAULT);
