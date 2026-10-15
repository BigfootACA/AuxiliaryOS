/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef USER_KVM_LINUX_VMM_H
#define USER_KVM_LINUX_VMM_H

#include<linux/kvm.h>
#include<pthread.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>

#define GUEST_RAM UINT64_C(0x40000000)
#define GUEST_SIZE (64U*1024*1024)
#define GUEST_INITRD (40U*1024*1024)
#define GUEST_DTB (48U*1024*1024)
#define GUEST_UART UINT64_C(0x09000000)
#define GUEST_DIST UINT64_C(0x08000000)
#define GUEST_GICC UINT64_C(0x08010000)
#define GUEST_REDIST UINT64_C(0x080a0000)
#define GUEST_UART_IRQ 33
#define VMM_MAX_CPUS 8
#define CORE(_field) (KVM_REG_ARM64|KVM_REG_SIZE_U64|KVM_REG_ARM_CORE|KVM_REG_ARM_CORE_REG(_field))

typedef enum vmm_gic_kind{
	VMM_GIC_V2=2,
	VMM_GIC_V3=3,
}vmm_gic_kind;

typedef enum vmm_terminal_state{
	VMM_RUNNING,
	VMM_SHUTDOWN,
	VMM_FAILED,
}vmm_terminal_state;

typedef struct vmm_machine vmm_machine;
typedef struct vmm_cpu{
	vmm_machine*machine;
	unsigned id;
	int fd;
	struct kvm_run*run;
	pthread_t thread;
}vmm_cpu;

struct vmm_machine{
	int device;
	int fd;
	int gic;
	uint8_t*ram;
	uint64_t entry;
	unsigned cpu_count;
	vmm_gic_kind gic_kind;
	vmm_cpu cpus[VMM_MAX_CPUS];
	unsigned thread_count;
	bool started;
	vmm_terminal_state terminal;
	pthread_mutex_t uart_lock;
	pthread_cond_t uart_wake;
	pthread_t uart_thread;
	bool uart_stopping;
	uint32_t uart_regs[1024];
	uint8_t uart_fifo[32];
	unsigned uart_head;
	unsigned uart_count;
	uint64_t uart_progress;
	bool uart_level;
	uint64_t uart_assertions;
	uint64_t uart_bytes;
};

extern vmm_machine*vmm_active;
extern void vmm_initialize(vmm_machine*machine);
extern int vmm_load(vmm_machine*machine,const char*kernel,const char*initrd,const char*dtb);
extern int vmm_create(vmm_machine*machine);
extern int vmm_run(vmm_machine*machine);
extern void vmm_stop(vmm_machine*machine,vmm_terminal_state reason);
extern void vmm_destroy(vmm_machine*machine);
extern int vmm_uart(vmm_machine*machine,struct kvm_run*run);
extern void vmm_uart_initialize(vmm_machine*machine);
extern int vmm_uart_start(vmm_machine*machine);
extern void vmm_uart_stop(vmm_machine*machine);
extern int vmm_set(int cpu,uint64_t id,uint64_t value);
extern uint64_t vmm_get(int cpu,uint64_t id);

#endif
