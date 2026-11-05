// SPDX-License-Identifier: GPL-2.0-only

#define TAG "qcom-smp"
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<limits.h>
#include<kernel/core/kernel.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/qcom/scm.h>
#include<platform.h>
#include"qcom-smp.h"

static bool qcom_smp_cold_boot_set;

int qcom_smp_resolve_acc(const of_node*node,uint64_t*base,uint64_t*size){
	of_phandle_args args;
	int r;
	if(unlikely(!node||!base||!size))return EINVAL;
	if((r=of_parse_phandle_with_fixed_args((of_node*)node,"qcom,acc",0,0,&args))!=0)
		return r;
	if((r=of_address_to_resource(&args.node,0,base,size))!=0)return r;
	if(*size<QCOM_SMP_ACC_PWR_GATE_CTL+sizeof(uint32_t))return ERANGE;
	return 0;
}

int qcom_cortex_a7_release(const qcom_smp_mmio_ops*ops,uint64_t cpu_id){
	uint32_t value;
	if(unlikely(!ops||!ops->write||!ops->delay||!ops->wake))return EINVAL;
	/* Put the CPU into reset before changing its power gate. */
	value=QCOM_SMP_CORE_RST|QCOM_SMP_COREPOR_RST|QCOM_SMP_CLAMP|QCOM_SMP_CORE_MEM_CLAMP;
	ops->write(ops->context,QCOM_SMP_ACC_CPU_PWR_CTL,value);
	ops->write(ops->context,QCOM_SMP_ACC_PWR_GATE_CTL,
		QCOM_SMP_BHS_EN|(0x10U<<QCOM_SMP_BHS_CNT_SHIFT));
	ops->delay(ops->context,2);
	value&=~QCOM_SMP_CORE_MEM_CLAMP;
	ops->write(ops->context,QCOM_SMP_ACC_CPU_PWR_CTL,value);
	value|=QCOM_SMP_L2DT_SLP;
	ops->write(ops->context,QCOM_SMP_ACC_CPU_PWR_CTL,value);
	ops->delay(ops->context,2);
	value=(value|BIT(17))&~QCOM_SMP_CLAMP;
	ops->write(ops->context,QCOM_SMP_ACC_CPU_PWR_CTL,value);
	ops->delay(ops->context,2);
	value&=~(QCOM_SMP_CORE_RST|QCOM_SMP_COREPOR_RST);
	ops->write(ops->context,QCOM_SMP_ACC_CPU_PWR_CTL,value);
	value|=QCOM_SMP_CORE_PWRD_UP;
	ops->write(ops->context,QCOM_SMP_ACC_CPU_PWR_CTL,value);
	mem_barrier();
	(void)ops->wake(ops->context,cpu_id);
	return 0;
}

static void qcom_smp_mmio_write(void*context,uint32_t offset,uint32_t value){
	mmio_write32((uint8_t*)context+offset,value);
}

static void qcom_smp_mmio_delay(void*context,unsigned microseconds){
	(void)context;
	usleep(microseconds?:1U);
}

int qcom_smp_wake_cpu(uint64_t cpu_id,qcom_smp_send_event_fn send_event){
	(void)cpu_id;
	if(unlikely(!send_event))return EINVAL;
	send_event();
	return 0;
}

static int qcom_smp_wake(void*context,uint64_t cpu_id){
	(void)context;
	return qcom_smp_wake_cpu(cpu_id,cpu_send);
}

int qcom_smp_prepare_cold_boot(bool*ready,uint64_t entry,int(*set_addr)(uint64_t)){
	int r;
	if(unlikely(!ready||!set_addr))return EINVAL;
	if(*ready)return 0;
	if((r=set_addr(entry))==0)*ready=true;
	return r;
}

static int qcom_smp_cpu_init(cpu*c){
	uintn_t entry=mm_virt_to_phys((uintn_t)secondary_cpu_entry);
	int r;
	(void)c;
	if(unlikely(entry==UINTN_MAX))return ENOEXEC;
	r=qcom_smp_prepare_cold_boot(&qcom_smp_cold_boot_set,entry,
		qcom_scm_set_cold_boot_addr);
	return r==EPROBE_DEFER?0:r;
}

static int qcom_smp_cpu_on(cpu*c){
	const qcom_smp_mmio_ops ops={
		.write=qcom_smp_mmio_write,.delay=qcom_smp_mmio_delay,.wake=qcom_smp_wake,
	};
	memory_map_flags flags={.num=MEM_FLAG_RW};
	uint64_t base,size;
	uintn_t entry,virt;
	int r;
	if(unlikely(!c))return EINVAL;
	entry=mm_virt_to_phys((uintn_t)secondary_cpu_entry);
	if(unlikely(entry==UINTN_MAX))return ENOEXEC;
	if((r=qcom_smp_prepare_cold_boot(&qcom_smp_cold_boot_set,entry,
		qcom_scm_set_cold_boot_addr))!=0)return r;
	if((r=qcom_smp_resolve_acc(&c->of,&base,&size))!=0){
		log_warn("resolve CPU %"FMT_UN" ACC failed: %s",c->index,strerror(r));
		return r;
	}
	if(base>SIZE_MAX||base>UINTN_MAX||size>SIZE_MAX)return EOVERFLOW;
	virt=mm_map_kernel_phy_mem((uintn_t)base,(size_t)size,MEM_MMIO,flags);
	if(unlikely(!virt))return EFAULT;
	qcom_smp_mmio_ops local=ops;
	local.context=(void*)virt;
	return qcom_cortex_a7_release(&local,c->cpu_id);
}

REGISTER_CPU_OPS(msm8916_smp){
	.name     = "qcom,msm8916-smp",
	.cpu_init = qcom_smp_cpu_init,
	.cpu_on   = qcom_smp_cpu_on,
};

REGISTER_CPU_OPS(arm_cortex_acc){
	.name     = "qcom,arm-cortex-acc",
	.cpu_init = qcom_smp_cpu_init,
	.cpu_on   = qcom_smp_cpu_on,
};
