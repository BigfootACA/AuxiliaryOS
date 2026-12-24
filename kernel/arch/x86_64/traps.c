/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "trap"
#include<defines.h>
#include<stdint.h>
#include<string.h>
#include<platform.h>
#include<irqflags.h>
#include<kernel/core/kernel.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/core/debugging.h>
#include<kernel/core/cmdline.h>
#include<kernel/task/syscall.h>
#include<kernel/task/signal.h>
#include<kernel/task/exec.h>
#include<kernel/task/handoff.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/vma.h>
#include<kernel/soc/cpu.h>

struct descriptor_pointer{uint16_t limit;uint64_t base;}cdecl_attr_packed;
struct idt_gate{
	uint16_t low,selector;
	uint8_t ist,flags;
	uint16_t middle;
	uint32_t high,zero;
}cdecl_attr_packed;
struct tss64{
	uint32_t reserved0;
	uint64_t rsp[3],reserved1,ist[7],reserved2;
	uint16_t reserved3,iomap;
}cdecl_attr_packed;
static struct trap_cpu{
	struct tss64 tss;
	uint64_t gdt[7] cdecl_attr(aligned(16));
	struct idt_gate idt[256] cdecl_attr(aligned(16));
	char emergency_stack[16384] cdecl_attr(aligned(16));
	char nmi_stack[16384] cdecl_attr(aligned(16));
	struct{uintn_t kernel_rsp,user_rsp;}entry;
	cpu_context*test_outer;
	bool test_nested,context_tested;
}trap_cpus[64];
extern const uintn_t x86_vectors[256];
extern void x86_syscall_entry(void);
extern void x86_load_gdt(struct descriptor_pointer*pointer);
extern void x86_irq_vector(cpu_context*ctx);
extern void x86_tlb_interrupt(void);
extern bool x86_tlb_test_fault(cpu_context*ctx);

static struct trap_cpu*current_traps(void){
	cpu*c=arch_get_cpu_pointer();
	return &trap_cpus[c?c->index:0];
}

void x86_set_kernel_stack(uintn_t top){
	struct trap_cpu*s=current_traps();
	s->tss.rsp[0]=s->entry.kernel_rsp=top;
}

void x86_traps_init(void){
	struct trap_cpu*s=current_traps();
	struct tss64*tss=&s->tss;
	uint64_t*gdt=s->gdt;
	struct idt_gate*idt=s->idt;
	uintn_t base=(uintn_t)tss;
	gdt[1]=0x00af9a000000ffff;
	gdt[2]=0x00cf92000000ffff;
	gdt[3]=0x00cff2000000ffff;
	gdt[4]=0x00affa000000ffff;
	gdt[5]=(sizeof(*tss)-1)|((base&0xffffff)<<16)|((uint64_t)0x89<<40)|((base>>24&0xff)<<56);
	gdt[6]=base>>32;
	tss->iomap=sizeof(*tss);
	tss->ist[0]=(uintn_t)s->emergency_stack+sizeof(s->emergency_stack);
	tss->ist[1]=(uintn_t)s->nmi_stack+sizeof(s->nmi_stack);
	x86_load_gdt(&(struct descriptor_pointer){sizeof(s->gdt)-1,(uintn_t)gdt});
	for(unsigned i=0;i<256;i++){
		uintn_t addr=x86_vectors[i];
		idt[i]=(struct idt_gate){addr,8,i==8?1:i==2?2:0,
			i==0x80||i==3?0xee:0x8e,addr>>16,addr>>32,0};
	}
	asm volatile("lidt %0"::"m"((struct descriptor_pointer){sizeof(s->idt)-1,(uintn_t)idt}):"memory");
	x86_write_msr(0xc0000101,(uintn_t)&s->entry);
	x86_write_msr(0xc0000102,0);
	x86_write_msr(0xc0000080,x86_read_msr(0xc0000080)|1);
	x86_write_msr(0xc0000081,((uint64_t)0x13<<48)|((uint64_t)8<<32));
	x86_write_msr(0xc0000082,(uintn_t)x86_syscall_entry);
	x86_write_msr(0xc0000084,BIT(8)|BIT(9)|BIT(10)|BIT(14)|BIT(18));
}

static void x86_user_trap_signal_info(const cpu_context_x86_64*r,
	int*sig,int*code,uint64_t*address){
	*sig=r->vector==0?SIGFPE:r->vector==6?SIGILL:SIGSEGV;
	*code=1;
	*address=r->cr2;
	if(r->vector==1)*address=0;
	if(r->vector==3){
		*sig=SIGTRAP;
		*code=SI_KERNEL;
		*address=0;
	}
}

#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
void x86_user_trap_signal_test(uint64_t vector,
	int*sig,int*code,uint64_t*address){
	cpu_context_x86_64 frame={.vector=vector};
	x86_user_trap_signal_info(&frame,sig,code,address);
}

uint8_t x86_int3_gate_flags_test(void){
	return current_traps()->idt[3].flags;
}
#endif

void x86_trap_handler(cpu_context*ctx){
	cpu_context_x86_64*r=&ctx->x86_64;
	/* Shootdowns must also complete while a target holds an irqsave lock. */
	if(r->vector==2){x86_tlb_interrupt();return;}
	if(r->vector==14&&x86_tlb_test_fault(ctx))return;
	struct trap_cpu*s=current_traps();
	bool user=(r->cs&3)==3;
	bool user_sync=user&&(
		(r->vector<32&&r->vector!=1&&r->vector!=8&&r->vector!=18)||
		r->vector==0x80
	);
	task*t=task_current();
	PANIC_IF(ctx->arch!=ARCH_X86_64||ctx->size!=X86_CONTEXT_SIZE||
		((uintn_t)r->fx&15),"invalid x86 trap frame");
	if(r->vector==0xf8&&s->test_outer&&!user){
		PANIC_IF(!t||(uintn_t)ctx<(uintn_t)t->stack+PAGE_SIZE||
			(uintn_t)ctx+X86_TRAP_SIZE>(uintn_t)s->test_outer,"nested x86 frame overlaps outer frame");
		s->test_nested=true;
		return;
	}
	if(user&&t)t->user_frame=ctx;
	/* SYSCALL and synchronous faults clear IF on entry.  Once the frame is
	 * saved this is normal task context; external IRQ vectors stay masked for
	 * their handler. */
	if(user_sync){
		arch_local_irq_enable();
	}
	if(user&&r->vector==0x80&&!s->context_tested){
		s->context_tested=true;
		if(cmdline_lookup("x86_context_selftest")>=0){
			uint8_t saved[X86_CONTEXT_FRAME_SIZE];
			memcpy(saved,ctx,sizeof(saved));
			s->test_outer=ctx;
			asm volatile("int $0xf8":::"memory");
			s->test_outer=NULL;
			PANIC_IF(!s->test_nested||memcmp(saved,ctx,sizeof(saved)),"nested x86 trap corrupted context");
			log_debug("x86 context selftest: nested trap preserved %u-byte user frame",X86_CONTEXT_FRAME_SIZE);
		}
	}
	syscall_result result=SYSCALL_NOT_HANDLED;
	if(r->vector>=32&&r->vector!=0x80)x86_irq_vector(ctx);
	else if((result=syscall_handle(ctx))==SYSCALL_NOT_HANDLED&&!mm_handle_fault(ctx)){
		if(user){
			int signal,code;
			uint64_t address;
			x86_user_trap_signal_info(r,&signal,&code,&address);
			signal_raise(signal,code,address);
		}else{
			log_error("RSP %llx RBP %llx RDI %llx RSI %llx RBX %llx",r->rsp,r->rbp,r->rdi,r->rsi,r->rbx);
			uintn_t frames[16];
			int count=stack_backtrace_context(ctx,0,frames,sizeof(frames));
			for(int i=0;i<count;i++)log_error("frame %d: %llx",i,frames[i]);
			panic("x86 exception %llu error 0x%llx RIP 0x%llx CR2 0x%llx",
				r->vector,r->error,r->rip,r->cr2);
		}
	}
	if(!user)return;
	/* Keep the final scheduler and signal checks masked around the iret frame. */
	bool unsafe_sync=r->vector==1||r->vector==8||r->vector==18;
	bool irq_window=!unsafe_sync;
	bool resume_allowed=result!=SYSCALL_REJECTED;
	bool resume_pending=resume_allowed;
	bool resume_retry_pending=false;
	bool checkpoint_pending=result==SYSCALL_REJECTED;
	arch_local_irq_disable();
	for(;;){
		t=task_current();
		if(t&&t->need_resched){
			task*before=t;
			uint64_t switches=before?before->switches:0;
			if(irq_window)arch_local_irq_enable();
			t=task_current();
			if(t&&t->need_resched){
				t->need_resched=false;
				schedule();
			}
			if(irq_window)arch_local_irq_disable();
			t=task_current();
			/* Do not replay a callback staged before a no-op schedule. */
			if(t!=before||(t&&t->switches!=switches)){
				resume_pending=resume_allowed;
				checkpoint_pending=result==SYSCALL_REJECTED;
			}
			continue;
		}
		if(resume_pending){
			task*before=t;
			uint64_t switches=before?before->switches:0;
			if(irq_window)arch_local_irq_enable();
			if(resume_retry_pending)exec_task_resume_retry(task_current(),ctx);
			else exec_task_resume(task_current(),ctx);
			if(irq_window)arch_local_irq_disable();
			resume_pending=false;
			resume_retry_pending=true;
			t=task_current();
			if(t!=before||(t&&t->switches!=switches)){
				resume_pending=resume_allowed;
				checkpoint_pending=result==SYSCALL_REJECTED;
				continue;
			}
		}else if(checkpoint_pending){
			task*before=t;
			uint64_t switches=before?before->switches:0;
			if(irq_window)arch_local_irq_enable();
			sched_handoff_checkpoint();
			if(irq_window)arch_local_irq_disable();
			checkpoint_pending=false;
			t=task_current();
			if(t!=before||(t&&t->switches!=switches)){
				resume_pending=resume_allowed;
				checkpoint_pending=result==SYSCALL_REJECTED;
				resume_retry_pending=false;
				continue;
			}
		}
		t=task_current();
		if(t&&t->need_resched){
			continue;
		}
		if(t&&signal_pending(t)){
			task*before=t;
			uint64_t switches=before->switches;
			bool delivered;
			if(irq_window)arch_local_irq_enable();
			delivered=signal_deliver(ctx);
			if(irq_window)arch_local_irq_disable();
			t=task_current();
			if(t!=before||(t&&t->switches!=switches)){
				resume_pending=resume_allowed;
				checkpoint_pending=result==SYSCALL_REJECTED;
				continue;
			}
			if(!delivered&&signal_pending(t))break;
			continue;
		}
		break;
	}
	signal_restore_deferred_mask(task_current());
	syscall_restart_finish(task_current(),ctx);
	if(r->rip<VIRT_USER_START||r->rip>=VIRT_USER_END||
		r->rsp<VIRT_USER_START||r->rsp>=VIRT_USER_END)task_exit_signal(SIGSEGV);
	r->cs=0x23,r->ss=0x1b;
	r->rflags=(r->rflags&0xcd5)|0x202;
}
