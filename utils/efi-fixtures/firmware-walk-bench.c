/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

#define FIRMWARE_BENCHMARK_PAGES 512U
#define FIRMWARE_BENCHMARK_QUERIES 8192U
#define FIRMWARE_PHYSICAL_PAGE_MASK UINT64_C(0x0000fffffffff000)

static efi_address pages[FIRMWARE_BENCHMARK_PAGES];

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

static char16*append_text(char16*out,const char16*text){
	while(*text)*out++=*text++;
	return out;
}

static char16*append_hex(char16*out,uint64_t value){
	static const char16 digits[]=L"0123456789abcdef";
	for(unsigned i=0;i<16;i++)*out++=digits[(value>>((15-i)*4))&15U];
	return out;
}

static uint64_t translate(uintn_t address,bool write){
	if(write)__asm__ volatile("at s1e1w, %0; isb"::"r"(address):"memory");
	else __asm__ volatile("at s1e1r, %0; isb"::"r"(address):"memory");
	uint64_t par;
	__asm__ volatile("mrs %0, par_el1":"=r"(par));
	return par;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	efi_boot_services*boot=system->boot_services;
	for(unsigned i=0;i<FIRMWARE_BENCHMARK_PAGES;i++){
		efi_status status=boot->alloc_pages(allocate_any_pages,efi_loader_data,1,pages+i);
		if(status!=EFI_SUCCESS)return status;
	}
	/* Complete lazy firmware-table refresh before timing just the AT/MRS workload. */
	if(translate(pages[0].uintn,false)&1)return EFI_DEVICE_ERROR;
	uint64_t begin,end,frequency;
	__asm__ volatile("isb; mrs %0, cntvct_el0":"=r"(begin)::"memory");
	for(unsigned i=0;i<FIRMWARE_BENCHMARK_QUERIES;i++){
		uintn_t address=pages[(i/2)%FIRMWARE_BENCHMARK_PAGES].uintn;
		uint64_t par=translate(address+(i%4096),!!(i&1));
		if((par&1)||(par&FIRMWARE_PHYSICAL_PAGE_MASK)!=address||(par>>56)!=UINT8_MAX)return EFI_DEVICE_ERROR;
	}
	__asm__ volatile("isb; mrs %0, cntvct_el0":"=r"(end)::"memory");
	__asm__ volatile("mrs %0, cntfrq_el0":"=r"(frequency));
	uint64_t cache_begin,cache_end;
	/* Exercise the firmware descriptor reader through the actual cache
	 * trap path, including the final authorization and physical page pin. */
	__asm__ volatile("dc cvau, %0; ic ivau, %0; dsb ish; isb"::"r"(pages[0].uintn):"memory");
	__asm__ volatile("mrs %0, cntvct_el0":"=r"(cache_begin)::"memory");
	for(unsigned i=0;i<FIRMWARE_BENCHMARK_QUERIES;i++){
		uintn_t address=pages[(i/2)%FIRMWARE_BENCHMARK_PAGES].uintn+(i%4096);
		__asm__ volatile("dc cvau, %0; ic ivau, %0"::"r"(address):"memory");
	}
	__asm__ volatile("dsb ish; isb; mrs %0, cntvct_el0":"=r"(cache_end)::"memory");
	for(unsigned i=0;i<FIRMWARE_BENCHMARK_PAGES;i++){
		efi_status status=boot->free_pages(pages[i],1);
		if(status!=EFI_SUCCESS)return status;
	}
	char16 text[144],*out=text;
	out=append_text(out,L"EFI_FIRMWARE_WALK_BENCH ticks=0x");
	out=append_hex(out,end-begin);
	out=append_text(out,L" frequency=0x");
	out=append_hex(out,frequency);
	out=append_text(out,L"\r\nEFI_FIRMWARE_WALK_BENCH queries=8192 pages=512\r\n");
	*out=0;
	efi_status status=system->con_stdout->output_string(system->con_stdout,text);
	if(status!=EFI_SUCCESS)return status;
	out=append_text(text,L"EFI_FIRMWARE_CACHE_BENCH ticks=0x");
	out=append_hex(out,cache_end-cache_begin);
	out=append_text(out,L" frequency=0x");
	out=append_hex(out,frequency);
	out=append_text(out,L"\r\nEFI_FIRMWARE_CACHE_BENCH pairs=8192 pages=512\r\n");
	*out=0;
	return system->con_stdout->output_string(system->con_stdout,text);
}
