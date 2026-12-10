/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"uefi-memory-test-stubs.h"

/* Use the actual importer, inventory, normalizer and early physical allocator. */
#ifndef PHY_MEMORY_SOURCE
#define PHY_MEMORY_SOURCE "../kernel/mm/physical.c"
#endif
#ifndef UEFI_MEMORY_SOURCE
#define UEFI_MEMORY_SOURCE "../kernel/mm/uefi.c"
#endif
#ifndef UEFI_FDT_SOURCE
#define UEFI_FDT_SOURCE "../kernel/uefi/runtime/fdt.c"
#endif
#include PHY_MEMORY_SOURCE
#undef TAG
#include UEFI_MEMORY_SOURCE
#undef TAG
#include "../kernel/mm/early.c"
#undef TAG
#include "../kernel/uefi/runtime/boot-map.c"
#undef TAG
#include UEFI_FDT_SOURCE
#undef TAG
#include "../kernel/drivers/base/fdt.c"
#undef TAG
static unsigned fdt_injection,reserver_calls;
static const char*refused_name;
static int fdt_test_registration(const char*name,mem_type type,uint64_t base,uint64_t size,uint32_t flags){
	if(fdt_injection&&type==MEM_RESERVED&&base==0x1004000){
		memory_map item={.base=base,.size=size,.type=MEM_KERNEL,.flags.num=flags};
		if(fdt_injection==2)strlcpy(item.name,name,sizeof(item.name));
		return mm_add_phy_mem(&item);
	}
	return mm_add_phy_mem_simple(name,type,base,size,flags);
}
#define mm_add_phy_mem_simple fdt_test_registration
#include "../kernel/mm/fdt.c"
#undef mm_add_phy_mem_simple

efi_runtime efi_rt;
void*fdt_phy_address,*fdt_virt_address,*image_phy_start;
uint8_t kernel_start[3*PAGE_SIZE],setupheap_start[4096],setupheap_end[1];
/* A three page image, so the importer can tell where the kernel sits. */
__asm__(".globl kernel_end\n.set kernel_end,kernel_start+12288");
static jmp_buf failure;
static char panic_message[256];
static uintn_t mapping_failure;
static bool valid_st,valid_rt;
static uint8_t tree[16384];
#define STALE_MAP_COUNT 4097U
#define LARGE_MAP_COUNT 2000U
#define MEDIUM_MAP_COUNT 1023U
#define TEST_MAP_COUNT STALE_MAP_COUNT
#define EXISTING_MAP_COUNT (MEM_MAP_MAX - 2U)
static efi_memory_descriptor descriptors[TEST_MAP_COUNT];
static efi_runtime_services rt;
static efi_system_table st={.runtime_services=&rt};

noreturn void panic(const char*fmt,...){
	va_list args;va_start(args,fmt);vsnprintf(panic_message,sizeof(panic_message),fmt,args);va_end(args);
	longjmp(failure,1);
}
bool efi_check_st(efi_system_table*t){(void)t;return valid_st;}
bool efi_check_rt(efi_runtime_services*t){(void)t;return valid_rt;}
uintn_t mm_map_kernel_phy_mem(uintn_t p,size_t n,mem_type t,memory_map_flags f){
	(void)n;(void)t;(void)f;return p==mapping_failure?0:p;
}
void mm_mmu_update(memory_map*m){(void)m;}
void ramoops_reserve_live(void){}
void mm_print_phy_map(void){}
uint32_t crc32(const void*p,size_t n){
	const uint8_t*b=p;uint32_t value=~0U;
	while(n--){value^=*b++;for(unsigned i=0;i<8;i++)value=(value>>1)^((0U-(value&1))&0xedb88320U);}
	return ~value;
}
static void setup(bool stopped,unsigned count){
	assert(count <= TEST_MAP_COUNT);
	mm_phy_map_reset();memzero(&efi_rt,sizeof(efi_rt));memzero(descriptors,sizeof(descriptors));
	valid_st=valid_rt=true;mapping_failure=0;panic_message[0]=0;test_reserver.value=NULL;
	fdt_injection=reserver_calls=0;refused_name=NULL;
	fdt_phy_address=image_phy_start=NULL;
	assert(!fdt_create_empty_tree(tree,sizeof(tree)));
	int node=fdt_add_subnode(tree,0,"chosen");assert(node>=0);fdt_virt_address=tree;
	assert(!fdt_setprop_u32(tree,node,"auxiliaryos,pci-dma-stopped",stopped));
	assert(!fdt_setprop_u64(tree,node,"linux,uefi-system-table",(uintptr_t)&st));
	assert(!fdt_setprop_u64(tree,node,"linux,uefi-mmap-start",(uintptr_t)descriptors));
	assert(!fdt_setprop_u32(tree,node,"linux,uefi-mmap-size",count*sizeof(*descriptors)));
	assert(!fdt_setprop_u32(tree,node,"linux,uefi-mmap-desc-size",sizeof(*descriptors)));
	assert(!fdt_setprop_u32(tree,node,"linux,uefi-mmap-desc-ver",1));
	assert(!mm_add_phy_mem_simple("DT memory",MEM_AVAILABLE,0x1000000,0x1000000,MEM_FLAG_RWX));
	for(unsigned i=0;i<count;i++)descriptors[i]=(efi_memory_descriptor){
		.type=efi_loader_data,.physical_start.uintn=0x1000000+i*2*PAGE_SIZE,
		.pages=1,.attribute=EFI_MEMORY_WB,
	};
}
static void add_memory_source(void)
{
	fdt64_t bank[] = {cpu_to_fdt64(0x1000000), cpu_to_fdt64(0x1000000)};
	int node;

	assert(!fdt_setprop_u32(tree, 0, "#address-cells", 2));
	assert(!fdt_setprop_u32(tree, 0, "#size-cells", 2));
	node = fdt_add_subnode(tree, 0, "memory");
	assert(node >= 0);
	assert(!fdt_setprop_string(tree, node, "device_type", "memory"));
	assert(!fdt_setprop(tree, node, "reg", bank, sizeof(bank)));
}
static void add_existing_ranges(unsigned count)
{
	for (unsigned i = 0; i < count; i++)
		assert(!mm_add_phy_mem_simple("existing", MEM_RESERVED,
			0x50000000 + i * 2 * PAGE_SIZE, PAGE_SIZE, MEM_FLAG_RO));
}
static void inventory_and_allocator(bool stopped){
	memory_map item;
	assert(mm_lookup_phy_map_item(&item,descriptors[0].physical_start.uintn));
	assert(item.type==(stopped?MEM_AVAILABLE:MEM_RESERVED));
	size_t allocated=0;
	uintn_t address;
	while((address=mm_early_reserve_phys("allocation",PAGE_SIZE,PAGE_SIZE))){
		for(unsigned i=0;i<efi_rt.map.map_size/efi_rt.map.desc_size;i++)
			if(!stopped&&efi_memory_keep_dma(descriptors[i].type,false))
				assert(address<descriptors[i].physical_start.uintn||
					address>=descriptors[i].physical_start.uintn+descriptors[i].pages*PAGE_SIZE);
		allocated++;
	}
	assert(allocated==(stopped?4096U:4092U));
}
static void import_and_allocate(void){
	efi_runtime_fill_fdt();mm_scan_memory_uefi();mm_phy_map_sort();
	inventory_and_allocator(false);
}
static void scan(void);
static void expect_panic(void(*operation)(void),const char*reason){
	if(!setjmp(failure)){operation();fputs("FAIL: unsafe handoff continued\n",stderr);exit(1);}
	assert(strstr(panic_message,"PCI DMA not stopped")&&strstr(panic_message,reason));
	printf("expected panic: %s\n",panic_message);
}
static void expect_panic_message(const char *reason)
{
	if (!setjmp(failure)) {
		scan();
		fputs("FAIL: unsafe handoff continued\n", stderr);
		exit(1);
	}
	if (!strstr(panic_message, reason)) {
		fprintf(stderr, "FAIL: expected %s, got %s\n", reason, panic_message);
		exit(1);
	}
	printf("expected panic: %s\n", panic_message);
}
static void scan(void){efi_runtime_fill_fdt();mm_scan_memory_uefi();}
static void unsorted_map(void){
	setup(true,2);
	descriptors[0].physical_start.uintn=0x1004000;
	descriptors[1].physical_start.uintn=0x1000000;
	efi_runtime_fill_fdt();
	assert(efi_rt.map_valid&&efi_rt.map.map);
	assert(efi_rt.map.map[0].physical_start.uintn==0x1004000);
	assert(efi_rt.map.map[1].physical_start.uintn==0x1000000);
	puts("unsorted EFI memory map: accepted without reordering");
}
static void map_validation(void){
	setup(false,1);
	assert(!fdt_setprop_u32(tree,fdt_path_offset(tree,"/chosen"),
		"linux,uefi-mmap-size",sizeof(*descriptors)-1));
	expect_panic(scan,"memory map unavailable");
	setup(false,1);
	assert(!fdt_setprop_u32(tree,fdt_path_offset(tree,"/chosen"),
		"linux,uefi-mmap-desc-size",0));
	expect_panic(scan,"memory map unavailable");
	setup(false,1);
	assert(!fdt_setprop_u32(tree,fdt_path_offset(tree,"/chosen"),
		"linux,uefi-mmap-desc-size",sizeof(*descriptors)-1));
	expect_panic(scan,"memory map unavailable");
	setup(false,1);
	descriptors[0].pages=UINT64_MAX;
	expect_panic(scan,"memory map unavailable");
	setup(false,1);
	descriptors[0].physical_start.uintn=PHY_ADDR_MAX&~(PAGE_SIZE-1);
	descriptors[0].pages=2;
	expect_panic(scan,"memory map unavailable");
	setup(false,2);
	descriptors[1].physical_start=descriptors[0].physical_start;
	expect_panic(scan,"memory map unavailable");
	setup(false,2);
	descriptors[0].pages=2;
	descriptors[1].physical_start.uintn=descriptors[0].physical_start.uintn+PAGE_SIZE;
	expect_panic(scan,"memory map unavailable");
	puts("EFI memory map validation: malformed shape, overflow and overlap rejected");

static void expect_capacity_decline(void)
{
	if (setjmp(failure)) {
		fprintf(stderr, "FAIL: oversized EFI memory map panicked: %s\n",
			panic_message);
		exit(1);
	}
	scan();
	assert(!efi_rt.map_valid && !efi_rt.map.map &&
		!efi_rt.map_expected && efi_rt.map_capacity_failed);
}

static void stale_map_regression(void)
{
	setup(false, STALE_MAP_COUNT);
	if (!setjmp(failure)) {
		scan();
		fputs("FAIL: stale EFI memory map was accepted\n", stderr);
		exit(1);
	}
	if (!strstr(panic_message, "memory map unavailable")) {
		fprintf(stderr, "FAIL: stale EFI memory map reached import: %s\n",
			panic_message);
		exit(1);
	}
	printf("stale EFI memory map rejected: %s\n", panic_message);

	setup(false, LARGE_MAP_COUNT);
	for (unsigned int i = 0; i < LARGE_MAP_COUNT; i++)
		descriptors[i].physical_start.uintn = 0x1000000 + i * PAGE_SIZE;
	if (setjmp(failure)) {
		fputs("FAIL: adjacent large EFI map panicked\n", stderr);
		exit(1);
	}
	scan();
	assert(efi_rt.map_valid && efi_rt.map.map &&
		efi_rt.map.map_size == sizeof(efi_memory_descriptor));
	mm_phy_map_sort();
	puts("adjacent large EFI memory map coalesced");

	setup(true, LARGE_MAP_COUNT);
	for (unsigned int i = 0; i < LARGE_MAP_COUNT; i++)
		descriptors[i].physical_start.uintn = 0x1000000 + i * 4 * PAGE_SIZE;
	add_memory_source();
	if (setjmp(failure)) {
		fputs("FAIL: fragmented large EFI map panicked\n", stderr);
		exit(1);
	}
	scan();
	assert(!efi_rt.map_valid && !efi_rt.map.map &&
		!efi_rt.map_expected && efi_rt.map_capacity_failed);
	mm_phy_map_sort();
	puts("fragmented large EFI memory map declined");

	setup(true, LARGE_MAP_COUNT);
	for (unsigned int i = 0; i < LARGE_MAP_COUNT; i++) {
		descriptors[i].type = efi_reserved_memory_type;
		descriptors[i].physical_start.uintn = 0x20000000 + i * PAGE_SIZE;
	}
	add_memory_source();
	if (setjmp(failure)) {
		fputs("FAIL: adjacent reserved EFI map panicked\n", stderr);
		exit(1);
	}
	scan();
	assert(efi_rt.map_valid && efi_rt.map.map &&
		efi_rt.map.map_size == sizeof(efi_memory_descriptor));
	puts("adjacent reserved EFI memory map coalesced");

	setup(true, LARGE_MAP_COUNT);
	for (unsigned int i = 0; i < LARGE_MAP_COUNT; i++)
		descriptors[i].physical_start.uintn = 0x24000000 + i * PAGE_SIZE,
		descriptors[i].virtual_start.uintn = 0x80000000 + i * PAGE_SIZE;
	add_memory_source();
	if (setjmp(failure)) {
		fputs("FAIL: virtual EFI map panicked\n", stderr);
		exit(1);
	}
	scan();
	assert(efi_rt.map_valid && efi_rt.map.map &&
		efi_rt.map.map_size == sizeof(efi_memory_descriptor));
	puts("virtually contiguous EFI memory map coalesced");

	setup(true, MEDIUM_MAP_COUNT);
	for (unsigned int i = 0; i < MEDIUM_MAP_COUNT; i++)
		descriptors[i].physical_start.uintn = 0x1000000 + i * 4 * PAGE_SIZE;
	add_memory_source();
	expect_capacity_decline();
	puts("1023-range EFI memory map declined with existing ranges");

	const unsigned counts[] = {513, 768, 1023, 1024};
	for (unsigned i = 0; i < ARRAY_SIZE(counts); i++) {
		unsigned count = counts[i];
		setup(false, count);
		for (unsigned i = 0; i < count; i++)
			descriptors[i].physical_start.uintn =
				0x30000000 + i * 4 * PAGE_SIZE;
		add_existing_ranges(EXISTING_MAP_COUNT);
		expect_panic_message("memory map exceeds physical ranges while DMA is active");
	}
	puts("513..1024-range EFI maps declined before strict import");

	setup(false, 513);
	for (unsigned i = 0; i < 513; i++)
		descriptors[i].physical_start.uintn = 0x1000000 + i * 4 * PAGE_SIZE;
	expect_panic_message("memory map exceeds physical ranges while DMA is active");

	setup(true, 513);
	for (unsigned i = 0; i < 513; i++)
		descriptors[i].physical_start.uintn = 0x1000000 + i * 4 * PAGE_SIZE;
	add_memory_source();
	expect_capacity_decline();
	puts("fragmented EFI map declined after physical-map preflight");

	for (unsigned i = 0; i < ARRAY_SIZE(counts); i++) {
		unsigned count = counts[i];
		setup(true, count);
		for (unsigned j = 0; j < count; j++)
			descriptors[j].physical_start.uintn =
				0x30000000 + j * 4 * PAGE_SIZE;
		add_memory_source();
		add_existing_ranges(EXISTING_MAP_COUNT);
		expect_capacity_decline();
	}
	puts("513..1024-range EFI maps declined with existing ranges");

	setup(true, 1);
	descriptors[0].physical_start.uintn = 0x70000000;
	image_phy_start = (void *)0x60000000;
	fdt_phy_address = (void *)0x61000000;
	add_memory_source();
	add_existing_ranges(MEM_MAP_MAX - 5U);
	expect_capacity_decline();
	puts("EFI map declined before mandatory kernel/FDT/nullptr ranges");

	setup(false, 1024);
	for (unsigned i = 0; i < 1024; i++)
		descriptors[i].physical_start.uintn = 0x30000000 + i * 4 * PAGE_SIZE;
	add_existing_ranges(EXISTING_MAP_COUNT);
	expect_panic_message("memory map exceeds physical ranges while DMA is active");

	setup(false, LARGE_MAP_COUNT);
	for (unsigned int i = 0; i < LARGE_MAP_COUNT; i++)
		descriptors[i].physical_start.uintn = 0x1000000 + i * 4 * PAGE_SIZE;
	expect_panic_message("DMA is active");

	setup(true, LARGE_MAP_COUNT);
	for (unsigned int i = 0; i < LARGE_MAP_COUNT; i++)
		descriptors[i].physical_start.uintn = 0x1000000 + i * 4 * PAGE_SIZE;
	assert(fdt_path_offset(tree, "/memory") < 0);
	assert(!fdt_setprop_empty(tree, 0, "auxiliaryos,transport-only"));
	expect_panic_message("no alternate RAM source");
	puts("loader handoff without /memory rejects an unimportable map");

	setup(true, STALE_MAP_COUNT);
	add_memory_source();
	if (setjmp(failure)) {
		fprintf(stderr, "FAIL: stopped handoff panicked: %s\n", panic_message);
		exit(1);
	}
	scan();
	assert(!efi_rt.map_valid && !efi_rt.map.map);
	mm_phy_map_sort();
	puts("stale EFI memory map ignored after DMA stop");

	setup(true, 2);
	descriptors[1].physical_start = descriptors[0].physical_start;
	assert(fdt_path_offset(tree, "/memory") < 0);
	if (!setjmp(failure)) {
		scan();
		fputs("FAIL: invalid stopped EFI map continued without RAM source\n", stderr);
		exit(1);
	}
	assert(strstr(panic_message,"no alternate RAM source"));
	puts("invalid stopped EFI map rejected without /memory");
}
static int reject_fdt_reservation(const memory_map*item){
	if(item&&(refused_name?!strcmp(item->name,refused_name):item->base==0x1004000)){
		reserver_calls++;return ENOMEM;
	}
	return 0;
}
static void scan_fdt_first(void){mm_scan_memory_fdt();scan();}
static void assert_unallocatable(uint64_t base,uint64_t size){
	memory_map item;
	assert(mm_lookup_phy_map_item(&item,base)&&item.type==MEM_RESERVED);
	assert(item.base<=base&&item.size>=size&&base-item.base<=item.size-size);
	uintn_t address;size_t count=0;
	while((address=mm_early_reserve_phys("allocation",PAGE_SIZE,PAGE_SIZE))){
		assert(address<base||address>=base+size);
		count++;
	}
	assert(count==4097+(fdt_injection!=0));
}

static void assert_invalid_range(uint64_t base, uint64_t size)
{
	int ret = mm_add_phy_mem_simple("invalid", MEM_AVAILABLE, base, size,
		MEM_FLAG_RW);
	assert(ret == EINVAL);
}
static void fdt_reservation_failures(void){
	for(unsigned injection=0;injection<3;injection++)for(unsigned stopped=0;stopped<2;stopped++){
		setup(stopped,2);
		descriptors[0].type=efi_conventional_memory;descriptors[0].pages=4096;
		/* A valid reservation overlaps conventional EFI RAM. */
		uint64_t top=PHY_ADDR_MAX+1ULL-PAGE_SIZE;
		uint64_t reserved = top - 3 * PAGE_SIZE;
		descriptors[1]=(efi_memory_descriptor){.type=efi_conventional_memory,
			.physical_start.uintn = reserved, .pages = 4,
			.attribute = EFI_MEMORY_WB};
		assert(!fdt_setprop_u32(tree,0,"#address-cells",2));
		assert(!fdt_setprop_u32(tree,0,"#size-cells",2));
		int bank=fdt_add_subnode(tree,0,"memory");assert(bank>=0);
		assert(!fdt_setprop_string(tree,bank,"device_type","memory"));
		fdt64_t banks[]={cpu_to_fdt64(0x1000000),cpu_to_fdt64(0x1000000),
			cpu_to_fdt64(reserved), cpu_to_fdt64(4 * PAGE_SIZE)};
		assert(!fdt_setprop(tree,bank,"reg",banks,sizeof(banks)));
		mm_phy_map_reset();
		assert(!fdt_add_mem_rsv(tree, reserved, PAGE_SIZE));
		/* Conventional EFI RAM overlaps a legal FDT reservation. */
		assert(!fdt_add_mem_rsv(tree,0x1002000,PAGE_SIZE));
		assert(!fdt_add_mem_rsv(tree,0x1004000,PAGE_SIZE));
		fdt_injection=injection;test_reserver.value=(void*)reject_fdt_reservation;
		if(injection&&!stopped){
			expect_panic(scan_fdt_first,"earlier physical memory reservation failed");
			assert(reserver_calls==(injection==2));
			/* Also exercise errors after strict mode has already been enabled. */
			mm_phy_map_reset();efi_runtime_fill_fdt();
			expect_panic(mm_scan_memory_fdt,"physical memory reservation failed");
			continue;
		}
		scan_fdt_first();
		memory_map item;
		assert(mm_lookup_phy_map_item(&item, reserved));
		assert(item.type == MEM_RESERVED);
		assert(item.base == reserved);
		assert(item.size == PAGE_SIZE);
		assert_invalid_range(PHY_ADDR_MAX + 1ULL, PAGE_SIZE);
		assert_invalid_range(0x2000000, UINT64_MAX);
		assert_invalid_range(top, 2 * PAGE_SIZE);
		/* A failed independent insertion must not discard the earlier legal one. */
		test_reserver.value=NULL;
		assert_unallocatable(0x1002000,PAGE_SIZE);
	}
	puts("FDT range integration passed (errors, panic, allocator exclusion)");
}
static void fdt_reserved_reg(unsigned scenario,unsigned order){
	const uint64_t top=PHY_ADDR_MAX+1ULL-PAGE_SIZE;
	const uint64_t base=scenario==2?top-3*PAGE_SIZE:0x1000000;
	const uint64_t reserved=base+(scenario==2?3:1)*PAGE_SIZE;
	const unsigned blocked=scenario==1?3:1;
	fdt64_t reg[]={cpu_to_fdt64(reserved),cpu_to_fdt64(PAGE_SIZE),0,0};
	setup(order==2,1);mm_phy_map_reset();
	descriptors[0]=(efi_memory_descriptor){.type=efi_conventional_memory,
		.physical_start.uintn=base,.pages=4,.attribute=EFI_MEMORY_WB};
	int parent=fdt_add_subnode(tree,0,"reserved-memory");assert(parent>=0);
	assert(!fdt_setprop_u32(tree,parent,"#address-cells",2));
	assert(!fdt_setprop_u32(tree,parent,"#size-cells",2));
	int node=fdt_add_subnode(tree,parent,"fixture");assert(node>=0);
	assert(!fdt_setprop(tree,node,"no-map",NULL,0));
	size_t length=2*sizeof(*reg);
	if(!scenario){
		reg[2]=reg[0];reg[3]=reg[1];reg[0]=cpu_to_fdt64(PHY_ADDR_MAX+1ULL);
		length=sizeof(reg);
	}else if(scenario==1)reg[1]=cpu_to_fdt64(UINT64_MAX);
	else if(scenario==2)reg[1]=cpu_to_fdt64(2*PAGE_SIZE);
	else if(scenario==4){
		reg[2]=reg[0];reg[3]=reg[1];reg[0]=cpu_to_fdt64(base);reg[1]=0;
		length=sizeof(reg);
	}else length-=sizeof(fdt32_t);
	if(scenario==5){
		assert(!fdt_setprop(tree,parent,"ranges",NULL,0));
		node=fdt_subnode_offset(tree,parent,"fixture");assert(node>=0);
		assert(!fdt_setprop_u64(tree,node,"size",0));
	}else assert(!fdt_setprop(tree,node,"reg",reg,length));
	if (scenario == 0 || scenario == 1 || scenario == 2) {
		uint64_t address, size;
		int ret = fdt_get_reserved_reg(tree, node, 0, &address, &size);
		assert(ret == -FDT_ERR_BADVALUE);
	}
	if (scenario == 0 || scenario == 1 || scenario == 2 ||
	    scenario == 3 || scenario == 5) {
		expect_panic(scan_fdt_first,"earlier physical memory reservation failed");
		mm_phy_map_reset();efi_runtime_fill_fdt();
		expect_panic(mm_scan_memory_fdt,"physical memory reservation failed");
		printf("reserved-memory %s: strict panic before and after EFI import\n",
			scenario == 0 ? "out-of-range base" : scenario == 1 ? "wrapping reg" :
			scenario == 2 ? "range beyond physical memory" :
			scenario == 3 ? "malformed reg" : "dynamic zero size");
		return;
	}
	if(setjmp(failure)){fprintf(stderr,"FAIL: %s\n",panic_message);exit(1);}
	if(order==1){efi_runtime_fill_fdt();mm_scan_memory_fdt();mm_scan_memory_uefi();}
	else scan_fdt_first();
	memory_map item;
	assert(!mm_fdt_range_nomap(base,PAGE_SIZE));
	for(unsigned page=0;page<blocked;page++){
		uint64_t at=reserved+page*PAGE_SIZE;
		assert(mm_lookup_phy_map_item(&item,at)&&item.type==MEM_RESERVED&&item.flags.bits.nomap);
		assert(mm_fdt_range_nomap(at,PAGE_SIZE));
	}
	if(scenario==4){
		uint64_t address,size;
		assert(!fdt_get_reserved_reg(tree,node,0,&address,&size)&&address==base&&!size);
		assert(!fdt_get_reserved_reg(tree,node,1,&address,&size)&&address==reserved&&size==PAGE_SIZE);
		assert(fdt_get_reserved_reg(tree,node,2,&address,&size)==-FDT_ERR_NOTFOUND);
		assert(!mm_fdt_check_initrd_range(tree,base,PAGE_SIZE));
		assert(mm_fdt_check_initrd_range(tree,reserved,PAGE_SIZE)==EACCES);
		for(unsigned page=0;page<4;page++){
			uint64_t at=base+page*PAGE_SIZE;
			assert(mm_lookup_phy_map_item(&item,at)&&item.type==(page==1?MEM_RESERVED:MEM_AVAILABLE));
			assert(item.flags.bits.nomap==(page==1)&&mm_fdt_range_nomap(at,PAGE_SIZE)==(page==1));
			if(page==1)assert(item.base==reserved&&item.size==PAGE_SIZE);
		}
	}
	uintn_t address;unsigned count=0;
	while((address=mm_early_reserve_phys("allocation",PAGE_SIZE,PAGE_SIZE))){
		assert(address>=base&&address<base+4*PAGE_SIZE);
		assert(address<reserved||address>=reserved+blocked*PAGE_SIZE);
		count++;
	}
	assert(count==4-blocked);
	printf("reserved-memory %s: inventory, allocator and no-map passed\n",
		order == 0 ? "zero then valid, strict after scan" :
		order==1?"zero then valid, strict before scan":"zero then valid, non-strict");
}
static void kernel_reservation_failures(void){
	for(unsigned target=0;target<2;target++)for(unsigned stopped=0;stopped<2;stopped++){
		setup(stopped,1);descriptors[0].type=efi_conventional_memory;descriptors[0].pages=4096;
		efi_runtime_fill_fdt();
		image_phy_start=(void*)0x1004000;fdt_phy_address=tree;
		refused_name=target?"fdt":"kernel";test_reserver.value=(void*)reject_fdt_reservation;
		if(stopped){mm_phy_init();assert(mm_phy_is_initialized());}
		else expect_panic(mm_phy_init,"physical memory reservation failed");
		assert(reserver_calls==1);
	}
	puts("kernel/FDT registration: passed (real boot inventory callback refusal)");
}
static void kernel_inside_loader_memory(void){
	for(unsigned stopped=0;stopped<2;stopped++){
		memory_map item;
		setup(stopped,2);
		descriptors[0]=(efi_memory_descriptor){.type=efi_loader_data,
			.physical_start.uintn=0x1000000,.pages=0x100,.attribute=EFI_MEMORY_WB};
		descriptors[1]=(efi_memory_descriptor){.type=efi_conventional_memory,
			.physical_start.uintn=0x1100000,.pages=0xf00,.attribute=EFI_MEMORY_WB};
		efi_runtime_fill_fdt();
		image_phy_start=(void*)0x1004000;
		mm_phy_init();
		/* The image keeps its kernel type even though its loader memory stays reserved. */
		for(uint64_t at=0x1004000;at<0x1007000;at+=PAGE_SIZE){
			assert(mm_lookup_phy_map_item(&item,at));
			assert(item.type==MEM_KERNEL);
		}
		for(uint64_t at=0x1003000;at<=0x1007000;at+=0x4000){
			assert(mm_lookup_phy_map_item(&item,at));
			assert(item.type==(stopped?MEM_AVAILABLE:MEM_RESERVED));
			assert(stopped||!strcmp(item.name,"uefi-dma"));
		}
		assert(mm_lookup_phy_map_item(&item,0x1000000));
		assert(item.type==(stopped?MEM_AVAILABLE:MEM_RESERVED));
		assert(mm_lookup_phy_map_item(&item,0x10ff000));
		assert(item.type==(stopped?MEM_AVAILABLE:MEM_RESERVED));
	}
	puts("kernel image in loader memory: passed (stays executable kernel memory, rest reserved)");
}
#undef TAG
#include<kernel/core/cmdline.h>
#include"uefi-initramfs-test.h"
#include"uefi-initrd-test.h"
void test_pci_memory_inventory(void*handoff,bool stopped){
	setup(stopped,4);
	for(unsigned i=0;i<4;i++)descriptors[i].type=(efi_memory_type)(efi_loader_code+i);
	uint32_t value=2;
	assert(!fdt_getprop_u32(handoff,fdt_path_offset(handoff,"/chosen"),
		"auxiliaryos,pci-dma-stopped",0,&value)&&value==stopped);
	/* Preserve the actual loader's handoff value during the real MM import. */
	assert(!fdt_setprop_u32(tree,fdt_path_offset(tree,"/chosen"),"auxiliaryos,pci-dma-stopped",value));
	efi_runtime_fill_fdt();mm_scan_memory_uefi();mm_phy_map_sort();
	inventory_and_allocator(stopped);
}
#ifndef UEFI_MEMORY_NO_MAIN
int main(int argc,char**argv){
	if(argc>1){
		setup(false,4);
		for(unsigned i=0;i<4;i++)descriptors[i].type=(efi_memory_type)(efi_loader_code+i);
		if(!strcmp(argv[1],"runtime")){valid_rt=false;import_and_allocate();}
		else if(!strcmp(argv[1],"mapping")){mapping_failure=(uintptr_t)&rt;import_and_allocate();}
		else if(!strcmp(argv[1],"unsorted"))unsorted_map();
		else if(!strcmp(argv[1],"map-validation"))map_validation();
		else if(!strcmp(argv[1],"fragmentation")){
			setup(false, MEM_MAP_MAX + 20);
			expect_panic_message("memory map exceeds physical ranges while DMA is active");
		}
		else if(!strcmp(argv[1],"stale-map"))
			stale_map_regression();
		else if(!strcmp(argv[1],"loadfile"))retained_initrd(true);
		else if(!strcmp(argv[1],"file"))retained_initrd(false);
		else if(!strcmp(argv[1],"fdt"))fdt_reservation_failures();
		else if(!strcmp(argv[1],"fdt-multi"))fdt_reserved_reg(0,0);
		else if(!strcmp(argv[1],"fdt-wrap"))fdt_reserved_reg(1,0);
		else if(!strcmp(argv[1],"fdt-clamp"))fdt_reserved_reg(2,0);
		else if(!strcmp(argv[1],"fdt-malformed"))fdt_reserved_reg(3,0);
		else if(!strcmp(argv[1],"fdt-zero-late"))fdt_reserved_reg(4,0);
		else if(!strcmp(argv[1],"fdt-zero-early"))fdt_reserved_reg(4,1);
		else if(!strcmp(argv[1],"fdt-zero"))fdt_reserved_reg(4,2);
		else if(!strcmp(argv[1],"fdt-dynamic-zero"))fdt_reserved_reg(5,0);
		else if(!strcmp(argv[1],"reservations"))kernel_reservation_failures();
		else if(!strcmp(argv[1],"kernel-loader"))kernel_inside_loader_memory();
		else return 2;
		return 0;
	}
	kernel_inside_loader_memory();
	for(unsigned scenario=0;scenario<5;scenario++){
		setup(false,4);
		for(unsigned i=0;i<4;i++)descriptors[i].type=(efi_memory_type)(efi_loader_code+i);
		if(scenario==1)valid_st=false;
		if(scenario==2)valid_rt=false;
		if(scenario==3)mapping_failure=(uintptr_t)&st;
		if(scenario==4)mapping_failure=(uintptr_t)&rt;
		import_and_allocate();
		if(scenario)assert(!efi_rt.rt);
	}
	setup(false,1);mapping_failure=(uintptr_t)descriptors;expect_panic(scan,"memory map unavailable");
	setup(false,1);assert(!fdt_delprop(tree,fdt_path_offset(tree,"/chosen"),"linux,uefi-mmap-size"));
	expect_panic(scan,"memory map unavailable");
	setup(false,1);descriptors[0].pages=UINT64_MAX;expect_panic(scan,"memory map unavailable");
	setup(false,1);assert(!fdt_setprop_u32(tree,fdt_path_offset(tree,"/chosen"),"linux,uefi-mmap-size",sizeof(*descriptors)-1));
	expect_panic(scan,"memory map unavailable");
	setup(false,1);assert(!fdt_setprop_u32(tree,fdt_path_offset(tree,"/chosen"),"linux,uefi-mmap-desc-size",0));
	expect_panic(scan,"memory map unavailable");
	setup(false,1);assert(!fdt_setprop_u32(tree,fdt_path_offset(tree,"/chosen"),"auxiliaryos,uefi-mmap-crc32",1));
	expect_panic(scan,"memory map unavailable");
	setup(false,2);descriptors[1].physical_start=descriptors[0].physical_start;
	expect_panic(scan,"memory map unavailable");
	setup(false,1);expect_panic(mm_scan_memory_uefi,"memory map unavailable");
	setup(false, MEM_MAP_MAX + 20);
	expect_panic_message("memory map exceeds physical ranges while DMA is active");
	setup(false,1);
	for(unsigned i=0;i<MEM_MAP_MAX-1;i++)assert(!mm_add_phy_mem_simple("fragment",MEM_RESERVED,
		0x4000000+i*2*PAGE_SIZE,PAGE_SIZE,MEM_FLAG_RO));
	expect_panic_message("memory map exceeds physical ranges while DMA is active");
	setup(false,4);assert(!fdt_delprop(tree,fdt_path_offset(tree,"/chosen"),"linux,uefi-system-table"));
	for(unsigned i=0;i<4;i++)descriptors[i].type=(efi_memory_type)(efi_loader_code+i);
	import_and_allocate();assert(!efi_rt.rt);
	setup(true,4);efi_runtime_fill_fdt();mm_scan_memory_uefi();inventory_and_allocator(true);
	setup(true,1);mapping_failure=(uintptr_t)descriptors;scan();assert(!efi_rt.map.map);
	setup(true,MEM_MAP_MAX+20);
	expect_panic_message("no alternate RAM source");
	retained_initrd(true);retained_initrd(false);
	fdt_reservation_failures();
	for(unsigned scenario=0;scenario<6;scenario++)fdt_reserved_reg(scenario,0);
	fdt_reserved_reg(4,1);fdt_reserved_reg(4,2);
	kernel_reservation_failures();
	setup(false,1);descriptors[0].type=efi_bs_data;
	int chosen=fdt_path_offset(tree,"/chosen");
	assert(!fdt_setprop_u64(tree,chosen,"linux,initrd-start",descriptors[0].physical_start.uintn));
	assert(!fdt_setprop_u64(tree,chosen,"linux,initrd-end",descriptors[0].physical_start.uintn+128));
	scan();mm_reserve_boot_initrd();
	assert(mm_check_boot_initrd(descriptors[0].physical_start.uintn,128)==EACCES);
	puts("EFI memory integration: passed (runtime failure, mapping failure, malformed map, fragmentation, allocator exhaustion)");
	return 0;
}
#endif
