/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "device-cache-attr-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<acpi.h>
#include<mmu.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static int production_conflict(void){
#if __SIZEOF_POINTER__ >= 8
	memory_map request={
		.base=0x100000000000ULL,.size=PAGE_SIZE,.type=MEM_RESERVED,
		.flags={.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED},.name="device-cache-wb"
	};
	passed=failed=0;
	check(!mm_add_phy_mem(&request),"register the first Normal-NC reservation");
	request.flags.num&=~MEM_FLAG_UNCACHED;
	strlcpy(request.name,"device-cache-wb-change",sizeof(request.name));
	errno=0;
	check(mm_add_phy_mem(&request)==EBUSY&&errno==EBUSY,
		"reject a WB registration for the existing NC range");
	request.flags.num|=MEM_FLAG_UNCACHED;
	strlcpy(request.name,"device-cache-wb-duplicate",sizeof(request.name));
	errno=0;
	check(mm_add_phy_mem(&request)==EEXIST&&errno==EEXIST,
		"reuse an identical NC registration");
	log_info("device cache production conflict self test done: %u passed, %u failed",
		passed,failed);
	return failed?EIO:0;
#else
	log_info("device cache production conflict self test skipped: PHY_ADDR_BITS < 48");
	return 0;
#endif
}

static int device_conflict(void){
#if __SIZEOF_POINTER__ >= 8
	memory_map entries[]={
		{.base=0x130000000000ULL,.size=PAGE_SIZE,.type=MEM_MMIO,
		 .flags={.num=MEM_FLAG_RW},.name="device-cache-device"},
		{.base=0x130000001000ULL,.size=PAGE_SIZE,.type=MEM_RESERVED,
		 .flags={.num=MEM_FLAG_RW},.name="device-cache-wb"},
		{.base=0x130000002000ULL,.size=PAGE_SIZE,.type=MEM_RESERVED,
	 .flags={.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED},.name="device-cache-nc"},
	{.base=0x130000004000ULL,.size=PAGE_SIZE,.type=MEM_RESERVED,
	 .flags={.num=MEM_FLAG_RW|MEM_FLAG_WRITE_THROUGH},.name="device-cache-wt"}
	};
	memory_map reservation={
		.base=0x110000000000ULL,.size=PAGE_SIZE,.type=MEM_RESERVED,
		.flags={.num=MEM_FLAG_RW},.name="device-cache-reservation"
	};
	driver drv={.features.write_combine=true};
	device dev={.id="device-cache-conflict",.driver=&drv};
	passed=failed=0;
	for(size_t i=0;i<ARRAYLEN(entries);i++)
		check(!mm_add_phy_mem(&entries[i]),"register Device/WB/NC baseline");
	memory_map device_wb={
		.base=entries[0].base,.size=PAGE_SIZE,.type=MEM_RESERVED,
		.flags={.num=MEM_FLAG_RW},.name="device-cache-device-wb"
	};
	errno=0;
	check(mm_add_phy_mem(&device_wb)==EBUSY&&errno==EBUSY,
		"registration rejects a WB alias for Device memory");
	check(mm_phy_mapping_conflict_check(&(memory_map){.base=entries[0].base,
		.size=PAGE_SIZE,.type=MEM_RESERVED,.flags={.num=MEM_FLAG_RW}})==EBUSY,
		"Device and WB overlap conflicts");
	check(mm_phy_mapping_conflict_check(&(memory_map){.base=entries[1].base,
		.size=PAGE_SIZE,.type=MEM_RESERVED,.flags={.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED}})==EBUSY,
		"WB and NC overlap conflicts");
	check(mm_phy_mapping_conflict_check(&(memory_map){.base=entries[0].base,
		.size=PAGE_SIZE,.type=MEM_RESERVED,
		.flags={.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED}})==EBUSY,
		"NC and Device overlap conflicts");
	check(!mm_phy_mapping_conflict_check(&(memory_map){.base=entries[0].base,
		.size=PAGE_SIZE,.type=MEM_MMIO,.flags={.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED}}),
		"Device and Device overlap is compatible");
	check(!mm_phy_mapping_conflict_check(&(memory_map){.base=entries[1].base,
		.size=PAGE_SIZE,.type=MEM_RESERVED,.flags={.num=MEM_FLAG_RW}}),
		"WB and WB overlap is compatible");
	check(!mm_phy_mapping_conflict_check(&(memory_map){.base=entries[2].base,
		.size=PAGE_SIZE,.type=MEM_RESERVED,.flags={.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED}}),
		"NC and NC overlap is compatible");
	check(!mm_phy_mapping_conflict_check(&(memory_map){.base=entries[3].base,
		.size=PAGE_SIZE,.type=MEM_RESERVED,.flags={.num=MEM_FLAG_RW|MEM_FLAG_WRITE_THROUGH}}),
		"WT and WT overlap is compatible");
	check(mm_phy_mapping_conflict_check(&(memory_map){.base=entries[3].base,
		.size=PAGE_SIZE,.type=MEM_RESERVED,.flags={.num=MEM_FLAG_RW}})==EBUSY,
		"WT and WB overlap conflicts");
	errno=0;
	check(!mm_map_kernel_phy_mem(entries[0].base,PAGE_SIZE,MEM_RESERVED,
		(memory_map_flags){.num=MEM_FLAG_RW})&&errno==EBUSY,
		"direct WB remap rejects Device memory");
	errno=0;
	check(!vmap_phys(entries[0].base,PAGE_SIZE,MEM_RESERVED,
		(memory_map_flags){.num=MEM_FLAG_RW})&&errno==EBUSY,
		"vmalloc WB alias rejects Device memory");
	check(!mm_add_phy_mem(&reservation),"register a WB reservation");
	errno=0;
	check(!device_mem_add_locked(&dev,reservation.base,PAGE_SIZE)&&errno==EBUSY,
		"reject a conflicting NC device alias");
	check(!dev.res,"do not retain a conflicting device resource");
	log_info("device cache conflict self test done: %u passed, %u failed",
		passed,failed);
	return failed?EIO:0;
#else
	log_info("device cache conflict self test skipped: PHY_ADDR_BITS < 48");
	return 0;
#endif
}

static int mapping_guard(void){
#if __SIZEOF_POINTER__ >= 8
	memory_map firmware={
		.base=0x120000000000ULL,.size=PAGE_SIZE,.type=MEM_FIRMWARE,
		.flags={.num=MEM_FLAG_RW},.name="device-cache-aml"
	};
	memory_map nomap={
		.base=0x120000010000ULL,.size=PAGE_SIZE,.type=MEM_RESERVED,
		.flags={.num=MEM_FLAG_RW|MEM_FLAG_NOMAP},.name="device-cache-nomap"
	};
	uint8_t level;
	table_desc*entry;
	void*aml,*managed,*ram,*nomap_alias;
	uintn_t zero=mm_map_kernel_phy_mem(0,PAGE_SIZE,MEM_MMIO,
		(memory_map_flags){.num=MEM_FLAG_RW});
	passed=failed=0;
	check(zero&&zero!=0,"map a physical-zero device through the null guard");
	if(zero)vfree((void*)zero);
	driver zero_driver={};
	device zero_device={.id="device-cache-zero",.driver=&zero_driver};
	device_mem*zero_mem=device_mem_add_locked(&zero_device,0,PAGE_SIZE);
	check(zero_mem&&zero_mem->mapping,
		"physical-zero MMIO registration uses the null-guard alias");
	if(zero_mem)check(!device_mem_remove_locked(&zero_device,zero_mem->base),
		"physical-zero MMIO alias releases cleanly");
	check(!mm_add_phy_mem(&firmware),"register firmware AML backing");
	errno=0;
	check(!mm_map_kernel_phy_mem(firmware.base,PAGE_SIZE,MEM_RESERVED,
		(memory_map_flags){.num=MEM_FLAG_RW})&&errno==EBUSY,
		"direct WB remap rejects firmware memory");
	errno=0;
	check(!vmap_phys(firmware.base,PAGE_SIZE,MEM_RESERVED,
		(memory_map_flags){.num=MEM_FLAG_RW})&&errno==EBUSY,
		"vmalloc WB alias rejects firmware memory");
	aml=AcpiOsMapMemory(firmware.base,PAGE_SIZE);
	entry=aml?mmu_lookup_map((uintn_t)aml,&level):NULL;
	check(aml&&entry&&entry->block.mair_index==MAIR_INDEX_NON_CACHE,
		"firmware AML mapping remains non-cached");
	if(aml)AcpiOsUnmapMemory(aml,PAGE_SIZE);
	managed=mm_mem_alloc_pages(1);
	check(managed,"allocate managed RAM backing");
	ram=managed?AcpiOsMapMemory(mm_virt_to_phys((uintn_t)managed),PAGE_SIZE):NULL;
	entry=ram?mmu_lookup_map((uintn_t)ram,&level):NULL;
	check(ram&&entry&&entry->block.mair_index==MAIR_INDEX_WRITE_BACK,
		"managed AML mapping remains write-back");
	if(ram)AcpiOsUnmapMemory(ram,PAGE_SIZE);
	if(managed)mm_mem_free(managed);
	check(!mm_add_phy_mem(&nomap),"register no-map reserved backing");
	nomap_alias=vmap_phys(nomap.base,PAGE_SIZE,MEM_MMIO,
		(memory_map_flags){.num=MEM_FLAG_RW});
	check(nomap_alias!=NULL,"vmap_phys maps no-map reserved memory as MMIO");
	if(nomap_alias)vfree(nomap_alias);
	log_info("device cache mapping guard self test done: %u passed, %u failed",
		passed,failed);
	return failed?EIO:0;
#else
	log_info("device cache mapping guard self test skipped: PHY_ADDR_BITS < 48");
	return 0;
#endif
}

static int range_guards(void){
	passed=failed=0;
	check(mm_phy_range_conflicts(0,0),"reject an empty physical range");
	check(mm_phy_range_conflicts(PHY_ADDR_MAX,PAGE_SIZE),
		"reject a wrapping physical range");
	check(!mm_phy_range_nomap(PHY_ADDR_MAX,0),"reject an empty no-map range");
	check(!mm_phy_range_nomap(PHY_ADDR_MAX,PAGE_SIZE),
		"reject a wrapping no-map range");
	check(mm_check_boot_initrd(PHY_ADDR_MAX,PAGE_SIZE)==ERANGE,
		"reject a wrapping initrd range");
	check(!mm_phy_range_nomap(PHY_ADDR_MAX + 1 - PAGE_SIZE,PAGE_SIZE),
		"query the final aligned physical page");
	check(mm_phy_mapping_conflict_check(&(memory_map){
		.base=PHY_ADDR_MAX + 1 - PAGE_SIZE,.size=PAGE_SIZE,
		.type=MEM_MMIO,.flags={.num=MEM_FLAG_RW}})==0,
		"accept the final aligned physical page");
	log_info("device cache range guard self test done: %u passed, %u failed",
		passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	device_cache_production,"device-cache-production",
	"production cache conflict rejection self test",
	production_conflict,SELFTEST_DEFAULT
);
REGISTER_DRIVER_SELFTEST(
	device_cache_conflict,"device-cache-conflict",
	"device alias cache conflict self test",
	device_conflict,SELFTEST_DEFAULT
);
REGISTER_DRIVER_SELFTEST(
	device_cache_mapping,"device-cache-mapping",
	"physical-zero and AML cache mapping self test",
	mapping_guard,SELFTEST_DEFAULT
);
REGISTER_DRIVER_SELFTEST(
	device_cache_range,"device-cache-range",
	"physical range boundary self test",
	range_guards,SELFTEST_DEFAULT
);
