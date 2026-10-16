/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<efi/efi_spec.h>

#define MAP_BENCH_ITERATIONS 8U

static uint64_t counter(void){
	uint64_t value;
	__asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(value)::"memory");
	return value;
}

static void number(char16**output,uint64_t value){
	char16 digits[24];
	unsigned count=0;
	do{
		digits[count++]=L'0'+value%10;
		value/=10;
	}while(value);
	while(count)*(*output)++=digits[--count];
}

static efi_status result(efi_system_table*system,uint64_t ticks){
	char16 line[128],*out=line;
	const char16*text=L"EFI_MAP_BENCH_TIME: ticks=";
	while(*text)*out++=*text++;
	number(&out,ticks);
	text=L" frequency=";
	while(*text)*out++=*text++;
	uint64_t frequency;
	__asm__ volatile("mrs %0,cntfrq_el0":"=r"(frequency));
	number(&out,frequency);
	text=L" iterations=";
	while(*text)*out++=*text++;
	number(&out,MAP_BENCH_ITERATIONS);
	*out++=L'\r';
	*out++=L'\n';
	*out=0;
	return system->con_stdout->output_string(system->con_stdout,line);
}

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t index=0;index<size;index++)out[index]=in[index];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t index=0;index<size;index++)out[index]=value;
	return destination;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	efi_boot_services*boot=system->boot_services;
	uintn_t size=0,key=0,stride=0;
	uint32_t version=0;
	efi_status status=boot->get_mem_map(&size,NULL,&key,&stride,&version);
	if(status!=EFI_BUFFER_TOO_SMALL||stride<sizeof(efi_memory_descriptor)||stride>((uintn_t)-1)/32)return EFI_DEVICE_ERROR;
	if(size>((uintn_t)-1)-32*stride)return EFI_OUT_OF_RESOURCES;
	uintn_t capacity=size+32*stride;
	efi_memory_descriptor*map=NULL;
	status=boot->alloc_pool(efi_loader_data,capacity,(void**)&map);
	if(status!=EFI_SUCCESS)return status;
	uint64_t start=counter();
	for(unsigned iteration=0;iteration<MAP_BENCH_ITERATIONS;iteration++){
		size=capacity;
		status=boot->get_mem_map(&size,map,&key,&stride,&version);
		if(status!=EFI_SUCCESS)break;
		if(!size||size>capacity||stride<sizeof(*map)||size%stride||version!=1||!key){
			status=EFI_COMPROMISED_DATA;
			break;
		}
		uint64_t end=0;
		for(size_t offset=0;offset<size;offset+=stride){
			const efi_memory_descriptor*entry=(const void*)((const uint8_t*)map+offset);
			uint64_t start=entry->physical_start.uintn;
			if(!entry->pages||entry->pages>UINT64_MAX/4096||start%4096||start<end||entry->virtual_start.uintn){
				status=EFI_COMPROMISED_DATA;
				break;
			}
			uint64_t bytes=entry->pages*4096;
			if(bytes>UINT64_MAX-start){
				status=EFI_COMPROMISED_DATA;
				break;
			}
			end=start+bytes;
		}
		if(status!=EFI_SUCCESS)break;
	}
	uint64_t ticks=counter()-start;
	efi_status released=boot->free_pool(map);
	if(status!=EFI_SUCCESS)return status;
	if(released!=EFI_SUCCESS)return released;
	status=result(system,ticks);
	if(status!=EFI_SUCCESS)return status;
	return system->con_stdout->output_string(system->con_stdout,L"EFI_MAP_BENCH_PASS\r\n");
}
