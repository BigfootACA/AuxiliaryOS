/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/panic.h>
#include<kernel/core/irq.h>
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/soc/cpu.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"panic-private.h"

#define PANIC_STOP_SGI 14U

static_assert(CPU_MAX_COUNT<=64U,"panic stop IPI mask is too small");
static uint64_t panic_stop_ack;
static bool panic_stop_ipi_ready;

noreturn void kernel_panic_stop_this_cpu(void){
	cpu*c;
	cpu_disable_interrupt();
	c=cpu_get_by_id(cpu_get_number(),cpus_virt_map);
	if(c){
		if(c->index<CPU_MAX_COUNT)
			__atomic_fetch_or(&panic_stop_ack,ULL(1)<<c->index,__ATOMIC_RELEASE);
		__atomic_store_n(&c->status,CPU_STOPPED,__ATOMIC_RELEASE);
	}
	cpu_freeze();
}

void kern_panic_stop_peer(void){
	uintn_t owner=__atomic_load_n(&panic_cpu,__ATOMIC_ACQUIRE);
	if(owner!=UINTN_MAX&&cpu_get_number()!=owner)
		kernel_panic_stop_this_cpu();
}

static bool panic_stop_ipi(unsigned irq,void*arg){
	(void)irq;
	(void)arg;
	if(!kern_panic_in_progress())return false;
	kern_panic_stop_peer();
	return true;
}

static void panic_stop_init(void){
	irq_data*data=irq_get_data(PANIC_STOP_SGI);
	if(!data||!(data->flags&IRQ_DATA_PER_CPU))return;
	if(irq_register(PANIC_STOP_SGI,panic_stop_ipi,NULL,"panic-stop"))return;
	irq_enable(PANIC_STOP_SGI);
	__atomic_store_n(&panic_stop_ipi_ready,true,__ATOMIC_RELEASE);
}
KERNEL_CONSTRUCTOR(panic_stop_init);

void kernel_panic_stop_peers(void){
	uint64_t targets=0;
	uint64_t frequency,start;
	panic_counter_read read=timer_read_tick;
	uintn_t self=cpu_get_number();
	cpu*owner=cpu_get_by_id(self,cpus_virt_map);
	unsigned total=0,stopped=0;
	for(unsigned i=0;i<CPU_MAX_COUNT;i++){
		cpu*c=cpus_virt_map[i];
		if(!c||c==owner)continue;
		cpu_status status=__atomic_load_n(&c->status,__ATOMIC_ACQUIRE);
		if(status!=CPU_RUNNING&&
			!(__atomic_load_n(&panic_stop_ack,__ATOMIC_ACQUIRE)&(ULL(1)<<i)))continue;
		targets|=ULL(1)<<i;
		total++;
	}
	if(!total)return;
	cpu_send();
	if(__atomic_load_n(&panic_stop_ipi_ready,__ATOMIC_ACQUIRE))
		(void)irq_send_ipi(PANIC_STOP_SGI,targets);
	frequency=timer_read_freq();
	if(!frequency&&arch_panic_counter_get(&frequency))read=arch_panic_counter_read;
	start=frequency?read():0;
	/* There is no NMI fallback for an IRQ-masked peer; keep the wait bounded. */
	do{
		stopped=0;
		for(unsigned i=0;i<CPU_MAX_COUNT;i++){
			if(!(targets&(ULL(1)<<i)))continue;
			cpu*c=cpus_virt_map[i];
			if(c&&__atomic_load_n(&c->status,__ATOMIC_ACQUIRE)==CPU_STOPPED)stopped++;
		}
		if(stopped==total||!frequency||read()-start>=frequency)break;
		cpu_relax();
	}while(true);
	log_emerg("panic: stopped %u/%u peer CPUs before the reboot delay",stopped,total);
}
