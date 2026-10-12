/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

extern const uint8_t cached_register_current_el[],cached_register_current_el_end[];
extern const uint8_t cached_register_control[],cached_register_control_end[];

#define CACHED_REGISTER_PAGE 4096U
#define CACHED_REGISTER_PHYSICAL_MASK UINT64_C(0x0000fffffffff000)
#define CACHED_REGISTER_INDEX_MASK 511U
enum{CACHED_REGISTER_LOGICAL_EL1=4};

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<size;i++)out[i]=in[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t i=0;i<size;i++)out[i]=(uint8_t)value;
	return destination;
}

static void invalidate(void){
	__asm__ volatile("dsb ishst; tlbi vmalle1is; dsb ish; isb":::"memory");
}

static void code_publish(uintn_t address){
	__asm__ volatile("dc cvau, %0; dsb ish; ic ivau, %0; dsb ish; isb"::"r"(address):"memory");
}

static bool clone_path(uintn_t root,uintn_t tables,uintn_t code){
	uint64_t source=root&CACHED_REGISTER_PHYSICAL_MASK;
	for(unsigned level=0;level<4;level++){
		uint64_t*copy=(void*)(tables+level*CACHED_REGISTER_PAGE);
		memcpy(copy,(const void*)(uintn_t)source,CACHED_REGISTER_PAGE);
		unsigned index=(unsigned)((code>>(39U-9U*level))&CACHED_REGISTER_INDEX_MASK);
		uint64_t descriptor=copy[index];
		if((descriptor&3U)!=3U)return false;
		if(level<3){
			source=descriptor&CACHED_REGISTER_PHYSICAL_MASK;
			copy[index]=(descriptor&~CACHED_REGISTER_PHYSICAL_MASK)|(tables+(level+1)*CACHED_REGISTER_PAGE);
		}else copy[index]=(descriptor&~CACHED_REGISTER_PHYSICAL_MASK)|(code+CACHED_REGISTER_PAGE);
	}
	return true;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	efi_boot_services*boot=system->boot_services;
	efi_address tables={0},code={0};
	efi_status status=boot->alloc_pages(allocate_any_pages,efi_loader_data,4,&tables);
	if(status!=EFI_SUCCESS)return status;
	status=boot->alloc_pages(allocate_any_pages,efi_loader_code,2,&code);
	if(status!=EFI_SUCCESS)goto release_tables;
	memcpy(code.ptr,cached_register_current_el,(size_t)((uintn_t)cached_register_current_el_end-(uintn_t)cached_register_current_el));
	memcpy(
		(uint8_t*)code.ptr+CACHED_REGISTER_PAGE,cached_register_control,
		(size_t)((uintn_t)cached_register_control_end-(uintn_t)cached_register_control)
	);
	code_publish(code.uintn);
	code_publish(code.uintn+CACHED_REGISTER_PAGE);
	uint64_t root,control,par;
	__asm__ volatile("mrs %0,ttbr0_el1; mrs %1,sctlr_el1":"=r"(root),"=r"(control));
	/* Refresh the immutable firmware tree after every fixture allocation. */
	__asm__ volatile("at s1e1r,%1; isb; mrs %0,par_el1":"=r"(par):"r"(code.uintn):"memory");
	if((par&1)||!clone_path(root,tables.uintn,code.uintn)){
		status=EFI_DEVICE_ERROR;
		goto release_code;
	}
	typedef uint64_t(*register_call)(uint64_t root,uint64_t previous,uint64_t invalidate);
	register_call call=(register_call)code.ptr;
	uint64_t before=call(tables.uintn,root,0);
	invalidate();
	uint64_t after=call(tables.uintn,root,1);
	invalidate();
	status=EFI_DEVICE_ERROR;
	if(before==CACHED_REGISTER_LOGICAL_EL1&&after==control){
		status=system->con_stdout->output_string(
			system->con_stdout,L"EFI cached privilege instructions retained before TLBI and replaced after TLBI\r\n"
		);
	}else (void)system->con_stdout->output_string(system->con_stdout,L"EFI cached privilege instruction view differed\r\n");
release_code:
	{
		efi_status released=boot->free_pages(code,2);
		if(status==EFI_SUCCESS)status=released;
	}
release_tables:
	{
		efi_status released=boot->free_pages(tables,4);
		if(status==EFI_SUCCESS)status=released;
	}
	return status;
}
