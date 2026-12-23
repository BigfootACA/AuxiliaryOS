/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kexec-test"
#include"kexec-test-private.h"

static unsigned passed,failed;

bool kexec_check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

bool kexec_fixture_create(kexec_test_fixture*fixture){
	*fixture=(kexec_test_fixture){0};
	if(!(fixture->memory=mm_pinned_alloc(1)))return false;
	kexec_target target={
		.kind=KEXEC_ENTRY_ARM64_CONTINUATION,
		.level=KEXEC_LEVEL_EL1,
		.pc=mm_pinned_phys(fixture->memory),
		.sp=mm_pinned_phys(fixture->memory)+2*PAGE_SIZE,
	};
	fixture->plan=kexec_plan_create(&target);
	if(fixture->plan&&!kexec_plan_preserve(fixture->plan,fixture->memory,0,2*PAGE_SIZE,KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE|KEXEC_MEMORY_EXECUTE))
		return true;
	kexec_fixture_destroy(fixture);
	return false;
}

void kexec_fixture_destroy(kexec_test_fixture*fixture){
	if(fixture->plan)kexec_check(!kexec_plan_destroy(fixture->plan),"release the test plan and all retained resources");
	mm_pinned_unref(fixture->memory);
	*fixture=(kexec_test_fixture){0};
}

static int kexec_selftest(void){
	passed=failed=0;
	kexec_test_resources();
	kexec_test_moves();
	kexec_test_transactions();
	kexec_test_device_transactions();
	kexec_test_irq_lifetime();
	kexec_test_concurrent();
	kexec_test_inventory_contention();
	kexec_test_wait_preparation();
	kexec_test_image();
	kexec_test_reservation_commit();
#if defined(__aarch64__)
	kexec_test_architecture();
	kexec_test_el2_banks();
#endif
	log_info("kexec core self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(kexec,"kexec","generic physical handoff core self test",kexec_selftest,SELFTEST_DEFAULT);
