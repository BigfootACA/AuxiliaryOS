/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-monotonic-test"
#include"../../uefi/domain/domain-private.h"
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

typedef struct monotonic_boundary_case{
	uint64_t initial;
	uint64_t first;
	uint64_t second;
	uint64_t third;
}monotonic_boundary_case;

static void reset_counter(efi_domain*domain,uint64_t value){
	mutex_lock_uninterruptible(&domain->lock);
	domain->monotonic_count=value;
	domain->monotonic_exhausted=false;
	domain->monotonic_persistent=false;
	domain->monotonic_started=true;
	mutex_unlock(&domain->lock);
}

static int efi_monotonic_selftest(void){
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	uint64_t first=0,second=0;
	uint32_t high_first=0,high_second=0;
	passed=failed=0;
	check(domain!=NULL,"create a domain for monotonic count checks");
	if(!domain)return ENOMEM;
	check(efi_domain_monotonic_init(domain)==EFI_SUCCESS,"initialize the monotonic boot counter");
	check(efi_domain_monotonic_next(domain,&first)==EFI_SUCCESS&&
		efi_domain_monotonic_next(domain,&second)==EFI_SUCCESS&&second==first+1&&
		(uint32_t)(first>>32)==(uint32_t)(second>>32),
		"GetNextMonotonicCount increments its low half and keeps the boot half stable");
	check(efi_domain_monotonic_next_high(domain,&high_first)==EFI_SUCCESS&&
		efi_domain_monotonic_next_high(domain,&high_second)==EFI_SUCCESS&&
		high_second==high_first+1,
		"GetNextHighMonotonicCount serializes high-half updates");
	static const monotonic_boundary_case cases[]={
		{UINT64_C(0x00000001fffffffe),UINT64_C(0x00000001fffffffe),
			UINT64_C(0x00000001ffffffff),UINT64_C(0x0000000200000000)},
		{UINT64_MAX-1,UINT64_MAX-1,UINT64_MAX,0},
	};
	for(size_t index=0;index<ARRAY_SIZE(cases);index++){
		uint64_t value=0;
		reset_counter(domain,cases[index].initial);
		check(efi_domain_monotonic_next(domain,&value)==EFI_SUCCESS&&value==cases[index].first,
			"GetNextMonotonicCount returns the table's first boundary value");
		check(efi_domain_monotonic_next(domain,&value)==EFI_SUCCESS&&value==cases[index].second,
			"GetNextMonotonicCount returns the table's second boundary value");
		if(index==0)check(efi_domain_monotonic_next(domain,&value)==EFI_SUCCESS&&value==cases[index].third,
			"GetNextMonotonicCount carries low overflow into the next high half");
		else check(efi_domain_monotonic_next(domain,&value)==EFI_DEVICE_ERROR,
			"GetNextMonotonicCount reports the terminal exhausted value");
	}
	reset_counter(domain,UINT64_C(0xfffffffeffffffff));
	check(efi_domain_monotonic_next_high(domain,&high_first)==EFI_SUCCESS&&high_first==UINT32_MAX&&
		efi_domain_monotonic_next(domain,&first)==EFI_SUCCESS&&first==UINT64_C(0xffffffff00000000),
		"GetNextHighMonotonicCount preserves the next full value after low overflow");
	reset_counter(domain,UINT64_MAX);
	check(efi_domain_monotonic_next(domain,&first)==EFI_SUCCESS&&first==UINT64_MAX&&
		efi_domain_monotonic_next(domain,&second)==EFI_DEVICE_ERROR&&
		efi_domain_monotonic_next_high(domain,&high_first)==EFI_DEVICE_ERROR,
		"the terminal monotonic value exhausts both APIs exactly once");
	check(!efi_domain_destroy(domain),"destroy the monotonic test domain");
	efi_domain_unref(domain);
	log_info("EFI monotonic self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_monotonic,"efi-monotonic","EFI monotonic count self test",efi_monotonic_selftest,SELFTEST_DEFAULT);
