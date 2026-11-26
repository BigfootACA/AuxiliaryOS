/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"guest-machine-private.h"
#include<kernel/core/log.h>
#include<arch/arm64/emulated-cpu.h>
#include<reference/esr.h>

#define ARM64_GUEST_UNKNOWN_LOG_LIMIT 8U

static int irq_output(void*context,unsigned id,bool irq,bool fiq){
	arm64_guest_machine*machine=context;
	if(id)return EINVAL;
	int error=virt_vcpu_set_interrupt(machine->cpu,VIRT_CPU_IRQ,irq);
	return error?:virt_vcpu_set_interrupt(machine->cpu,VIRT_CPU_FIQ,fiq);
}

static int uart_irq(void*context,unsigned intid,bool level){
	return arm_vgic_set_level(((arm64_guest_machine*)context)->gic,0,intid,level);
}

static int validate_layout(virt_vm*vm,const arm64_guest_layout*layout){
	if(layout->uart_irq<32||layout->uart_irq>=1020||
		layout->physical_timer_irq<16||layout->physical_timer_irq>=32||
		layout->virtual_timer_irq<16||layout->virtual_timer_irq>=32||
		layout->physical_timer_irq==layout->virtual_timer_irq)return EINVAL;
	virt_memory_view*memory=virt_vm_memory(vm);
	unsigned bits=virt_memory_view_ipa_bits(memory);
	uint64_t bases[]={layout->distributor,layout->cpu_interface,layout->uart};
	const uint64_t sizes[]={0x10000,0x10000,0x1000};
	int error=0;
	for(unsigned i=0;!error&&i<ARRAY_SIZE(bases);i++){
		if(!bases[i]||(bases[i]&4095)||bases[i]>=(UINT64_C(1)<<bits)||
			sizes[i]>(UINT64_C(1)<<bits)-bases[i]){error=EINVAL;break;}
		for(unsigned j=0;j<i;j++)if(bases[i]<bases[j]+sizes[j]&&bases[j]<bases[i]+sizes[i])error=EINVAL;
		for(unsigned id=0;!error&&id<virt_memory_view_slot_count(memory);id++){
			virt_memory_slot slot;
			if(!virt_memory_view_slot(memory,id,&slot)&&slot.size&&
				bases[i]<slot.address+slot.size&&slot.address<bases[i]+sizes[i])error=EINVAL;
		}
	}
	virt_memory_view_unref(memory);
	return error;
}

static int serial_create(arm64_guest_machine*machine,file*input,file*output){
	const virt_device_type*type=virt_device_type_find("pl011",5);
	if(!type)return ENODEV;
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"backend");
	ipcbus_write_map_begin(&writer);
	if(output){
		if(input){ipcbus_write_key(&writer,"input");ipcbus_write_fd(&writer,0);}
		ipcbus_write_key(&writer,"output");ipcbus_write_fd(&writer,input?1:0);
	}else{
		ipcbus_write_key(&writer,"null");ipcbus_write_bool(&writer,true);
	}
	ipcbus_write_map_end(&writer);
	ipcbus_write_key(&writer,"options");
	ipcbus_write_map_begin(&writer);ipcbus_write_map_end(&writer);
	ipcbus_write_map_end(&writer);
	const void*data;
	size_t size;
	int error=ipcbus_writer_finish(&writer,&data,&size);
	file*files[]={input?:output,output};
	virt_device_open open={
		.vm=machine->vm,.id="console",.mmio_base=machine->layout.uart,.mmio_size=0x1000,
		.irq=machine->layout.uart_irq,.irq_flags=4,.files=files,.nfiles=input?2:1,
	};
	if(!error){
		open.request=ipcbus_view_root(data,size,NULL);
		error=type->create(&open,&machine->uart);
	}
	ipcbus_writer_fini(&writer);
	if(error)return error;
	virt_device*uart=machine->uart;
	uart->type=type;
	uart->core=machine->vm;
	uart->mmio_base=open.mmio_base;
	uart->mmio_size=open.mmio_size;
	uart->irq=open.irq;
	uart->irq_flags=open.irq_flags;
	uart->route_irq=uart_irq;
	uart->irq_context=machine;
	uart->state=VIRT_DEVICE_READY;
	spinlock_init(&uart->lock);
	return type->reset?type->reset(uart):0;
}

arm64_guest_machine*arm64_guest_machine_create(
	virt_vm*vm,virt_vcpu*cpu,const arm64_guest_layout*layout,file*input,file*output
){
	if(!vm||!cpu||!layout||virt_vcpu_vm(cpu)!=vm)EPRET(EINVAL);
	virt_engine_info info;
	int error=virt_vm_get_info(vm,&info);
	if(error)EPRET(error);
	if(!(info.features&VIRT_ENGINE_CPU_IRQ_LINES)||!info.max_budget_us)EPRET(ENOTSUP);
	if((error=validate_layout(vm,layout)))EPRET(error);
	arm64_guest_machine*machine=zalloc(sizeof(*machine));
	if(!machine)return NULL;
	machine->vm=virt_vm_ref(vm);
	machine->cpu=virt_vcpu_ref(cpu);
	machine->layout=*layout;
	machine->budget=MIN(info.max_budget_us,10000U);
	if(info.features&VIRT_ENGINE_ARM64_NATIVE_POU)machine->run_flags=VIRT_RUN_ARM64_NATIVE_POU;
	machine->model=arm64_guest_cpu_create(info.max_ipa_bits,false);
	machine->gic=arm_vgic_create(ARM_VGIC_V2,info.max_ipa_bits,irq_output,machine);
	if(!machine->model||!machine->gic){error=errno?:ENOMEM;goto fail;}
	arm64_native_state state;
	if((error=virt_vcpu_get_state(cpu,&state,sizeof(state))))goto fail;
	if((error=arm_vgic_attach_cpu(machine->gic,0,state.sys[NATIVE_MPIDR])))goto fail;
	uint64_t base=layout->distributor;
	if((error=arm_vgic_region(machine->gic,ARM_VGIC_DIST_REGION,&base,true)))goto fail;
	base=layout->cpu_interface;
	if((error=arm_vgic_region(machine->gic,ARM_VGIC_CPU_REGION,&base,true)))goto fail;
	if((error=arm_vgic_initialize(machine->gic)))goto fail;
	if((error=serial_create(machine,input,output)))goto fail;
	return machine;
fail:
	arm64_guest_machine_destroy(machine);
	EPRET(error);
}

void arm64_guest_machine_destroy(arm64_guest_machine*machine){
	if(!machine)return;
	if(machine->rejected_traps)log_warn("ARM64 guest rejected %u unknown HVC/SMC exits; %u warnings suppressed",
		machine->rejected_traps,
		machine->rejected_traps>ARM64_GUEST_UNKNOWN_LOG_LIMIT?
		machine->rejected_traps-ARM64_GUEST_UNKNOWN_LOG_LIMIT:0);
	if(machine->uart){
		machine->uart->type->destroy(machine->uart);
		free(machine->uart);
	}
	arm_vgic_destroy(machine->gic);
	arm64_guest_cpu_destroy(machine->model);
	virt_vcpu_unref(machine->cpu);
	virt_vm_unref(machine->vm);
	free(machine);
}

int arm64_guest_machine_start(arm64_guest_machine*machine,const arm64_emulated_pmu*pmu){
	machine->pmu=*pmu;
	arm64_native_debug*bank=&machine->debug_bank;
	bank->id=arm64_native_debug_id();
	int error=0;
	if(bank->id){
		error=virt_vcpu_set_state_group(machine->cpu,VIRT_STATE_GROUP_ARM64_DEBUG,bank,sizeof(*bank));
		if(error)bank->id=0;
		else arm64_guest_cpu_set_debug_id(machine->model,bank->id);
	}
	arm64_guest_cpu_set_pmu_id(machine->model,machine->pmu.available);
	return error==ENOTSUP?0:error;
}

static unsigned count(void*context){(void)context;return 1;}
static int describe(void*context,unsigned id,uint64_t*mpidr,virt_guest_power*power){
	if(id)return -ENOENT;
	arm64_native_state state;
	int error=virt_vcpu_get_state(((arm64_guest_machine*)context)->cpu,&state,sizeof(state));
	if(error)return -error;
	*mpidr=state.sys[NATIVE_MPIDR];*power=VIRT_GUEST_POWER_ON;
	return 0;
}
static int system_event(void*context,bool reset){
	((arm64_guest_machine*)context)->result=reset?ARM64_GUEST_RESET:ARM64_GUEST_SHUTDOWN;
	return 0;
}

static void log_rejected_trap(arm64_guest_machine*machine,const char*kind,const virt_exit*exit,
		const arm64_native_state*state){
		unsigned count=machine->rejected_traps++;
		if(count<ARM64_GUEST_UNKNOWN_LOG_LIMIT)log_warn("ARM64 guest %s ESR %llu PC %llx X0 %llx",
			kind,(unsigned long long)exit->arm64.esr,(unsigned long long)state->pc,
			(unsigned long long)state->x[0]);
}

static int forward_exception(arm64_native_state*state,uint64_t esr,bool require_base){
	uint64_t offset,base=state->sys[NATIVE_VBAR];
	switch(state->pstate&31){
		case ARM64_NATIVE_PSTATE_EL0:offset=ARM64_EMULATED_LOWER_A64_SYNC;break;
		case ARM64_NATIVE_PSTATE_EL1T:offset=0;break;
		case ARM64_NATIVE_PSTATE_EL1H:offset=ARM64_EMULATED_SPX_SYNC;break;
		default:return EINVAL;
	}
	if((require_base&&!base)||(base&(ARM64_EMULATED_VECTOR_ALIGNMENT-1))||base>UINT64_MAX-offset)return EACCES;
	state->sys[NATIVE_ESR]=esr;
	state->sys[NATIVE_ELR]=state->pc;
	state->sys[NATIVE_SPSR]=state->pstate;
	state->pstate=(state->pstate&ARM64_EMULATED_NZCV_MASK)|ARM64_EMULATED_DAIF_MASK|ARM64_NATIVE_PSTATE_EL1H;
	state->pc=base+offset;
	return 0;
}

static int forward_breakpoint(arm64_native_state*state,uint64_t esr){
	return forward_exception(state,esr,true);
}

int arm64_guest_machine_undefined(arm64_native_state*state){
	/* An AArch64 undefined instruction reports EC=0x00 with IL=1 and
	 * leaves ELR pointing at the faulting word.
	 */
	uint64_t esr=((uint64_t)ESR_EC_UNKNOWN<<26)|(UINT64_C(1)<<25);
	return forward_exception(state,esr,false);
}

int arm64_guest_machine_run(
	arm64_guest_machine*machine,arm64_guest_result*result,bool*provider_exit
){
	if(!machine||!result||!provider_exit)return EINVAL;
	*provider_exit=false;
	if(signal_pending(task_current()))return EINTR;
	arm64_native_state state;
	int error=virt_vcpu_get_state(machine->cpu,&state,sizeof(state));
	if(error)return error;
	if((error=arm64_guest_machine_timer(machine,&state)))return error;
	virt_exit exit={0};
	error=virt_vcpu_run_flags(machine->cpu,machine->budget,machine->run_flags,&exit);
	if(error){
		if(error!=EAGAIN&&error!=EBUSY)
			log_warn("ARM64 guest entry failed at PC %#llx: %d",
				(unsigned long long)state.pc,error);
		return error;
	}
	if((error=virt_vcpu_get_state(machine->cpu,&state,sizeof(state))))return error;
	if(exit.memory_invalidated)return EAGAIN;
	if((error=arm64_guest_machine_timer(machine,&state)))return error;
	switch(exit.reason){
		case VIRT_EXIT_HVC:{
			unsigned immediate=exit.arm64.esr&UINT16_MAX;
			if(immediate==0xEF10U){
				*provider_exit=true;
				break;
			}
			if(immediate){
				log_rejected_trap(machine,"HVC",&exit,&state);
				return ENOTSUP;
			}
			virt_guest_psci_ops ops={.ctx=machine,.self=0,.count=count,.describe=describe,.system=system_event};
			error=virt_guest_psci_call(&ops,(uint32_t)state.x[0],false,state.x);
			if(!error&&machine->result==ARM64_GUEST_RESET)
				log_info("ARM64 guest requested reset at PC %#llx",
					(unsigned long long)state.pc);
			break;
		}
		case VIRT_EXIT_SMC:{
			if(exit.arm64.esr&UINT16_MAX){
				log_rejected_trap(machine,"SMC",&exit,&state);
				return ENOTSUP;
			}
			state.pc+=4;
			break;
		}
		case VIRT_EXIT_SYSREG:error=arm64_guest_machine_sysreg(machine,&state,exit.arm64.esr);break;
		case VIRT_EXIT_FAULT:case VIRT_EXIT_MMIO:
			if((exit.arm64.esr>>26)==ESR_EC_BRK_AARCH64)error=forward_breakpoint(&state,exit.arm64.esr);
			else error=arm64_guest_machine_mmio(machine,&state,&exit);
			break;
		case VIRT_EXIT_WFI:case VIRT_EXIT_WFE:task_yield();break;
		case VIRT_EXIT_INTERRUPT:case VIRT_EXIT_TIMESLICE:break;
		default:
			error=EIO;
			break;
	}
	if(!error)error=virt_vcpu_set_state(machine->cpu,&state,sizeof(state));
	if(error)log_warn("ARM64 guest exit %u PC %#llx ESR %#llx FAR %#llx: %d",exit.reason,
		(unsigned long long)state.pc,(unsigned long long)exit.arm64.esr,(unsigned long long)exit.arm64.far,error);
	*result=machine->result;
	return error;
}
