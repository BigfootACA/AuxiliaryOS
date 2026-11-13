/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<platform.h>
#include<irqflags.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/tlb.h>
#include<kernel/soc/cpu.h>

static spinlock shoot_lock=spinlock_initiator;
static struct{
	uintn_t request,complete,address;
}targets[256];
/* xAPIC has no offline/suspend ops: membership only grows after NMI setup. */
static uint64_t online[4];
static bool stopped,startup_closed;
static unsigned test_drop=256;
static unsigned test_drop_once=256;
static unsigned test_delay_id=256,test_delay_us;
static bool test_nmi_entered;
static bool test_pause_sender;
static uintn_t generation;
static uintn_t test_count[256];
extern int x86_apic_send(unsigned id,uint32_t command);

static noreturn void shoot_fail(const char*reason,const uint64_t*pending){
	char message[192];
	__atomic_store_n(&stopped,true,__ATOMIC_RELEASE);
	snprintf(message,sizeof(message),"x86 TLB %s: generation %llu pending APIC mask %016llx:%016llx:%016llx:%016llx",
		reason,generation,pending[3],pending[2],pending[1],pending[0]);
	/* Diagnostics must survive a target holding the normal logger's lock. */
	for(const char*p=message;*p;p++)x86_serial_putc(*p);
	x86_serial_putc('\n');
	panic("%s",message);
}

static uintn_t lock_shoot(void){
	uintn_t flags=arch_local_irq_save();
	uint64_t start=x86_apic_ticks();
	while(spinlock_trylock(&shoot_lock)){
		if(__atomic_load_n(&stopped,__ATOMIC_ACQUIRE))cpu_freeze();
		if(x86_apic_timeout(start,10000000))shoot_fail("serialization timed out",online);
		cpu_relax();
	}
	if(__atomic_load_n(&stopped,__ATOMIC_ACQUIRE))cpu_freeze();
	return flags;
}

static void local_flush(uintn_t address){
	/* PCID and PGE stay disabled: CR3 also flushes paging-structure caches. */
	if(address==UINTN_MAX){
		uintn_t root;
		asm volatile("mov %%cr3,%0; mov %0,%%cr3":"=r"(root)::"memory");
	}else asm volatile("invlpg (%0)"::"r"(address):"memory");
}

void x86_tlb_interrupt(void){
	unsigned id=cpu_get_number();
	if(__atomic_load_n(&stopped,__ATOMIC_ACQUIRE))return;
	if(id==__atomic_load_n(&test_drop,__ATOMIC_RELAXED))return;
	unsigned expected=id;
	if(__atomic_compare_exchange_n(&test_drop_once,&expected,256,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED))return;
	if(id==__atomic_load_n(&test_delay_id,__ATOMIC_ACQUIRE)){
		unsigned us=__atomic_exchange_n(&test_delay_us,0,__ATOMIC_ACQ_REL);
		if(us){
			__atomic_store_n(&test_nmi_entered,true,__ATOMIC_RELEASE);
			x86_apic_delay(us);
		}
	}
	uintn_t request=__atomic_load_n(&targets[id].request,__ATOMIC_ACQUIRE);
	if(request==__atomic_load_n(&targets[id].complete,__ATOMIC_RELAXED))return;
	local_flush(targets[id].address);
	__atomic_store_n(&targets[id].complete,request,__ATOMIC_RELEASE);
}

bool x86_tlb_online(void){
	uintn_t flags=lock_shoot();
	if(startup_closed){spinlock_unlock_irqrestore(&shoot_lock,flags);return false;}
	unsigned id=cpu_get_number();
	local_flush(UINTN_MAX);
	targets[id].address=UINTN_MAX;
	__atomic_store_n(&targets[id].complete,generation,__ATOMIC_RELAXED);
	__atomic_store_n(&targets[id].request,generation,__ATOMIC_RELEASE);
	online[id/64]|=ULL(1)<<(id%64);
	cpu*c=arch_get_cpu_pointer();
	if(c)__atomic_store_n(&c->status,CPU_RUNNING,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&shoot_lock,flags);
	return true;
}

bool x86_tlb_cancel_start(cpu*c){
	uintn_t flags=lock_shoot();
	bool cancel=!(online[c->cpu_id/64]&(ULL(1)<<(c->cpu_id%64)));
	if(cancel){
		startup_closed=true;
		__atomic_store_n(&c->status,CPU_FAILED,__ATOMIC_RELEASE);
	}
	spinlock_unlock_irqrestore(&shoot_lock,flags);
	return cancel;
}

void x86_tlb_test_drop(unsigned id){
	__atomic_store_n(&test_drop,id,__ATOMIC_RELAXED);
}

void x86_tlb_test_drop_once(unsigned id){
	__atomic_store_n(&test_drop_once,id,__ATOMIC_RELEASE);
}

void x86_tlb_test_pause_sender(void){
	__atomic_store_n(&test_pause_sender,true,__ATOMIC_RELEASE);
}

uintn_t x86_tlb_test_count(void){
	return __atomic_load_n(&test_count[cpu_get_number()],__ATOMIC_RELAXED);
}

void x86_tlb_test_delay(unsigned id,unsigned us){
	__atomic_store_n(&test_nmi_entered,false,__ATOMIC_RELAXED);
	__atomic_store_n(&test_delay_us,us,__ATOMIC_RELAXED);
	__atomic_store_n(&test_delay_id,id,__ATOMIC_RELEASE);
	PANIC_IF(x86_apic_send(id,4<<8),"cannot inject delayed NMI");
	uint64_t start=x86_apic_ticks();
	while(!__atomic_load_n(&test_nmi_entered,__ATOMIC_ACQUIRE)){
		PANIC_IF(x86_apic_timeout(start,1000000),"delayed NMI did not enter");
		cpu_relax();
	}
}

static void shootdown(uintn_t address){
	uintn_t flags=lock_shoot();
	unsigned self=cpu_get_number();
	__atomic_add_fetch(&test_count[self],1,__ATOMIC_RELAXED);
	uint64_t pending[4];
	for(unsigned i=0;i<4;i++)pending[i]=online[i];
	pending[self/64]&=~(ULL(1)<<(self%64));
	uintn_t request=++generation;
	/* Publish page-table writes before any remote invalidation/acknowledgment. */
	for(unsigned id=0;id<ARRAYLEN(targets);id++)if(pending[id/64]&(ULL(1)<<(id%64))){
		targets[id].address=address;
		__atomic_store_n(&targets[id].request,request,__ATOMIC_RELEASE);
		if(x86_apic_send(id,4<<8))shoot_fail("IPI delivery failed",pending);
	}
	local_flush(address);
	uint64_t start=x86_apic_ticks();
	uint64_t retry=start;
	for(;;){
		for(unsigned id=0;id<ARRAYLEN(targets);id++)if(pending[id/64]&(ULL(1)<<(id%64)))
			if(__atomic_load_n(&targets[id].complete,__ATOMIC_ACQUIRE)==request)
				pending[id/64]&=~(ULL(1)<<(id%64));
		if(!(pending[0]|pending[1]|pending[2]|pending[3]))break;
		if(__atomic_load_n(&test_pause_sender,__ATOMIC_RELAXED)&&
			__atomic_exchange_n(&test_pause_sender,false,__ATOMIC_ACQ_REL))x86_apic_delay(6000000);
		if(x86_apic_timeout(retry,1000)){
			if(x86_apic_timeout(start,5000000)){
				/* The sender may have been descheduled after its first snapshot. */
				for(unsigned id=0;id<ARRAYLEN(targets);id++)if(pending[id/64]&(ULL(1)<<(id%64)))
					if(__atomic_load_n(&targets[id].complete,__ATOMIC_ACQUIRE)==request)
						pending[id/64]&=~(ULL(1)<<(id%64));
				if(pending[0]|pending[1]|pending[2]|pending[3])shoot_fail("completion timed out",pending);
				break;
			}
			/* Retry pending requests; only a completed flush acknowledges one. */
			for(unsigned id=0;id<ARRAYLEN(targets);id++)if(pending[id/64]&(ULL(1)<<(id%64)))
				if(x86_apic_send(id,4<<8))shoot_fail("IPI delivery failed",pending);
			retry=x86_apic_ticks();
		}
		cpu_relax();
	}
	spinlock_unlock_irqrestore(&shoot_lock,flags);
}

void arch_flush_tlb_all(void){shootdown(UINTN_MAX);}
void arch_flush_tlb_page(uintn_t address){shootdown(address);}
/* mmu_map_virt_to_phy already completes any flush for a replaced mapping. */
void arch_flush_tlb_after_map(uintn_t address){(void)address;}
