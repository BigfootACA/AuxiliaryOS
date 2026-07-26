/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel drivers Memory-Mapped I/O dummy implements
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdlib.h>
#include<kernel/mmio.h>

weak_func uintn_t mmio_readn(void*address){return *(volatile uintn_t*)address;}
weak_func uint8_t mmio_read8(void*address){return *(volatile uint8_t*)address;}
weak_func uint16_t mmio_read16(void*address){return *(volatile uint16_t*)address;}
weak_func uint32_t mmio_read32(void*address){return *(volatile uint32_t*)address;}
weak_func uint64_t mmio_read64(void*address){return *(volatile uint64_t*)address;}
weak_func void mmio_writen(void*address,uintn_t value){*((volatile uintn_t*)address)=value;}
weak_func void mmio_write8(void*address,uint8_t value){*((volatile uint8_t*)address)=value;}
weak_func void mmio_write16(void*address,uint16_t value){*((volatile uint16_t*)address)=value;}
weak_func void mmio_write32(void*address,uint32_t value){*((volatile uint32_t*)address)=value;}
weak_func void mmio_write64(void*address,uint64_t value){*((volatile uint64_t*)address)=value;}

weak_func void mmio_reads(void*address,void*buffer,size_t size,int allow){
	size_t off=0;
	while(off<size){
		#define DO_READ(_bit) \
			if(has_bit(allow,_bit)&&((uintptr_t)address+off)%sizeof(uint##_bit##_t)==0){\
				uint##_bit##_t v=mmio_read##_bit(address+off);\
				if(buffer)*((uint##_bit##_t*)(buffer+off))=v;\
				off+=sizeof(uint##_bit##_t);\
			}else
		DO_READ(64)
		DO_READ(32)
		DO_READ(16)
		DO_READ(8)
		abort();
	}
}

weak_func void mmio_writes(void*address,const void*buffer,size_t size,int allow){
	size_t off=0;
	while(off<size){
		#define DO_WRITE(_bit) \
			if(has_bit(allow,_bit)&&((uintptr_t)address+off)%sizeof(uint##_bit##_t)==0){\
				uint##_bit##_t v=0;\
				if(buffer)v=*((uint##_bit##_t*)(buffer+off));\
				mmio_write##_bit(address+off,v);\
				off+=sizeof(uint##_bit##_t);\
			}else
		DO_WRITE(64)
		DO_WRITE(32)
		DO_WRITE(16)
		DO_WRITE(8)
		abort();
	}
}
