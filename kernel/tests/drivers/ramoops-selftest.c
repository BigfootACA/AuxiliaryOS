/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "ramoops-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<string.h>
#include<arch/arm64/mmu.h>
#include<arch/arm64/mmu-upper.h>
#include<kernel/core/log.h>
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
			!!(mapping.flags.num&MEM_FLAG_WRITE_THROUGH)==(type==2U)&&
			!!(mapping.flags.num&MEM_FLAG_UNBUFFERED)==(type==1U),
			"the selected cache policy persists ring writes without per-byte cleaning"
		);
		ok&=ramoops_mapping_persists(type,&mapping,physical);
	}
	free_page(page);
	return ok?0:EIO;
}

REGISTER_DRIVER_SELFTEST(
	ramoops,"ramoops","ramoops mapping persistence",ramoops_selftest,SELFTEST_DEFAULT
);
