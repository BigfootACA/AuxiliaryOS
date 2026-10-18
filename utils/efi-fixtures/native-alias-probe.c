/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

typedef enum alias_probe_kind{
	ALIAS_PROBE_SUCCESS,
	ALIAS_PROBE_WRITE_DENIED,
	ALIAS_PROBE_FOREIGN_BACKING,
	ALIAS_PROBE_RELEASED_BACKING,
	ALIAS_PROBE_UPPER_WRITE_DENIED,
	ALIAS_PROBE_UPPER_FOREIGN_BACKING,
	ALIAS_PROBE_UPPER_RELEASED_BACKING,
	ALIAS_PROBE_BENCHMARK,
	ALIAS_PROBE_TLBI_BENCHMARK,
	ALIAS_PROBE_INDEX_STRESS,
	ALIAS_PROBE_SPARSE_INVALIDATION_BENCHMARK,
}alias_probe_kind;

typedef enum alias_descriptor_bits{
	ALIAS_DESCRIPTOR_VALID=1,
	ALIAS_DESCRIPTOR_TABLE=2,
	ALIAS_DESCRIPTOR_READ_ONLY=1U<<7,
	ALIAS_DESCRIPTOR_SHAREABLE=3U<<8,
	ALIAS_DESCRIPTOR_ACCESS=1U<<10,
	ALIAS_DESCRIPTOR_PXN=UINT64_C(1)<<53,
	ALIAS_DESCRIPTOR_UXN=UINT64_C(1)<<54,
	ALIAS_INSTRUCTION_RETURN_37=0xD28004A0,
	ALIAS_INSTRUCTION_MRS_SCTLR_X0=0xD5381000,
	ALIAS_INSTRUCTION_RET=0xD65F03C0,
}alias_descriptor_bits;

typedef enum alias_leaf_slot{
	ALIAS_LEAF_FIRST_DATA,
	ALIAS_LEAF_SECOND_DATA,
	ALIAS_LEAF_CODE,
	ALIAS_LEAF_SPARSE,
}alias_leaf_slot;

#define ALIAS_VIRTUAL_BASE UINT64_C(0x100000000)
#define ALIAS_UPPER_BASE UINT64_C(0xfffff00000000000)
#define ALIAS_TCR_EPD1 (UINT64_C(1)<<23)
#define ALIAS_PAGE_SIZE 4096U
#define ALIAS_TABLE_BASE_PAGES 8U
#define ALIAS_PHYSICAL_MASK UINT64_C(0x0000fffffffff000)
#define ALIAS_BENCHMARK_VMAS 512U
#define ALIAS_BENCHMARK_STORES 4096U
#define ALIAS_TLBI_PAGES 128U
#define ALIAS_TLBI_ROUNDS 16U
#define ALIAS_INDEX_PAGES 4096U
#define ALIAS_SPARSE_BRANCHES 512U
#define ALIAS_SPARSE_ROUNDS 256U
#define ALIAS_SPARSE_STRIDE (UINT64_C(512)*ALIAS_PAGE_SIZE)
#ifndef EFI_ALIAS_PROBE_KIND
#define EFI_ALIAS_PROBE_KIND ALIAS_PROBE_SUCCESS
#endif
#define ALIAS_INDEX_TABLE_PAGES (EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_INDEX_STRESS?ALIAS_INDEX_PAGES/512U:0U)
#define ALIAS_SPARSE_TABLE_PAGES (EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_SPARSE_INVALIDATION_BENCHMARK?ALIAS_SPARSE_BRANCHES-1U:0U)
#define ALIAS_TABLE_PAGES (ALIAS_TABLE_BASE_PAGES+ALIAS_INDEX_TABLE_PAGES+ALIAS_SPARSE_TABLE_PAGES)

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

static uint32_t checksum(const uint8_t*data,size_t size){
	uint32_t crc=UINT32_MAX;
	for(size_t i=0;i<size;i++){
		crc^=data[i];
		for(unsigned bit=0;bit<8;bit++)crc=(crc>>1)^((crc&1)?UINT32_C(0xedb88320):0);
	}
	return ~crc;
}

static void invalidate(void){
	__asm__ volatile("dsb ishst; tlbi vmalle1is; dsb ish; isb":::"memory");
}

static efi_address benchmark_pages[ALIAS_BENCHMARK_VMAS];

static char16*append_text(char16*out,const char16*text){
	while(*text)*out++=*text++;
	return out;
}

static char16*append_hex(char16*out,uint64_t value){
	static const char16 digits[]=L"0123456789abcdef";
	for(unsigned i=0;i<16;i++)*out++=digits[(value>>((15-i)*4))&15U];
	return out;
}

static efi_status benchmark(efi_system_table*system,volatile uint64_t*upper,uint64_t*physical){
	uint64_t begin,end,frequency;
	__asm__ volatile("isb; mrs %0, cntvct_el0":"=r"(begin)::"memory");
	__asm__ volatile("movi v0.16b, #0x5a; movi v1.16b, #0xa5":::"v0","v1");
	for(unsigned i=0;i<ALIAS_BENCHMARK_STORES;i++){
		__asm__ volatile("st1 {v0.16b-v1.16b}, [%0]"::"r"((uint8_t*)upper+256):"memory");
	}
	__asm__ volatile("isb; mrs %0, cntvct_el0":"=r"(end)::"memory");
	__asm__ volatile("mrs %0, cntfrq_el0":"=r"(frequency));
	if(physical[32]!=UINT64_C(0x5a5a5a5a5a5a5a5a)||physical[34]!=UINT64_C(0xa5a5a5a5a5a5a5a5))return EFI_DEVICE_ERROR;
	char16 text[128],*out=text;
	out=append_text(out,L"EFI_UPPER_BENCH ticks=0x");
	out=append_hex(out,end-begin);
	out=append_text(out,L" frequency=0x");
	out=append_hex(out,frequency);
	out=append_text(out,L"\r\nEFI_UPPER_BENCH stores=4096 vmas=512\r\n");
	*out=0;
	return system->con_stdout->output_string(system->con_stdout,text);
}

static bool atomic_tests(volatile uint64_t*upper,uint64_t*physical){
	uint64_t first=0,second=0,increment=1;
	uint32_t retry=0;
	*upper=0;
	for(unsigned i=0;i<128;i++){
		__asm__ volatile(
			"1: ldxr %0, [%3]\n"
			"add %1, %0, %4\n"
			"stxr %w2, %1, [%3]\n"
			"cbnz %w2, 1b\n"
			:"=&r"(first),"=&r"(second),"=&r"(retry):"r"(upper),"r"(increment):"memory"
		);
		if(first!=i||second!=i+1||physical[0]!=i+1)return false;
	}
	for(unsigned i=0;i<128;i++){
		__asm__ volatile(".arch_extension lse\n ldaddal %2, %0, [%1]":"=r"(first):"r"(upper),"r"(increment):"memory");
		if(first!=128+i||physical[0]!=129+i)return false;
	}
	first=256,second=37;
	__asm__ volatile("casal %0, %2, [%1]":"+r"(first):"r"(upper),"r"(second):"memory");
	if(first!=256||physical[0]!=37)return false;
	first=256;
	__asm__ volatile("casal %0, %2, [%1]":"+r"(first):"r"(upper),"r"(second):"memory");
	if(first!=37||physical[0]!=37)return false;
	physical[2]=7,physical[3]=~UINT64_C(7);
	uint64_t mask=UINT64_MAX;
	__asm__ volatile(
		"1: ldaxp %0, %1, [%3]\n"
		"add %0, %0, #1\n"
		"eor %1, %0, %4\n"
		"stlxp %w2, %0, %1, [%3]\n"
		"cbnz %w2, 1b\n"
		:"=&r"(first),"=&r"(second),"=&r"(retry):"r"(upper+2),"r"(mask):"memory"
	);
	return physical[2]==8&&physical[3]==~UINT64_C(8)&&first==8&&second==~UINT64_C(8);
}

static efi_status tlbi_benchmark(efi_system_table*system,uint64_t*physical){
	uint64_t begin,end,frequency;
	__asm__ volatile("isb; mrs %0,cntvct_el0":"=r"(begin)::"memory");
	for(unsigned round=0;round<ALIAS_TLBI_ROUNDS;round++){
		for(unsigned page=0;page<ALIAS_TLBI_PAGES;page++){
			volatile uint64_t*alias=(void*)(uintn_t)(ALIAS_UPPER_BASE+(uint64_t)(page+3)*ALIAS_PAGE_SIZE);
			*alias=round+1;
		}
		invalidate();
	}
	__asm__ volatile("isb; mrs %0,cntvct_el0":"=r"(end)::"memory");
	__asm__ volatile("mrs %0,cntfrq_el0":"=r"(frequency));
	if(physical[ALIAS_PAGE_SIZE/sizeof(*physical)]!=ALIAS_TLBI_ROUNDS)return EFI_DEVICE_ERROR;
	physical[ALIAS_PAGE_SIZE/sizeof(*physical)]=UINT64_C(0xfedcba9876543210);
	char16 text[128],*out=text;
	out=append_text(out,L"EFI_UPPER_TLBI_BENCH ticks=0x");
	out=append_hex(out,end-begin);
	out=append_text(out,L" frequency=0x");
	out=append_hex(out,frequency);
	out=append_text(out,L"\r\nEFI_UPPER_TLBI_BENCH rounds=16 pages=128\r\n");
	*out=0;
	return system->con_stdout->output_string(system->con_stdout,text);
}

static volatile uint64_t*index_leaf(efi_address tables,unsigned page){
	unsigned table=(page+3)/512U;
	size_t offset=table?ALIAS_TABLE_BASE_PAGES+table-1:ALIAS_TABLE_BASE_PAGES-1;
	return (volatile uint64_t*)(tables.uintn+offset*ALIAS_PAGE_SIZE)+(page+3)%512U;
}

static efi_status index_stress(efi_system_table*system,efi_address tables,efi_address data,uint64_t leaf,uint64_t*physical){
	uint64_t begin,end,frequency,control;
	__asm__ volatile("mrs %0,sctlr_el1; isb; mrs %1,cntvct_el0":"=r"(control),"=r"(begin)::"memory");
	for(unsigned round=0;round<2;round++){
		if(round){
			for(unsigned page=0;page<ALIAS_INDEX_PAGES;page++)if(page%17U){
				uint64_t physical_page=data.uintn+((page&1U)?0:ALIAS_PAGE_SIZE);
				*index_leaf(tables,page)=physical_page|leaf|ALIAS_DESCRIPTOR_PXN|ALIAS_DESCRIPTOR_UXN;
			}
			invalidate();
		}
		for(unsigned iteration=0;iteration<ALIAS_INDEX_PAGES;iteration++){
			unsigned page=round?ALIAS_INDEX_PAGES-iteration-1:iteration;
			uint64_t address=ALIAS_UPPER_BASE+(uint64_t)(page+3)*ALIAS_PAGE_SIZE;
			if(!(page%17U)){
				uintn_t(*function)(void)=(void*)(uintn_t)(address+2*sizeof(uint32_t));
				if(function()!=control)return EFI_DEVICE_ERROR;
			}else{
				volatile uint64_t*alias=(void*)(uintn_t)address;
				uint64_t wanted=UINT64_C(0x1234567800000000)|page;
				size_t offset=round&&(page&1U)?0:ALIAS_PAGE_SIZE/sizeof(*physical);
				*alias=wanted;
				if(physical[offset]!=wanted||*alias!=wanted)return EFI_DEVICE_ERROR;
			}
		}
	}
	__asm__ volatile("isb; mrs %0,cntvct_el0; mrs %1,cntfrq_el0":"=r"(end),"=r"(frequency)::"memory");
	char16 text[128],*out=text;
	out=append_text(out,L"EFI_UPPER_INDEX_BENCH ticks=0x");
	out=append_hex(out,end-begin);
	out=append_text(out,L" frequency=0x");
	out=append_hex(out,frequency);
	out=append_text(out,L"\r\nEFI_UPPER_INDEX_BENCH pages=4096 rounds=2\r\n");
	*out=0;
	physical[0]=UINT64_C(0x123456789abcdef0);
	physical[ALIAS_PAGE_SIZE/sizeof(*physical)]=UINT64_C(0xfedcba9876543210);
	return system->con_stdout->output_string(system->con_stdout,text);
}

static volatile uint64_t*sparse_alias(unsigned branch){
	return (void*)(uintn_t)(ALIAS_UPPER_BASE+branch*ALIAS_SPARSE_STRIDE+ALIAS_LEAF_SPARSE*ALIAS_PAGE_SIZE);
}

static efi_status sparse_invalidation_benchmark(efi_system_table*system,uint64_t*physical){
	for(unsigned branch=0;branch<ALIAS_SPARSE_BRANCHES;branch++)*sparse_alias(branch)=branch+1;
	invalidate();
	uint64_t begin,end,empty_ticks,frequency;
	__asm__ volatile("isb; mrs %0,cntvct_el0":"=r"(begin)::"memory");
	for(unsigned round=0;round<ALIAS_SPARSE_ROUNDS;round++)invalidate();
	__asm__ volatile("isb; mrs %0,cntvct_el0":"=r"(end)::"memory");
	empty_ticks=end-begin;
	if(*sparse_alias(0)!=ALIAS_SPARSE_BRANCHES||*sparse_alias(ALIAS_SPARSE_BRANCHES-1)!=ALIAS_SPARSE_BRANCHES)return EFI_DEVICE_ERROR;
	invalidate();
	__asm__ volatile("isb; mrs %0,cntvct_el0":"=r"(begin)::"memory");
	for(unsigned round=0;round<ALIAS_SPARSE_ROUNDS;round++){
		unsigned branch=(round*73U)&(ALIAS_SPARSE_BRANCHES-1U);
		*sparse_alias(branch)=round+1;
		if(physical[ALIAS_PAGE_SIZE/sizeof(*physical)]!=round+1)return EFI_DEVICE_ERROR;
		invalidate();
	}
	__asm__ volatile("isb; mrs %0,cntvct_el0; mrs %1,cntfrq_el0":"=r"(end),"=r"(frequency)::"memory");
	uint64_t hot_ticks=end-begin;
	if(physical[ALIAS_PAGE_SIZE/sizeof(*physical)]!=ALIAS_SPARSE_ROUNDS)return EFI_DEVICE_ERROR;
	physical[ALIAS_PAGE_SIZE/sizeof(*physical)]=UINT64_C(0xfedcba9876543210);
	char16 message[512],*out=message;
	out=append_text(out,L"EFI_UPPER_EMPTY_BENCH ticks=0x");
	out=append_hex(out,empty_ticks);
	out=append_text(out,L" frequency=0x");
	out=append_hex(out,frequency);
	out=append_text(out,L"\r\nEFI_UPPER_EMPTY_BENCH rounds=256 branches=512\r\n");
	out=append_text(out,L"EFI_UPPER_HOT_BENCH ticks=0x");
	out=append_hex(out,hot_ticks);
	out=append_text(out,L" frequency=0x");
	out=append_hex(out,frequency);
	out=append_text(out,L"\r\nEFI_UPPER_HOT_BENCH rounds=256 branches=512\r\n");
	*out=0;
	return system->con_stdout->output_string(system->con_stdout,message);
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_INVALID_PARAMETER;
	efi_boot_services*boot=system->boot_services;
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_BENCHMARK)for(unsigned i=0;i<ALIAS_BENCHMARK_VMAS;i++){
		efi_status allocated=boot->alloc_pages(allocate_any_pages,efi_loader_data,1,benchmark_pages+i);
		if(allocated!=EFI_SUCCESS)return allocated;
	}
	efi_address tables={0},data={0},code={0};
	efi_status status=boot->alloc_pages(allocate_any_pages,efi_loader_data,ALIAS_TABLE_PAGES,&tables);
	if(status!=EFI_SUCCESS)return status;
	status=boot->alloc_pages(allocate_any_pages,efi_loader_data,2,&data);
	if(status!=EFI_SUCCESS)return status;
	status=boot->alloc_pages(allocate_any_pages,efi_loader_code,1,&code);
	if(status!=EFI_SUCCESS)return status;
	uint64_t original,original_upper,original_tcr;
	__asm__ volatile("mrs %0, ttbr0_el1":"=r"(original));
	__asm__ volatile("mrs %0, ttbr1_el1":"=r"(original_upper));
	__asm__ volatile("mrs %0, tcr_el1":"=r"(original_tcr));
	volatile uint64_t*root=(void*)tables.uintn;
	volatile uint64_t*level1=(void*)(tables.uintn+ALIAS_PAGE_SIZE);
	volatile uint64_t*level2=(void*)(tables.uintn+2*ALIAS_PAGE_SIZE);
	volatile uint64_t*level3=(void*)(tables.uintn+3*ALIAS_PAGE_SIZE);
	const uint64_t*firmware=(void*)(uintn_t)(original&ALIAS_PHYSICAL_MASK);
	memcpy((void*)root,firmware,ALIAS_PAGE_SIZE);
	const uint64_t*firmware_level1=(void*)(uintn_t)(root[0]&ALIAS_PHYSICAL_MASK);
	memcpy((void*)level1,firmware_level1,ALIAS_PAGE_SIZE);
	root[0]=(tables.uintn+ALIAS_PAGE_SIZE)|ALIAS_DESCRIPTOR_VALID|ALIAS_DESCRIPTOR_TABLE;
	level1[ALIAS_VIRTUAL_BASE>>30]=(tables.uintn+2*ALIAS_PAGE_SIZE)|ALIAS_DESCRIPTOR_VALID|ALIAS_DESCRIPTOR_TABLE;
	level2[0]=(tables.uintn+3*ALIAS_PAGE_SIZE)|ALIAS_DESCRIPTOR_VALID|ALIAS_DESCRIPTOR_TABLE;
	uint64_t leaf=ALIAS_DESCRIPTOR_VALID|ALIAS_DESCRIPTOR_TABLE|ALIAS_DESCRIPTOR_ACCESS|ALIAS_DESCRIPTOR_SHAREABLE;
	level3[0]=data.uintn|leaf|ALIAS_DESCRIPTOR_PXN|ALIAS_DESCRIPTOR_UXN;
	level3[1]=(data.uintn+ALIAS_PAGE_SIZE)|leaf|ALIAS_DESCRIPTOR_PXN|ALIAS_DESCRIPTOR_UXN;
	level3[2]=code.uintn|leaf|ALIAS_DESCRIPTOR_READ_ONLY;
	volatile uint64_t*upper_root=(void*)(tables.uintn+4*ALIAS_PAGE_SIZE);
	volatile uint64_t*upper_level1=(void*)(tables.uintn+5*ALIAS_PAGE_SIZE);
	volatile uint64_t*upper_level2=(void*)(tables.uintn+6*ALIAS_PAGE_SIZE);
	volatile uint64_t*upper_level3=(void*)(tables.uintn+7*ALIAS_PAGE_SIZE);
	upper_root[(ALIAS_UPPER_BASE>>39)&511U]=(tables.uintn+5*ALIAS_PAGE_SIZE)|ALIAS_DESCRIPTOR_VALID|ALIAS_DESCRIPTOR_TABLE;
	upper_level1[0]=(tables.uintn+6*ALIAS_PAGE_SIZE)|ALIAS_DESCRIPTOR_VALID|ALIAS_DESCRIPTOR_TABLE;
	upper_level2[0]=(tables.uintn+7*ALIAS_PAGE_SIZE)|ALIAS_DESCRIPTOR_VALID|ALIAS_DESCRIPTOR_TABLE;
	upper_level3[0]=data.uintn|leaf|ALIAS_DESCRIPTOR_PXN|ALIAS_DESCRIPTOR_UXN;
	upper_level3[1]=(data.uintn+ALIAS_PAGE_SIZE)|leaf|ALIAS_DESCRIPTOR_PXN|ALIAS_DESCRIPTOR_UXN;
	upper_level3[2]=code.uintn|leaf|ALIAS_DESCRIPTOR_READ_ONLY;
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_TLBI_BENCHMARK)for(unsigned page=0;page<ALIAS_TLBI_PAGES;page++)
		upper_level3[page+3]=(data.uintn+ALIAS_PAGE_SIZE)|leaf|ALIAS_DESCRIPTOR_PXN|ALIAS_DESCRIPTOR_UXN;
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_INDEX_STRESS){
		for(unsigned table=1;table<=ALIAS_INDEX_PAGES/512U;table++){
			upper_level2[table]=(tables.uintn+(ALIAS_TABLE_BASE_PAGES+table-1)*ALIAS_PAGE_SIZE)|ALIAS_DESCRIPTOR_VALID|ALIAS_DESCRIPTOR_TABLE;
		}
		for(unsigned page=0;page<ALIAS_INDEX_PAGES;page++){
			uint64_t entry=(data.uintn+ALIAS_PAGE_SIZE)|leaf|ALIAS_DESCRIPTOR_PXN|ALIAS_DESCRIPTOR_UXN;
			if(!(page%17U))entry=code.uintn|leaf|ALIAS_DESCRIPTOR_READ_ONLY;
			*index_leaf(tables,page)=entry;
		}
	}
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_SPARSE_INVALIDATION_BENCHMARK)for(unsigned branch=0;branch<ALIAS_SPARSE_BRANCHES;branch++){
		size_t page=branch?ALIAS_TABLE_BASE_PAGES+branch-1:ALIAS_TABLE_BASE_PAGES-1;
		uint64_t address=tables.uintn+page*ALIAS_PAGE_SIZE;
		upper_level2[branch]=address|ALIAS_DESCRIPTOR_VALID|ALIAS_DESCRIPTOR_TABLE;
		volatile uint64_t*branch_table=(void*)(uintn_t)address;
		branch_table[ALIAS_LEAF_SPARSE]=(data.uintn+ALIAS_PAGE_SIZE)|leaf|ALIAS_DESCRIPTOR_PXN|ALIAS_DESCRIPTOR_UXN;
	}
	uint64_t*physical=(void*)data.uintn;
	physical[0]=UINT64_C(0x123456789abcdef0);
	physical[ALIAS_PAGE_SIZE/sizeof(*physical)]=UINT64_C(0xfedcba9876543210);
	volatile uint32_t*instructions=(void*)code.uintn;
	instructions[0]=ALIAS_INSTRUCTION_RETURN_37;
	instructions[1]=ALIAS_INSTRUCTION_RET;
	instructions[2]=ALIAS_INSTRUCTION_MRS_SCTLR_X0;
	instructions[3]=ALIAS_INSTRUCTION_RET;
	__asm__ volatile("dc cvau, %0; dsb ish; ic ivau, %0; dsb ish; isb"::"r"(code.uintn):"memory");
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_WRITE_DENIED)level3[0]|=ALIAS_DESCRIPTOR_READ_ONLY;
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_FOREIGN_BACKING)level3[0]=UINT64_C(0x40000000)|leaf;
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_UPPER_WRITE_DENIED)upper_level3[0]|=ALIAS_DESCRIPTOR_READ_ONLY;
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_UPPER_FOREIGN_BACKING)upper_level3[0]=UINT64_C(0x40000000)|leaf;
	__asm__ volatile(
		"msr ttbr0_el1, %0; msr ttbr1_el1, %1; msr tcr_el1, %2; isb"
		::"r"(tables.uintn),"r"(tables.uintn+4*ALIAS_PAGE_SIZE),"r"(original_tcr&~ALIAS_TCR_EPD1):"memory"
	);
	invalidate();
	volatile uint64_t*alias=(void*)(uintn_t)ALIAS_VIRTUAL_BASE;
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_WRITE_DENIED){
		*alias=0;
		return EFI_ABORTED;
	}
	if(*alias!=UINT64_C(0x123456789abcdef0))return EFI_DEVICE_ERROR;
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_RELEASED_BACKING||EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_UPPER_RELEASED_BACKING){
		status=boot->free_pages(data,2);
		if(status!=EFI_SUCCESS)return status;
		volatile uint64_t*freed=EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_RELEASED_BACKING?alias:(void*)(uintn_t)ALIAS_UPPER_BASE;
		if(*freed!=UINT64_C(0x123456789abcdef0))return EFI_DEVICE_ERROR;
		if(boot->free_pages(data,2)!=EFI_NOT_FOUND)return EFI_DEVICE_ERROR;
		efi_address reused=data;
		status=boot->alloc_pages(allocate_address,efi_loader_data,2,&reused);
		if(status!=EFI_SUCCESS||reused.uintn!=data.uintn||*freed)return EFI_DEVICE_ERROR;
		physical[0]=UINT64_C(0x123456789abcdef0);
		physical[ALIAS_PAGE_SIZE/sizeof(*physical)]=UINT64_C(0xfedcba9876543210);
		if(*freed!=physical[0])return EFI_DEVICE_ERROR;
		status=system->con_stdout->output_string(system->con_stdout,L"EFI freed conventional alias and exact reuse passed\r\n");
		if(status!=EFI_SUCCESS)return status;
	}
	volatile uint64_t*upper=(void*)(uintn_t)ALIAS_UPPER_BASE;
	if(*upper!=UINT64_C(0x123456789abcdef0))return EFI_DEVICE_ERROR;
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_UPPER_WRITE_DENIED){
		*upper=0;
		return EFI_ABORTED;
	}
	*upper=UINT64_C(0x8877665544332211);
	if(physical[0]!=*upper||*alias!=*upper)return EFI_DEVICE_ERROR;
	uint64_t first=0,second=0;
	__asm__ volatile("ldp %0, %1, [%2]":"=r"(first),"=r"(second):"r"(upper):"memory");
	if(first!=*upper||second!=physical[1])return EFI_DEVICE_ERROR;
	__asm__ volatile("ldar %0, [%1]":"=r"(first):"r"(upper):"memory");
	if(first!=*upper)return EFI_DEVICE_ERROR;
	first=UINT64_C(0x1122334455667788);
	__asm__ volatile("stlr %0, [%1]"::"r"(first),"r"(upper):"memory");
	if(physical[0]!=first)return EFI_DEVICE_ERROR;
	__asm__ volatile("ldr q0, [%0]; str q0, [%1]"::"r"(upper),"r"((uint8_t*)physical+32):"v0","memory");
	if(physical[4]!=physical[0]||physical[5]!=physical[1])return EFI_DEVICE_ERROR;
	uint64_t destination=ALIAS_UPPER_BASE+64;
	__asm__ volatile(
		"ld1 {v0.16b-v1.16b}, [%1]; st1 {v0.16b-v1.16b}, [%0], #32"
		:"+r"(destination):"r"(upper):"v0","v1","memory"
	);
	if(destination!=ALIAS_UPPER_BASE+96)return EFI_DEVICE_ERROR;
	for(unsigned i=0;i<4;i++)if(physical[i]!=physical[i+8])return EFI_DEVICE_ERROR;
	if(!atomic_tests(upper,physical))return EFI_DEVICE_ERROR;
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_BENCHMARK){
		status=benchmark(system,upper,physical);
		if(status!=EFI_SUCCESS)return status;
	}
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_TLBI_BENCHMARK){
		status=tlbi_benchmark(system,physical);
		if(status!=EFI_SUCCESS)return status;
	}
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_INDEX_STRESS){
		status=index_stress(system,tables,data,leaf,physical);
		if(status!=EFI_SUCCESS)return status;
	}
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_SPARSE_INVALIDATION_BENCHMARK){
		status=sparse_invalidation_benchmark(system,physical);
		if(status!=EFI_SUCCESS)return status;
	}
	*alias=UINT64_C(0x1122334455667788);
	if(physical[0]!=*alias)return EFI_DEVICE_ERROR;
	uint32_t crc=0;
	status=boot->calculate_crc32((void*)(uintn_t)ALIAS_VIRTUAL_BASE,sizeof(*alias),&crc);
	if(status!=EFI_SUCCESS||crc!=checksum((void*)physical,sizeof(*alias)))return EFI_DEVICE_ERROR;
	status=boot->calculate_crc32((void*)(uintn_t)ALIAS_UPPER_BASE,sizeof(*upper),&crc);
	if(status!=EFI_SUCCESS||crc!=checksum((void*)physical,sizeof(*upper)))return EFI_DEVICE_ERROR;
	uintn_t(*function)(void)=(void*)(uintn_t)(ALIAS_VIRTUAL_BASE+2*ALIAS_PAGE_SIZE);
	if(function()!=37)return EFI_DEVICE_ERROR;
	function=(void*)(uintn_t)(ALIAS_UPPER_BASE+2*ALIAS_PAGE_SIZE);
	if(function()!=37)return EFI_DEVICE_ERROR;
	uint64_t control;
	__asm__ volatile("mrs %0, sctlr_el1":"=r"(control));
	function=(void*)(uintn_t)(ALIAS_UPPER_BASE+2*ALIAS_PAGE_SIZE+2*sizeof(*instructions));
	if(function()!=control)return EFI_DEVICE_ERROR;
	__asm__ volatile("dc cvau, %0; dsb ish; ic ivau, %0; dsb ish; isb"::"r"(ALIAS_UPPER_BASE+2*ALIAS_PAGE_SIZE):"memory");
	__asm__ volatile("dc cvau, %0; dsb ish; ic ivau, %0; dsb ish; isb"::"r"(ALIAS_VIRTUAL_BASE+2*ALIAS_PAGE_SIZE):"memory");
	level3[0]=(data.uintn+ALIAS_PAGE_SIZE)|leaf|ALIAS_DESCRIPTOR_PXN|ALIAS_DESCRIPTOR_UXN;
	upper_level3[0]=(data.uintn+ALIAS_PAGE_SIZE)|leaf|ALIAS_DESCRIPTOR_PXN|ALIAS_DESCRIPTOR_UXN;
	invalidate();
	if(*alias!=UINT64_C(0xfedcba9876543210))return EFI_DEVICE_ERROR;
	if(*upper!=UINT64_C(0xfedcba9876543210))return EFI_DEVICE_ERROR;
	__asm__ volatile(
		"msr ttbr0_el1, %0; msr ttbr1_el1, %1; msr tcr_el1, %2; isb"
		::"r"(original),"r"(original_upper),"r"(original_tcr):"memory"
	);
	invalidate();
	status=boot->free_pages(code,1);
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_BENCHMARK)for(unsigned i=0;status==EFI_SUCCESS&&i<ALIAS_BENCHMARK_VMAS;i++){
		status=boot->free_pages(benchmark_pages[i],1);
	}
	if(status==EFI_SUCCESS)status=boot->free_pages(data,2);
	if(status==EFI_SUCCESS)status=boot->free_pages(tables,ALIAS_TABLE_PAGES);
	if(status!=EFI_SUCCESS)return status;
	return system->con_stdout->output_string(system->con_stdout,L"EFI native lower/upper aliases, ordered/SIMD access and service copy passed\r\n");
}
