/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

#define LOWER_ALIAS_BASE UINT64_C(0x100000000)
#define LOWER_PAGE_SIZE 4096U
#define LOWER_PAGES 8192U
#define LOWER_TABLE_PAGES (3U+LOWER_PAGES/512U)
#define LOWER_PHYSICAL_MASK UINT64_C(0x0000fffffffff000)

typedef enum lower_round{
	LOWER_FORWARD,
	LOWER_REVERSE,
	LOWER_PERMUTED,
	LOWER_ROUNDS,
}lower_round;

typedef enum lower_descriptor_bits{
	LOWER_TABLE=3,
	LOWER_READ_ONLY=1U<<7,
	LOWER_SHAREABLE=3U<<8,
	LOWER_ACCESS=1U<<10,
	LOWER_PXN=UINT64_C(1)<<53,
	LOWER_UXN=UINT64_C(1)<<54,
	LOWER_MRS_SCTLR=0xd5381000,
	LOWER_RET=0xd65f03c0,
}lower_descriptor_bits;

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

static uint64_t counter(void){
	uint64_t value;
	__asm__ volatile("isb; mrs %0,cntvct_el0":"=r"(value)::"memory");
	return value;
}

static char16*text(char16*out,const char16*value){
	while(*value)*out++=*value++;
	return out;
}

static char16*hexadecimal(char16*out,uint64_t value){
	static const char16 digits[]=L"0123456789abcdef";
	for(unsigned i=0;i<16;i++)*out++=digits[(value>>((15-i)*4))&15U];
	return out;
}

static efi_status output(efi_system_table*system,const char16*prefix,uint64_t ticks,uint64_t frequency,const char16*suffix){
	char16 message[160],*out=message;
	out=text(out,prefix);
	out=text(out,L" ticks=0x");
	out=hexadecimal(out,ticks);
	out=text(out,L" frequency=0x");
	out=hexadecimal(out,frequency);
	out=text(out,L"\r\n");
	out=text(out,suffix);
	*out=0;
	return system->con_stdout->output_string(system->con_stdout,message);
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	efi_boot_services*boot=system->boot_services;
	efi_address tables={0},data={0},code={0};
	efi_status status=boot->alloc_pages(allocate_any_pages,efi_loader_data,LOWER_TABLE_PAGES,&tables);
	if(status!=EFI_SUCCESS)return status;
	if((status=boot->alloc_pages(allocate_any_pages,efi_loader_data,2,&data))!=EFI_SUCCESS)return status;
	if((status=boot->alloc_pages(allocate_any_pages,efi_loader_code,1,&code))!=EFI_SUCCESS)return status;
	uint64_t original,control,frequency;
	__asm__ volatile("mrs %0,ttbr0_el1; mrs %1,sctlr_el1; mrs %2,cntfrq_el0":"=r"(original),"=r"(control),"=r"(frequency));
	volatile uint64_t*root=(void*)tables.uintn;
	volatile uint64_t*level1=(void*)(tables.uintn+LOWER_PAGE_SIZE);
	volatile uint64_t*level2=(void*)(tables.uintn+2*LOWER_PAGE_SIZE);
	volatile uint64_t*leaves=(void*)(tables.uintn+3*LOWER_PAGE_SIZE);
	const uint64_t*firmware=(void*)(uintn_t)(original&LOWER_PHYSICAL_MASK);
	memcpy((void*)root,firmware,LOWER_PAGE_SIZE);
	memcpy((void*)level1,(void*)(uintn_t)(root[0]&LOWER_PHYSICAL_MASK),LOWER_PAGE_SIZE);
	root[0]=(tables.uintn+LOWER_PAGE_SIZE)|LOWER_TABLE;
	level1[LOWER_ALIAS_BASE>>30]=(tables.uintn+2*LOWER_PAGE_SIZE)|LOWER_TABLE;
	for(unsigned table=0;table<LOWER_PAGES/512U;table++)
		level2[table]=(tables.uintn+(3U+table)*LOWER_PAGE_SIZE)|LOWER_TABLE;
	volatile uint32_t*instructions=(void*)code.uintn;
	instructions[0]=LOWER_MRS_SCTLR;
	instructions[1]=LOWER_RET;
	__asm__ volatile("dc cvau,%0; dsb ish; ic ivau,%0; dsb ish; isb"::"r"(code.uintn):"memory");
	volatile uint64_t*physical=(void*)data.uintn;
	uint64_t measured[LOWER_ROUNDS]={0};
	__asm__ volatile("msr ttbr0_el1,%0; isb"::"r"(tables.uintn):"memory");
	uint64_t begin=counter();
	for(lower_round round=LOWER_FORWARD;round<LOWER_ROUNDS;round++){
		for(unsigned page=0;page<LOWER_PAGES;page++){
			uint64_t descriptor=LOWER_TABLE|LOWER_SHAREABLE|LOWER_ACCESS;
			if(!(page%17U))descriptor|=code.uintn|LOWER_READ_ONLY;
			else descriptor|=(data.uintn+((page^round)&1U)*LOWER_PAGE_SIZE)|LOWER_PXN|LOWER_UXN;
			leaves[page]=descriptor;
		}
		invalidate();
		uint64_t start=counter();
		for(unsigned iteration=0;iteration<LOWER_PAGES;iteration++){
			unsigned page=iteration;
			if(round==LOWER_REVERSE)page=LOWER_PAGES-iteration-1;
			else if(round==LOWER_PERMUTED)page=(iteration*4051U)&(LOWER_PAGES-1U);
			uintn_t address=LOWER_ALIAS_BASE+(uint64_t)page*LOWER_PAGE_SIZE;
			if(!(page%17U)){
				uintn_t(*function)(void)=(void*)address;
				if(function()!=control)return EFI_DEVICE_ERROR;
			}else{
				volatile uint64_t*alias=(void*)address;
				uint64_t wanted=UINT64_C(0x1234567800000000)|((uint64_t)round<<16)|page;
				*alias=wanted;
				if(*alias!=wanted||physical[((page^round)&1U)*LOWER_PAGE_SIZE/sizeof(*physical)]!=wanted)return EFI_DEVICE_ERROR;
			}
		}
		measured[round]=counter()-start;
	}
	uint64_t elapsed=counter()-begin;
	__asm__ volatile("msr ttbr0_el1,%0; isb"::"r"(original):"memory");
	invalidate();
	if((status=boot->free_pages(code,1))!=EFI_SUCCESS)return status;
	if((status=boot->free_pages(data,2))!=EFI_SUCCESS)return status;
	if((status=boot->free_pages(tables,LOWER_TABLE_PAGES))!=EFI_SUCCESS)return status;
	static const char16*const names[]={L"EFI_LOWER_FORWARD",L"EFI_LOWER_REVERSE",L"EFI_LOWER_PERMUTED"};
	for(lower_round round=LOWER_FORWARD;round<LOWER_ROUNDS;round++){
		status=output(system,names[round],measured[round],frequency,L"");
		if(status!=EFI_SUCCESS)return status;
	}
	return output(system,L"EFI_LOWER_INDEX_BENCH",elapsed,frequency,L"EFI_LOWER_INDEX_BENCH pages=8192 rounds=3\r\n");
}
