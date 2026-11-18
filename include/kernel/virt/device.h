/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * In-kernel virtual devices: a model claims a guest MMIO interval, and the
 * run path hands it the accesses that fall inside. Models are engine
 * independent and live as long as the image.
 */
#ifndef KERNEL_VIRT_DEVICE_H
#define KERNEL_VIRT_DEVICE_H

#include<kernel/virt/vm.h>
#include<kernel/virt/memory.h>
#include<kernel/core/initdata.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/fs/filesystem.h>
#include<stddef.h>
#include<stdint.h>

#define VIRT_DEVICE_MAX 64U
#define VIRT_DEVICE_ID_MAX 32U

typedef struct virt_device virt_device;
typedef struct virt_device_type virt_device_type;

/* One guest access, already decoded by the provider. */
typedef struct virt_mmio_access{
	uint64_t address;
	uint64_t data;
	unsigned width;
	bool write;
}virt_mmio_access;

typedef enum virt_device_state{
	VIRT_DEVICE_CREATED,
	VIRT_DEVICE_READY,
	VIRT_DEVICE_QUIESCED,
	VIRT_DEVICE_FAILED,
}virt_device_state;

typedef struct virt_device_info{
	const char*type;
	virt_device_state state;
	int error;
	uint64_t rx_bytes,tx_bytes,requests,errors,resets;
	unsigned queues_ready;
	bool irq_level;
}virt_device_info;

/* What a model gets when it is created: the bus has already checked the
 * common fields and resolved the descriptors the request named. */
typedef struct virt_device_open{
	virt_vm*vm;
	const char*id;
	uint64_t mmio_base;
	uint64_t mmio_size;
	uint64_t ram_base;
	uint64_t ram_size;
	unsigned irq;
	unsigned irq_flags;
	ipcbus_view request;
	file*const*files;
	size_t nfiles;
}virt_device_open;

/* What a kernel caller asks a model for, as DeviceAdd carries it. */
typedef struct virt_device_config{
	virt_vm*vm;
	const char*id;
	const char*type;
	uint64_t mmio_base;
	uint64_t mmio_size;
	unsigned irq;
	unsigned irq_flags;
	/* The options and backend maps of the request that named them. */
	ipcbus_view request;
	file*const*files;
	size_t nfiles;
}virt_device_config;

struct virt_device{
	const virt_device_type*type;
	virt_vm*core;
	virt_device*next;
	uint64_t handle;
	char id[VIRT_DEVICE_ID_MAX];
	char path[80];
	uint64_t mmio_base,mmio_size;
	unsigned irq,irq_flags;
	virt_device_state state;
	int error;
	bool irq_level;
	/* Highest level requested and the one last applied, so an old
	 * deassert can never erase a newer assert. */
	uint64_t level_seq,level_applied;
	uint64_t rx_bytes,tx_bytes,requests,errors,resets;
	unsigned queues_ready;
	ipcbus_kproperty*props[5];
	virt_mmio_access access;
	bool in_access;
	/* The model's own state, released by its destroy op. */
	void*private;
	int(*route_irq)(void*context,unsigned intid,bool level);
	void*irq_context;
	spinlock lock;
};

struct virt_device_type{
	const char*name;
	/* Both may fail; a failed create leaves nothing to release. */
	int(*create)(const virt_device_open*open,virt_device**out);
	void(*destroy)(virt_device*dev);
	/* 0 when handled, ENODEV when the access is not this model's. */
	int(*mmio)(virt_device*dev,virt_mmio_access*access);
	int(*status)(virt_device*dev,virt_device_info*info);
	int(*quiesce)(virt_device*dev);
	int(*reset)(virt_device*dev);
	/* The model needs a guest interrupt line routed by the provider. */
	bool irq;
};

#define REGISTER_VIRT_DEVICE(_type) \
	INITDATA(virt_device_type_##_type,INITDATA_VIRT_DEVICE,&(_type))

extern const virt_device_type*virt_device_type_find(const char*name,size_t len);

/* The engine-independent entry points, for kernel callers and the bus. */
extern int virt_device_add(virt_vm*vm,const virt_device_config*config,
	uint64_t*handle);
extern int virt_device_remove(virt_vm*vm,uint64_t handle);
extern int virt_device_status(virt_vm*vm,uint64_t handle,virt_device_info*info);
extern int virt_device_dispatch(virt_vcpu*vcpu,virt_mmio_access*access);
extern int virt_device_irq_set(virt_device*dev,bool level);
extern int virt_devices_quiesce(virt_vm*vm);
extern int virt_devices_reset(virt_vm*vm);
extern int virt_devices_destroy(virt_vm*vm);

/* A bounded guest copy under one immutable memory view. */
typedef struct virt_guest_access{
	virt_vm*vm;
	virt_memory_view*view;
	uint64_t started_ns;
}virt_guest_access;

extern int virt_guest_access_begin(virt_vm*vm,virt_guest_access*access);
extern int virt_guest_read(virt_guest_access*access,uint64_t address,void*data,
	size_t size);
extern int virt_guest_write(virt_guest_access*access,uint64_t address,
	const void*data,size_t size);
extern void virt_guest_access_end(virt_guest_access*access);

#endif
