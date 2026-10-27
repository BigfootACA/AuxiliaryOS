/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "acpi-power"
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<platform.h>
#include<kernel/core/log.h>
#include<kernel/core/reboot.h>
#include<kernel/firmware/acpi-boot.h>
#include<kernel/mm/memory.h>

static uint16_t pm1a,pm1b;
static uint8_t type_a,type_b;

static uint8_t*table(const char*signature,size_t*size){
	uint64_t phys=acpi_boot_find_table(signature,size);
	return phys?(void*)mm_map_kernel_phy_mem(phys,*size,MEM_FIRMWARE,
		(memory_map_flags){.num=MEM_FLAG_READABLE}):NULL;
}

static bool integer(const uint8_t**ptr,const uint8_t*end,uint8_t*value){
	if(*ptr>=end)return false;
	uint8_t op=*(*ptr)++;
	if(op<=1){*value=op;return true;}
	if(op!=0x0a||*ptr>=end)return false;
	*value=*(*ptr)++;
	return true;
}

/* Only a literal Name(_S5,Package(...)) is supported, never AML methods. */
static bool sleep_types(const uint8_t*aml,size_t size){
	for(size_t i=36;i+8<size;i++){
		const uint8_t*p=aml+i,*end=aml+size;
		if(*p++!=8)continue;
		if(*p=='\\')p++;
		if(end-p<7||memcmp(p,"_S5_",4)||p[4]!=0x12)continue;
		p+=5;
		const uint8_t*start=p;
		unsigned following=*p>>6;
		uint32_t length=*p++&(following?15:63);
		if(end-p<following+1)continue;
		for(unsigned j=0;j<following;j++)length|=(uint32_t)*p++<<(4+8*j);
		if(length>(size_t)(end-start)||length<following+2)continue;
		end=start+length;
		if(*p++<2)continue;
		if(integer(&p,end,&type_a)&&integer(&p,end,&type_b)&&type_a<8&&type_b<8)return true;
	}
	return false;
}

static void power_action(kern_reboot_notify_data*data){
	if(data->mode!=REBOOT_POWER_OFF)return;
	x86_out16(pm1a,(x86_in16(pm1a)&~0x3c00)|(type_a<<10)|BIT(13));
	if(pm1b)x86_out16(pm1b,(x86_in16(pm1b)&~0x3c00)|(type_b<<10)|BIT(13));
}

void x86_power_init(void){
	size_t size;
	uint8_t*fadt=table("FACP",&size);
	if(!fadt||size<90||fadt[89]!=2)return;
	uint32_t a=*(uint32_t*)(fadt+64),b=*(uint32_t*)(fadt+68);
	if(!a||a>0xfffe||b>0xfffe)return;
	uint8_t*dsdt=table("DSDT",&size);
	if(!dsdt||!sleep_types(dsdt,size)){
		log_warn("ACPI poweroff requires a literal _S5 package");
		return;
	}
	pm1a=a,pm1b=b;
	int error=kern_reboot_notify_register(REBOOT_PRIO_FIRMWARE,power_action,NULL);
	if(error)log_warn("poweroff registration failed: %d",error);
}
