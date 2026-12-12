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
/* Exercise the real unusable-memory bitmap and CRC implementation. */
#include "../libc/crypt/crc32.c"
#include "../kernel/mm/unusable.c"
#undef TAG
#include PHY_MEMORY_SOURCE
#undef TAG
#include UEFI_MEMORY_SOURCE
#undef TAG
#include "../kernel/mm/early.c"
#undef TAG
#define crc32 crc32_production
#include "../libc/crypt/crc32.c"
#undef crc32
#undef TAG
#include "../kernel/mm/unusable.c"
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

/* Pull in the production ramoops deferral and live-map validation. */
#include<kernel/core/cmdline.h>
struct test_cmdline_handler{
	const char*key;
	uint32_t type;
	union{
		void*ptr;
		void(*func)(cmdline_argument*);
	}callback;
};
const char*cmdline_get_value(char*buffer,size_t length,const char*key){
	(void)buffer;(void)length;(void)key;
	return NULL;
}
static device*device_find_by_driver_id(const char*id){
	(void)id;
	return NULL;
}
#define REGISTER_EARLY_CMDLINE(name) \
	static const struct test_cmdline_handler cmdline_##name=
#define REGISTER_BOOT_SERIAL_SOURCE(name,callback) \
	static fdt*(*const boot_serial_##name)(const char*)=callback
#undef TAG
#include "../kernel/drivers/serial/ramoops-params.c"
#undef REGISTER_EARLY_CMDLINE
#undef REGISTER_BOOT_SERIAL_SOURCE

efi_runtime efi_rt;
void*fdt_phy_address,*fdt_virt_address,*image_phy_start;
uint8_t kernel_start[3*PAGE_SIZE],setupheap_start[4096],setupheap_end[1];
/* A three page image, so the importer can tell where the kernel sits. */
__asm__(".globl kernel_end\n.set kernel_end,kernel_start+12288");
static jmp_buf failure;
static char panic_message[256];
static bool panic_armed;
static const char*volatile expected_panic_reason;
static uintn_t mapping_failure;
static bool valid_st,valid_rt;
static uint8_t tree[16384];
#define STALE_MAP_COUNT 4097U
#define LARGE_MAP_COUNT (MEM_MAP_MAX-MM_PHY_MAP_POST_UEFI_FREE_SLOTS+64U)
#define MEDIUM_MAP_COUNT (MEM_MAP_MAX-MM_PHY_MAP_POST_UEFI_FREE_SLOTS+8U)
#define TEST_MAP_COUNT ((STALE_MAP_COUNT>LARGE_MAP_COUNT)?STALE_MAP_COUNT:LARGE_MAP_COUNT)
#define EXISTING_MAP_COUNT (MEM_MAP_MAX - 2U)
static efi_memory_descriptor descriptors[TEST_MAP_COUNT];
static efi_runtime_services rt;
static efi_system_table st={.runtime_services=&rt};

noreturn void panic(const char*fmt,...){
	va_list args;va_start(args,fmt);vsnprintf(panic_message,sizeof(panic_message),fmt,args);va_end(args);
	if(!panic_armed){
		fprintf(stderr,"FAIL: unexpected panic: %s\n",panic_message);
		exit(1);
	}
	panic_armed=false;
	longjmp(failure,1);
}
bool efi_check_st(efi_system_table*t){(void)t;return valid_st;}
bool efi_check_rt(efi_runtime_services*t){(void)t;return valid_rt;}
uintn_t mm_map_kernel_phy_mem(uintn_t p,size_t n,mem_type t,memory_map_flags f){
	(void)n;(void)t;(void)f;return p==mapping_failure?0:p;
}
void mm_mmu_update(memory_map*m){(void)m;}
int kexec_reserve_physical(uint64_t base,size_t size){
	(void)base;(void)size;
	return 0;
}
void mm_fmreclaim_early(void){}
bool mm_phy_early_alias_complete(void){return true;}
uint64_t mm_phy_early_alias_limit(uint64_t base,uint64_t len){
	(void)base;(void)len;
	return UINT64_MAX;
}
void mm_print_phy_map(void){}
static void setup(bool stopped,unsigned count){
	assert(count <= TEST_MAP_COUNT);
	mm_phy_map_reset();memzero(&efi_rt,sizeof(efi_rt));memzero(descriptors,sizeof(descriptors));
	valid_st=valid_rt=true;mapping_failure=0;panic_message[0]=0;test_reserver.value=NULL;
	st.runtime_services=&rt;
	ramoops_test_reset();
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
static void add_dynamic_reserved(void)
{
	int parent,node;
	assert(!fdt_setprop_u32(tree,0,"#address-cells",2));
	assert(!fdt_setprop_u32(tree,0,"#size-cells",2));
	parent=fdt_add_subnode(tree,0,"reserved-memory");
	assert(parent>=0);
	assert(!fdt_setprop_u32(tree,parent,"#address-cells",2));
	assert(!fdt_setprop_u32(tree,parent,"#size-cells",2));
	assert(!fdt_setprop_empty(tree,parent,"ranges"));
	node=fdt_add_subnode(tree,parent,"capacity");
	assert(node>=0);
	assert(!fdt_setprop_u64(tree,node,"size",PAGE_SIZE));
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
static void expect_panic(void(*operation)(void),const char*reason);
static void duplicate_table_reservation(void){
	memory_map extra,item;
	uefi_duplicate_debug=0;
	setup(true,1);
	efi_runtime_fill_fdt();
	assert(efi_rt.map_valid&&efi_rt.map.map);
	extra=(memory_map){
		.name="uefi-rt",.base=0x2000000,.size=PAGE_SIZE,
		.type=MEM_FIRMWARE,.flags.num=MEM_FLAG_READABLE,
	};
	efi_capacity_extra[0]=extra;
	efi_capacity_extra_count=1;
	assert(!mm_add_phy_mem(&extra));
	if(setjmp(failure)){
		fprintf(stderr,"FAIL: duplicate EFI table reservation panicked: %s\n",
			panic_message);
		exit(1);
	}
	panic_armed=true;
	mm_scan_memory_uefi();
	panic_armed=false;
	assert(efi_rt.map_valid&&efi_rt.map.map);
	assert(mm_lookup_phy_map_item(&item,extra.base));
	assert(item.type==MEM_FIRMWARE&&item.flags.num==MEM_FLAG_READABLE);
	assert(mm_lookup_phy_map_item(&item,descriptors[0].physical_start.uintn));
	assert(item.type==MEM_AVAILABLE);
	assert(uefi_duplicate_debug==1);
	puts("duplicate EFI table reservation is accepted");
	uefi_duplicate_debug=0;
	setup(false,1);
	efi_runtime_fill_fdt();
	efi_capacity_extra[0]=extra;
	efi_capacity_extra_count=1;
	assert(!mm_add_phy_mem(&extra));
	efi_capacity_extra[0].type=MEM_RESERVED;
	efi_capacity_extra[0].flags.num=MEM_FLAG_READABLE;
	expect_panic(mm_scan_memory_uefi,"cannot reserve EFI table");
	assert(!uefi_duplicate_debug);
	puts("conflicting EFI table reservation is rejected");
}
static void scan(void);
static void trigger_unexpected_panic(void)
{
	panic("unexpected panic guard");
}
static void expect_panic(void(*operation)(void),const char*reason){
	static char expected[128];
	strlcpy(expected,reason,sizeof(expected));
	if(!setjmp(failure)){
		panic_armed=true;
		operation();
		panic_armed=false;
		fputs("FAIL: unsafe handoff continued\n",stderr);
		exit(1);
	}
	if(!strstr(panic_message,"PCI DMA not stopped")||!strstr(panic_message,expected)){
		fprintf(stderr,"FAIL: expected %s, got %s\n",expected,panic_message);
		exit(1);
	}
	printf("expected panic: %s\n",panic_message);
}
static void expect_panic_reason(void(*operation)(void),const char*reason)
{
	static char expected[128];
	strlcpy(expected,reason,sizeof(expected));
	if(!setjmp(failure)){
		panic_armed=true;
		operation();
		panic_armed=false;
		fputs("FAIL: expected fixture panic\n",stderr);
		exit(1);
	}
	if(!strstr(panic_message,expected)){
		fprintf(stderr,"FAIL: expected %s, got %s\n",expected,panic_message);
		exit(1);
	}
	printf("expected panic: %s\n",panic_message);
}
static void expect_panic_message(const char *reason)
{
	static char expected[128];
	static unsigned call;
	strlcpy(expected,reason,sizeof(expected));
	call++;
	if (!setjmp(failure)) {
		panic_armed=true;
		scan();
		panic_armed=false;
		fputs("FAIL: unsafe handoff continued\n", stderr);
		exit(1);
	}
	if (!strstr(panic_message, expected)) {
		fprintf(stderr, "FAIL: panic check %u expected %s, got %s\n",
			call,expected,panic_message);
		exit(1);
	}
	printf("expected panic: %s\n", panic_message);
}
static void expect_capacity_panic(void)
{
	if(!setjmp(failure)){
		panic_armed=true;
		scan();
		panic_armed=false;
		fputs("FAIL: capacity check continued\n",stderr);
		exit(1);
	}
	if(!strstr(panic_message,"physical ranges while DMA is active")&&
		!strstr(panic_message,"no alternate RAM source")){
		fprintf(stderr,"FAIL: unexpected capacity panic: %s\n",panic_message);
		exit(1);
	}
	printf("expected panic: %s\n",panic_message);
}
static void expect_panic_reason(void(*operation)(void),const char*reason){
	expected_panic_reason=reason;
	if(!setjmp(failure)){operation();fputs("FAIL: unsafe handoff continued\n",stderr);exit(1);}
	assert(strstr(panic_message,expected_panic_reason));
	printf("expected panic: %s\n",panic_message);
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
}

static void production_ramoops_capacity(void)
{
	struct ramoops_params params={
		.mem_address=0x1008000,.mem_size=16*PAGE_SIZE,
		.console_size=4096,.record_size=4096,
	};
	memory_map item;

	setup(true,1);
	add_memory_source();
	assert(ramoops_test_idle());
	assert(!ramoops_test_defer(tree,&params));
	if(setjmp(failure)){
		fprintf(stderr,"FAIL: production ramoops preflight panicked: %s\n",
			panic_message);
		exit(1);
	}
	scan();
	assert(efi_rt.map_valid&&efi_rt.map.map);
	/* Capacity mode validates and inserts but deliberately does not publish. */
	assert(!ramoops_test_idle());
	ramoops_reserve_live();
	assert(ramoops_test_source_ready("ramoops"));
	assert(mm_lookup_phy_map_item(&item,params.mem_address));
	assert(item.type==MEM_RESERVED&&!strcmp(item.name,"ramoops-params"));
	ramoops_test_reset();
	puts("production ramoops deferral, capacity validation and publish passed");
}

static void production_ramoops_capacity_failure(void)
{
	struct ramoops_params params={
		.mem_address=0x1008000,.mem_size=16*PAGE_SIZE,
		.console_size=4096,.record_size=4096,
	};

	setup(true,1);
	add_existing_ranges(MEM_MAP_MAX-8U);
	assert(!ramoops_test_defer(tree,&params));
	if(setjmp(failure)){
		fprintf(stderr,"FAIL: ramoops capacity failure panicked: %s\n",
			panic_message);
		exit(1);
	}
	scan();
	assert(efi_rt.map_valid&&efi_rt.map.map);
	assert(ramoops_test_idle());
	ramoops_test_reset();
	puts("optional ramoops dropped without blocking EFI-only handoff");
}

static void production_ramoops_optional_invalid(void)
{
	struct ramoops_params params={
		.mem_address=0x9000000,.mem_size=16*PAGE_SIZE,
		.console_size=4096,.record_size=4096,
	};

	setup(true,1);
	assert(!ramoops_test_defer(tree,&params));
	if(setjmp(failure)){
		fprintf(stderr,"FAIL: invalid optional ramoops panicked: %s\n",
			panic_message);
		exit(1);
	}
	scan();
	assert(efi_rt.map_valid&&efi_rt.map.map);
	assert(ramoops_test_idle());
	puts("invalid optional ramoops disabled without EFI handoff decline");
}

static void capacity_limit_with_ram(void)
{
	setup(true,1);
	add_memory_source();
	add_existing_ranges(MEM_MAP_MAX-4U);
	if(setjmp(failure)){
		fprintf(stderr,"FAIL: exact capacity RAM case panicked: %s\n",panic_message);
		exit(1);
	}
	scan();
	if(efi_rt.map_capacity_failed){
		assert(!efi_rt.map.map);
		puts("exact capacity preflight declined before MEM_HEAP exhaustion");
	}else{
		fputs("FAIL: exact capacity map was accepted without heap headroom\n",stderr);
		exit(1);
	}
}

static void invalid_descriptor_regression(void)
{
	setup(true,1);
	descriptors[0].physical_start.uintn=0;
	descriptors[0].pages=UINT64_C(1)<<36;
	add_memory_source();
	scan();
	assert(!efi_rt.map_valid&&!efi_rt.map.map);
	setup(false,1);
	descriptors[0].physical_start.uintn=0;
	descriptors[0].pages=UINT64_C(1)<<36;
	expect_panic_reason(scan,"EFI memory map");
	puts("invalid EFI descriptor declined before capacity simulation");
}

static void table_outcome_matrix(void)
{
	for(unsigned outcome=0;outcome<3;outcome++)
		for(unsigned variant=0;variant<3;variant++){
			setup(true, outcome==2?LARGE_MAP_COUNT:1);
			if(outcome==2){
				for(unsigned i=0;i<LARGE_MAP_COUNT;i++)
					descriptors[i].physical_start.uintn=
						0x1000000+i*4*PAGE_SIZE;
			}else add_memory_source();
			if(variant==1)st.runtime_services=NULL;
			if(variant==2){
				image_phy_start=(void*)0x60000000;
				fdt_phy_address=(void*)0x61000000;
			}
			if(outcome==1)add_existing_ranges(MEM_MAP_MAX-2U);
			if(outcome==2){
				expect_panic_reason(scan,"no alternate RAM source");
				assert(!efi_rt.st&&!efi_rt.rt);
			}else if(outcome==1){
				if(setjmp(failure)){
					fprintf(stderr,"FAIL: table decline panicked: %s\n",panic_message);
					exit(1);
				}
				scan();
				assert(efi_rt.map_capacity_failed&&!efi_rt.map.map);
				assert(!efi_rt.st&&!efi_rt.rt);
			}else{
				scan();
				if(variant==2&&efi_rt.map_capacity_failed){
					assert(!efi_rt.map.map&&!efi_rt.st&&!efi_rt.rt);
				}else{
					assert(efi_rt.map_valid&&efi_rt.map.map);
					assert((efi_rt.st!=NULL)==(efi_rt.rt!=NULL));
				}
			}
		}
	puts("EFI table outcome matrix passed (accepted, DT decline, no-RAM decline)");
}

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
		panic_armed=true;
		scan();
		panic_armed=false;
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
		fprintf(stderr, "FAIL: virtual EFI map panicked: %s\n", panic_message);
		exit(1);
	}
	scan();
	assert(efi_rt.map_valid && efi_rt.map.map &&
		efi_rt.map.map_size == sizeof(efi_memory_descriptor));
	puts("virtually contiguous EFI memory map coalesced");

	setup(true,1);
	uint64_t runtime_base=MIN((uintn_t)&st,(uintn_t)&rt);
	uint64_t runtime_end=MAX((uintn_t)&st+sizeof(st),(uintn_t)&rt+sizeof(rt));
	descriptors[0]=(efi_memory_descriptor){
		.type=efi_rs_data,
		.physical_start.uintn=round_down(runtime_base,PAGE_SIZE),
		.pages=round_up(runtime_end-runtime_base,PAGE_SIZE)/PAGE_SIZE,
		.attribute=EFI_MEMORY_WB,
	};
	add_memory_source();
	add_existing_ranges(MEM_MAP_MAX-5U);
	if(setjmp(failure)){
		fprintf(stderr,"FAIL: overlapping EFI runtime map panicked: %s\n",panic_message);
		exit(1);
	}
	scan();
	assert(efi_rt.map_valid&&efi_rt.map.map);
	puts("EFI runtime descriptor overlap follows table-before-map order");

	production_ramoops_capacity();
	production_ramoops_capacity_failure();
	production_ramoops_optional_invalid();
	capacity_limit_with_ram();
	invalid_descriptor_regression();
	table_outcome_matrix();

	setup(true,1);
	add_memory_source();
	add_dynamic_reserved();
	add_existing_ranges(MEM_MAP_MAX-6U);
	expect_capacity_decline();
	puts("exact preflight includes dynamic reserved memory");

	setup(true, MEDIUM_MAP_COUNT);
	for (unsigned int i = 0; i < MEDIUM_MAP_COUNT; i++)
		descriptors[i].physical_start.uintn = 0x1000000 + i * 4 * PAGE_SIZE;
	add_memory_source();
	expect_capacity_decline();
	printf("%u-range EFI memory map declined before import\n", MEDIUM_MAP_COUNT);

	const unsigned counts[] = {MEM_MAP_MAX/2U+1U,MEM_MAP_MAX*3U/4U,MEM_MAP_MAX-1U,MEM_MAP_MAX};
	for (unsigned i = 0; i < ARRAY_SIZE(counts); i++) {
		unsigned count = counts[i];
		setup(false, count);
		for (unsigned i = 0; i < count; i++)
			descriptors[i].physical_start.uintn =
				0x30000000 + i * 4 * PAGE_SIZE;
		add_existing_ranges(EXISTING_MAP_COUNT);
		expect_panic_message("memory map exceeds physical ranges while DMA is active");
	}
	printf("%u..%u-range EFI maps declined before strict import\n",
		counts[0], counts[ARRAY_SIZE(counts)-1]);

	setup(false, LARGE_MAP_COUNT);
	for (unsigned i = 0; i < LARGE_MAP_COUNT; i++)
		descriptors[i].physical_start.uintn = 0x1000000 + i * 4 * PAGE_SIZE;
	expect_panic_message("memory map exceeds physical ranges while DMA is active");

	setup(true, LARGE_MAP_COUNT);
	for (unsigned i = 0; i < LARGE_MAP_COUNT; i++)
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
	printf("%u..%u-range EFI maps declined with existing ranges\n",
		counts[0], counts[ARRAY_SIZE(counts)-1]);

	setup(true, 1);
	descriptors[0].physical_start.uintn = 0x70000000;
	image_phy_start = (void *)0x60000000;
	fdt_phy_address = (void *)0x61000000;
	add_memory_source();
	add_existing_ranges(MEM_MAP_MAX - 5U);
	expect_capacity_decline();
	puts("EFI map declined before mandatory kernel/FDT/nullptr ranges");

	setup(false, MEM_MAP_MAX);
	for (unsigned i = 0; i < MEM_MAP_MAX; i++)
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
	expect_capacity_panic();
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
		panic_armed=true;
		scan();
		panic_armed=false;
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
static void assert_unallocatable(uint64_t base,uint64_t size,unsigned expected){
	memory_map item;
	assert(mm_lookup_phy_map_item(&item,base)&&item.type==MEM_RESERVED);
	assert(item.base<=base&&item.size>=size&&base-item.base<=item.size-size);
	uintn_t address;size_t count=0;
	while((address=mm_early_reserve_phys("allocation",PAGE_SIZE,PAGE_SIZE))){
		assert(address<base||address>=base+size);
		count++;
	}
	assert(count==expected);
}

static void assert_invalid_range(uint64_t base, uint64_t size, int expected)
{
	if(!setjmp(failure)){
		panic_armed=true;
		int ret = mm_add_phy_mem_simple("invalid", MEM_AVAILABLE, base, size,
			MEM_FLAG_RW);
		panic_armed=false;
		assert(ret == expected);
	}else assert(strstr(panic_message,"physical memory reservation failed"));
}
static void invalid_range_failures(void){
	setup(false,1);
	assert_invalid_range(PHY_ADDR_MAX + 1ULL, PAGE_SIZE);
	assert_invalid_range(0x2000000, UINT64_MAX);
	assert_invalid_range(PHY_ADDR_MAX + 1ULL - PAGE_SIZE, 2 * PAGE_SIZE);
	mm_phy_map_reset();
	puts("invalid physical ranges: rejected before strict import");
}
static void fdt_reservation_failures(void){
	invalid_range_failures();
	for(unsigned injection=0;injection<3;injection++)for(unsigned stopped=0;stopped<2;stopped++){
		setup(stopped,2);
		descriptors[0].type=efi_conventional_memory;descriptors[0].pages=4096;
		/* A valid reservation overlaps conventional EFI RAM. */
		uint64_t top=PHY_ADDR_MAX+1ULL-PAGE_SIZE;
		uint64_t reserved = 0x3000000;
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
			expect_panic_reason(scan_fdt_first,"cannot record physical memory");
			assert(reserver_calls==(injection==2));
			/* Also exercise errors after strict mode has already been enabled. */
			mm_phy_map_reset();efi_runtime_fill_fdt();
			expect_panic_reason(mm_scan_memory_fdt,"cannot record physical memory");
			continue;
		}
		if(stopped&&injection){
			expect_panic_reason(scan_fdt_first,"cannot record physical memory");
			continue;
		}
		if(!setjmp(failure))scan_fdt_first();
		else{
			fprintf(stderr,"FAIL: FDT fixture panicked: %s\n",panic_message);
			exit(1);
		}
		memory_map item;
		assert(mm_lookup_phy_map_item(&item, reserved));
		assert(item.type == MEM_RESERVED);
		assert(item.base == reserved);
		assert(item.size == PAGE_SIZE);
		assert_invalid_range(PHY_ADDR_MAX + 1ULL, PAGE_SIZE, EINVAL);
		assert_invalid_range(0x2000000, UINT64_MAX, ERANGE);
		assert_invalid_range(top, 2 * PAGE_SIZE, EINVAL);
		/* A failed independent insertion must not discard the earlier legal one. */
		test_reserver.value=NULL;
		assert_unallocatable(0x1002000,PAGE_SIZE,4097);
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
		descriptors[0].physical_start.uintn=0x2000000;
		efi_runtime_fill_fdt();
		image_phy_start=(void*)0x1004000;fdt_phy_address=tree;
		refused_name=target?"fdt":"kernel";test_reserver.value=(void*)reject_fdt_reservation;
			expect_panic_reason(mm_phy_init,"cannot record physical memory");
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
			setup(false, LARGE_MAP_COUNT);
			expect_panic_message("memory map exceeds physical ranges while DMA is active");
		}
		else if(!strcmp(argv[1],"stale-map"))
			stale_map_regression();
		else if (!strcmp(argv[1], "capacity-limit"))
			capacity_limit_with_ram();
		else if(!strcmp(argv[1],"panic-guard"))
			trigger_unexpected_panic();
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
		else if (!strcmp(argv[1], "range-outside")) {
			import_and_allocate();
			assert_invalid_range(PHY_ADDR_MAX + 1ULL, PAGE_SIZE, EINVAL);
		} else if (!strcmp(argv[1], "range-wrap")) {
			import_and_allocate();
			assert_invalid_range(0x2000000, UINT64_MAX, ERANGE);
		}
		else return 2;
		return 0;
	}
	kernel_inside_loader_memory();
	duplicate_table_reservation();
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
	setup(false, LARGE_MAP_COUNT);
	expect_panic_message("memory map exceeds physical ranges while DMA is active");
	setup(false,1);
	for(unsigned i=0;i<MEM_MAP_MAX-1;i++)assert(!mm_add_phy_mem_simple("fragment",MEM_RESERVED,
		0x4000000+i*2*PAGE_SIZE,PAGE_SIZE,MEM_FLAG_RO));
	expect_capacity_panic();
	setup(false,4);assert(!fdt_delprop(tree,fdt_path_offset(tree,"/chosen"),"linux,uefi-system-table"));
	for(unsigned i=0;i<4;i++)descriptors[i].type=(efi_memory_type)(efi_loader_code+i);
	import_and_allocate();assert(!efi_rt.rt);
	setup(true,4);efi_runtime_fill_fdt();mm_scan_memory_uefi();inventory_and_allocator(true);
	setup(true,1);mapping_failure=(uintptr_t)descriptors;
	expect_panic_reason(scan,"no alternate RAM source");
	assert(!efi_rt.map.map);
	setup(true,LARGE_MAP_COUNT);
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
