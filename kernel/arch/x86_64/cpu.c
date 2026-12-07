/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "x86"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<platform.h>
#include<irqflags.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/debugging.h>
#include<kernel/core/sections.h>
#include<kernel/soc/cpu.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/memory.h>

cpu_architecture cpu_arch=ARCH_X86_64;
static cpu*cpu_pointers[256];
extern uintn_t boot_status;
extern void x86_traps_init(void);
extern int x86_platform_init(void);

cpu*arch_get_cpu_pointer(void){return cpu_pointers[cpu_get_number()];}
void arch_set_cpu_pointer(cpu*c){
	PANIC_IF(c&&c->index>=64,"too many x86 CPUs");
	cpu_pointers[cpu_get_number()]=c;
}

uintn_t cpu_get_number(void){
	uint32_t a,b,c,d;
	x86_cpuid(1,0,&a,&b,&c,&d);
	return b>>24;
}

uintn_t cpu_get_id(void){
	uint32_t a,b,c,d;
	x86_cpuid(1,0,&a,&b,&c,&d);
	(void)a,(void)c,(void)d;
	return b>>24;
}

void cpu_disable_interrupt(void){arch_local_irq_disable();}
void cpu_enable_interrupt(void){arch_local_irq_enable();}
void arch_enable_exceptions(void){arch_local_irq_enable();}
void arch_disable_exceptions(void){arch_local_irq_disable();}
noreturn void cpu_freeze(void){for(;;)asm volatile("cli; hlt":::"memory");}
void arch_set_boot_status(uintn_t status){boot_status=status;}

int arch_spin_trylock(spinlock*s){
	uintn_t zero=0;
	if(!__atomic_compare_exchange_n(&s->val,&zero,1,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED))return 1;
	s->cpu=cpu_get_number();
	return 0;
}

void arch_spin_lock(spinlock*s){
	while(arch_spin_trylock(s))while(__atomic_load_n(&s->val,__ATOMIC_RELAXED))cpu_relax();
}

void arch_spin_unlock(spinlock*s){
	s->cpu=UINTN_MAX;
	__atomic_store_n(&s->val,0,__ATOMIC_RELEASE);
}

/* x86 normal memory and DMA are coherent; instruction publication serializes. */
void cache_wb_data(void*addr,size_t len){(void)addr;(void)len;mem_barrier();}
void cache_wb_inv_data(void*addr,size_t len){cache_wb_data(addr,len);}
void cache_inv_data(void*addr,size_t len){cache_wb_data(addr,len);}
void cache_inv_ins(void*addr,size_t len){
	uint32_t a,b,c,d;
	(void)addr;(void)len;
	x86_cpuid(0,0,&a,&b,&c,&d);
}
void cache_all_inv_ins(void){cache_inv_ins(NULL,0);}
void cache_all_inv_data(void){asm volatile("wbinvd":::"memory");}
void cache_all_wb_data(void){asm volatile("wbinvd":::"memory");}

static bool serial_flush(log_level level,const char*str,size_t len,void*data){
	(void)level;(void)data;
	for(size_t i=0;i<len;i++)if(!x86_serial_try_putc(str[i]))return false;
	return true;
}

void x86_cpu_bootstrap(void){
	uintn_t cr0,cr4;
	asm volatile("mov %%cr0,%0":"=r"(cr0));
	asm volatile("mov %%cr4,%0":"=r"(cr4));
	cr0=(cr0|BIT(1)|BIT(5)|BIT(16))&~(BIT(2)|BIT(3));
	cr4=(cr4|BIT(9)|BIT(10))&~(BIT(7)|BIT(12)|BIT(16)|BIT(17)|BIT(18));
	asm volatile("mov %0,%%cr0; mov %1,%%cr4; fninit"::"r"(cr0),"r"(cr4):"memory");
	x86_out8(0x3f9,0);
	x86_out8(0x3fb,0x80);
	x86_out8(0x3f8,1);
	x86_out8(0x3f9,0);
	x86_out8(0x3fb,3);
	x86_out8(0x3fa,0xc7);
	x86_out8(0x3fc,3);
	x86_traps_init();
	mm_heap_init();
	PANIC_IF(!log_register_flush_cb_panic_safe("x86-serial",LOG_ALL,serial_flush,NULL),"serial logger allocation failed");
	log_info("x86_64 UEFI handoff complete");
}

void arch_early_setup(void){
	int error=x86_platform_init();
	PANIC_IF(error,"unsupported x86 interrupt/timer platform: %d",error);
}
void arch_cpu_setup(void){extern void arch_timer_irq_init(void);arch_timer_irq_init();}

void arch_boot_serial_handoff(void){
	int error=log_unregister_flush_cb_by_name("x86-serial");
	if(error&&error!=ENOENT)
		log_warn("unregister x86 bootstrap serial failed: %s",strerror(error));
}

int stack_backtrace_context(cpu_context*ctx,int skip,uintn_t*buffer,size_t size){
	size_t count=0,capacity=size/sizeof(uintn_t);
	uintn_t fp=ctx->x86_64.rbp;
	if(!buffer||!capacity)return 0;
	if(!skip)buffer[count++]=ctx->x86_64.rip;
	else skip--;
	for(unsigned depth=0;depth<STACK_BACKTRACE_MAX&&count<capacity;depth++){
		if(fp&7||!valid_address(fp,16,4))break;
		uintn_t*frame=(void*)fp;
		if(!skip)buffer[count++]=frame[1];
		else skip--;
		if(frame[0]<=fp)break;
		fp=frame[0];
	}
	return count;
}

int stack_backtrace(int skip,uintn_t*buffer,size_t size){
	cpu_context ctx={.arch=ARCH_X86_64};
	ctx.x86_64.rbp=(uintn_t)__builtin_frame_address(0);
	ctx.x86_64.rip=(uintn_t)__builtin_return_address(0);
	return stack_backtrace_context(&ctx,skip,buffer,size);
}
