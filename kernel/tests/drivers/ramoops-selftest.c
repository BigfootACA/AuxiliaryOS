/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "ramoops-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<string.h>
#include<libfdt.h>
#include<arch/arm64/mmu.h>
#include<arch/arm64/mmu-upper.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/driver.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/inventory.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/serial/ramoops-internal.h"

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

/* Build the EFI transport tree Q8B uses: one zero-length memory bank. */
static bool ramoops_efi_tree(void*tree,size_t size){
	fdt64_t bank[]={cpu_to_fdt64(0x80000000),cpu_to_fdt64(0)};
	uint64_t base=0,len=0;
	int memory;
	if(fdt_create_empty_tree(tree,size)||
	   fdt_setprop_u32(tree,0,"#address-cells",2)||
	   fdt_setprop_u32(tree,0,"#size-cells",2)||
	   (memory=fdt_add_subnode(tree,0,"memory"))<0||
	   fdt_setprop_string(tree,memory,"device_type","memory")||
	   fdt_setprop(tree,memory,"reg",bank,sizeof(bank)))return false;
	return fdt_get_memory(tree,0,&base,&len)&&len==0&&
		!ramoops_has_fdt_ram(tree);
}

/* The live map is caller supplied so the test can drive EFI-only fixtures
 * that cannot be created against the real physical map. */
static bool ramoops_ram_map_test(void){
	uint64_t storage[256];
	fdt tree=storage;
	const uint64_t base=0x80000000,size=0x400000;
	memory_map map[4]={0};
	size_t count=0;
	if(!check(ramoops_efi_tree(tree,sizeof(storage)),
		"build a transport-only EFI tree with one zero-length RAM bank"))return false;
	/* A single reserved carveout covering the whole region. */
	map[0]=(memory_map){
		.base=0x80000000,.size=0x400000,.type=MEM_RESERVED,
		.flags={.bits={.readable=true,.writable=true}},
	};
	strlcpy(map[0].name,"fdt-rsv-reg",sizeof(map[0].name));
	count=1;
	check(!ramoops_check_ram_range(tree,map,count,base,size),
		"accept a reserved live-map region on an EFI-only FDT");
	/* Adjacent reserved entries cover the region just as well. */
	map[0].size=0x200000;
	map[1]=(memory_map){
		.base=0x80200000,.size=0x200000,.type=MEM_FIRMWARE,
		.flags={.bits={.readable=true,.writable=true}},
	};
	strlcpy(map[1].name,"uefi-conv",sizeof(map[1].name));
	count=2;
	check(!ramoops_check_ram_range(tree,map,count,base,size),
		"accept contiguous RAM entries on an EFI-only FDT");
	/* EFI conventional memory is the actual Q8B transport-only RAM type. */
	map[0].type=MEM_AVAILABLE,map[1].type=MEM_AVAILABLE;
	check(!ramoops_check_ram_range(tree,map,count,base,size),
		"accept conventional RAM from the live EFI memory map");
	map[0].type=MEM_RESERVED;
	/* A hole, MMIO, kernel image or ordinary allocated RAM is not pstore RAM. */
	map[1].base=0x80300000;
	check(ramoops_check_ram_range(tree,map,count,base,size)==ENODEV,
		"reject a gap in the live physical RAM map");
	map[1].base=0x80200000,map[1].type=MEM_MMIO;
	check(ramoops_check_ram_range(tree,map,count,base,size)==ENODEV,
		"reject a device window inside the live RAM map");
	map[1].type=MEM_KERNEL;
	check(ramoops_check_ram_range(tree,map,count,base,size)==ENODEV,
		"reject kernel image RAM inside the live RAM map");
	map[1].type=MEM_HEAP;
	check(ramoops_check_ram_range(tree,map,count,base,size)==ENODEV,
		"reject ordinary allocated RAM overlapping the ramoops region");
	/* The region must lie fully inside RAM, not just start there. */
	map[1].type=MEM_FIRMWARE;
	check(ramoops_check_ram_range(tree,map,count,base,size+PAGE_SIZE)==ENODEV,
		"reject a ramoops region extending past live RAM");
	check(ramoops_check_ram_range(tree,map,count,base+size,PAGE_SIZE)==ENODEV,
		"reject a ramoops region outside live RAM");
	check(ramoops_check_ram_range(tree,map,count,0,size)==EINVAL,
		"reject a null physical start");
	check(ramoops_check_ram_range(tree,map,count,UINT64_MAX-PAGE_SIZE+1,2*PAGE_SIZE)==EINVAL,
		"reject a wrapping physical range");
	return true;
}

/* The generated boot console must stay hidden until the live map has
 * accepted the deferred range. Drive the same deferral path as the early
 * command line handler with an EFI transport tree. */
static bool ramoops_boot_gate_test(void){
	uint64_t storage[256];
	fdt tree=storage;
	const uint64_t base=UINT64_C(0x100000000),size=0x400000;
	struct ramoops_params params={
		.mem_address=base,.mem_size=size,
		.console_size=4096,.record_size=4096,.pmsg_size=4096,.ftrace_size=4096,
	};
	memory_map map={0};
	bool ok=true;
	if(device_find_by_driver_id("ramoops")||!ramoops_test_idle()){
		log_debug("ramoops boot gate test skipped: reservation already active");
		return true;
	}
	if(!check(ramoops_efi_tree(tree,sizeof(storage)),
		"build an EFI-only tree for the boot-serial gate test"))return false;
	ok&=check(ramoops_test_defer(tree,&params)==0,
		"defer ramoops parameters on an EFI-only tree");
	ok&=check(!ramoops_test_source_ready("ramoops"),
		"bootserial=ramoops is hidden until the live map validates it");
	map=(memory_map){
		.base=base,.size=size,.type=MEM_HEAP,
		.flags={.bits={.readable=true,.writable=true}},
	};
	strlcpy(map.name,"allocated-ram",sizeof(map.name));
	ok&=check(ramoops_test_validate_live(tree,&map,1)==ENODEV,
		"reject an allocator-owned range on the deferred EFI source");
	ok&=check(!ramoops_test_source_ready("ramoops")&&
		!device_find_by_driver_id("ramoops"),
		"an invalid deferred range is never probed, mapped or written");
	map.type=MEM_RESERVED;
	strlcpy(map.name,"fdt-rsv-reg",sizeof(map.name));
	ok&=check(ramoops_test_validate_live(tree,&map,1)==0,
		"accept a reserved range on the deferred EFI source");
	ok&=check(!ramoops_test_source_ready("ramoops"),
		"the deferred source waits for the reservation to be published");
	ramoops_test_publish();
	ok&=check(ramoops_test_source_ready("ramoops"),
		"bootserial=ramoops becomes available after validation");
	ramoops_test_reset();
	ok&=check(!ramoops_test_source_ready("ramoops"),
		"the gate test leaves no boot source exposed");
	return ok;
}

static void ramoops_layout_test(void){
	uint64_t storage[256],value;
	fdt tree=storage;
	device dev={0};
	size_t offset,size;
	struct ramoops_params params={
		.mem_address=0x48000000,.mem_size=0x400000,
		.console_size=0x200000,.pmsg_size=0x200000,
	};
	check(ramoops_parse_number("0xb0000000",&value)==0&&value==UINT64_C(0xb0000000),
		"parse a hexadecimal physical address without truncation");
	check(ramoops_parse_number("0",&value)==0&&value==0&&
		ramoops_parse_number("010",&value)==0&&value==8,
		"parse zero and C-style octal parameters");
	check(ramoops_parse_number("4194304",&value)==0&&value==0x400000,
		"parse Linux decimal parameter values");
	check(ramoops_parse_number("18446744073709551616",&value)!=0&&
		ramoops_parse_number("-1",&value)!=0&&ramoops_parse_number("4096junk",&value)!=0&&
		ramoops_parse_number("",&value)!=0,"reject overflow, negative and malformed parameters");
	if(!check(ramoops_params_build(&params,storage,sizeof(storage))==0,"build a console from parameters"))return;
	dev.of.fdt=&tree;
	dev.of.node=of_path_offset(tree,"/reserved-memory/ramoops");
	check(ramoops_console_layout(&dev,(size_t)params.mem_size,&offset,&size)==0&&
		offset==0&&size==0x200000,"a zero-record console starts at the reserved base");
	params.mem_size=0x100000,params.console_size=0x80000,params.pmsg_size=0x8000;
	params.record_size=0x1000,params.ftrace_size=0x1000;
	check(ramoops_params_build(&params,storage,sizeof(storage))==0&&
		ramoops_console_layout(&dev,(size_t)params.mem_size,&offset,&size)==0&&
		offset==0x77000&&size==0x80000,"console follows all Linux dump zones with ftrace and pmsg reserved");
	params.ecc=1;
	check(ramoops_params_build(&params,storage,sizeof(storage))==ENOTSUP,"reject unsupported ECC before writing a zone");
	params.ecc=0,params.mem_type=3;
	check(ramoops_params_build(&params,storage,sizeof(storage))==EINVAL,"reject invalid memory mapping types");
	params.mem_type=0,params.console_size=0x200000;
	check(ramoops_params_build(&params,storage,sizeof(storage))==ENOSPC,"reject zones larger than the reservation");
	params.console_size=0x80000,params.mem_address=UINT64_MAX-0xfff;
	check(ramoops_params_build(&params,storage,sizeof(storage))==ERANGE,"reject physical ranges that wrap");
}

static void ramoops_linux_reader_test(void){
	uint32_t storage[11]={0};
	struct ramoops_buffer*buffer=(void*)storage;
	char decoded[32];
	static const char first[]="0123456789abcdefghijklmnopqrstuv";
	static const char last[]="WXYZ";
	buffer->sig=RAMOOPS_SIG;
	check(offsetof(struct ramoops_buffer,data)==12&&sizeof(*buffer)==12,
		"persistent_ram has three 32-bit header fields before its data");
	ramoops_buffer_write(buffer,sizeof(decoded),first,10);
	check(!memcmp(storage,"DBGC",4)&&storage[1]==10&&storage[2]==10,
		"console uses the Linux DBGC signature, start and size layout");
	/* Linux persistent_ram_save_old copies [start,size), then [0,start). */
	memcpy(decoded,buffer->data+buffer->start,buffer->size-buffer->start);
	memcpy(decoded+buffer->size-buffer->start,buffer->data,buffer->start);
	check(!memcmp(decoded,first,10),"Linux recovers a partially filled console");
	ramoops_buffer_write(buffer,sizeof(decoded),first+10,sizeof(decoded)-10);
	ramoops_buffer_write(buffer,sizeof(decoded),last,sizeof(last)-1);
	memcpy(decoded,buffer->data+buffer->start,buffer->size-buffer->start);
	memcpy(decoded+buffer->size-buffer->start,buffer->data,buffer->start);
	check(buffer->start==4&&buffer->size==sizeof(decoded)&&
		!memcmp(decoded,first+4,sizeof(decoded)-4)&&!memcmp(decoded+sizeof(decoded)-4,last,4),
		"Linux recovers the most recent bytes after the real writer wraps");
}

static void ramoops_replay_format_test(void){
	static const uint8_t raw[]={'A',0,'B',0x1b,'\\','Z'};
	char text[64],short_text[12];
	size_t length=ramoops_replay_format(raw,sizeof(raw),text,sizeof(text));
	check(length==strlen("A\\x00B\\x1B\\x5CZ")&&
		!strcmp(text,"A\\x00B\\x1B\\x5CZ"),
		"previous-console replay escapes NUL, terminal controls and backslashes");
	size_t short_length=ramoops_replay_format(raw,sizeof(raw),short_text,
		sizeof(short_text));
	if(short_length>=sizeof(short_text)||!short_text[0]||
	   !strchr(short_text,'~')){
		log_error("short replay formatter output: %s (%zu bytes)",
			short_text,short_length);
		check(false,"a replay line truncated by its output buffer remains visibly marked");
	}else check(true,"a replay line truncated by its output buffer remains visibly marked");
}

static void ramoops_resource_test(void){
	uint64_t storage[256],physical,total;
	fdt tree=storage;
	fdt64_t range[]={cpu_to_fdt64(0x48000000),cpu_to_fdt64(0x400000)};
	device direct={0},consumer={0};
	struct ramoops_params params={
		.mem_address=0x48000000,.mem_size=0x400000,.pmsg_size=0x200000,
	};
	int node;
	if(!check(!ramoops_params_build(&params,storage,sizeof(storage)),
		"build a pmsg-only reservation resource fixture"))return;
	direct.of.fdt=&tree;
	direct.of.node=of_path_offset(tree,"/reserved-memory/ramoops");
	check(!ramoops_resolve_region(&direct,&physical,&total)&&
	      physical==0x48000000&&total==0x400000,
		"resolve a statically placed upstream ramoops node");
	node=direct.of.node;
	if(!check(!fdt_delprop(tree,node,"reg")&&
	          !fdt_setprop_u64(tree,node,"size",0x200000)&&
	          !fdt_setprop(tree,node,"alloc-ranges",range,sizeof(range))&&
	          !fdt_setprop_u32(tree,node,"phandle",1),
		"replace reg with a flexible reservation request"))return;
	if((node=fdt_add_subnode(tree,0,"persistent-console"))<0)return;
	if(fdt_setprop_string(tree,node,"compatible","qcom,ramoops")||
	   fdt_setprop_u32(tree,node,"memory-region",1))return;
	consumer.of.fdt=&tree;
	consumer.of.node=node;
	direct.of.node=of_path_offset(tree,"/reserved-memory/ramoops");
	check(ramoops_resolve_region(&direct,&physical,&total)==EPROBE_DEFER&&
	      ramoops_resolve_region(&consumer,&physical,&total)==EPROBE_DEFER,
		"both bindings defer until dynamic reserved memory has a placement");
	check(fdt_set_reserved_alloc(tree,direct.of.node,0x48200000,0x200000),
		"allocate the ramoops reservation without editing the DT");
	check(!ramoops_resolve_region(&direct,&physical,&total)&&
	      physical==0x48200000&&total==0x200000,
		"the upstream binding uses the allocator's physical placement");
	check(!ramoops_resolve_region(&consumer,&physical,&total)&&
	      physical==0x48200000&&total==0x200000,
		"the downstream memory-region binding shares the same placement");
	fdt_clear_reserved_allocs(tree);
}

static void ramoops_early_reservation_test(void){
	char text[64];
	uint64_t base,size;
	memory_map item;
	if(!cmdline_get_value(text,sizeof(text),"ramoops.mem_size"))return;
	if(ramoops_parse_number(text,&size)||!size)return;
	if(!cmdline_get_value(text,sizeof(text),"ramoops.mem_address")||ramoops_parse_number(text,&base))return;
	check(mm_lookup_phy_map_item(&item,(uintn_t)base)&&item.type==MEM_RESERVED&&
		item.base<=base&&item.size>=size&&base-item.base<=item.size-size,
		"early ramoops reservation survives physical map initialization");
	bool conflict=false;
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_HEAP,i);i++)
		if(item.base<base+size&&base<item.base+item.size)conflict=true;
	check(!conflict,"the page allocator never receives the persistent console region");
}

static bool ramoops_mapping_persists(
	uint32_t mem_type,const struct ramoops_mapping*expected,uintn_t physical
){
	static const char payload[]="ramoops persistence";
	volatile struct ramoops_buffer*buffer;
	table_desc*entry;
	uint8_t level=0;
	uint8_t mair;
	bool ok=true;
	void*alias=vmap_phys(physical,PAGE_SIZE,expected->type,expected->flags);
	if(!check(alias!=NULL,"map a real page with the selected ramoops attributes"))return false;
	entry=mmu_lookup_map_in(arm64_mmu_kernel_root(),(uintn_t)alias,&level);
	mair=(expected->flags.num&MEM_FLAG_WRITE_THROUGH)?MAIR_INDEX_WRITE_THROUGH:MAIR_INDEX_NON_CACHE;
	ok&=check(
		entry&&entry->valid&&level==3&&entry->block.mair_index==mair&&
		entry->block.accessible&&!entry->block.unwritable,
		"the ramoops alias uses the requested cacheable and permission attributes"
	);
	buffer=alias;
	buffer->sig=RAMOOPS_SIG;
	buffer->start=0;
	buffer->size=sizeof(payload);
	for(size_t i=0;i<sizeof(payload);i++)buffer->data[i]=(uint8_t)payload[i];
	cache_inv_data(alias,PAGE_SIZE);
	ok&=check(
		buffer->sig==RAMOOPS_SIG&&buffer->start==0&&buffer->size==sizeof(payload),
		"the ring header reaches RAM without per-byte cache maintenance"
	);
	ok&=check(
		!memcmp((const void*)buffer->data,payload,sizeof(payload)),
		"console bytes survive a cache discard through the ramoops mapping"
	);
	vfree(alias);
	alias=vmap_phys(physical,PAGE_SIZE,expected->type,expected->flags);
	ok&=check(alias!=NULL,"remap the persistent page for a second boot view");
	if(alias){
		buffer=alias;
		ok&=check(
			buffer->sig==RAMOOPS_SIG&&buffer->start==0&&buffer->size==sizeof(payload)&&
			!memcmp((const void*)buffer->data,payload,sizeof(payload)),
			"the complete ring survives alias teardown and recreation"
		);
		vfree(alias);
	}
	if(!ok)log_error("ramoops mapping contract failed for mem-type %u",mem_type);
	return ok;
}

static int ramoops_selftest(void){
	struct ramoops_mapping mapping;
	page*page;
	uintn_t physical;
	bool ok=true;
	passed=failed=0;
	ramoops_layout_test();
	ramoops_linux_reader_test();
	ramoops_replay_format_test();
	ramoops_resource_test();
	ramoops_ram_map_test();
	ramoops_boot_gate_test();
	ramoops_early_reservation_test();
	check(ramoops_mapping_for_type(3,&mapping)==EINVAL,"invalid mem-type is rejected");
	if(!(page=alloc_page()))return ENOMEM;
	physical=page_to_phys(page);
	memzero(page_to_virt(page),PAGE_SIZE);
	cache_wb_inv_data(page_to_virt(page),PAGE_SIZE);
	for(uint32_t type=0;type<=2&&ok;type++){
		mapping=(struct ramoops_mapping){0};
		ok&=check(ramoops_mapping_for_type(type,&mapping)==0,"select a mapping for every valid mem-type");
		ok&=check(
			mapping.type==(type==2U?MEM_KERNEL:MEM_RESERVED),
			"cached ramoops uses normal memory while uncached modes use reserved memory attributes"
		);
		ok&=check(
			!!(mapping.flags.num&MEM_FLAG_UNCACHED)==(type==0U)&&
			!!(mapping.flags.num&MEM_FLAG_WRITE_THROUGH)==(type==2U)&&
			!!(mapping.flags.num&MEM_FLAG_UNBUFFERED)==(type==1U),
			"the selected cache policy persists ring writes without per-byte cleaning"
		);
		ok&=ramoops_mapping_persists(type,&mapping,physical);
	}
	free_page(page);
	log_info("ramoops selftest: %u passed, %u failed",passed,failed);
	return ok&&!failed?0:EIO;
}

REGISTER_DRIVER_SELFTEST(
	ramoops,"ramoops","ramoops mapping persistence",ramoops_selftest,SELFTEST_DEFAULT
);
