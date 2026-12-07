/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _X86_64_PLATFORM_H
#define _X86_64_PLATFORM_H
#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
header_func void x86_cpuid(uint32_t leaf,uint32_t sub,uint32_t*a,uint32_t*b,uint32_t*c,uint32_t*d){
	asm volatile("cpuid":"=a"(*a),"=b"(*b),"=c"(*c),"=d"(*d):"a"(leaf),"c"(sub):"memory");
}
header_func bool x86_cpu_has_aes(void){
	uint32_t a,b,c,d;
	x86_cpuid(1,0,&a,&b,&c,&d);
	return (c&BIT(25))!=0;
}
header_func uint8_t x86_in8(uint16_t port){uint8_t v;asm volatile("inb %1,%0":"=a"(v):"Nd"(port));return v;}
header_func void x86_out8(uint16_t port,uint8_t value){asm volatile("outb %0,%1"::"a"(value),"Nd"(port));}
header_func uint16_t x86_in16(uint16_t port){uint16_t v;asm volatile("inw %1,%0":"=a"(v):"Nd"(port));return v;}
header_func void x86_out16(uint16_t port,uint16_t value){asm volatile("outw %0,%1"::"a"(value),"Nd"(port));}
header_func bool x86_serial_try_putc(char c){
	if(!(x86_in8(0x3fd)&0x20))return false;
	x86_out8(0x3f8,c);
	return true;
}
header_func void x86_serial_putc(char c){
	while(!x86_serial_try_putc(c))asm volatile("pause");
}
header_func void cpu_relax(void){asm volatile("pause":::"memory");}
header_func void mem_barrier(void){asm volatile("mfence":::"memory");}
header_func void cpu_wait(void){cpu_relax();}
header_func void cpu_wait_interrupt(void){asm volatile("hlt":::"memory");}
header_func void cpu_send(void){asm volatile("":::"memory");}
header_func uint64_t x86_read_msr(uint32_t reg){
	uint32_t lo,hi;
	asm volatile("rdmsr":"=a"(lo),"=d"(hi):"c"(reg));
	return ((uint64_t)hi<<32)|lo;
}
header_func void x86_write_msr(uint32_t reg,uint64_t value){
	asm volatile("wrmsr"::"c"(reg),"a"((uint32_t)value),"d"((uint32_t)(value>>32)):"memory");
}
extern uint64_t x86_apic_ticks(void);
extern bool x86_apic_timeout(uint64_t start,unsigned us);
extern void x86_apic_delay(unsigned us);
#endif
