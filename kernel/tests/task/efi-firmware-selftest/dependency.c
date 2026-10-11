/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"firmware-test-private.h"

typedef struct dependency_context{
	bool present;
	unsigned calls;
	efi_status status;
}dependency_context;

static efi_status lookup(void*data,const efi_guid*guid,bool*present){
	dependency_context*context=data;
	context->calls++;
	if(memcmp(guid,&efi_firmware_fixture_guid,sizeof(*guid)))return EFI_NOT_FOUND;
	if(context->status!=EFI_SUCCESS)return context->status;
	*present=context->present;
	return EFI_SUCCESS;
}

static void boolean_test(void){
	uint8_t bytes[24]={EFI_DEP_PUSH};
	memcpy(bytes+1,&efi_firmware_fixture_guid,sizeof(efi_guid));
	const uint8_t tail[]={EFI_DEP_FALSE,EFI_DEP_NOT,EFI_DEP_AND,EFI_DEP_END};
	memcpy(bytes+1+sizeof(efi_guid),tail,sizeof(tail));
	efi_dxe_dependency dependency={0};
	if(!efi_firmware_check(
		efi_dxe_dependency_create(bytes,1+sizeof(efi_guid)+sizeof(tail),&dependency)==EFI_SUCCESS,
		"validate actual postfix protocol dependency, NOT, AND and END"
	))return;
	memset(bytes,0xff,sizeof(bytes));
	dependency_context context={0};
	bool ready=true;
	efi_firmware_check(
		efi_dxe_dependency_evaluate(&dependency,lookup,&context,false,&ready)==EFI_SUCCESS&&!ready&&context.calls==1,
		"absent protocol makes a valid dependency false without changing its immutable program"
	);
	context.present=true;
	efi_firmware_check(
		efi_dxe_dependency_evaluate(&dependency,lookup,&context,false,&ready)==EFI_SUCCESS&&ready&&context.calls==2,
		"new protocol publication changes readiness on the next evaluation"
	);
	context.status=EFI_DEVICE_ERROR;
	ready=false;
	efi_firmware_check(
		efi_dxe_dependency_evaluate(&dependency,lookup,&context,false,&ready)==EFI_DEVICE_ERROR&&!ready,
		"lookup failure propagates without a fake true result"
	);
	efi_firmware_check(
		efi_dxe_dependency_evaluate(&dependency,NULL,NULL,false,&ready)==EFI_UNSUPPORTED,
		"protocol expressions require an actual registry lookup adapter"
	);
	efi_dxe_dependency_free(&dependency);
	efi_firmware_check(!dependency.bytes&&!dependency.size&&!dependency.stack,"dependency teardown clears owned program and stack metadata");
	const uint8_t disjunction[]={EFI_DEP_FALSE,EFI_DEP_TRUE,EFI_DEP_OR,EFI_DEP_END};
	efi_firmware_check(
		efi_dxe_dependency_create(disjunction,sizeof(disjunction),&dependency)==EFI_SUCCESS&&
		efi_dxe_dependency_evaluate(&dependency,NULL,NULL,false,&ready)==EFI_SUCCESS&&ready,
		"constant OR expression needs no protocol registry"
	);
	efi_dxe_dependency_free(&dependency);
}

static void special_test(void){
	uint8_t requested[19]={EFI_DEP_SOR,EFI_DEP_PUSH};
	memcpy(requested+2,&efi_firmware_fixture_guid,sizeof(efi_guid));
	requested[18]=EFI_DEP_END;
	efi_dxe_dependency dependency={0};
	dependency_context context={.present=true};
	bool ready=true;
	efi_firmware_check(
		efi_dxe_dependency_create(requested,sizeof(requested),&dependency)==EFI_SUCCESS&&dependency.requested,
		"SOR retains an explicit scheduling requirement"
	);
	efi_firmware_check(
		efi_dxe_dependency_evaluate(&dependency,lookup,&context,false,&ready)==EFI_SUCCESS&&!ready&&!context.calls,
		"SOR cannot become runnable through protocol readiness alone"
	);
	efi_firmware_check(
		efi_dxe_dependency_evaluate(&dependency,lookup,&context,true,&ready)==EFI_SUCCESS&&ready&&context.calls==1,
		"scheduled SOR driver still evaluates its protocol dependency"
	);
	efi_dxe_dependency_free(&dependency);
	uint8_t ordering[18]={EFI_DEP_BEFORE};
	memcpy(ordering+1,&efi_firmware_fixture_guid,sizeof(efi_guid));
	ordering[17]=EFI_DEP_END;
	for(unsigned after=0;after<2;after++){
		ordering[0]=after?EFI_DEP_AFTER:EFI_DEP_BEFORE;
		efi_firmware_check(
			efi_dxe_dependency_create(ordering,sizeof(ordering),&dependency)==EFI_SUCCESS&&
			dependency.kind==(after?EFI_DEPENDENCY_AFTER:EFI_DEPENDENCY_BEFORE)&&
			!memcmp(&dependency.target,&efi_firmware_fixture_guid,sizeof(efi_guid)),
			"BEFORE/AFTER preserve target identity as ordering constraints"
		);
		efi_firmware_check(
			efi_dxe_dependency_evaluate(&dependency,lookup,&context,true,&ready)==EFI_UNSUPPORTED,
			"ordering constraints never turn into Boolean true without a dispatch queue"
		);
		efi_dxe_dependency_free(&dependency);
	}
}

static bool rejected(const void*bytes,size_t size,efi_status expected){
	efi_dxe_dependency dependency={0};
	efi_status status=efi_dxe_dependency_create(bytes,size,&dependency);
	bool clean=!dependency.bytes&&!dependency.size;
	efi_dxe_dependency_free(&dependency);
	return status==expected&&clean;
}

static void invalid_test(void){
	static const uint8_t invalid[][5]={
		{EFI_DEP_END},
		{EFI_DEP_AND,EFI_DEP_END},
		{EFI_DEP_NOT,EFI_DEP_END},
		{EFI_DEP_TRUE,EFI_DEP_TRUE,EFI_DEP_END},
		{EFI_DEP_TRUE,EFI_DEP_END,EFI_DEP_FALSE},
		{EFI_DEP_TRUE,EFI_DEP_SOR,EFI_DEP_END},
		{EFI_DEP_TRUE,EFI_DEP_BEFORE,EFI_DEP_END},
		{EFI_DEP_TRUE,EFI_DEP_AFTER,EFI_DEP_END},
		{EFI_DEP_PUSH,EFI_DEP_END},
		{EFI_DEP_SOR,EFI_DEP_END},
		{0xff,EFI_DEP_END},
		{EFI_DEP_TRUE},
	};
	static const uint8_t lengths[]={1,2,2,3,3,3,3,3,2,2,2,1};
	for(size_t i=0;i<ARRAY_SIZE(invalid);i++)efi_firmware_check(
		rejected(invalid[i],lengths[i],EFI_INVALID_PARAMETER),
		"malformed dependency opcodes, arity, END and scope are rejected before lookup"
	);
	efi_firmware_check(rejected(NULL,0,EFI_INVALID_PARAMETER),"missing DEPEX remains an architectural-services prerequisite rather than unconditional TRUE");
	uint8_t value=EFI_DEP_TRUE;
	efi_firmware_check(rejected(&value,EFI_DEP_BYTES_LIMIT+1,EFI_OUT_OF_RESOURCES),"dependency byte quota precedes input reads");
	uint8_t*amplification=malloc(EFI_DEP_STACK_LIMIT+2);
	if(!efi_firmware_check(amplification!=NULL,"allocate stack amplification regression outside the kernel stack"))return;
	memset(amplification,EFI_DEP_TRUE,EFI_DEP_STACK_LIMIT+1);
	amplification[EFI_DEP_STACK_LIMIT+1]=EFI_DEP_END;
	efi_firmware_check(rejected(amplification,EFI_DEP_STACK_LIMIT+2,EFI_OUT_OF_RESOURCES),"dependency stack quota bounds heap growth");
	free(amplification);
}

void efi_firmware_dependency_tests(void){
	boolean_test();
	special_test();
	invalid_test();
}
