/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "physical-map-reserve-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<stdlib.h>
#include<libfdt.h>
#include<list.h>
#include<kernel/core/driver.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/mm/inventory.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

static const char test_name[]="physical-map-reserve-test";
static bool reject_registration;
static unsigned passed,failed,prepare_calls,witness_calls,initializations,witness_initializations;
static const memory_map*expected_input;
static memory_map incoming_copy;
static memory_map before_map[MEM_MAP_MAX],after_map[MEM_MAP_MAX];
static size_t before_count;
static bool original_pointer,map_readable,map_unchanged_at_prepare;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static int reject_test_ram(const memory_map*incoming){
	if(!incoming){
		initializations++;
		return 0;
	}
	if(!__atomic_load_n(&reject_registration,__ATOMIC_ACQUIRE)||strcmp(incoming->name,test_name))return 0;
	prepare_calls++;
	original_pointer=incoming==expected_input;
	incoming_copy=*incoming;
	size_t count=0;
	map_readable=!mm_inventory_copy_map(after_map,ARRAY_SIZE(after_map),&count);
	map_unchanged_at_prepare=map_readable&&count==before_count&&!memcmp(before_map,after_map,count*sizeof(*after_map));
	return ENOMEM;
}

static int witness_test_ram(const memory_map*incoming){
	if(!incoming){
		witness_initializations++;
		return 0;
	}
	if(__atomic_load_n(&reject_registration,__ATOMIC_ACQUIRE)&&!strcmp(incoming->name,test_name))witness_calls++;
	return 0;
}

REGISTER_MM_MAP_RESERVER(physical_map_refusal,reject_test_ram);
REGISTER_MM_MAP_RESERVER(physical_map_witness,witness_test_ram);

static void device_resource_failure_selftest(void){
	static const driver mock_driver={.features.mmio=true};
	device*dev=zalloc(sizeof(*dev));
	uint64_t storage[128];
	fdt tree=storage;
	uint64_t invalid_base=PHY_ADDR_MAX+UINT64_C(1);
	fdt32_t reg[]={cpu_to_fdt32(invalid_base>>32),cpu_to_fdt32(invalid_base),
		0,cpu_to_fdt32(PAGE_SIZE)};
	fdt32_t ranges[]={0,cpu_to_fdt32(1),cpu_to_fdt32(invalid_base>>32),
		cpu_to_fdt32(invalid_base),0,cpu_to_fdt32(PAGE_SIZE)};
	if(!dev){check(false,"allocate device error fixture");return;}
	dev->driver=&mock_driver;
	device_mem*resource=device_mem_add_locked(dev,(uintn_t)image_phy_start,PAGE_SIZE);
	int error=errno;
	check(!resource&&error==EINVAL&&!dev->res,
		"device resource rejects physical map registration failure");
	device_mem_free_all(dev);
	memzero(dev,sizeof(*dev));
	if(fdt_create_empty_tree(tree,sizeof(storage))||
		fdt_setprop_u32(tree,0,"#address-cells",2)||
		fdt_setprop_u32(tree,0,"#size-cells",2)){
		check(false,"create device error tree");
		free(dev);
		return;
	}
	int node=fdt_add_subnode(tree,0,"test-bus");
	if(node<0||fdt_setprop_u32(tree,node,"#address-cells",2)||
		fdt_setprop_u32(tree,node,"#size-cells",2)||
		fdt_setprop(tree,node,"reg",reg,sizeof(reg))||
		fdt_setprop(tree,node,"ranges",ranges,sizeof(ranges))){
		check(false,"populate device error tree");
		free(dev);
		return;
	}
	of_node of={.fdt=&tree,.node=node};
	dev->driver=&mock_driver;
	strlcpy(dev->id,"resource-test",sizeof(dev->id));
	check(device_fill_of_node_locked(dev,&of)==EINVAL&&!dev->res,
		"device tree resource failure reaches its caller");
	device_mem_free_all(dev);
	memzero(dev,sizeof(*dev));
	dev->driver=driver_find_by_id("simple-bus");
	dev->of=of;
	strlcpy(dev->id,"bus-resource-test",sizeof(dev->id));
	check(dev->driver&&dev->driver->probe&&dev->driver->probe(dev)==EINVAL&&!dev->data,
		"simple bus propagates resource failure without adding a window");
	if(dev->data)list_free_all((list*)dev->data,list_default_free);
	device_mem_free_all(dev);
	dev->data=NULL;
	fdt32_t partial_ranges[]={
		0,cpu_to_fdt32(2),0,cpu_to_fdt32(2),0,cpu_to_fdt32(PAGE_SIZE),
		0,cpu_to_fdt32(1),cpu_to_fdt32(invalid_base>>32),
		cpu_to_fdt32(invalid_base),0,cpu_to_fdt32(PAGE_SIZE),
	};
	if(fdt_setprop(tree,node,"ranges",partial_ranges,sizeof(partial_ranges)))
		check(false,"populate partial simple bus fixture");
	else check(dev->driver&&dev->driver->probe&&dev->driver->probe(dev)==EINVAL&&
		!dev->data&&!dev->res,"failed simple bus probe discards partial windows");
	if(dev->data)list_free_all((list*)dev->data,list_default_free);
	device_mem_free_all(dev);
	dev->data=NULL;
	device_mem*existing=zalloc(sizeof(*existing));
	if(!existing)check(false,"allocate existing bus resource");
	else{
		dev->res=existing;
		uint64_t target=(uintn_t)image_phy_start;
		fdt32_t mapped_ranges[]={
			0,cpu_to_fdt32(2),cpu_to_fdt32(target>>32),
			cpu_to_fdt32(target),0,cpu_to_fdt32(PAGE_SIZE),
			0,cpu_to_fdt32(1),cpu_to_fdt32(invalid_base>>32),
			cpu_to_fdt32(invalid_base),0,cpu_to_fdt32(PAGE_SIZE),
		};
		device_mem*valid=device_mem_add_locked(dev,target,PAGE_SIZE);
		bool ready=valid!=NULL;
		check(ready,"prepare a valid bus resource before failure");
		if(valid)device_mem_remove_locked(dev,valid->base);
		if(fdt_setprop(tree,node,"ranges",mapped_ranges,sizeof(mapped_ranges)))
			check(false,"populate mapped simple bus fixture");
		else check(ready&&dev->driver->probe(dev)==EINVAL&&!dev->data&&
			dev->res==existing&&!existing->next,
			"failed bus probe releases new resources and preserves existing ones");
		if(dev->data)list_free_all((list*)dev->data,list_default_free);
		device_mem_free_all(dev);
	}
	free(dev);
}

static int physical_map_reserve_selftest(void){
	memory_map incoming={0};
	size_t after_count=0;
	passed=failed=prepare_calls=witness_calls=initializations=witness_initializations=0;
	memory_map entries[3]={
		{.name="ram",.type=MEM_AVAILABLE,.base=0x1000,.size=0x3000},
		{.name="protected",.type=MEM_RESERVED,.base=0x8000,.size=0x1000,
		 .flags.num=MEM_FLAG_NOMAP},
	};
	memory_map original[2];
	memcpy(original,entries,sizeof(original));
	memory_map overlap={.name="overlap",.type=MEM_RESERVED,.base=0x2000,.size=0x1000};
	size_t count=2;
	int insert=mm_test_phy_map_insert(entries,&count,ARRAY_SIZE(entries),&overlap,true);
	check(insert==ENOSPC,"physical map insertion rejects normalization overflow");
	check(count==2&&!memcmp(entries,original,sizeof(original)),
		"normalization overflow preserves the existing no-map reservation");
	memcpy(entries,original,sizeof(original));
	count=2;
	insert=mm_test_phy_map_insert(entries,&count,ARRAY_SIZE(entries),&overlap,false);
	check(insert==ENOSPC&&count==2&&!memcmp(entries,original,sizeof(original)),
		"early insertion rejects overflow without changing reservations");
	memcpy(entries,original,sizeof(original));
	entries[2]=overlap;
	memory_map raw[3];
	memcpy(raw,entries,sizeof(raw));
	check(mm_phy_map_normalize(entries,ARRAY_SIZE(entries),ARRAY_SIZE(entries))==SIZE_MAX&&
		!memcmp(entries,raw,sizeof(raw)),
		"normalization reports overflow without changing its input");
	memory_map ram={.type=MEM_AVAILABLE},firmware={.type=MEM_FIRMWARE};
	memory_map kernel={.type=MEM_KERNEL};
	check(mm_phy_map_boot_failure_fatal(false,&original[1])&&
		mm_phy_map_boot_failure_fatal(false,&firmware)&&
		mm_phy_map_boot_failure_fatal(false,&kernel),
		"early protected map overflow requires a panic");
	check(!mm_phy_map_boot_failure_fatal(false,&ram),
		"early available RAM overflow can be skipped");
	memory_map nomap_available={.type=MEM_AVAILABLE,.flags.num=MEM_FLAG_NOMAP};
	check(mm_phy_map_boot_failure_fatal(false,&nomap_available),
		"early no-map overflow requires panic even on available memory");
	check(!mm_phy_map_boot_failure_fatal(true,&original[1])&&
		!mm_phy_map_boot_failure_fatal(true,&ram)&&
		!mm_phy_map_boot_failure_fatal(true,&nomap_available),
		"runtime map overflow returns an error to its caller");
	memory_map invalid={.name="invalid-range",.type=MEM_RESERVED,.base=1,.size=PAGE_SIZE,
		.flags.num=MEM_FLAG_NOMAP};
	bool fatal=false;
	check(mm_test_phy_mem_validation(&invalid,false,&fatal)==EINVAL&&fatal,
		"invalid early reservation requires panic");
	invalid.type=MEM_AVAILABLE;
	fatal=false;
	check(mm_test_phy_mem_validation(&invalid,false,&fatal)==EINVAL&&fatal,
		"invalid early no-map RAM requires panic");
	invalid.flags.num=0;
	fatal=true;
	check(mm_test_phy_mem_validation(&invalid,false,&fatal)==EINVAL&&!fatal,
		"invalid early available RAM can be skipped");
	invalid.type=MEM_RESERVED;
	fatal=true;
	check(mm_test_phy_mem_validation(&invalid,true,&fatal)==EINVAL&&!fatal,
		"invalid runtime reservation returns an error");
	check(mm_add_phy_mem(&invalid)==EINVAL,
		"live registration propagates invalid reservation errors");
	device_resource_failure_selftest();
	original_pointer=map_readable=map_unchanged_at_prepare=false;
	__atomic_store_n(&reject_registration,false,__ATOMIC_RELEASE);
	check(mm_map_reservation_prepare(NULL)==EINVAL,"reject a missing initial metadata preparer");
	check(!mm_map_reservation_prepare(reject_test_ram)&&initializations==1,"initial activation delivers NULL to its selected preparer");
	check(!mm_map_reservation_prepare(reject_test_ram)&&initializations==2,"initial metadata preparation can be repeated idempotently");
	check(!witness_initializations,"initial activation is not broadcast to other metadata consumers");
	bool found=mm_get_phy_map_item(&incoming,MEM_HEAP,0);
	if(!found)found=mm_get_phy_map_item(&incoming,MEM_KERNEL,0);
	check(found&&incoming.size>=PAGE_SIZE,"select already described RAM for the real registration refusal");
	if(!found||incoming.size<PAGE_SIZE)goto done;
	incoming.size=PAGE_SIZE;
	strlcpy(incoming.name,test_name,sizeof(incoming.name));
	expected_input=&incoming;
	check(!mm_inventory_copy_map(before_map,ARRAY_SIZE(before_map),&before_count),"capture the raw map before RAM preflight");
	if(!before_count)goto done;
	__atomic_store_n(&reject_registration,true,__ATOMIC_RELEASE);
	int result=mm_add_phy_mem(&incoming);
	__atomic_store_n(&reject_registration,false,__ATOMIC_RELEASE);
	check(result==ENOMEM,"the real RAM registration propagates its metadata consumer's refusal");
	check(prepare_calls==1&&witness_calls==1,"RAM registration calls every registered metadata preparer before commit");
	check(original_pointer&&!memcmp(&incoming,&incoming_copy,sizeof(incoming)),"preflight receives the original unmodified RAM argument");
	check(map_readable&&map_unchanged_at_prepare,"preflight may inspect the still unchanged map outside map_lock");
	check(
		!mm_inventory_copy_map(after_map,ARRAY_SIZE(after_map),&after_count)&&after_count==before_count&&
		!memcmp(before_map,after_map,after_count*sizeof(*after_map)),
		"rejected RAM registration leaves every raw physical-map record unchanged"
	);
	check(mm_add_phy_mem(NULL)==EINVAL&&prepare_calls==1,"disabling the test gate preserves normal API validation");
done:
	/* The exact-name refusal is disabled on every exit and never touches ordinary RAM users. */
	__atomic_store_n(&reject_registration,false,__ATOMIC_RELEASE);
	expected_input=NULL;
	log_info("Physical map reserve self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	physical_map_reserve,"physical-map-reserve","Physical RAM registration metadata preflight self test",physical_map_reserve_selftest,SELFTEST_DEFAULT
);
