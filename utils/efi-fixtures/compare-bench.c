/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<efi/efi_spec.h>

#define COMPARE_BENCH_BYTES (3U*1024U*1024U)
#define COMPARE_BENCH_ITERATIONS 64U
#define COMPARE_TRANSITION_ITERATIONS 128U

typedef unsigned long compare_word __attribute__((__may_alias__));
typedef int(*comparison)(const void*left,const void*right,size_t size);

typedef enum cache_target{
	CACHE_TO_POU,
	CACHE_TO_POC,
}cache_target;

extern int efi_compare_block(const void*left,const void*right,size_t size);

__attribute__((target("general-regs-only")))
static int baseline_compare(const void*vl,const void*vr,size_t n){
	const unsigned char*l=vl,*r=vr;
	if(vl==vr)return 0;
	if(!vl||!vr)return 1;
	const size_t width=sizeof(compare_word),mask=width-1;
	if(!(((uintptr_t)l^(uintptr_t)r)&mask)){
		while(n&&((uintptr_t)l&mask)){
			if(*l!=*r)return *l-*r;
			n--,l++,r++;
		}
		while(n>=width){
			if(*(const compare_word*)l!=*(const compare_word*)r)break;
			l+=width,r+=width,n-=width;
		}
	}
	for(;n&&*l==*r;n--,l++,r++);
	return n?*l-*r:0;
}

#define READ_WORD(base,index) __atomic_load_n((base)+(index),__ATOMIC_RELAXED)

__attribute__((target("general-regs-only")))
static int scalar_compare(const void*vl,const void*vr,size_t n){
	const unsigned char*l=vl,*r=vr;
	if(vl==vr)return 0;
	if(!vl||!vr)return 1;
	const size_t width=sizeof(compare_word),mask=width-1;
	if(!(((uintptr_t)l^(uintptr_t)r)&mask)){
		while(n&&((uintptr_t)l&mask)){
			if(*l!=*r)return *l-*r;
			n--,l++,r++;
		}
		const size_t block=8*width;
		while(n>=block){
			const compare_word*a=(const compare_word*)l,*b=(const compare_word*)r;
			compare_word difference=(READ_WORD(a,0)^READ_WORD(b,0))|(READ_WORD(a,1)^READ_WORD(b,1));
			difference|=(READ_WORD(a,2)^READ_WORD(b,2))|(READ_WORD(a,3)^READ_WORD(b,3));
			difference|=(READ_WORD(a,4)^READ_WORD(b,4))|(READ_WORD(a,5)^READ_WORD(b,5));
			difference|=(READ_WORD(a,6)^READ_WORD(b,6))|(READ_WORD(a,7)^READ_WORD(b,7));
			if(difference)break;
			l+=block,r+=block,n-=block;
		}
		while(n>=width){
			if(*(const compare_word*)l!=*(const compare_word*)r)break;
			l+=width,r+=width,n-=width;
		}
	}
	for(;n&&*l==*r;n--,l++,r++);
	return n?*l-*r:0;
}

#undef READ_WORD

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

static efi_status print_result(efi_system_table*system,const char16*name,uint64_t ticks,unsigned iterations){
	char16 line[160],*out=line;
	const char16*text=L"EFI_COMPARE_BENCH: ";
	while(*text)*out++=*text++;
	while(*name)*out++=*name++;
	text=L" ticks=";
	while(*text)*out++=*text++;
	number(&out,ticks);
	text=L" frequency=";
	while(*text)*out++=*text++;
	uint64_t frequency;
	__asm__ volatile("mrs %0,cntfrq_el0":"=r"(frequency));
	if(!frequency)return EFI_DEVICE_ERROR;
	number(&out,frequency);
	text=L" iterations=";
	while(*text)*out++=*text++;
	number(&out,iterations);
	*out++=L'\r';
	*out++=L'\n';
	*out=0;
	return system->con_stdout->output_string(system->con_stdout,line);
}

static efi_status measure(efi_system_table*system,const char16*name,comparison compare,const uint8_t*left,uint8_t*right){
	if(compare(left,right,COMPARE_BENCH_BYTES)||compare(left,right,COMPARE_BENCH_BYTES-1))return EFI_COMPROMISED_DATA;
	right[0]=0x59;
	right[COMPARE_BENCH_BYTES-1]=0x5b;
	bool first=compare(left,right,COMPARE_BENCH_BYTES)==1&&compare(right,left,COMPARE_BENCH_BYTES)==-1;
	right[0]=0x5a;
	bool last=compare(left,right,COMPARE_BENCH_BYTES)==-1;
	right[COMPARE_BENCH_BYTES-1]=0x5a;
	if(!first||!last)return EFI_COMPROMISED_DATA;
	volatile int observed=0;
	uint64_t start=counter();
	for(unsigned iteration=0;iteration<COMPARE_BENCH_ITERATIONS;iteration++){
		/* The comparator may be inferred pure by LTO. Every iteration must
		 * still read memory, so no timed invocation can be hoisted away. */
		__asm__ volatile("":::"memory");
		observed|=compare(left,right,COMPARE_BENCH_BYTES);
	}
	uint64_t ticks=counter()-start;
	if(observed)return EFI_COMPROMISED_DATA;
	return print_result(system,name,ticks,COMPARE_BENCH_ITERATIONS);
}

static efi_status measure_register(efi_system_table*system){
	uint64_t original,after;
	__asm__ volatile("mrs %0,sctlr_el1":"=r"(original));
	/* Warm the mandatory once-only warning and write back exactly the
	 * captured control value. No new memory or cache regime is requested. */
	__asm__ volatile("msr sctlr_el1,%0; isb"::"r"(original):"memory");
	uint64_t start=counter();
	for(unsigned iteration=0;iteration<COMPARE_TRANSITION_ITERATIONS;iteration++)
		__asm__ volatile("msr sctlr_el1,%0; isb"::"r"(original):"memory");
	uint64_t ticks=counter()-start;
	__asm__ volatile("mrs %0,sctlr_el1":"=r"(after));
	if(after!=original)return EFI_COMPROMISED_DATA;
	/* The fresh firmware regime has no upper root. Exercise an actual XZR
	 * source without changing any active translation or requesting memory. */
	__asm__ volatile("mrs %0,ttbr1_el1":"=r"(after));
	if(after)return EFI_COMPROMISED_DATA;
	__asm__ volatile("msr ttbr1_el1,xzr; isb; mrs %0,ttbr1_el1":"=r"(after)::"memory");
	if(after)return EFI_COMPROMISED_DATA;
	return print_result(system,L"sctlr-write",ticks,COMPARE_TRANSITION_ITERATIONS);
}

static efi_status measure_service(efi_system_table*system){
	char data[]="123456789";
	uint32_t crc=0;
	efi_boot_services*boot=system->boot_services;
	uint64_t start=counter();
	for(unsigned iteration=0;iteration<COMPARE_TRANSITION_ITERATIONS;iteration++){
		efi_status status=boot->calculate_crc32(data,sizeof(data)-1,&crc);
		if(status!=EFI_SUCCESS)return status;
		if(crc!=UINT32_C(0xcbf43926))return EFI_COMPROMISED_DATA;
	}
	uint64_t ticks=counter()-start;
	return print_result(system,L"crc-service",ticks,COMPARE_TRANSITION_ITERATIONS);
}

static void clean_line(const uint8_t*data,cache_target target){
	if(target==CACHE_TO_POC)__asm__ volatile("dc cvac,%0"::"r"(data):"memory");
	else __asm__ volatile("dc cvau,%0"::"r"(data):"memory");
}

static efi_status measure_cache(efi_system_table*system,const uint8_t*data,cache_target target){
	clean_line(data,target);
	__asm__ volatile("dsb ish":::"memory");
	uint64_t start=counter();
	for(unsigned iteration=0;iteration<COMPARE_TRANSITION_ITERATIONS;iteration++)
		clean_line(data,target);
	__asm__ volatile("dsb ish":::"memory");
	uint64_t ticks=counter()-start;
	if(data[0]!=0x5a||data[COMPARE_BENCH_BYTES-1]!=0x5a)return EFI_COMPROMISED_DATA;
	return print_result(system,target==CACHE_TO_POC?L"dc-cvac":L"dc-cvau",ticks,COMPARE_TRANSITION_ITERATIONS);
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	efi_boot_services*boot=system->boot_services;
	void*raw_left=NULL,*raw_right=NULL;
	efi_status status=boot->alloc_pool(efi_loader_data,COMPARE_BENCH_BYTES+16,&raw_left);
	if(status!=EFI_SUCCESS)return status;
	status=boot->alloc_pool(efi_loader_data,COMPARE_BENCH_BYTES+16,&raw_right);
	if(status!=EFI_SUCCESS)goto done;
	if(!raw_left||!raw_right||(uintn_t)raw_left>((uintn_t)-1)-15||(uintn_t)raw_right>((uintn_t)-1)-15){
		status=EFI_DEVICE_ERROR;
		goto done;
	}
	uint8_t*left=(void*)(((uintn_t)raw_left+15)&~(uintn_t)15);
	uint8_t*right=(void*)(((uintn_t)raw_right+15)&~(uintn_t)15);
	memset(left,0x5a,COMPARE_BENCH_BYTES);
	memset(right,0x5a,COMPARE_BENCH_BYTES);
	status=measure(system,L"word",baseline_compare,left,right);
	if(status==EFI_SUCCESS)status=measure(system,L"block",efi_compare_block,left,right);
	if(status==EFI_SUCCESS)status=measure(system,L"scalar",scalar_compare,left,right);
	if(status==EFI_SUCCESS)status=measure_register(system);
	if(status==EFI_SUCCESS)status=measure_cache(system,left,CACHE_TO_POU);
	if(status==EFI_SUCCESS)status=measure_cache(system,left,CACHE_TO_POC);
	if(status==EFI_SUCCESS)status=measure_service(system);
done:
	if(raw_right){
		efi_status freed=boot->free_pool(raw_right);
		if(status==EFI_SUCCESS)status=freed;
	}
	if(raw_left){
		efi_status freed=boot->free_pool(raw_left);
		if(status==EFI_SUCCESS)status=freed;
	}
	if(status!=EFI_SUCCESS)return status;
	return system->con_stdout->output_string(system->con_stdout,L"EFI_COMPARE_BENCH_PASS\r\n");
}
