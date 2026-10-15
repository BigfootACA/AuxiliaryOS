/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"vmm.h"
#include<sys/ioctl.h>
#include<signal.h>
#include<unistd.h>
#include<errno.h>
#include<stdio.h>

static void interrupt_worker(int signal){
	(void)signal;
}

void vmm_stop(vmm_machine*machine,vmm_terminal_state reason){
	vmm_terminal_state expected=VMM_RUNNING;
	if(!__atomic_compare_exchange_n(&machine->terminal,&expected,reason,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return;
	for(unsigned id=0;id<machine->thread_count;id++){
		vmm_cpu*cpu=&machine->cpus[id];
		__atomic_store_n(&cpu->run->immediate_exit,1,__ATOMIC_RELEASE);
		pthread_kill(cpu->thread,SIGUSR1);
	}
}

static void*run_cpu(void*argument){
	vmm_cpu*cpu=argument;
	vmm_machine*machine=cpu->machine;
	while(!__atomic_load_n(&machine->started,__ATOMIC_ACQUIRE))usleep(1000);
	struct kvm_run*run=cpu->run;
	while(__atomic_load_n(&machine->terminal,__ATOMIC_ACQUIRE)==VMM_RUNNING){
		if(ioctl(cpu->fd,KVM_RUN,0)){
			if(errno==EINTR)continue;
			fprintf(stderr,"KVM_RUN CPU%u failed: errno%d\n",cpu->id,errno);
			break;
		}
		if(__atomic_load_n(&machine->terminal,__ATOMIC_ACQUIRE)!=VMM_RUNNING)return NULL;
		if(run->exit_reason==KVM_EXIT_MMIO){
			if(!vmm_uart(machine,run))continue;
			fprintf(
				stderr,"Unhandled MMIO CPU%u: 0x%llx len%u write%u\n",cpu->id,
				(unsigned long long)run->mmio.phys_addr,run->mmio.len,run->mmio.is_write
			);
			break;
		}
		if(run->exit_reason==KVM_EXIT_SYSTEM_EVENT&&run->system_event.type==KVM_SYSTEM_EVENT_SHUTDOWN){
			vmm_stop(machine,VMM_SHUTDOWN);
			return NULL;
		}
		fprintf(
			stderr,"Linux exit%u CPU%u ESR0x%llx FAR0x%llx HPFAR0x%llx PC0x%llx\n",run->exit_reason,cpu->id,
			(unsigned long long)run->internal.data[1],(unsigned long long)run->internal.data[2],
			(unsigned long long)run->internal.data[3],(unsigned long long)vmm_get(cpu->fd,CORE(regs.pc))
		);
		break;
	}
	vmm_stop(machine,VMM_FAILED);
	return NULL;
}

int vmm_run(vmm_machine*machine){
	struct sigaction action={.sa_handler=interrupt_worker},previous;
	sigemptyset(&action.sa_mask);
	if(sigaction(SIGUSR1,&action,&previous))return -1;
	if(vmm_uart_start(machine)){
		sigaction(SIGUSR1,&previous,NULL);
		return -1;
	}
	for(unsigned id=0;id<machine->cpu_count;id++){
		vmm_cpu*cpu=&machine->cpus[id];
		int result=pthread_create(&cpu->thread,NULL,run_cpu,cpu);
		if(result){
			errno=result;
			vmm_stop(machine,VMM_FAILED);
			break;
		}
		machine->thread_count++;
	}
	__atomic_store_n(&machine->started,true,__ATOMIC_RELEASE);
	for(unsigned id=0;id<machine->thread_count;id++)if(pthread_join(machine->cpus[id].thread,NULL)){
		/* Never unmap a run page while a worker may still own KVM_RUN. */
		fputs("FAIL: VMM worker join failed\n",stderr);
		_exit(1);
	}
	vmm_uart_stop(machine);
	sigaction(SIGUSR1,&previous,NULL);
	if(machine->terminal!=VMM_SHUTDOWN){
		errno=EIO;
		return -1;
	}
	return 0;
}
