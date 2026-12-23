/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kvm-test.h"
#include<linux/psci.h>
#include<sys/mman.h>
#include<sys/ioctl.h>
#include<signal.h>
#include<pthread.h>
#include<unistd.h>
#include<errno.h>
#include<string.h>

typedef struct power_worker{
	int cpu;
	int result;
	int error;
	unsigned ready;
	unsigned done;
}power_worker;

typedef struct power_signal{
	pthread_t target;
	int result;
}power_signal;

static volatile sig_atomic_t interrupted;

static void signal_handler(int signal){
	(void)signal;
	interrupted=1;
}

static void*signal_worker(void*argument){
	power_signal*request=argument;
	usleep(100000);
	request->result=pthread_kill(request->target,SIGUSR1);
	return NULL;
}

static void interrupt_run(int cpu){
	interrupted=0;
	power_signal request={.target=pthread_self(),.result=-1};
	pthread_t thread;
	if(!check(!pthread_create(&thread,NULL,signal_worker,&request),"start power-wait signal sender"))return;
	int result=ioctl(cpu,KVM_RUN,0),error=errno;
	check(result<0&&error==EINTR&&interrupted,"signal interrupts a parked vCPU without executing the following instruction");
	check(!pthread_join(thread,NULL)&&!request.result,"join power-wait signal sender");
}

static void*run_worker(void*argument){
	power_worker*worker=argument;
	__atomic_store_n(&worker->ready,1,__ATOMIC_RELEASE);
	worker->result=ioctl(worker->cpu,KVM_RUN,0);
	worker->error=worker->result<0?errno:0;
	__atomic_store_n(&worker->done,1,__ATOMIC_RELEASE);
	return NULL;
}

static uint32_t power_state(int cpu){
	struct kvm_mp_state state={.mp_state=UINT32_MAX};
	check(!ioctl(cpu,KVM_GET_MP_STATE,&state),"get Linux MP state");
	return state.mp_state;
}

static bool set_power(int cpu,uint32_t power){
	struct kvm_mp_state state={.mp_state=power};
	return check(!ioctl(cpu,KVM_SET_MP_STATE,&state),"set Linux MP state");
}

static void entry(int cpu,char*code,uint64_t function,uint64_t a1,uint64_t a2,uint64_t a3){
	check(!set_reg(cpu,REG64(regs.pc),TEST_RAM+(code-kvm_guest_start)),"set power guest PC");
	check(!set_reg(cpu,REG64(regs.regs[0]),function),"set firmware function");
	check(!set_reg(cpu,REG64(regs.regs[1]),a1),"set firmware argument1");
	check(!set_reg(cpu,REG64(regs.regs[2]),a2),"set firmware argument2");
	check(!set_reg(cpu,REG64(regs.regs[3]),a3),"set firmware argument3");
	check(!set_reg(cpu,REG64(regs.regs[9]),TEST_MMIO),"set firmware result device");
}

static int64_t firmware(int cpu,struct kvm_run*run,char*code,uint64_t function,uint64_t a1,uint64_t a2,uint64_t a3){
	entry(cpu,code,function,a1,a2,a3);
	if(!mmio(cpu,run,TEST_MMIO,8,true))return INT64_MIN;
	int64_t result;
	memcpy(&result,run->mmio.data,sizeof(result));
	check(
		!get_reg(cpu,REG64(regs.regs[1]))&&!get_reg(cpu,REG64(regs.regs[2]))&&!get_reg(cpu,REG64(regs.regs[3])),
		"SMCCC result clears x1 through x3"
	);
	finish_pending(cpu,run);
	return result;
}

static void secondary_boot(int source,struct kvm_run*run,int target,struct kvm_run*target_run,uint64_t context){
	power_worker worker={.cpu=target,.result=-1};
	pthread_t thread;
	if(!check(!pthread_create(&thread,NULL,run_worker,&worker),"start a concurrently parked secondary KVM_RUN"))return;
	for(unsigned retry=0;retry<100&&!__atomic_load_n(&worker.ready,__ATOMIC_ACQUIRE);retry++)usleep(1000);
	usleep(20000);
	check(!__atomic_load_n(&worker.done,__ATOMIC_ACQUIRE),"POWER_OFF secondary waits instead of entering its zero PC");
	uint64_t address=TEST_RAM+(kvm_guest_secondary-kvm_guest_start);
	check(
		firmware(source,run,kvm_guest_hvc,PSCI_0_2_FN64_CPU_ON,3,address,context)==PSCI_RET_SUCCESS,
		"PSCI CPU_ON wakes another thread holding the target execution mutex"
	);
	for(unsigned retry=0;retry<100&&!__atomic_load_n(&worker.done,__ATOMIC_ACQUIRE);retry++)usleep(10000);
	if(!__atomic_load_n(&worker.done,__ATOMIC_ACQUIRE))pthread_kill(thread,SIGUSR1);
	check(!pthread_join(thread,NULL),"join started secondary execution thread");
	if(!check(worker.result==0&&target_run->exit_reason==KVM_EXIT_MMIO,"secondary reaches its real bootstrap MMIO"))return;
	uint64_t result;
	memcpy(&result,target_run->mmio.data,sizeof(result));
	check(result==context,"CPU_ON installs the requested entry and full-width x0 context");
	check(get_reg(target,REG64(regs.regs[17]))==0,"CPU_ON resets stale general registers");
	finish_pending(target,target_run);
	if(mmio(target,target_run,TEST_MMIO+8,8,true)){
		memcpy(&result,target_run->mmio.data,sizeof(result));
		check((result&UINT64_C(0xff00ffffff))==3,"secondary observes its assigned MPIDR affinity");
	}
	finish_pending(target,target_run);
	interrupt_run(target);
	check(power_state(target)==KVM_MP_STATE_STOPPED,"guest CPU_OFF parks its own vCPU");
}

void kvm_power_tests(int device,uint8_t*ram){
	int vm=-1,cpu=-1,target=-1,legacy=-1,uninitialized=-1;
	struct kvm_run*run=MAP_FAILED,*target_run=MAP_FAILED,*legacy_run=MAP_FAILED;
	struct sigaction action={.sa_handler=signal_handler},previous;
	sigemptyset(&action.sa_mask);
	if(!check(!sigaction(SIGUSR1,&action,&previous),"install power-wait signal handler"))return;
	vm=ioctl(device,KVM_CREATE_VM,0);
	if(!check(vm>=0,"create an independent SMP firmware VM"))goto done;
	check(ioctl(vm,KVM_CHECK_EXTENSION,KVM_CAP_MP_STATE)==1,"advertise implemented MP state support");
	check(ioctl(vm,KVM_CHECK_EXTENSION,KVM_CAP_ARM_PSCI_0_2)==1,"advertise implemented PSCI0.2 support");
	check(ioctl(vm,KVM_CHECK_EXTENSION,KVM_CAP_IRQCHIP)==1,"advertise the implemented virtual GIC device interface");
	struct kvm_userspace_memory_region region={.slot=0,.guest_phys_addr=TEST_RAM,.memory_size=2*TEST_PAGE,.userspace_addr=(uintptr_t)ram};
	if(!check(!ioctl(vm,KVM_SET_USER_MEMORY_REGION,&region),"register SMP guest code RAM"))goto done;
	cpu=ioctl(vm,KVM_CREATE_VCPU,0);
	target=ioctl(vm,KVM_CREATE_VCPU,3);
	legacy=ioctl(vm,KVM_CREATE_VCPU,5);
	uninitialized=ioctl(vm,KVM_CREATE_VCPU,4);
	if(!check(cpu>=0&&target>=0&&legacy>=0&&uninitialized>=0,"create primary, secondary, legacy and uninitialized vCPUs"))goto done;
	struct kvm_vcpu_init init={.target=KVM_ARM_TARGET_GENERIC_V8,.features={1U<<KVM_ARM_VCPU_PSCI_0_2}};
	if(!check(!ioctl(cpu,KVM_ARM_VCPU_INIT,&init),"initialize PSCI0.2 primary"))goto done;
	init.features[0]|=1U<<KVM_ARM_VCPU_POWER_OFF;
	if(!check(!ioctl(target,KVM_ARM_VCPU_INIT,&init),"initialize powered-off PSCI0.2 secondary"))goto done;
	init.features[0]=0;
	if(!check(!ioctl(legacy,KVM_ARM_VCPU_INIT,&init),"initialize legacy PSCI0.1 vCPU"))goto done;
	check(ioctl(cpu,KVM_ARM_VCPU_INIT,&init)<0&&errno==EINVAL,"reject changing initialized CPU features");
	init.features[0]=1U<<KVM_ARM_VCPU_PMU_V3;
	check(ioctl(cpu,KVM_ARM_VCPU_INIT,&init)<0&&errno==ENOENT,"reject unsupported initialization features");
	check(power_state(cpu)==KVM_MP_STATE_RUNNABLE&&power_state(target)==KVM_MP_STATE_STOPPED,"POWER_OFF controls the initial MP state");
	struct kvm_mp_state invalid={.mp_state=KVM_MP_STATE_HALTED};
	check(ioctl(cpu,KVM_SET_MP_STATE,&invalid)<0&&errno==EINVAL,"reject ARM-inapplicable MP states");
	check(ioctl(cpu,KVM_GET_MP_STATE,(void*)1)<0&&errno==EFAULT,"bad MP state output pointer is EFAULT");
	check(ioctl(cpu,KVM_SET_MP_STATE,(void*)1)<0&&errno==EFAULT,"bad MP state input pointer is EFAULT");
	set_power(target,KVM_MP_STATE_SUSPENDED);
	check(power_state(target)==KVM_MP_STATE_SUSPENDED,"preserve the userspace suspended MP state");
	set_power(target,KVM_MP_STATE_STOPPED);
	run=mmap(NULL,TEST_PAGE,PROT_READ|PROT_WRITE,MAP_SHARED,cpu,0);
	target_run=mmap(NULL,TEST_PAGE,PROT_READ|PROT_WRITE,MAP_SHARED,target,0);
	legacy_run=mmap(NULL,TEST_PAGE,PROT_READ|PROT_WRITE,MAP_SHARED,legacy,0);
	if(!check(run!=MAP_FAILED&&target_run!=MAP_FAILED&&legacy_run!=MAP_FAILED,"map independent SMP run pages"))goto done;
	check(firmware(cpu,run,kvm_guest_hvc,PSCI_0_2_FN_PSCI_VERSION,0,0,0)==PSCI_VERSION(0,2),"real HVC reports PSCI0.2");
	check(firmware(cpu,run,kvm_guest_smc,PSCI_0_2_FN_PSCI_VERSION,0,0,0)==PSCI_VERSION(0,2),"trapped SMC returns once at the next instruction");
	check(firmware(cpu,run,kvm_guest_bad_hvc,PSCI_0_2_FN_PSCI_VERSION,0,0,0)==PSCI_RET_NOT_SUPPORTED,"nonzero HVC immediate cannot invoke firmware");
	check(firmware(cpu,run,kvm_guest_hvc,PSCI_1_0_FN_PSCI_FEATURES,0,0,0)==PSCI_RET_NOT_SUPPORTED,"PSCI0.2 does not falsely report PSCI1 features");
	check(firmware(cpu,run,kvm_guest_hvc,PSCI_0_2_FN_MIGRATE_INFO_TYPE,0,0,0)==PSCI_0_2_TOS_MP,"guest has no migratable trusted OS");
	check(firmware(cpu,run,kvm_guest_hvc,PSCI_0_2_FN64_AFFINITY_INFO,3,0,0)==PSCI_0_2_AFFINITY_LEVEL_OFF,"query secondary powered-off affinity");
	check(firmware(cpu,run,kvm_guest_hvc,PSCI_0_2_FN64_AFFINITY_INFO,3,1,0)==PSCI_0_2_AFFINITY_LEVEL_ON,"aggregate a cluster with a running primary");
	check(firmware(cpu,run,kvm_guest_hvc,PSCI_0_2_FN64_AFFINITY_INFO,3,4,0)==PSCI_RET_INVALID_PARAMS,"reject invalid affinity levels");
	check(firmware(cpu,run,kvm_guest_hvc,PSCI_0_2_FN64_AFFINITY_INFO,UINT64_C(1)<<24,0,0)==PSCI_RET_INVALID_PARAMS,"reject reserved affinity bits");
	check(firmware(cpu,run,kvm_guest_hvc,PSCI_0_2_FN64_CPU_ON,4,TEST_RAM,0)==PSCI_RET_INVALID_PARAMS,"reject uninitialized target vCPUs");
	check(firmware(cpu,run,kvm_guest_hvc,PSCI_0_2_FN64_CPU_ON,0,TEST_RAM,0)==PSCI_RET_ALREADY_ON,"running CPU_ON target reports ALREADY_ON");
	check(firmware(cpu,run,kvm_guest_hvc,PSCI_0_2_FN64_CPU_ON,3,TEST_RAM+1,0)==PSCI_RET_INVALID_ADDRESS,"reject unaligned AArch64 reset entry");
	check(!set_reg(target,REG64(regs.regs[17]),0xfeed),"seed stale secondary register state");
	secondary_boot(cpu,run,target,target_run,UINT64_C(0x123456789abcdef0));
	uint64_t wide_entry=UINT64_C(0x100000000)+TEST_RAM+(kvm_guest_secondary-kvm_guest_start);
	check(
		firmware(cpu,run,kvm_guest_hvc,PSCI_0_2_FN_CPU_ON,UINT64_C(0x100000003),wide_entry,UINT64_C(0x100000055))==PSCI_RET_SUCCESS,
		"32-bit CPU_ON narrows affinity, entry and context arguments"
	);
	if(mmio(target,target_run,TEST_MMIO,8,true)){
		uint64_t result;
		memcpy(&result,target_run->mmio.data,sizeof(result));
		check(result==0x55,"32-bit CPU_ON actually enters the narrowed PC with narrowed x0");
	}
	set_power(target,KVM_MP_STATE_STOPPED);
	check(
		firmware(legacy,legacy_run,kvm_guest_hvc,PSCI_0_2_FN_PSCI_VERSION,0,0,0)==PSCI_RET_NOT_SUPPORTED,
		"legacy vCPU does not silently enable PSCI0.2"
	);
	check(
		firmware(legacy,legacy_run,kvm_guest_hvc,KVM_PSCI_FN_CPU_ON,5,TEST_RAM,0)==PSCI_RET_INVALID_PARAMS,
		"legacy CPU_ON uses its historical already-on error"
	);
	uint64_t secondary_entry=TEST_RAM+(kvm_guest_secondary-kvm_guest_start);
	check(
		firmware(legacy,legacy_run,kvm_guest_hvc,KVM_PSCI_FN_CPU_ON,3,secondary_entry,0x777)==PSCI_RET_SUCCESS,
		"legacy CPU_ON starts a stopped secondary"
	);
	if(mmio(target,target_run,TEST_MMIO,8,true)){
		uint64_t result;
		memcpy(&result,target_run->mmio.data,sizeof(result));
		check(result==0x777,"queued CPU_ON resets the previous pending MMIO context");
	}
	finish_pending(target,target_run);
	entry(cpu,kvm_guest_wfi,0xaaa,0,0,0);
	interrupt_run(cpu);
	check(power_state(cpu)==KVM_MP_STATE_RUNNABLE,"WFI preserves the runnable MP state");
	check(get_reg(cpu,REG64(regs.pc))==TEST_RAM+(kvm_guest_wfi-kvm_guest_start)+4,"WFI advances PC exactly once before blocking");
	set_power(cpu,KVM_MP_STATE_RUNNABLE);
	mmio(cpu,run,TEST_MMIO,8,true);
	finish_pending(cpu,run);
	entry(cpu,kvm_guest_wfe,0xbbb,0,0,0);
	mmio(cpu,run,TEST_MMIO,8,true);
	finish_pending(cpu,run);
	entry(cpu,kvm_guest_hvc,PSCI_0_2_FN64_CPU_SUSPEND,0,0,0);
	interrupt_run(cpu);
	check(get_reg(cpu,REG64(regs.regs[0]))==PSCI_RET_SUCCESS,"CPU_SUSPEND standby preserves its success return");
	set_power(cpu,KVM_MP_STATE_RUNNABLE);
	mmio(cpu,run,TEST_MMIO,8,true);
	finish_pending(cpu,run);
	for(unsigned which=0;which<2;which++){
		uint64_t function=which?PSCI_0_2_FN_SYSTEM_RESET:PSCI_0_2_FN_SYSTEM_OFF;
		entry(cpu,which?kvm_guest_smc:kvm_guest_hvc,function,0,0,0);
		check(!ioctl(cpu,KVM_RUN,0)&&run->exit_reason==KVM_EXIT_SYSTEM_EVENT,"system power call exits to the VMM");
		check(
			run->system_event.type==(which?KVM_SYSTEM_EVENT_RESET:KVM_SYSTEM_EVENT_SHUTDOWN)&&
			run->system_event.ndata==1&&!run->system_event.data[0],"system event has standard type, count and flags"
		);
		check(
			power_state(cpu)==KVM_MP_STATE_STOPPED&&power_state(target)==KVM_MP_STATE_STOPPED&&
			power_state(legacy)==KVM_MP_STATE_STOPPED,"system events stop every vCPU in this VM"
		);
		check(get_reg(cpu,REG64(regs.regs[0]))==(uint64_t)(int64_t)PSCI_RET_INTERNAL_FAILURE,"resuming a completed reset cannot see success");
		check(ioctl(device,KVM_GET_API_VERSION,0)==KVM_API_VERSION,"guest system event leaves the host alive");
		set_power(cpu,KVM_MP_STATE_RUNNABLE);
		entry(cpu,which?kvm_guest_smc:kvm_guest_hvc,function,0,0,0);
		check(
			!ioctl(cpu,KVM_RUN,0)&&run->exit_reason==KVM_EXIT_SYSTEM_EVENT&&power_state(cpu)==KVM_MP_STATE_STOPPED,
			"a system event right after another one still exits to the VMM"
		);
		interrupt_run(cpu);
		set_power(cpu,KVM_MP_STATE_RUNNABLE);
	}
done:
	if(legacy_run!=MAP_FAILED)munmap(legacy_run,TEST_PAGE);
	if(target_run!=MAP_FAILED)munmap(target_run,TEST_PAGE);
	if(run!=MAP_FAILED)munmap(run,TEST_PAGE);
	if(uninitialized>=0)close(uninitialized);
	if(legacy>=0)close(legacy);
	if(target>=0)close(target);
	if(cpu>=0)close(cpu);
	if(vm>=0)close(vm);
	sigaction(SIGUSR1,&previous,NULL);
}
