/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kexec-psci-test"
#include"../../kexec/arm64/psci-entry-private.h"
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>

#define TEST_CALLERS 4U
#define TEST_CLAIMS 2000U

typedef struct psci_fixture{
	kexec_psci_header header;
	kexec_psci_slot slots[TEST_CALLERS+1U];
	unsigned inside,claims,overlaps;
}psci_fixture;

typedef struct psci_caller{
	psci_fixture*fixture;
	kexec_psci_slot*slot;
}psci_caller;

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
}

/* load and store exclusive, compare and swap, and the atomic memory operations */
static bool needs_monitor(uint32_t instruction){
	if((instruction&0x3f000000U)==0x08000000U)
		return !(instruction&BIT(23))||(instruction&BIT(21));
	return (instruction&0x3b200c00U)==0x38200000U;
}

static int claim_worker(void*argument){
	psci_caller*caller=argument;
	psci_fixture*fixture=caller->fixture;
	kexec_psci_slot*target=&fixture->slots[TEST_CALLERS];
	for(unsigned won=0;won<TEST_CLAIMS;){
		uintn_t flags=irq_save();
		uint64_t state=kexec_psci_claim(caller->slot,target);
		if(!state){
			if(__atomic_add_fetch(&fixture->inside,1,__ATOMIC_SEQ_CST)!=1)
				__atomic_add_fetch(&fixture->overlaps,1,__ATOMIC_RELAXED);
			fixture->claims++;
			__atomic_sub_fetch(&fixture->inside,1,__ATOMIC_SEQ_CST);
			__atomic_store_n(&target->state,0,__ATOMIC_SEQ_CST);
			won++;
		}
		irq_restore(flags);
		if(state)task_yield();
	}
	return 0;
}

static int kexec_psci_selftest(void){
	psci_fixture*fixture=zalloc(sizeof(*fixture));
	psci_caller callers[TEST_CALLERS];
	task*workers[TEST_CALLERS]={0};
	const uint32_t*code=(const uint32_t*)kexec_psci_start;
	size_t count=(size_t)(kexec_psci_end-kexec_psci_start)/sizeof(*code);
	unsigned found=0,started=0;
	kexec_psci_slot*target;
	if(!fixture)return ENOMEM;
	passed=failed=0;
	for(size_t i=0;i<count;i++)if(needs_monitor(code[i])){
		found++;
		log_error("instruction %#x at offset %#zx",code[i],i*sizeof(*code));
	}
	check(count&&!found,"park CPUs without exclusive accesses, as the MMU is off");

	fixture->header=(kexec_psci_header){.count=ARRAY_SIZE(fixture->slots),.slots=(uintptr_t)fixture->slots};
	for(unsigned i=0;i<ARRAY_SIZE(fixture->slots);i++)
		fixture->slots[i].header=(uintptr_t)&fixture->header;
	target=&fixture->slots[TEST_CALLERS];
	check(!kexec_psci_claim(&fixture->slots[0],target)&&target->state==1,"claim a CPU which is off");
	check(kexec_psci_claim(&fixture->slots[1],target)==1&&target->state==1,"report a CPU which is starting");
	target->state=2;
	check(kexec_psci_claim(&fixture->slots[2],target)==2&&target->state==2,"report a CPU which is on");
	check(!fixture->slots[0].ticket&&!fixture->slots[1].ticket&&!fixture->slots[2].ticket&&
		!fixture->slots[0].choosing,"leave the queue afterwards");
	target->state=0;
	for(unsigned i=0;i<TEST_CALLERS;i++){
		callers[i]=(psci_caller){fixture,&fixture->slots[i]};
		workers[i]=task_create_kernel_ex("kexec-psci-claim",claim_worker,&callers[i],TASK_PRIORITY_DEFAULT,false);
		if(!workers[i])break;
		if(task_start(workers[i])){
			task_free(workers[i]);
			break;
		}
		started++;
	}
	for(unsigned i=0;i<started;i++)selftest_task_join(workers[i],NULL);
	check(started==TEST_CALLERS&&!fixture->overlaps&&fixture->claims==TEST_CALLERS*TEST_CLAIMS,
		"let one of several callers claim a CPU at a time");
	free(fixture);
	log_info("kexec PSCI self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	kexec_psci,"kexec-psci",
	"kexec CPU parking without the MMU",kexec_psci_selftest,SELFTEST_DEFAULT
);
