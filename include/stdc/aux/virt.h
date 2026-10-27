/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUX_VIRT_H
#define AUX_VIRT_H
#include<stdint.h>
#include<sys/ioctl.h>

#define AUX_VIRT_VERSION 1U
#define AUX_VIRT_ENGINE_AUTO 0U
#define AUX_VIRT_ENGINE_ARM64_NVHE 1U
#define AUX_VIRT_ENGINE_ARM64_VHE 2U
#define AUX_VIRT_ENGINE_GUNYAH_LEGACY 3U
#define AUX_VIRT_ENGINE_GUNYAH 4U
#define AUX_VIRT_RUN_BOUNDED 0U
#define AUX_VIRT_RUN_PROXY 1U
#define AUX_VIRT_RAM_BASE UINT64_C(0x40000000)
#define AUX_VIRT_CAP_STATE (1U<<0)
#define AUX_VIRT_CAP_IMAGE_BOOT (1U<<1)
#define AUX_VIRT_CAP_MEMORY (1U<<2)
#define AUX_VIRT_CAP_MMIO (1U<<3)
#define AUX_VIRT_CAP_DOORBELL (1U<<4)
#define AUX_VIRT_CAP_SHARE (1U<<5)
#define AUX_VIRT_CAP_LEND (1U<<6)
#define AUX_VIRT_CAP_IRQFD (1U<<7)
#define AUX_VIRT_CAP_IOEVENTFD (1U<<8)
#define AUX_VIRT_BOOT_LEND 1U
#define AUX_VIRT_RUN_COMPLETE 1U
#define AUX_VIRT_RUN_FAULT 2U
#define AUX_VIRT_EVENT_REMOVE 1U
#define AUX_VIRT_EVENT_MATCH 2U
#define AUX_VIRT_EXIT_INTERRUPT 7U
#define AUX_VIRT_EXIT_FAULT 9U
#define AUX_VIRT_EXIT_CANCELLED 10U
#define AUX_VIRT_EXIT_MMIO 13U
#define AUX_VIRT_EXIT_SHUTDOWN 14U

typedef struct aux_virt_info{
	uint32_t version;
	uint32_t engine;
	uint32_t capabilities;
	uint32_t run_model;
	uint32_t max_vcpus;
	uint32_t ipa_bits;
	uint32_t max_budget_us;
	uint32_t state_size;
	uint32_t architecture;
	uint32_t reserved;
	uint64_t max_memory_size;
}aux_virt_info;

typedef struct aux_virt_create{
	uint32_t engine;
	uint32_t ipa_bits;
}aux_virt_create;

typedef struct aux_virt_memory{
	uint64_t offset;
	uint64_t address;
	uint64_t size;
}aux_virt_memory;

typedef struct aux_virt_boot{
	uint64_t address;
	uint64_t entry;
	uint64_t dtb_offset;
	uint64_t dtb_size;
	uint32_t flags;
	uint32_t reserved;
}aux_virt_boot;

/* Proxy runs accept zero budget; bounded runs require a nonzero budget. */
typedef struct aux_virt_run{
	uint32_t flags;
	uint32_t budget_us;
	uint64_t data;
	uint32_t reason;
	uint32_t size;
	uint64_t address;
	uint64_t syndrome;
	uint64_t fault_address;
	uint64_t fault_ipa;
	uint32_t write;
	uint32_t reserved;
}aux_virt_run;

/* IRQFD consumes the counter. FLUSH data is the cumulative delivery count. */
typedef struct aux_virt_event{
	uint64_t address;
	uint64_t data;
	int32_t fd;
	uint32_t size;
	uint32_t label;
	uint32_t flags;
}aux_virt_event;

typedef struct aux_virt_state{
	uint64_t address;
	uint32_t size;
	uint32_t reserved;
}aux_virt_state;

#define AUX_VIRT_QUERY _IOWR('V',0,aux_virt_info)
#define AUX_VIRT_CREATE _IOW('V',1,aux_virt_create)
#define AUX_VIRT_ALLOC _IO('V',2)
#define AUX_VIRT_READ _IOW('V',3,aux_virt_memory)
#define AUX_VIRT_WRITE _IOW('V',4,aux_virt_memory)
#define AUX_VIRT_BOOT _IOW('V',5,aux_virt_boot)
#define AUX_VIRT_CPU _IO('V',6)
#define AUX_VIRT_RUN _IOWR('V',7,aux_virt_run)
#define AUX_VIRT_STOP _IO('V',8)
#define AUX_VIRT_RESET _IO('V',9)
#define AUX_VIRT_RECLAIM _IO('V',10)
#define AUX_VIRT_DOORBELL _IOW('V',11,aux_virt_event)
#define AUX_VIRT_IRQFD _IOW('V',12,aux_virt_event)
#define AUX_VIRT_IOEVENTFD _IOW('V',13,aux_virt_event)
#define AUX_VIRT_GET_STATE _IOW('V',14,aux_virt_state)
#define AUX_VIRT_SET_STATE _IOW('V',15,aux_virt_state)
#define AUX_VIRT_CAPABILITY _IO('V',16)
#define AUX_VIRT_DESTROY _IO('V',17)
#define AUX_VIRT_IRQFD_FLUSH _IOW('V',18,aux_virt_event)

#endif
