/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef UAPI_LINUX_KVM_H
#define UAPI_LINUX_KVM_H

#include<linux/types.h>
#include<sys/ioctl.h>

#define KVM_API_VERSION 12
#define KVMIO 0xae
#define KVM_REG_ARM64 0x6000000000000000ULL
#define KVM_REG_ARCH_MASK 0xff00000000000000ULL
#define KVM_REG_SIZE_SHIFT 52
#define KVM_REG_SIZE_MASK 0x00f0000000000000ULL
#define KVM_REG_SIZE_U32 0x0020000000000000ULL
#define KVM_REG_SIZE_U64 0x0030000000000000ULL
#define KVM_REG_SIZE_U128 0x0040000000000000ULL
#define KVM_REG_SIZE(id) (1U<<(((id)&KVM_REG_SIZE_MASK)>>KVM_REG_SIZE_SHIFT))

#include<asm/kvm.h>

struct kvm_userspace_memory_region{
	__u32 slot;
	__u32 flags;
	__u64 guest_phys_addr;
	__u64 memory_size;
	__u64 userspace_addr;
};

struct kvm_one_reg{
	__u64 id;
	__u64 addr;
};

struct kvm_reg_list{
	__u64 n;
	__u64 reg[];
};

struct kvm_mp_state{
	__u32 mp_state;
};

struct kvm_irq_level{
	union{__u32 irq;__s32 status;};
	__u32 level;
};

#define KVM_CREATE_DEVICE_TEST 1
struct kvm_create_device{
	__u32 type;
	__u32 fd;
	__u32 flags;
};

struct kvm_device_attr{
	__u32 flags;
	__u32 group;
	__u64 attr;
	__u64 addr;
};

enum kvm_device_type{
	KVM_DEV_TYPE_FSL_MPIC_20=1,
	KVM_DEV_TYPE_FSL_MPIC_42,
	KVM_DEV_TYPE_XICS,
	KVM_DEV_TYPE_VFIO,
	KVM_DEV_TYPE_ARM_VGIC_V2,
	KVM_DEV_TYPE_FLIC,
	KVM_DEV_TYPE_ARM_VGIC_V3,
	KVM_DEV_TYPE_ARM_VGIC_ITS,
};

#define KVM_MP_STATE_RUNNABLE 0
#define KVM_MP_STATE_UNINITIALIZED 1
#define KVM_MP_STATE_INIT_RECEIVED 2
#define KVM_MP_STATE_HALTED 3
#define KVM_MP_STATE_SIPI_RECEIVED 4
#define KVM_MP_STATE_STOPPED 5
#define KVM_MP_STATE_CHECK_STOP 6
#define KVM_MP_STATE_OPERATING 7
#define KVM_MP_STATE_LOAD 8
#define KVM_MP_STATE_AP_RESET_HOLD 9
#define KVM_MP_STATE_SUSPENDED 10

struct kvm_run{
	__u8 request_interrupt_window;
	__u8 immediate_exit;
	__u8 padding1[6];
	__u32 exit_reason;
	__u8 ready_for_interrupt_injection;
	__u8 if_flag;
	__u16 flags;
	__u64 cr8;
	__u64 apic_base;
	union{
		struct{__u64 hardware_exit_reason;}hw;
		struct{__u64 hardware_entry_failure_reason;__u32 cpu;}fail_entry;
		struct{__u32 exception;__u32 error_code;}ex;
		struct{__u64 phys_addr;__u8 data[8];__u32 len;__u8 is_write;}mmio;
		struct{__u64 nr;__u64 args[6];__u64 ret;__u64 flags;}hypercall;
		struct{__u32 suberror;__u32 ndata;__u64 data[16];}internal;
		struct{
			__u32 type;
			__u32 ndata;
			union{__u64 flags;__u64 data[16];};
		}system_event;
		struct{__u64 esr_iss;__u64 fault_ipa;}arm_nisv;
		char padding[256];
	};
	__u64 kvm_valid_regs;
	__u64 kvm_dirty_regs;
	union{
		struct kvm_sync_regs regs;
		char padding[2048];
	}s;
};

#define KVM_MEM_LOG_DIRTY_PAGES (1U<<0)
#define KVM_MEM_READONLY (1U<<1)
#define KVM_VM_TYPE_ARM_IPA_SIZE_MASK 0xffULL
#define KVM_VM_TYPE_ARM_IPA_SIZE(x) ((x)&KVM_VM_TYPE_ARM_IPA_SIZE_MASK)
#define KVM_VM_TYPE_ARM_PROTECTED (1UL<<31)

#define KVM_GET_API_VERSION _IO(KVMIO,0x00)
#define KVM_CREATE_VM _IO(KVMIO,0x01)
#define KVM_CHECK_EXTENSION _IO(KVMIO,0x03)
#define KVM_GET_VCPU_MMAP_SIZE _IO(KVMIO,0x04)
#define KVM_CREATE_VCPU _IO(KVMIO,0x41)
#define KVM_SET_USER_MEMORY_REGION _IOW(KVMIO,0x46,struct kvm_userspace_memory_region)
#define KVM_IRQ_LINE _IOW(KVMIO,0x61,struct kvm_irq_level)
#define KVM_CREATE_IRQCHIP _IO(KVMIO,0x60)
#define KVM_CREATE_DEVICE _IOWR(KVMIO,0xe0,struct kvm_create_device)
#define KVM_SET_DEVICE_ATTR _IOW(KVMIO,0xe1,struct kvm_device_attr)
#define KVM_GET_DEVICE_ATTR _IOW(KVMIO,0xe2,struct kvm_device_attr)
#define KVM_HAS_DEVICE_ATTR _IOW(KVMIO,0xe3,struct kvm_device_attr)
#define KVM_RUN _IO(KVMIO,0x80)
#define KVM_GET_REGS _IOR(KVMIO,0x81,struct kvm_regs)
#define KVM_SET_REGS _IOW(KVMIO,0x82,struct kvm_regs)
#define KVM_GET_MP_STATE _IOR(KVMIO,0x98,struct kvm_mp_state)
#define KVM_SET_MP_STATE _IOW(KVMIO,0x99,struct kvm_mp_state)
#define KVM_GET_ONE_REG _IOW(KVMIO,0xab,struct kvm_one_reg)
#define KVM_SET_ONE_REG _IOW(KVMIO,0xac,struct kvm_one_reg)
#define KVM_ARM_VCPU_INIT _IOW(KVMIO,0xae,struct kvm_vcpu_init)
#define KVM_ARM_PREFERRED_TARGET _IOR(KVMIO,0xaf,struct kvm_vcpu_init)
#define KVM_GET_REG_LIST _IOWR(KVMIO,0xb0,struct kvm_reg_list)

#define KVM_CAP_IRQCHIP 0
#define KVM_CAP_USER_MEMORY 3
#define KVM_CAP_NR_VCPUS 9
#define KVM_CAP_NR_MEMSLOTS 10
#define KVM_CAP_MP_STATE 14
#define KVM_CAP_SYNC_MMU 16
#define KVM_CAP_MAX_VCPUS 66
#define KVM_CAP_ONE_REG 70
#define KVM_CAP_READONLY_MEM 81
#define KVM_CAP_ARM_PSCI 87
#define KVM_CAP_DEVICE_CTRL 89
#define KVM_CAP_ARM_PSCI_0_2 102
#define KVM_CAP_MAX_VCPU_ID 128
#define KVM_CAP_IMMEDIATE_EXIT 136
#define KVM_CAP_ARM_USER_IRQ 144
#define KVM_CAP_ARM_VM_IPA_SIZE 165
#define KVM_CAP_ARM_IRQ_LINE_LAYOUT_2 174
#define KVM_CAP_SYSTEM_EVENT_DATA 215

#define KVM_EXIT_UNKNOWN 0
#define KVM_EXIT_EXCEPTION 1
#define KVM_EXIT_HYPERCALL 3
#define KVM_EXIT_HLT 5
#define KVM_EXIT_MMIO 6
#define KVM_EXIT_SHUTDOWN 8
#define KVM_EXIT_FAIL_ENTRY 9
#define KVM_EXIT_INTR 10
#define KVM_EXIT_INTERNAL_ERROR 17
#define KVM_EXIT_SYSTEM_EVENT 24
#define KVM_EXIT_ARM_NISV 28
#define KVM_SYSTEM_EVENT_SHUTDOWN 1
#define KVM_SYSTEM_EVENT_RESET 2
#define KVM_SYSTEM_EVENT_CRASH 3
#define KVM_SYSTEM_EVENT_WAKEUP 4
#define KVM_SYSTEM_EVENT_SUSPEND 5
#define KVM_INTERNAL_ERROR_EMULATION 1
#define KVM_INTERNAL_ERROR_UNEXPECTED_EXIT_REASON 4

#endif
