/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "physical-map-reserve-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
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

static int physical_map_reserve_selftest(void){
	memory_map incoming={0};
	size_t after_count=0;
	passed=failed=prepare_calls=witness_calls=initializations=witness_initializations=0;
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
