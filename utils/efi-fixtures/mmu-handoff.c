/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/loaded_image.h>

#define HANDOFF_UART_BASE UINT64_C(0x09000000)
#define HANDOFF_PAGE_SIZE UINT64_C(4096)
#define HANDOFF_TABLE_ADDRESS UINT64_C(0x0000fffffffff000)

typedef enum handoff_uart_register{
	HANDOFF_UART_DATA=0,
	HANDOFF_UART_FLAGS=0x18,
}handoff_uart_register;

typedef enum handoff_uart_flag{
	HANDOFF_UART_BUSY=1U<<3,
	HANDOFF_UART_TX_FULL=1U<<5,
}handoff_uart_flag;

typedef enum handoff_psci_function{
	HANDOFF_PSCI_AFFINITY_INFO=0xC4000004,
}handoff_psci_function;

typedef enum handoff_psci_state{
	HANDOFF_PSCI_OFF=1,
}handoff_psci_state;

static bool cpu_off(unsigned index){
	register uint64_t result __asm__("x0")=HANDOFF_PSCI_AFFINITY_INFO;
	register uint64_t target __asm__("x1")=index;
	register uint64_t level __asm__("x2")=0;
	__asm__ volatile(
		"hvc #0":"+r"(result),"+r"(target),"+r"(level)::
		"x3","x4","x5","x6","x7","x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","memory"
	);
	return result==HANDOFF_PSCI_OFF;
}

static void uart(const char*text){
	volatile uint32_t*data=(void*)(uintn_t)(HANDOFF_UART_BASE+HANDOFF_UART_DATA);
	volatile uint32_t*flags=(void*)(uintn_t)(HANDOFF_UART_BASE+HANDOFF_UART_FLAGS);
	while(*text){
		while(*flags&HANDOFF_UART_TX_FULL)__asm__ volatile("yield":::"memory");
		*data=(uint8_t)*text++;
	}
	while(*flags&HANDOFF_UART_BUSY)__asm__ volatile("yield":::"memory");
}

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

/* After EBS the application owns the machine. Add only the test UART to the
 * saved firmware tree, using application-owned pages for any new children. */
static bool map_uart(uint64_t root,uint64_t pages){
	uint64_t*table=(void*)(uintn_t)root;
	unsigned used=0;
	for(unsigned level=0;level<=3;level++){
		unsigned index=(unsigned)((HANDOFF_UART_BASE>>(12U+9U*(3U-level)))&511U);
		if(level==3){
			table[index]=HANDOFF_UART_BASE|UINT64_C(3)|(UINT64_C(1)<<2)|(UINT64_C(1)<<10)|
				(UINT64_C(1)<<53)|(UINT64_C(1)<<54);
			return true;
		}
		uint64_t descriptor=table[index];
		if(!(descriptor&1)){
			if(used>=4)return false;
			uint64_t child=pages+(uint64_t)used++*HANDOFF_PAGE_SIZE;
			memset((void*)(uintn_t)child,0,HANDOFF_PAGE_SIZE);
			descriptor=child|UINT64_C(3);
			table[index]=descriptor;
		}
		if(!(descriptor&2))return false;
		table=(void*)(uintn_t)(descriptor&HANDOFF_TABLE_ADDRESS);
	}
	return false;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->runtime_services)return EFI_INVALID_PARAMETER;
	uint64_t root,control,tcr,mair,level;
	__asm__ volatile("mrs %0, CurrentEL":"=r"(level));
	__asm__ volatile("mrs %0, ttbr0_el1":"=r"(root));
	__asm__ volatile("mrs %0, sctlr_el1":"=r"(control));
	__asm__ volatile("mrs %0, tcr_el1":"=r"(tcr));
	__asm__ volatile("mrs %0, mair_el1":"=r"(mair));
	if(level!=4||!root||!(control&1))return EFI_DEVICE_ERROR;
	efi_boot_services*boot=system->boot_services;
	static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	efi_loaded_image_protocol*loaded=NULL;
	if(boot->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded||loaded->load_options_size!=4)return EFI_INVALID_PARAMETER;
	const char16*options=loaded->load_options;
	if(!options||(options[0]!=L'1'&&options[0]!=L'4')||options[1])return EFI_INVALID_PARAMETER;
	unsigned cpus=options[0]-L'0';
	efi_address extra={0};
	efi_status status=boot->alloc_pages(allocate_any_pages,efi_loader_data,4,&extra);
	if(status!=EFI_SUCCESS)return status;
	efi_address growth={0};
	status=boot->alloc_pages(allocate_any_pages,efi_loader_data,4099,&growth);
	if(status!=EFI_SUCCESS)return status;
	volatile uint64_t*last=(void*)(uintn_t)(growth.uintn+4099*HANDOFF_PAGE_SIZE-sizeof(uint64_t));
	*last=UINT64_C(0xabcdef1234567890);
	uintn_t size=0,key=0,stride=0;
	uint32_t version=0;
	status=boot->get_mem_map(&size,NULL,&key,&stride,&version);
	if(status!=EFI_BUFFER_TOO_SMALL||!size||!stride)return EFI_DEVICE_ERROR;
	uintn_t capacity=size+256*stride;
	void*map=NULL;
	status=boot->alloc_pool(efi_loader_data,capacity,&map);
	if(status!=EFI_SUCCESS)return status;
	status=EFI_INVALID_PARAMETER;
	for(unsigned retry=0;retry<8;retry++){
		size=capacity;
		status=boot->get_mem_map(&size,map,&key,&stride,&version);
		if(status!=EFI_SUCCESS)return status;
		status=boot->exit_boot_services(image,key);
		if(status==EFI_SUCCESS)break;
		if(status!=EFI_INVALID_PARAMETER)return status;
	}
	if(status!=EFI_SUCCESS)return status;
	__asm__ volatile("mrs %0, CurrentEL":"=r"(level));
	if(level!=4){
		uart("FAIL: EFI MMU handoff did not enter physical EL1\r\n");
		return EFI_DEVICE_ERROR;
	}
	uint64_t affinity;
	__asm__ volatile("mrs %0, mpidr_el1":"=r"(affinity));
	if(affinity&UINT64_C(0xff00ffffff)){
		uart("FAIL: EFI MMU handoff did not select BSP\r\n");
		return EFI_DEVICE_ERROR;
	}
	for(unsigned index=1;index<cpus;index++)if(!cpu_off(index)){
		uart("FAIL: EFI MMU handoff left a secondary CPU online\r\n");
		return EFI_DEVICE_ERROR;
	}
	uart(cpus==1?"EFI_ARM64_CPUS_OFF_PASS: 0\r\n":"EFI_ARM64_CPUS_OFF_PASS: 3\r\n");
	if(!map_uart(root,extra.uintn)){
		uart("FAIL: EFI MMU handoff UART table expansion\r\n");
		return EFI_DEVICE_ERROR;
	}
	__asm__ volatile(
		"dsb sy; msr ttbr0_el1, %0; msr ttbr1_el1, xzr; msr tcr_el1, %1; msr mair_el1, %2;"
		"tlbi vmalle1; dsb sy; isb; msr sctlr_el1, %3; isb"
		::"r"(root),"r"(tcr),"r"(mair),"r"(control):"memory"
	);
	uint64_t actual;
	__asm__ volatile("mrs %0, sctlr_el1":"=r"(actual));
	if(!(actual&1)){
		uart("FAIL: EFI saved firmware MMU was not enabled\r\n");
		return EFI_DEVICE_ERROR;
	}
	if(*last!=UINT64_C(0xabcdef1234567890)){
		uart("FAIL: EFI additional allocation arena did not survive physical MMU handoff\r\n");
		return EFI_DEVICE_ERROR;
	}
	efi_time time={0};
	if(system->runtime_services->get_time(&time,NULL)!=EFI_SUCCESS||time.year<1900){
		uart("FAIL: EFI retained RS with saved firmware MMU\r\n");
		return EFI_DEVICE_ERROR;
	}
	uart("EFI_ARM64_SHADOW_MMU_ON_PASS: physical EL1 saved TTBR0 and retained RS\r\n");
	system->runtime_services->reset_system(RESET_SHUTDOWN,EFI_SUCCESS,0,NULL);
	return EFI_DEVICE_ERROR;
}
