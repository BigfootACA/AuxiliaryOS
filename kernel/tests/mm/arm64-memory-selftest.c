/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "arm64-memory-test"
#include<arch/arm64/emulated-memory.h>
#include<kernel/core/log.h>
#include<errno.h>
#include<string.h>

#define MEMORY_TEST_BASE UINT64_C(0xfffff00000000000)

typedef enum memory_test_instruction{
	TEST_LDR_X,TEST_LDR_W,TEST_LDRSB_X,TEST_LDRSB_W,TEST_LDRSW_LITERAL,TEST_LDPSW,
	TEST_LDP_POST,TEST_STP_PRE,TEST_LDR_PRE,TEST_STR_POST,TEST_LDURSH,TEST_LDTR,
	TEST_LDR_UXTW,TEST_LDR_SXTW,TEST_LDR_SXTX,TEST_LDR_LSL,TEST_LDR_SP,TEST_STR_ZR,
	TEST_LDR_ZR,TEST_LDR_Q,TEST_STR_Q,TEST_LDP_Q,TEST_LDR_B,TEST_LDAR,TEST_STLR,
	TEST_LDARH,TEST_LDR_S_LITERAL,TEST_PRFM,TEST_LDAXR,TEST_RESERVED_VECTOR,TEST_LDADD,
	TEST_ST1_TWO,TEST_LD1_FOUR,TEST_LD2,TEST_ST3,TEST_LD1_LANE,TEST_LD2R,TEST_ST1_LANE,
	TEST_LD1_NARROW,TEST_ST1_WRAP,TEST_RESERVED_STRUCTURE,
	TEST_INSTRUCTION_COUNT,
}memory_test_instruction;

extern const uint32_t arm64_memory_test_instructions[],arm64_memory_test_instructions_end[];
extern int arm64_memory_selftest(void);

typedef struct memory_fixture{
	uint8_t bytes[256];
	arm64_emulated_memory_access last;
	unsigned calls;
	int error;
}memory_fixture;

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
}

static int transfer(void*context,const arm64_emulated_memory_access*access){
	memory_fixture*fixture=context;
	fixture->last=*access;
	fixture->calls++;
	if(fixture->error)return fixture->error;
	if(access->address<MEMORY_TEST_BASE||access->address-MEMORY_TEST_BASE>sizeof(fixture->bytes))return EFAULT;
	size_t offset=access->address-MEMORY_TEST_BASE;
	if(access->size>sizeof(fixture->bytes)-offset)return EFAULT;
	if(access->write)memcpy(fixture->bytes+offset,access->data,access->size);
	else memcpy(access->data,fixture->bytes+offset,access->size);
	return 0;
}

static cpu_context_aarch64 initial(void){
	cpu_context_aarch64 frame={
		.x0=UINT64_MAX,
		.x1=MEMORY_TEST_BASE+64,
		.sp=MEMORY_TEST_BASE+128,
		.elr=MEMORY_TEST_BASE,
	};
	return frame;
}

static int execute(memory_fixture*fixture,cpu_context_aarch64*frame,memory_test_instruction instruction){
	return arm64_emulate_load_store(frame,arm64_memory_test_instructions[instruction],transfer,fixture);
}

typedef struct scalar_case{
	memory_test_instruction instruction;
	uint64_t index;
	size_t offset;
	unsigned size;
	uint64_t result;
}scalar_case;

static void scalar_tests(void){
	static const scalar_case cases[]={
		{TEST_LDR_X,0,64,8,UINT64_C(0x8877665544332281)},
		{TEST_LDR_W,0,64,4,UINT64_C(0x44332281)},
		{TEST_LDRSB_X,0,64,1,UINT64_C(0xffffffffffffff81)},
		{TEST_LDRSB_W,0,64,1,UINT64_C(0xffffff81)},
		{TEST_LDRSW_LITERAL,0,16,4,UINT64_C(0xffffffff80000081)},
		{TEST_LDR_PRE,0,72,8,UINT64_C(0x8877665544332281)},
		{TEST_LDURSH,0,61,2,UINT64_C(0xffffffffffff8081)},
		{TEST_LDTR,0,68,4,UINT64_C(0x44332281)},
		{TEST_LDR_UXTW,UINT64_C(0xffffffff00000002),80,8,UINT64_C(0x8877665544332281)},
		{TEST_LDR_SXTW,UINT64_C(0xfffffffe),56,4,UINT64_C(0x44332281)},
		{TEST_LDR_SXTX,UINT64_MAX,56,8,UINT64_C(0x8877665544332281)},
		{TEST_LDR_LSL,2,80,8,UINT64_C(0x8877665544332281)},
		{TEST_LDR_SP,0,144,8,UINT64_C(0x8877665544332281)},
		{TEST_LDAR,0,64,8,UINT64_C(0x8877665544332281)},
		{TEST_LDARH,0,64,2,UINT64_C(0x8081)},
	};
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		const scalar_case*test=cases+i;
		memory_fixture fixture={0};
		cpu_context_aarch64 frame=initial();
		frame.x2=test->index;
		memcpy(fixture.bytes+test->offset,&test->result,test->size);
		bool valid=!execute(&fixture,&frame,test->instruction)&&frame.x0==test->result;
		valid=valid&&fixture.calls==1&&!fixture.last.write&&fixture.last.size==test->size;
		valid=valid&&fixture.last.address==MEMORY_TEST_BASE+test->offset&&frame.elr==MEMORY_TEST_BASE+4;
		if(test->instruction==TEST_LDTR)valid=valid&&fixture.last.unprivileged;
		if(test->instruction==TEST_LDAR||test->instruction==TEST_LDARH)valid=valid&&fixture.last.order==ARM64_MEMORY_ACQUIRE;
		if(test->instruction==TEST_LDR_PRE)valid=valid&&frame.x1==MEMORY_TEST_BASE+72;
		if(test->instruction==TEST_LDR_SP)valid=valid&&fixture.last.sp_base&&frame.sp==MEMORY_TEST_BASE+128;
		if(!valid)log_error("scalar instruction case %u encoding 0x%08x",i,arm64_memory_test_instructions[test->instruction]);
		check(valid,"scalar width, signedness, address extension, SP and acquire semantics");
	}
}

static void pair_and_store_tests(void){
	memory_fixture fixture={0};
	cpu_context_aarch64 frame=initial();
	uint32_t signed_pair[]={UINT32_C(0xffffff80),UINT32_C(0x80000001)};
	memcpy(fixture.bytes+72,signed_pair,sizeof(signed_pair));
	check(
		!execute(&fixture,&frame,TEST_LDPSW)&&fixture.last.size==8&&fixture.last.element_size==4&&
		frame.x0==UINT64_C(0xffffffffffffff80)&&frame.x2==UINT64_C(0xffffffff80000001),
		"LDPSW reads two four-byte words and sign extends each to64 bits"
	);
	uint64_t pair[]={UINT64_C(0x123456789abcdef0),UINT64_C(0xfedcba9876543210)};
	frame=initial();
	memcpy(fixture.bytes+64,pair,sizeof(pair));
	check(
		!execute(&fixture,&frame,TEST_LDP_POST)&&frame.x0==pair[0]&&frame.x2==pair[1]&&frame.x1==MEMORY_TEST_BASE+80,
		"LDP publishes both values and post-index only after a complete transfer"
	);
	frame=initial();
	frame.x0=pair[0],frame.x2=pair[1];
	check(
		!execute(&fixture,&frame,TEST_STP_PRE)&&!memcmp(fixture.bytes+48,pair,sizeof(pair))&&frame.x1==MEMORY_TEST_BASE+48,
		"STP preserves both source registers and applies a negative pre-index"
	);
	frame=initial();
	frame.x0=pair[0];
	check(
		!execute(&fixture,&frame,TEST_STR_POST)&&!memcmp(fixture.bytes+64,pair,sizeof(uint64_t))&&frame.x1==MEMORY_TEST_BASE+56,
		"STR applies a negative post-index after storing the original source"
	);
	frame=initial();
	check(!execute(&fixture,&frame,TEST_STR_ZR)&&!memcmp(fixture.bytes+64,(uint64_t[]){0},8),"STR XZR writes zero rather than SP");
	frame=initial();
	uint64_t sp=frame.sp;
	unsigned calls=fixture.calls;
	check(!execute(&fixture,&frame,TEST_LDR_ZR)&&fixture.calls==calls+1&&frame.sp==sp,"LDR XZR still accesses memory and leaves SP intact");
	frame=initial();
	frame.x0=UINT64_C(0x12345678abcdef01);
	uint32_t word=UINT32_C(0xabcdef01);
	check(
		!execute(&fixture,&frame,TEST_STLR)&&fixture.last.order==ARM64_MEMORY_RELEASE&&fixture.last.size==4&&
		!memcmp(fixture.bytes+64,&word,sizeof(word)),"STLR W stores only the low word with release ordering"
	);
}

static void vector_and_failure_tests(void){
	memory_fixture fixture={0};
	uint64_t vector[]={1,2,3,4};
	memcpy(fixture.bytes+64,vector,sizeof(vector));
	memcpy(fixture.bytes+96,vector,sizeof(vector));
	cpu_context_aarch64 frame=initial();
	frame.x2=2;
	check(
		!execute(&fixture,&frame,TEST_LDR_Q)&&fixture.last.address==MEMORY_TEST_BASE+96&&fixture.last.size==16&&
		!memcmp(frame.vregs,vector,16),"SIMD register offset scales by sixteen bytes for Q loads"
	);
	frame=initial();
	memcpy(frame.vregs,vector,16);
	check(
		!execute(&fixture,&frame,TEST_STR_Q)&&fixture.last.size==16&&!memcmp(fixture.bytes+64,vector,16)&&
		frame.x1==MEMORY_TEST_BASE+80,"SIMD Q store preserves both64-bit halves and post-index"
	);
	frame=initial();
	check(!execute(&fixture,&frame,TEST_LDP_Q)&&fixture.last.size==32&&!memcmp(frame.vregs,vector,32),"SIMD pair loads transfer two complete Q registers");
	frame=initial();
	frame.vregs[0]=frame.vregs[1]=UINT64_MAX;
	check(!execute(&fixture,&frame,TEST_LDR_B)&&frame.vregs[0]==1&&!frame.vregs[1],"scalar SIMD loads zero the remainder of the128-bit register");
	frame=initial();
	uint32_t literal=UINT32_C(0x12345678);
	memcpy(fixture.bytes+16,&literal,sizeof(literal));
	check(!execute(&fixture,&frame,TEST_LDR_S_LITERAL)&&frame.vregs[0]==literal&&!frame.vregs[1],"SIMD literal loads read the encoded scalar width");
	frame=initial();
	unsigned calls=fixture.calls;
	check(!execute(&fixture,&frame,TEST_PRFM)&&fixture.calls==calls&&frame.elr==MEMORY_TEST_BASE+4,"prefetch does not fabricate an architectural data access");
	const memory_test_instruction fault_cases[]={TEST_LDR_PRE,TEST_LDP_POST,TEST_STP_PRE,TEST_STR_POST,TEST_LDP_Q};
	for(unsigned i=0;i<ARRAY_SIZE(fault_cases);i++){
		frame=initial();
		cpu_context_aarch64 saved=frame;
		fixture.error=EFAULT;
		check(execute(&fixture,&frame,fault_cases[i])==EFAULT&&!memcmp(&frame,&saved,sizeof(frame)),"failed accesses preserve registers, PC and writeback");
	}
	const memory_test_instruction reserved[]={TEST_LDAXR,TEST_RESERVED_VECTOR,TEST_LDADD,TEST_RESERVED_STRUCTURE};
	for(unsigned i=0;i<ARRAY_SIZE(reserved);i++){
		frame=initial();
		cpu_context_aarch64 saved=frame;
		calls=fixture.calls;
		check(
			execute(&fixture,&frame,reserved[i])==ENOSYS&&fixture.calls==calls&&!memcmp(&frame,&saved,sizeof(frame)),
			"exclusive, atomic and reserved vector encodings cannot fall through to ordinary loads/stores"
		);
	}
}

static void structure_tests(void){
	memory_fixture fixture={0};
	cpu_context_aarch64 frame=initial();
	uint64_t values[]={1,2,3,4,5,6,7,8};
	memcpy(frame.vregs,values,sizeof(values));
	check(
		!execute(&fixture,&frame,TEST_ST1_TWO)&&frame.x1==MEMORY_TEST_BASE+96&&fixture.last.size==32&&
		!memcmp(fixture.bytes+64,values,32),"Windows ST1 stores two full vectors and advances by32 bytes"
	);
	memcpy(fixture.bytes+64,values,sizeof(values));
	frame=initial();
	frame.x2=64;
	check(
		!execute(&fixture,&frame,TEST_LD1_FOUR)&&frame.x1==MEMORY_TEST_BASE+128&&fixture.last.size==64&&
		!memcmp(frame.vregs,values,sizeof(values)),"LD1 transfers four128-bit registers with a register post-index"
	);
	uint16_t interleaved[16],columns[2][8];
	for(unsigned lane=0;lane<8;lane++)for(unsigned field=0;field<2;field++){
		interleaved[lane*2+field]=(uint16_t)(lane+field*100);
		columns[field][lane]=interleaved[lane*2+field];
	}
	memcpy(fixture.bytes+64,interleaved,sizeof(interleaved));
	frame=initial();
	check(!execute(&fixture,&frame,TEST_LD2)&&!memcmp(frame.vregs,columns,sizeof(columns)),"LD2 deinterleaves halfword lanes into two registers");
	frame=initial();
	uint32_t triples[12];
	for(unsigned field=0;field<3;field++)for(unsigned lane=0;lane<4;lane++){
		uint32_t value=field*100+lane;
		memcpy((uint8_t*)frame.vregs+field*16+lane*4,&value,4);
		triples[lane*3+field]=value;
	}
	check(!execute(&fixture,&frame,TEST_ST3)&&!memcmp(fixture.bytes+64,triples,sizeof(triples)),"ST3 interleaves word lanes from three registers");
	frame=initial();
	memcpy(frame.vregs,values,16);
	uint8_t expected[16];
	memcpy(expected,frame.vregs,sizeof(expected));
	expected[9]=fixture.bytes[64]=0xa5;
	check(!execute(&fixture,&frame,TEST_LD1_LANE)&&!memcmp(frame.vregs,expected,16),"single-lane loads preserve all other vector lanes");
	frame=initial();
	memcpy(fixture.bytes+64,values,16);
	uint64_t replicated[]={1,1,2,2};
	check(
		!execute(&fixture,&frame,TEST_LD2R)&&frame.x1==MEMORY_TEST_BASE+80&&!memcmp(frame.vregs,replicated,32),
		"LD2R replicates each scalar into both lanes before immediate writeback"
	);
	frame=initial();
	frame.x2=24;
	memcpy(frame.vregs,values,16);
	check(
		!execute(&fixture,&frame,TEST_ST1_LANE)&&frame.x1==MEMORY_TEST_BASE+88&&!memcmp(fixture.bytes+64,values+1,8),
		"single-lane stores select the upper doubleword and original register post-index"
	);
	frame=initial();
	memcpy(fixture.bytes+64,values,32);
	memset(frame.vregs,0xff,64);
	bool narrow=!execute(&fixture,&frame,TEST_LD1_NARROW);
	for(unsigned i=0;i<4;i++)narrow=narrow&&frame.vregs[i*2]==values[i]&&!frame.vregs[i*2+1];
	check(narrow,"narrow structure loads zero each register's unused upper half");
	frame=initial();
	memcpy(frame.vregs+62,values,16);
	memcpy(frame.vregs,values+2,16);
	check(!execute(&fixture,&frame,TEST_ST1_WRAP)&&!memcmp(fixture.bytes+64,values,32),"structure register lists wrap from V31 to V0");
	frame=initial();
	cpu_context_aarch64 saved=frame;
	fixture.error=EFAULT;
	check(
		execute(&fixture,&frame,TEST_LD1_FOUR)==EFAULT&&!memcmp(&frame,&saved,sizeof(frame)),
		"failed structure transfers preserve every vector register and post-index"
	);
}

int arm64_memory_selftest(void){
	passed=failed=0;
	if(arm64_memory_test_instructions_end-arm64_memory_test_instructions!=TEST_INSTRUCTION_COUNT)return EINVAL;
	scalar_tests();
	pair_and_store_tests();
	vector_and_failure_tests();
	structure_tests();
	log_info("ARM64 memory instruction self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
