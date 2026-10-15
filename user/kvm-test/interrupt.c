/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kvm-test.h"
#include<sys/ioctl.h>
#include<sys/mman.h>
#include<pthread.h>
#include<signal.h>
#include<unistd.h>
#include<errno.h>
#include<time.h>
#include<string.h>

#define IRQ_RESULT (TEST_MMIO+0x80)
#define COUNT_WINDOW UINT64_C(1000000000)

typedef struct line_sender{
	int vm;
	unsigned id;
	unsigned line;
	int result;
	pthread_t target;
	bool signal;
}line_sender;

static volatile sig_atomic_t signalled;
static struct kvm_run*volatile signal_run;

static void signal_handler(int signal){
	(void)signal;
	signalled=1;
	if(signal_run)__atomic_store_n(&signal_run->immediate_exit,1,__ATOMIC_RELEASE);
}

static int line(int vm,unsigned id,unsigned number,uint32_t level){
	struct kvm_irq_level request={
		.irq=((id&KVM_ARM_IRQ_VCPU_MASK)<<KVM_ARM_IRQ_VCPU_SHIFT)|
			((id>>8)<<KVM_ARM_IRQ_VCPU2_SHIFT)|number,
		.level=level,
	};
	return ioctl(vm,KVM_IRQ_LINE,&request);
}

static void*send_line(void*argument){
	line_sender*request=argument;
	usleep(30000);
	request->result=line(request->vm,request->id,request->line,1);
	if(request->signal){
		usleep(30000);
		pthread_kill(request->target,SIGUSR2);
	}
	return NULL;
}

static uint64_t milliseconds(void){
	struct timespec time;
	if(clock_gettime(CLOCK_MONOTONIC,&time))return 0;
	return (uint64_t)time.tv_sec*1000+time.tv_nsec/1000000;
}

static uint64_t value(struct kvm_run*run){
	uint64_t result;
	memcpy(&result,run->mmio.data,sizeof(result));
	return result;
}

static void entry(int cpu,char*code){
	check(!set_reg(cpu,REG64(regs.pc),TEST_RAM+(code-kvm_guest_start)),"set interrupt fixture PC");
	check(!set_reg(cpu,REG64(regs.pstate),0x3c5),"start interrupt fixture with DAIF masked");
	check(!set_reg(cpu,REG64(sp_el1),TEST_RAM+2*TEST_PAGE),"set guest exception stack");
	check(!set_reg(cpu,REG64(regs.regs[9]),TEST_MMIO),"set interrupt fixture MMIO endpoint");
}

/* Timer transitions can return EINTR before a later device MMIO. */
static bool next_mmio(int cpu,struct kvm_run*run,uint64_t address){
	for(unsigned retry=0;retry<64;retry++){
		int result=ioctl(cpu,KVM_RUN,0);
		if(result<0&&errno==EINTR)continue;
		if(!check(!result&&run->exit_reason==KVM_EXIT_MMIO,"guest reaches real interrupt-test MMIO"))return false;
		return check(run->mmio.phys_addr==address&&run->mmio.is_write&&run->mmio.len==8,"interrupt-test MMIO metadata");
	}
	return check(false,"interrupt-test exits make forward progress");
}

static void input_test(int vm,int cpu,unsigned id,struct kvm_run*run,unsigned input,char*code,bool suspended){
	entry(cpu,code);
	if(suspended){
		struct kvm_mp_state state={.mp_state=KVM_MP_STATE_SUSPENDED};
		check(!ioctl(cpu,KVM_SET_MP_STATE,&state),"suspend vCPU before asynchronous wakeup");
	}
	line_sender request={.vm=vm,.id=id,.line=input,.result=-1};
	pthread_t sender;
	if(!check(!pthread_create(&sender,NULL,send_line,&request),"start asynchronous virtual interrupt source"))return;
	bool masked=code==kvm_guest_irq_masked;
	bool got=next_mmio(cpu,run,masked?TEST_MMIO:IRQ_RESULT);
	check(!pthread_join(sender,NULL)&&!request.result,"IRQ_LINE completes while target holds its execution mutex");
	check(!line(vm,id,input,0),"deassert virtual CPU input");
	if(!got)return;
	check(value(run)==(masked?0x72:input==KVM_ARM_IRQ_CPU_IRQ?1:2),"actual IRQ/FIQ vector or masked-WFI continuation");
	if(!masked){
		uint64_t saved=get_reg(cpu,ARM64_SYS_REG(3,0,4,0,0));
		check(!(saved&0xc0),"exception SPSR records the unmasked guest context");
		if(code==kvm_guest_irq_wait)
			check(get_reg(cpu,ARM64_SYS_REG(3,0,4,0,1))==TEST_RAM+(kvm_guest_irq_after-kvm_guest_start),"IRQ ELR follows the trapped WFI");
		else check(get_reg(cpu,REG64(regs.regs[23]))>0,"asynchronous interrupt preempts a genuinely running guest loop");
	}
	finish_pending(cpu,run);
	if(code==kvm_guest_irq_wait){
		if(next_mmio(cpu,run,TEST_MMIO))check(value(run)==0x71,"ERET resumes the interrupted EL1 continuation");
		finish_pending(cpu,run);
	}
	if(suspended){
		struct kvm_mp_state state={0};
		check(!ioctl(cpu,KVM_GET_MP_STATE,&state)&&state.mp_state==KVM_MP_STATE_RUNNABLE,"an interrupt wakes userspace-suspended vCPUs");
	}
}

static void timer_test(int vm,int cpu,struct kvm_run*run,bool virtual){
	entry(cpu,virtual?kvm_guest_vtimer:kvm_guest_ptimer);
	uint64_t started=milliseconds();
	int result=ioctl(cpu,KVM_RUN,0),error=errno;
	uint64_t elapsed=milliseconds()-started;
	unsigned bit=virtual?KVM_ARM_DEV_EL1_VTIMER:KVM_ARM_DEV_EL1_PTIMER;
	check(result<0&&error==EINTR&&run->exit_reason==KVM_EXIT_INTR,"timer output transition returns to the VMM");
	check(run->s.regs.device_irq_level==bit,"run page reports the correct physical or virtual timer output");
	check(elapsed>=20&&elapsed<1000,"WFI waits for the programmed timer deadline");
	/* The shared bitmap is output, never trusted notification state. */
	run->s.regs.device_irq_level=0;
	check(!line(vm,0,KVM_ARM_IRQ_CPU_IRQ,1),"userspace interrupt controller forwards timer to IRQ input");
	if(next_mmio(cpu,run,IRQ_RESULT))check(value(run)==1,"timer forwarding enters a real EL1 IRQ handler");
	check(!run->s.regs.device_irq_level,"timer deassertion is reported on a subsequent exit");
	check(!line(vm,0,KVM_ARM_IRQ_CPU_IRQ,0),"deassert forwarded timer IRQ");
	finish_pending(cpu,run);
	if(next_mmio(cpu,run,TEST_MMIO))check(value(run)==(virtual?0x73:0x74),"timer handler returns through ERET");
	finish_pending(cpu,run);
}

static void timer_registers(int cpu,int other,struct kvm_run*run){
	const uint64_t virtual_base=UINT64_C(0x100000000),physical_base=UINT64_C(0x80000000);
	check(!set_reg(cpu,KVM_REG_ARM_TIMER_CNT,virtual_base),"set shared VM virtual-counter domain");
	check(!set_reg(cpu,KVM_REG_ARM_PTIMER_CNT,physical_base),"set emulated physical-counter domain on ARMv8.0");
	uint64_t count=get_reg(other,KVM_REG_ARM_TIMER_CNT);
	check(count>=virtual_base&&count-virtual_base<COUNT_WINDOW,"other vCPU shares virtual counter offset");
	entry(other,kvm_guest_counters);
	struct kvm_run*other_run=mmap(NULL,TEST_PAGE,PROT_READ|PROT_WRITE,MAP_SHARED,other,0);
	if(check(other_run!=MAP_FAILED,"map second counter-domain run page")){
		if(next_mmio(other,other_run,TEST_MMIO)){
			count=value(other_run);
			check(count>=physical_base&&count-physical_base<COUNT_WINDOW,"real guest CNTPCT reads the emulated offset domain");
		}
		finish_pending(other,other_run);
		if(next_mmio(other,other_run,TEST_MMIO+8)){
			count=value(other_run);
			check(count>=virtual_base&&count-virtual_base<COUNT_WINDOW,"real guest CNTVCT uses native CNTVOFF with shared VM offset");
		}
		finish_pending(other,other_run);
		if(next_mmio(other,other_run,TEST_MMIO+16))check(value(other_run)>0,"guest counter frequency remains available");
		finish_pending(other,other_run);
		munmap(other_run,TEST_PAGE);
	}
	for(unsigned which=0;which<2;which++){
		uint64_t ctl=which?KVM_REG_ARM_TIMER_CTL:KVM_REG_ARM_PTIMER_CTL;
		uint64_t compare=which?KVM_REG_ARM_TIMER_CVAL:KVM_REG_ARM_PTIMER_CVAL;
		check(!set_reg(cpu,compare,UINT64_MAX)&&!set_reg(cpu,ctl,7),"attempt to write ISTATUS on a masked future timer");
		check((get_reg(cpu,ctl)&7)==3,"ISTATUS ignores writes and reflects the actual compare condition");
		entry(cpu,which?kvm_guest_vtval:kvm_guest_ptval);
		if(next_mmio(cpu,run,TEST_MMIO))check((int32_t)value(run)<0,"TVAL uses a signed32-bit countdown");
		finish_pending(cpu,run);
		check((get_reg(cpu,ctl)&7)==7,"masked expired timer exposes ISTATUS without asserting its IRQ");
		check(!run->s.regs.device_irq_level,"masked timer output stays low");
		check(!set_reg(cpu,compare,0)&&!set_reg(cpu,ctl,1),"unmask an already expired timer");
		run->s.regs.device_irq_level=which?KVM_ARM_DEV_EL1_VTIMER:KVM_ARM_DEV_EL1_PTIMER;
		uint64_t pc=get_reg(cpu,REG64(regs.pc));
		check(ioctl(cpu,KVM_RUN,0)<0&&errno==EINTR,"timer output changes exit before executing another guest instruction");
		check(run->s.regs.device_irq_level==(which?KVM_ARM_DEV_EL1_VTIMER:KVM_ARM_DEV_EL1_PTIMER),"untrusted output bitmap cannot suppress timer notifications");
		check(get_reg(cpu,REG64(regs.pc))==pc,"notification preserves the guest PC");
		check(!set_reg(cpu,ctl,2),"disable a timer and ignore writable ISTATUS");
		check(ioctl(cpu,KVM_RUN,0)<0&&errno==EINTR&&!run->s.regs.device_irq_level,"deassertion exits before guest reentry");
	}
}

void kvm_interrupt_tests(int device,uint8_t*ram){
	int vm=-1,cpu=-1,other=-1;
	struct kvm_run*run=MAP_FAILED,*other_run=MAP_FAILED;
	vm=ioctl(device,KVM_CREATE_VM,0);
	if(!check(vm>=0,"create an independent interrupt and timer VM"))goto done;
	check(ioctl(vm,KVM_CHECK_EXTENSION,KVM_CAP_ARM_USER_IRQ)==1,"advertise standard userspace device IRQ reporting");
	check(ioctl(vm,KVM_CHECK_EXTENSION,KVM_CAP_ARM_IRQ_LINE_LAYOUT_2)==1,"advertise extended vCPU IRQ encoding");
	check(ioctl(vm,KVM_CHECK_EXTENSION,KVM_CAP_IRQCHIP)==1,"VGIC capability coexists with userspace IRQ support");
	struct kvm_userspace_memory_region memory={.slot=0,.guest_phys_addr=TEST_RAM,.memory_size=2*TEST_PAGE,.userspace_addr=(uintptr_t)ram};
	if(!check(!ioctl(vm,KVM_SET_USER_MEMORY_REGION,&memory),"register interrupt guest RAM"))goto done;
	cpu=ioctl(vm,KVM_CREATE_VCPU,0);
	other=ioctl(vm,KVM_CREATE_VCPU,256);
	if(!check(cpu>=0&&other>=0,"create low and extended-ID vCPUs"))goto done;
	struct kvm_vcpu_init init={.target=KVM_ARM_TARGET_GENERIC_V8};
	if(!check(!ioctl(cpu,KVM_ARM_VCPU_INIT,&init)&&!ioctl(other,KVM_ARM_VCPU_INIT,&init),"initialize interrupt vCPUs"))goto done;
	run=mmap(NULL,TEST_PAGE,PROT_READ|PROT_WRITE,MAP_SHARED,cpu,0);
	other_run=mmap(NULL,TEST_PAGE,PROT_READ|PROT_WRITE,MAP_SHARED,other,0);
	if(!check(run!=MAP_FAILED&&other_run!=MAP_FAILED,"map interrupt run pages"))goto done;
	check(ioctl(vm,KVM_IRQ_LINE,(void*)1)<0&&errno==EFAULT,"bad IRQ request pointer is EFAULT");
	check(line(vm,17,KVM_ARM_IRQ_CPU_IRQ,1)<0&&errno==EINVAL,"reject IRQ routing to an absent vCPU");
	check(line(vm,0,2,1)<0&&errno==EINVAL,"reject an invalid CPU input number");
	struct kvm_irq_level spi={.irq=(KVM_ARM_IRQ_TYPE_SPI<<KVM_ARM_IRQ_TYPE_SHIFT)|32,.level=1};
	check(ioctl(vm,KVM_IRQ_LINE,&spi)<0&&errno==ENXIO,"SPI requires a real in-kernel VGIC");
	spi.irq=(KVM_ARM_IRQ_TYPE_PPI<<KVM_ARM_IRQ_TYPE_SHIFT)|27;
	check(ioctl(vm,KVM_IRQ_LINE,&spi)<0&&errno==ENXIO,"PPI injection also requires a VGIC");
	input_test(vm,cpu,0,run,KVM_ARM_IRQ_CPU_IRQ,kvm_guest_irq_wait,false);
	input_test(vm,cpu,0,run,KVM_ARM_IRQ_CPU_FIQ,kvm_guest_irq_wait,false);
	input_test(vm,cpu,0,run,KVM_ARM_IRQ_CPU_IRQ,kvm_guest_irq_active,false);
	input_test(vm,other,256,other_run,KVM_ARM_IRQ_CPU_IRQ,kvm_guest_irq_wait,false);
	input_test(vm,cpu,0,run,KVM_ARM_IRQ_CPU_IRQ,kvm_guest_irq_masked,true);
	struct sigaction handler={.sa_handler=signal_handler},previous;
	sigemptyset(&handler.sa_mask);
	if(check(!sigaction(SIGUSR2,&handler,&previous),"install powered-off IRQ observation handler")){
		struct kvm_mp_state off={.mp_state=KVM_MP_STATE_STOPPED};
		check(!ioctl(cpu,KVM_SET_MP_STATE,&off),"stop vCPU before asserting its input");
		line_sender request={.vm=vm,.id=0,.line=KVM_ARM_IRQ_CPU_IRQ,.target=pthread_self(),.signal=true,.result=-1};
		pthread_t sender;
		signalled=0;
		signal_run=run;
		if(check(!pthread_create(&sender,NULL,send_line,&request),"start powered-off IRQ source")){
			check(ioctl(cpu,KVM_RUN,0)<0&&errno==EINTR&&signalled,"IRQ does not start a PSCI-powered-off vCPU");
			check(!pthread_join(sender,NULL)&&!request.result,"join powered-off IRQ source");
		}
		signal_run=NULL;
		__atomic_store_n(&run->immediate_exit,0,__ATOMIC_RELEASE);
		check(!ioctl(cpu,KVM_GET_MP_STATE,&off)&&off.mp_state==KVM_MP_STATE_STOPPED,"powered-off state survives IRQ assertion");
		check(!line(vm,0,KVM_ARM_IRQ_CPU_IRQ,0),"clear stopped vCPU IRQ input");
		off.mp_state=KVM_MP_STATE_RUNNABLE;
		check(!ioctl(cpu,KVM_SET_MP_STATE,&off),"restore primary runnable state");
		sigaction(SIGUSR2,&previous,NULL);
	}
	timer_test(vm,cpu,run,true);
	timer_test(vm,cpu,run,false);
	timer_registers(cpu,other,run);
	uint64_t sctlr=get_reg(cpu,ARM64_SYS_REG(3,0,1,0,0));
	check(!set_reg(cpu,ARM64_SYS_REG(3,0,1,0,0),sctlr|(UINT64_C(1)<<25)),"select big-endian guest data accesses");
	entry(cpu,kvm_guest_be_mmio);
	check(!ioctl(cpu,KVM_RUN,0)&&run->exit_reason==KVM_EXIT_MMIO&&!run->mmio.is_write,"big-endian guest performs a real MMIO read");
	const uint8_t bytes[]={1,2,3,4,5,6,7,8};
	memcpy(run->mmio.data,bytes,sizeof(bytes));
	finish_pending(cpu,run);
	check(get_reg(cpu,REG64(regs.regs[2]))==UINT64_C(0x0102030405060708),"MMIO read completion honors captured guest endianness");
	if(next_mmio(cpu,run,TEST_MMIO+8))check(!memcmp(run->mmio.data,bytes,sizeof(bytes)),"big-endian MMIO write exports actual bus bytes");
	finish_pending(cpu,run);
	check(!set_reg(cpu,ARM64_SYS_REG(3,0,1,0,0),sctlr),"restore little-endian guest accesses");
	struct kvm_mp_state stopped={.mp_state=KVM_MP_STATE_STOPPED};
	check(!ioctl(cpu,KVM_SET_MP_STATE,&stopped),"stop primary before observing an in-kernel timer output");
	uint64_t deadline=get_reg(cpu,KVM_REG_ARM_TIMER_CNT)+1000000;
	check(!set_reg(cpu,KVM_REG_ARM_TIMER_CVAL,deadline)&&!set_reg(cpu,KVM_REG_ARM_TIMER_CTL,1),"arm a powered-off vCPU timer");
	uint64_t pc=get_reg(cpu,REG64(regs.pc));
	check(
		ioctl(cpu,KVM_RUN,0)<0&&errno==EINTR&&run->s.regs.device_irq_level==KVM_ARM_DEV_EL1_VTIMER,
		"powered-off vCPU still reports timer output to userspace"
	);
	check(!ioctl(cpu,KVM_GET_MP_STATE,&stopped)&&stopped.mp_state==KVM_MP_STATE_STOPPED,"timer notification cannot power on the guest");
	check(get_reg(cpu,REG64(regs.pc))==pc,"powered-off timer notification preserves guest PC");
	check(!set_reg(cpu,KVM_REG_ARM_TIMER_CTL,0),"disable powered-off timer");
	check(ioctl(cpu,KVM_RUN,0)<0&&errno==EINTR&&!run->s.regs.device_irq_level,"powered-off timer deassertion is also reported");
	stopped.mp_state=KVM_MP_STATE_RUNNABLE;
	check(!ioctl(cpu,KVM_SET_MP_STATE,&stopped),"restore primary after powered-off timer observations");
done:
	if(other_run!=MAP_FAILED)munmap(other_run,TEST_PAGE);
	if(run!=MAP_FAILED)munmap(run,TEST_PAGE);
	if(other>=0)close(other);
	if(cpu>=0)close(cpu);
	if(vm>=0)close(vm);
}
