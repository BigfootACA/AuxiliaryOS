/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-provider-abi-test"
#include"../../uefi/providers/console/console-private.h"
#include<kernel/tests/selftest.h>

typedef enum argument_test_geometry{
	ARGUMENT_TEST_GOP_COUNT=10,
	ARGUMENT_TEST_CROSS_COUNT=12,
	ARGUMENT_TEST_STACK_WORDS=4,
}argument_test_geometry;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool rejected(mm_struct*mm,unsigned count,const uint64_t*registers,uintn_t stack){
	uint64_t output[EFI_PROVIDER_ARGUMENTS_MAX],before[EFI_PROVIDER_ARGUMENTS_MAX];
	memset(before,0xa5,sizeof(before));
	memcpy(output,before,sizeof(output));
	return efi_provider_capture_arguments(mm,count,registers,stack,output)==EFI_INVALID_PARAMETER&&!memcmp(output,before,sizeof(output));
}

static void snapshot_test(efi_domain*a,efi_domain*b,uintn_t memory,uintn_t foreign){
	uint64_t registers[EFI_PROVIDER_ARGUMENTS_MAX],output[EFI_PROVIDER_ARGUMENTS_MAX];
	uint64_t stack[ARGUMENT_TEST_STACK_WORDS]={UINT64_C(0x9123456789abcdef),UINT64_C(0xfedcba9876543210),17,19};
	for(unsigned i=0;i<ARRAY_SIZE(registers);i++)registers[i]=UINT64_C(0x1234000000000000)+i;
	uintn_t address=memory+PAGE_SIZE-2*sizeof(*stack);
	if(!check(!mm_copy_to_user(a->mm,address,stack,sizeof(stack)),"prepare actual adjacent-page guest stack arguments"))return;
	check(
		efi_provider_capture_arguments(a->mm,ARGUMENT_TEST_GOP_COUNT,registers,address,output)==EFI_SUCCESS&&
		!memcmp(output,registers,EFI_PROVIDER_REGISTER_ARGUMENTS*sizeof(*output))&&
		output[EFI_PROVIDER_REGISTER_ARGUMENTS]==stack[0]&&output[EFI_PROVIDER_REGISTER_ARGUMENTS+1]==stack[1],
		"ten-argument GOP-style calls capture height and Delta from the stack instead of stub scratch registers"
	);
	bool empty=true;
	for(unsigned i=ARGUMENT_TEST_GOP_COUNT;i<ARRAY_SIZE(output);i++)empty&=!output[i];
	check(empty,"argument snapshots zero unused entries without leaking arbitrary saved registers");
	check(
		efi_provider_capture_arguments(a->mm,ARGUMENT_TEST_CROSS_COUNT,registers,address,output)==EFI_SUCCESS&&
		!memcmp(output+EFI_PROVIDER_REGISTER_ARGUMENTS,stack,sizeof(stack)),
		"stack words crossing adjacent mapped pages retain all64 bits and ordering"
	);
	address=memory+2*PAGE_SIZE-2*sizeof(*stack);
	if(!check(!mm_copy_to_user(a->mm,address,stack,2*sizeof(*stack)),"prepare a stack ending at the last readable page byte"))return;
	mm_struct*bounded=mm_new();
	if(check(bounded&&!mm_map_pinned(bounded,memory,a->memory,memory-mm_pinned_phys(a->memory),2*PAGE_SIZE,VM_READ),
		"map a genuinely bounded two-page argument view")){
		check(
			efi_provider_capture_arguments(bounded,ARGUMENT_TEST_GOP_COUNT,registers,address,output)==EFI_SUCCESS&&
			output[EFI_PROVIDER_REGISTER_ARGUMENTS+1]==stack[1],
			"exact stack footprint at a mapped page end needs no speculative following-page read"
		);
		check(rejected(bounded,ARGUMENT_TEST_GOP_COUNT+1,registers,address),
			"an extra unmapped stack word rejects the whole snapshot without partial output");
	}
	mm_unref(bounded);
	check(
		rejected(a->mm,ARGUMENT_TEST_GOP_COUNT,registers,address+sizeof(*stack)),
		"misaligned AAPCS64 SP is rejected before reading stack arguments"
	);
	check(
		rejected(a->mm,ARGUMENT_TEST_GOP_COUNT,registers,foreign),
		"another Runtime's readable backing is not a guest stack for this Runtime"
	);
	check(rejected(b->mm,ARGUMENT_TEST_GOP_COUNT,registers,memory),"stack isolation also holds in the opposite Runtime direction");
	check(rejected(a->mm,ARGUMENT_TEST_GOP_COUNT,registers,0),"null stack does not become a mapped physical address");
	check(rejected(a->mm,ARGUMENT_TEST_GOP_COUNT,registers,VIRT_USER_END),"stack outside the user address range is rejected");
	check(
		rejected(a->mm,EFI_PROVIDER_ARGUMENTS_MAX,registers,UINTN_MAX&~(uintn_t)(EFI_PROVIDER_STACK_ALIGNMENT-1)),
		"overflowing stack footprint is rejected without wrapping into readable memory"
	);
	check(
		rejected(a->mm,0,registers,address)&&rejected(a->mm,EFI_PROVIDER_ARGUMENTS_MAX+1,registers,address),
		"invalid arity cannot copy or dispatch partial arguments"
	);
	check(
		efi_provider_capture_arguments(a->mm,1,registers,1,output)==EFI_SUCCESS&&output[0]==registers[0]&&!output[1],
		"a one-argument method does not inspect an unused invalid SP"
	);
	check(
		efi_provider_capture_arguments(a->mm,EFI_PROVIDER_REGISTER_ARGUMENTS,registers,UINTN_MAX,output)==EFI_SUCCESS&&
		!memcmp(output,registers,EFI_PROVIDER_REGISTER_ARGUMENTS*sizeof(*output))&&!output[EFI_PROVIDER_REGISTER_ARGUMENTS],
		"a register-only method does not copy the service or provider scratch register"
	);
	uintn_t readonly=0,writeonly=0;
	if(check(!efi_domain_allocate_owned(a,efi_bs_data,1,VM_READ,&readonly),"allocate read-only stack backing")){
		memcpy((void*)mm_phys_to_virt(readonly),stack,sizeof(stack));
		check(
			efi_provider_capture_arguments(a->mm,ARGUMENT_TEST_GOP_COUNT,registers,readonly,output)==EFI_SUCCESS&&
			output[EFI_PROVIDER_REGISTER_ARGUMENTS]==stack[0],
			"stack marshalling requires readable memory without inventing a write permission requirement"
		);
	}
	if(check(!efi_domain_allocate_owned(a,efi_bs_data,1,VM_WRITE,&writeonly),"allocate explicitly unreadable argument backing"))
		check(rejected(a->mm,ARGUMENT_TEST_GOP_COUNT,registers,writeonly),"unreadable guest VMA cannot supply scalar stack arguments");
}

static void invoke_test(efi_domain*domain,uintn_t memory){
	if(!check(!efi_execution_tables_create(domain),"create actual providers for guest-call lifecycle verification"))return;
	efi_console_state*console=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	if(!check(console&&console->standard_output,"find a real standard TextOut provider"))return;
	uint64_t registers[EFI_PROVIDER_REGISTER_ARGUMENTS]={console->standard_output->output_address,0,memory,memory+sizeof(uintn_t)};
	uintn_t reference[2]={0},marker[2]={UINTN_MAX,UINTN_MAX};
	if(!check(
		efi_provider_invoke(domain,EFI_PROVIDER_CONSOLE,EFI_CONSOLE_TEXT_QUERY_MODE,registers)==EFI_SUCCESS&&
		!mm_copy_from_user(domain->mm,reference,memory,sizeof(reference))&&reference[0]&&reference[1],
		"capture the actual TextOut geometry through the kernel provider interface"
	))return;
	if(!check(!mm_copy_to_user(domain->mm,memory,marker,sizeof(marker)),"seed guest-call output guards independently of the reference"))return;
	check(
		efi_provider_invoke_guest(domain,EFI_PROVIDER_CONSOLE,EFI_CONSOLE_TEXT_QUERY_MODE,registers,1)==EFI_SUCCESS,
		"a pinned provider call captures only its four declared TextOut arguments"
	);
	uintn_t dimensions[2]={0};
	check(
		!mm_copy_from_user(domain->mm,dimensions,memory,sizeof(dimensions))&&
		!memcmp(dimensions,reference,sizeof(dimensions)),
		"captured arguments reach the real method and its owned output buffers"
	);
	check(
		efi_provider_invoke_guest(domain,EFI_PROVIDER_CONSOLE,EFI_CONSOLE_METHOD_COUNT,registers,1)==EFI_UNSUPPORTED,
		"method arity metadata rejects unsupported methods before guest memory access"
	);
	check(
		efi_provider_invoke_guest(domain,EFI_PROVIDER_COUNT,EFI_CONSOLE_TEXT_QUERY_MODE,registers,1)==EFI_UNSUPPORTED,
		"unknown providers do not acquire a method or read guest memory"
	);
}

static void release_domain(efi_domain*domain){
	if(!domain)return;
	check(!efi_domain_destroy(domain),"destroy argument fixture Runtime after guest provider calls drain");
	efi_domain_info info;
	check(!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,"argument snapshots retain no guest allocation");
	efi_domain_unref(domain);
}

static int provider_abi_selftest(void){
	passed=failed=0;
	efi_domain*a=efi_domain_create(9,EFI_EXECUTION_EL0),*b=efi_domain_create(9,EFI_EXECUTION_EL0);
	uintn_t memory=0,foreign=0;
	if(check(a&&b,"create independent argument fixture address spaces")&&
		check(!efi_domain_allocate_owned(a,efi_bs_data,2,VM_READ|VM_WRITE,&memory),"allocate two real adjacent stack pages")&&
		check(!efi_domain_allocate_owned(b,efi_bs_data,1,VM_READ|VM_WRITE,&foreign),"allocate a foreign Runtime page")){
		snapshot_test(a,b,memory,foreign);
		invoke_test(a,memory);
	}
	release_domain(a);
	release_domain(b);
	log_info("EFI provider ABI self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_provider_abi,"efi-provider-abi","EFI provider register and stack scalar ABI",provider_abi_selftest,0);
