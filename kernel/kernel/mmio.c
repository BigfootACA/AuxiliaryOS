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
#include<kernel/mm/mmio.h>

/* KVM cannot decode post-index MMIO accesses whose abort syndrome has ISV=0. */
weak_func uintn_t mmio_readn(void*address){
#if defined(__aarch64__)
	uintn_t value;
	__asm__ volatile("ldr %0,[%1]":"=r"(value):"r"(address):"memory");
	return value;
#else
	return *(volatile uintn_t*)address;
#endif
}
weak_func uint8_t mmio_read8(void*address){
#if defined(__aarch64__)
	uint8_t value;
	__asm__ volatile("ldrb %w0,[%1]":"=r"(value):"r"(address):"memory");
	return value;
#else
	return *(volatile uint8_t*)address;
#endif
}
weak_func uint16_t mmio_read16(void*address){
#if defined(__aarch64__)
	uint16_t value;
	__asm__ volatile("ldrh %w0,[%1]":"=r"(value):"r"(address):"memory");
	return value;
#else
	return *(volatile uint16_t*)address;
#endif
}
weak_func uint32_t mmio_read32(void*address){
#if defined(__aarch64__)
	uint32_t value;
	__asm__ volatile("ldr %w0,[%1]":"=r"(value):"r"(address):"memory");
	return value;
#else
	return *(volatile uint32_t*)address;
#endif
}
weak_func uint64_t mmio_read64(void*address){
#if defined(__aarch64__)
	uint64_t value;
	__asm__ volatile("ldr %0,[%1]":"=r"(value):"r"(address):"memory");
	return value;
#else
	return *(volatile uint64_t*)address;
#endif
}
weak_func void mmio_writen(void*address,uintn_t value){
#if defined(__aarch64__)
	__asm__ volatile("str %1,[%0]"::"r"(address),"r"(value):"memory");
#else
	*((volatile uintn_t*)address)=value;
#endif
}
weak_func void mmio_write8(void*address,uint8_t value){
#if defined(__aarch64__)
	__asm__ volatile("strb %w1,[%0]"::"r"(address),"r"(value):"memory");
#else
	*((volatile uint8_t*)address)=value;
#endif
}
weak_func void mmio_write16(void*address,uint16_t value){
#if defined(__aarch64__)
	__asm__ volatile("strh %w1,[%0]"::"r"(address),"r"(value):"memory");
#else
	*((volatile uint16_t*)address)=value;
#endif
}
weak_func void mmio_write32(void*address,uint32_t value){
#if defined(__aarch64__)
	__asm__ volatile("str %w1,[%0]"::"r"(address),"r"(value):"memory");
#else
	*((volatile uint32_t*)address)=value;
#endif
}
weak_func void mmio_write64(void*address,uint64_t value){
#if defined(__aarch64__)
	__asm__ volatile("str %1,[%0]"::"r"(address),"r"(value):"memory");
#else
	*((volatile uint64_t*)address)=value;
#endif
}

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
