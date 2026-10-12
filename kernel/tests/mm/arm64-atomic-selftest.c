/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "arm64-atomic-test"
#include<arch/arm64/emulated-atomic.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<string.h>

extern const uint32_t arm64_atomic_lse_instructions[],arm64_atomic_cas_instructions[];
extern const uint32_t arm64_atomic_exclusive_instructions[],arm64_atomic_pair_instructions[],arm64_atomic_byte_instructions[];

typedef struct atomic_fixture{
	uint64_t data[2] __attribute__((aligned(16)));
	const uint32_t*sequence;
	unsigned sequence_size;
	unsigned reads,compares;
	int error,compare_error;
	bool interfere;
}atomic_fixture;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void classification_tests(void){
	const uint32_t privileged[]={UINT32_C(0xd5384240),UINT32_C(0xd5182000),UINT32_C(0xd508871f),UINT32_C(0xd503201f)};
	const uint32_t*atomic[]={
		arm64_atomic_lse_instructions,arm64_atomic_cas_instructions,
		arm64_atomic_exclusive_instructions,arm64_atomic_pair_instructions,arm64_atomic_byte_instructions,
	};
	for(unsigned i=0;i<ARRAY_SIZE(atomic);i++)
		check(arm64_atomic_instruction_candidate(atomic[i][0]),"recognize each assembler-generated atomic family before Undefined dispatch");
	check(arm64_atomic_instruction_candidate(arm64_atomic_cas_instructions[5]),"classify CASP independently of scalar CAS encodings");
	for(unsigned i=0;i<ARRAY_SIZE(privileged);i++)
		check(!arm64_atomic_instruction_candidate(privileged[i]),"system registers, TLBI and NOP never enter atomic emulation");
}

static int read(void*context,const arm64_emulated_memory_access*access,bool read_modify_write){
	atomic_fixture*fixture=context;
	(void)read_modify_write;
	fixture->reads++;
	if(fixture->error)return fixture->error;
	if(access->address!=(uintn_t)fixture->data||access->size>sizeof(fixture->data))return EFAULT;
	if(access->size==8){
		uint64_t observed=__atomic_load_n(fixture->data,__ATOMIC_SEQ_CST);
		memcpy(access->data,&observed,sizeof(observed));
	}else memcpy(access->data,fixture->data,access->size);
	return 0;
}

static int fetch(void*context,uint64_t address,uint32_t*instruction){
	atomic_fixture*fixture=context;
	if(address<4||address%4||address/4>=fixture->sequence_size)return ENOSYS;
	*instruction=fixture->sequence[address/4];
	return 0;
}

static int compare_exchange(
	void*context,const arm64_emulated_memory_access*access,void*expected,const void*desired,bool*exchanged
){
	atomic_fixture*fixture=context;
	fixture->compares++;
	if(fixture->error)return fixture->error;
	if(fixture->compare_error)return fixture->compare_error;
	if(access->address!=(uintn_t)fixture->data||access->size>sizeof(fixture->data))return EFAULT;
	if(fixture->interfere){
		fixture->interfere=false;
		(void)__atomic_fetch_add(fixture->data,1,__ATOMIC_SEQ_CST);
	}
	return arm64_atomic_compare_exchange(fixture->data,access->size,expected,desired,exchanged);
}

static const arm64_emulated_atomic_ops operations={
	.read=read,
	.fetch=fetch,
	.compare_exchange=compare_exchange,
};

static cpu_context_aarch64 initial(atomic_fixture*fixture){
	cpu_context_aarch64 frame={.x0=3,.x1=(uintn_t)fixture->data,.x2=UINT64_MAX};
	return frame;
}

static int execute(atomic_fixture*fixture,cpu_context_aarch64*frame,uint32_t instruction){
	return arm64_emulate_atomic(frame,instruction,&operations,fixture);
}

static void lse_tests(void){
	static const uint64_t expected[]={11,8,11,11,8,3,8,3,3,11,11,11,11,11};
	for(unsigned i=0;i<ARRAY_SIZE(expected);i++){
		atomic_fixture fixture={.data={8,UINT64_C(0xfeedfacecafebeef)}};
		cpu_context_aarch64 frame=initial(&fixture);
		check(
			!execute(&fixture,&frame,arm64_atomic_lse_instructions[i])&&fixture.data[0]==expected[i]&&
			frame.x2==(i==13?UINT64_MAX:8)&&frame.elr==4&&fixture.data[1]==UINT64_C(0xfeedfacecafebeef),
			"assembled LSE operation preserves old result, width, neighbours and XZR semantics"
		);
	}
	atomic_fixture fixture={.data={UINT64_MAX},.interfere=true};
	cpu_context_aarch64 frame=initial(&fixture);
	check(
		!execute(&fixture,&frame,arm64_atomic_lse_instructions[0])&&fixture.data[0]==3&&!frame.x2&&fixture.compares==2,
		"LSE retries real compare interference and recomputes from the newly observed value"
	);
	fixture=(atomic_fixture){.data={UINT64_C(0xffffffffffffff80)}};
	frame=initial(&fixture);
	check(!execute(&fixture,&frame,arm64_atomic_lse_instructions[4])&&fixture.data[0]==3,"signed LSE max compares a negative64-bit operand");
}

static void cas_tests(void){
	for(unsigned i=0;i<5;i++)for(unsigned mismatch=0;mismatch<2;mismatch++){
		atomic_fixture fixture={.data={8}};
		cpu_context_aarch64 frame=initial(&fixture);
		frame.x0=mismatch?7:8,frame.x2=15;
		check(
			!execute(&fixture,&frame,arm64_atomic_cas_instructions[i])&&frame.x0==8&&fixture.data[0]==(mismatch?8:15)&&frame.elr==4,
			"assembled CAS observes old memory on both match and mismatch for each width"
		);
	}
	for(unsigned narrow=0;narrow<2;narrow++)for(unsigned mismatch=0;mismatch<2;mismatch++){
		atomic_fixture fixture={.data={1,2}};
		if(narrow)fixture.data[0]=UINT64_C(0x0000000200000001);
		cpu_context_aarch64 frame={.x0=1,.x1=mismatch?3:2,.x2=4,.x3=5,.x4=(uintn_t)fixture.data};
		check(
			!execute(&fixture,&frame,arm64_atomic_cas_instructions[5+narrow])&&frame.x0==1&&frame.x1==2&&
			fixture.data[0]==(narrow?(mismatch?UINT64_C(0x0000000200000001):UINT64_C(0x0000000500000004)):(mismatch?1:4))&&
			fixture.data[1]==(narrow?2:(mismatch?2:5)),"CASP validates and atomically exchanges both assembled register pairs"
		);
	}
}

static void exclusive_tests(void){
	for(unsigned interference=0;interference<2;interference++){
		atomic_fixture fixture={.data={8},.sequence=arm64_atomic_exclusive_instructions,.sequence_size=3,.interfere=interference};
		cpu_context_aarch64 frame={.x0=(uintn_t)fixture.data,.x1=3};
		check(
			!execute(&fixture,&frame,fixture.sequence[0])&&frame.x2==8&&frame.x3==11&&frame.x16==interference&&
			frame.elr==12&&fixture.data[0]==(interference?9:11),"Windows LDXR/ADD/STXR uses genuine CAS success or failure"
		);
	}
	atomic_fixture fixture={.data={8,~UINT64_C(8)},.sequence=arm64_atomic_pair_instructions,.sequence_size=4};
	cpu_context_aarch64 frame={.x0=(uintn_t)fixture.data,.x4=UINT64_MAX};
	check(
		!execute(&fixture,&frame,fixture.sequence[0])&&frame.elr==16&&!frame.x16&&fixture.data[0]==9&&fixture.data[1]==~UINT64_C(9),
		"paired acquire-exclusive and release-exclusive stores linearize one128-bit transaction"
	);
	fixture=(atomic_fixture){.data={255},.sequence=arm64_atomic_byte_instructions,.sequence_size=3};
	frame=(cpu_context_aarch64){.x0=(uintn_t)fixture.data,.x1=1};
	check(!execute(&fixture,&frame,fixture.sequence[0])&&frame.x2==255&&frame.x3==256&&!fixture.data[0],"byte exclusives truncate only the stored operand");
	uint32_t interrupted[]={arm64_atomic_exclusive_instructions[0],UINT32_C(0xd5033f5f),arm64_atomic_exclusive_instructions[2]}; /* CLREX */
	fixture=(atomic_fixture){.data={8},.sequence=interrupted,.sequence_size=3};
	frame=(cpu_context_aarch64){.x0=(uintn_t)fixture.data,.x1=3};
	cpu_context_aarch64 saved=frame;
	check(
		execute(&fixture,&frame,interrupted[0])==ENOSYS&&!fixture.reads&&!fixture.compares&&!memcmp(&frame,&saved,sizeof(frame)),
		"an interrupted exclusive sequence cannot leak an invented monitor or partial register state"
	);
	fixture.sequence=arm64_atomic_exclusive_instructions,fixture.error=EFAULT;
	check(
		execute(&fixture,&frame,fixture.sequence[0])==EFAULT&&!memcmp(&frame,&saved,sizeof(frame)),
		"failed backing authorization preserves the complete exclusive frame"
	);
	frame.x1++;
	saved=frame;
	check(
		execute(&fixture,&frame,arm64_atomic_lse_instructions[0])==EFAULT&&!memcmp(&frame,&saved,sizeof(frame)),
		"atomic access faults preserve all architectural registers"
	);
	fixture=(atomic_fixture){.data={8},.sequence=arm64_atomic_exclusive_instructions,.sequence_size=3,.compare_error=EFAULT};
	frame=(cpu_context_aarch64){.x0=(uintn_t)fixture.data,.x1=3};
	check(
		execute(&fixture,&frame,fixture.sequence[0])==EFAULT&&frame.elr==8&&frame.x2==8&&frame.x3==11&&fixture.data[0]==8,
		"a store permission fault reports STXR PC and the preceding real load/register results"
	);
}

#define ATOMIC_STRESS_ITERATIONS 2048U

static int native_writer(void*context){
	atomic_fixture*fixture=context;
	for(unsigned i=0;i<ATOMIC_STRESS_ITERATIONS;i++){
		(void)__atomic_fetch_add(fixture->data,1,__ATOMIC_SEQ_CST);
		if(!(i&63U))task_yield();
	}
	return 0;
}

static void concurrency_test(void){
	atomic_fixture fixture={.sequence=arm64_atomic_exclusive_instructions,.sequence_size=3};
	task*worker=task_create_kernel_ex("atomic-writer",native_writer,&fixture,16,false);
	if(!check(worker!=NULL,"create a native writer competing with emulated upper-address atomics"))return;
	if(!check(!task_start(worker),"start the native atomic writer")){
		task_free(worker);
		return;
	}
	bool valid=true;
	for(unsigned i=0;i<ATOMIC_STRESS_ITERATIONS;i++){
		cpu_context_aarch64 frame=initial(&fixture);
		frame.x0=1;
		if(execute(&fixture,&frame,arm64_atomic_lse_instructions[0]))valid=false;
		do{
			frame=(cpu_context_aarch64){.x0=(uintn_t)fixture.data,.x1=1};
			if(execute(&fixture,&frame,fixture.sequence[0])){
				valid=false;
				break;
			}
		}while(frame.x16);
		if(!(i&63U))task_yield();
	}
	int code=-1;
	check(
		!task_join(worker,&code)&&!code&&valid&&fixture.data[0]==ATOMIC_STRESS_ITERATIONS*3,
		"native/LSE/exclusive contenders lose no updates across real scheduler switches"
	);
}

static int selftest(void){
	passed=failed=0;
	classification_tests();
	lse_tests();
	cas_tests();
	exclusive_tests();
	concurrency_test();
	log_info("ARM64 atomic instruction self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_atomic,"arm64-atomic","concurrent translated ARM64 atomics",selftest,0);
