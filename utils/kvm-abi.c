/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Compile once against installed Linux, once against the repository UAPI. */
#include<linux/kvm.h>
#include<linux/psci.h>
#include<stddef.h>
extern int printf(const char*format,...);

int main(void){
	printf(
		"%zu %zu %zu %zu %zu %zu %zu %zu %zu\n",
		sizeof(struct kvm_run),offsetof(struct kvm_run,mmio),offsetof(struct kvm_run,s),
		sizeof(struct kvm_regs),offsetof(struct kvm_regs,fp_regs),sizeof(struct kvm_vcpu_init),
		sizeof(struct kvm_userspace_memory_region),sizeof(struct kvm_one_reg),sizeof(struct kvm_reg_list)
	);
	printf(
		"%lx %lx %lx %lx %lx %lx %lx %lx %lx\n",
		(unsigned long)KVM_GET_API_VERSION,(unsigned long)KVM_CREATE_VM,(unsigned long)KVM_GET_VCPU_MMAP_SIZE,
		(unsigned long)KVM_CREATE_VCPU,(unsigned long)KVM_SET_USER_MEMORY_REGION,(unsigned long)KVM_RUN,
		(unsigned long)KVM_ARM_VCPU_INIT,(unsigned long)KVM_GET_ONE_REG,(unsigned long)KVM_GET_REG_LIST
	);
	printf(
		"%llx %llx %llx %zu %zu\n",
		(unsigned long long)KVM_REG_ARM_TIMER_CTL,(unsigned long long)KVM_REG_ARM_TIMER_CVAL,
		(unsigned long long)KVM_REG_ARM_TIMER_CNT,(size_t)KVM_REG_ARM_CORE_REG(regs.pc),
		(size_t)KVM_REG_ARM_CORE_REG(fp_regs.fpcr)
	);
	printf(
		"%zu %lx %lx %u %u %u %x %x %x\n",
		sizeof(struct kvm_mp_state),(unsigned long)KVM_GET_MP_STATE,(unsigned long)KVM_SET_MP_STATE,
		KVM_MP_STATE_RUNNABLE,KVM_MP_STATE_STOPPED,KVM_MP_STATE_SUSPENDED,
		PSCI_0_2_FN64_CPU_ON,PSCI_0_2_FN_AFFINITY_INFO,KVM_PSCI_FN_CPU_ON
	);
	printf(
		"%zu %lx %u %u %u %u %u %u\n",
		sizeof(struct kvm_irq_level),(unsigned long)KVM_IRQ_LINE,KVM_ARM_IRQ_VCPU2_SHIFT,KVM_ARM_IRQ_VCPU_SHIFT,
		KVM_ARM_IRQ_TYPE_SHIFT,KVM_CAP_ARM_USER_IRQ,KVM_ARM_DEV_EL1_VTIMER,KVM_ARM_DEV_EL1_PTIMER
	);
	printf(
		"%zu %zu %lx %lx %lx %lx %u %u %u %u\n",
		sizeof(struct kvm_create_device),sizeof(struct kvm_device_attr),(unsigned long)KVM_CREATE_DEVICE,
		(unsigned long)KVM_SET_DEVICE_ATTR,(unsigned long)KVM_GET_DEVICE_ATTR,(unsigned long)KVM_HAS_DEVICE_ATTR,
		KVM_DEV_TYPE_ARM_VGIC_V2,KVM_DEV_TYPE_ARM_VGIC_V3,KVM_DEV_ARM_VGIC_GRP_CPU_SYSREGS,KVM_ARM_VCPU_TIMER_CTRL
	);
	printf(
		"%llx %llx %llx %llx %u %u\n",
		(unsigned long long)KVM_REG_ARM_DEMUX,(unsigned long long)KVM_REG_ARM_DEMUX_ID_MASK,
		(unsigned long long)KVM_REG_ARM_DEMUX_VAL_MASK,(unsigned long long)KVM_REG_ARM_DEMUX_ID_CCSIDR,
		KVM_REG_ARM_DEMUX_ID_SHIFT,KVM_REG_ARM_DEMUX_VAL_SHIFT
	);
	return 0;
}
