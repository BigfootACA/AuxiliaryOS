/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * What the VM frontend shares with the CPU objects it publishes: the VM
 * record itself, its methods' request helpers and the state they keep.
 */
#ifndef VIRT_CORE_BUS_PRIVATE_H
#define VIRT_CORE_BUS_PRIVATE_H

#include<kernel/virt/bus.h>
#include<kernel/virt/vm.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/shmem.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/task/eventfd.h>
#include<kernel/task/workqueue.h>
#include<aux/ipcbus-virt.h>
#include<kernel/virt/device.h>
#include<kernel/virt/console.h>

#define VM_NAME_MAX 64
#define VM_PLATFORM_GENERATION 1

enum{
	VM_PROP_NAME,
	VM_PROP_STATE,
	VM_PROP_PLATFORM,
	VM_PROP_GENERATION,
	VM_PROP_MEMORY,
	VM_PROP_CPUS,
	VM_PROP_DEVICES,
	VM_PROP_LAST_ERROR,
	VM_PROP_COUNTERS,
	VM_PROP_COUNT,
};

enum{
	VM_METHOD_CONFIGURE,
	VM_METHOD_MEMORY_ALLOCATE,
	VM_METHOD_MEMORY_WRITE,
	VM_METHOD_MEMORY_READ,
	VM_METHOD_CREATE_CPU,
	VM_METHOD_BOOT,
	VM_METHOD_STOP,
	VM_METHOD_RESET,
	VM_METHOD_RECLAIM,
	VM_METHOD_DEVICE_ADD,
	VM_METHOD_DEVICE_REMOVE,
	VM_METHOD_DEVICE_STATUS,
	VM_METHOD_IRQ_SET,
	VM_METHOD_IRQ_BIND,
	VM_METHOD_IRQ_UNBIND,
	VM_METHOD_IOEVENT_BIND,
	VM_METHOD_IOEVENT_UNBIND,
	VM_METHOD_DOORBELL,
	VM_METHOD_DESTROY,
	VM_METHOD_COUNT,
};

enum{
	VIRT_BUS_CPU_PROP_ID,
	VIRT_BUS_CPU_PROP_STATE,
	VIRT_BUS_CPU_PROP_CAPABILITIES,
	VIRT_BUS_CPU_PROP_COUNTERS,
	VIRT_BUS_CPU_PROP_COUNT,
};

typedef struct virt_bus_vm virt_bus_vm;
typedef struct virt_bus_cap virt_bus_cap;
typedef struct virt_bus_cpu virt_bus_cpu;

/* What a capability file names: the VM, and whether its close is a client
 * releasing ownership (only then does it start cleanup). */
struct virt_bus_cap{
	virt_bus_vm*vm;
	bool client;
};

/* A guest SPI routed from a shared line record the caller writes. */
typedef struct virt_irq_binding virt_irq_binding;
/* An MMIO write the kernel answers by signalling a caller's counter. */
typedef struct virt_ioevent_binding virt_ioevent_binding;
struct virt_ioevent_binding{
	virt_ioevent_binding*next;
	uint64_t id;
	uint64_t address;
	unsigned width;
	bool has_match;
	uint64_t match;
	file*event;
};

struct virt_bus_vm{
	unsigned refs;
	virt_bus_vm*next;
	uint64_t id;
	char path[48];
	char name[VM_NAME_MAX];
	const virt_platform*platform;
	virt_engine_info engine;
	virt_vm*vm;
	uid_t uid;
	gid_t gid;
	struct mm_struct*mm;
	void*platform_value;
	size_t platform_len;
	virt_bus_state state;
	uint64_t generation;
	mutex control;
	mutex devices_control;
	bool configured,allocated,booted;
	uint64_t ram_base,ram_size,shared_base,shared_size;
	unsigned ipa_bits,cpu_count,cpu_objects;
	/* Ownership epoch of the running generation, and the next to hand out. */
	uint64_t epoch,next_epoch;
	uint64_t runs,mmio_exits,active_accesses;
	virt_bus_cpu*cpus;
	char memory_model[16];
	int last_errno;
	char last_stage[32];
	char last_message[96];
	spinlock lock;
	/* Serializes the ioevent binding list with the lock-free run path. */
	spinlock ioevent_lock;
	/* Published only once Create has installed everything and replied. */
	bool published;
	/* Create is still installing the VM; cleanup waits for its end. */
	bool creating;
	/* A close or bus loss seen before publication. */
	bool retire;
	bool announced;
	bool cap_open;
	bool method_live;
	bool publish_ref;
	bool destroying;
	bool destroyed;
	ipcbus_kchannel*events;
	ipcbus_kproperty*props[VM_PROP_COUNT];
	ipcbus_kmethod*methods[VM_METHOD_COUNT];
	ipcbus_kwatch*watch;
	virt_device*devices;
	unsigned device_count;
	uint64_t next_device;
	virt_irq_binding*irqs;
	virt_ioevent_binding*ioevents;
	uint64_t next_binding;
	file*cap;
	work_struct cleanup;
};

struct virt_bus_cpu{
	virt_bus_cpu*next;
	virt_bus_vm*vm;
	unsigned id;
	char path[80];
	virt_vcpu*vcpu;
	ipcbus_kproperty*props[VIRT_BUS_CPU_PROP_COUNT];
	file*run;
	shmem_kmapping*run_map;
	aux_virt_run_page*page;
	file*submit;
	file*complete;
	task*worker;
	eventfd_listener kick;
	wait_queue wait;
	completion done;
	spinlock lock;
	/* stop fences a retiring CPU, destroying retires its worker. */
	bool stop,destroying,cancelled,failed,overflow,exited;
	/* The last request this worker took, and the cancellation it served. */
	uint64_t last_seq,cancel_ack;
	uint64_t epoch;
	bool pending;
	uint64_t pending_epoch;
	uint64_t pending_address;
	uint64_t pending_data;
	unsigned pending_size;
	bool pending_write;
	uint64_t runs,execution_ns;
};

extern virt_bus_vm*virt_bus_vm_get(virt_bus_vm*vm);
extern void virt_bus_vm_put(virt_bus_vm*vm);
extern void virt_bus_vm_event(virt_bus_vm*vm,const char*kind,int err,const char*device);
extern void virt_bus_vm_publish_state(virt_bus_vm*vm,virt_bus_state state,int err);
extern int virt_bus_request_keys(ipcbus_view req,const char*const*keys,size_t count);
extern int virt_bus_request_int(ipcbus_view req,const char*key,int64_t*out);
extern int virt_bus_request_string(ipcbus_view req,const char*key,const char**out,size_t*len);
extern int virt_bus_request_bool(ipcbus_view req,const char*key,bool*out);
extern virt_bus_vm*virt_bus_vm_from_owner(ipcbus_kcall*call,ipcbus_view req,
	const virt_bus_vm*expected,file**owner,int*status);
extern int virt_bus_reply_map(ipcbus_kcall*call,ipcbus_writer*w);
extern int virt_bus_reply_empty(ipcbus_kcall*call);
extern int virt_bus_set_property_string(ipcbus_kproperty*prop,const char*value);
extern int virt_bus_set_property_int(ipcbus_kproperty*prop,int64_t value);
extern int virt_bus_create_string_property(const char*path,const char*name,mode_t mode,
	uid_t uid,gid_t gid,const char*value,ipcbus_kproperty**out);
extern int virt_bus_create_int_property(const char*path,const char*name,mode_t mode,
	uid_t uid,gid_t gid,int64_t value,ipcbus_kproperty**out);
extern int virt_bus_create_null_property(const char*path,const char*name,mode_t mode,
	uid_t uid,gid_t gid,ipcbus_kproperty**out);
extern int virt_bus_create_map_property(const char*path,const char*name,mode_t mode,
	uid_t uid,gid_t gid,int(*writer)(ipcbus_writer*),ipcbus_kproperty**out);
extern int virt_bus_write_empty_array(ipcbus_writer*w);
extern void virt_bus_counters(ipcbus_writer*w,virt_bus_vm*vm);
/* The VM methods whose work is mostly CPU lifecycle. */
extern int virt_bus_cpu_create_method(ipcbus_kcall*call,void*priv);
extern int virt_bus_boot_method(ipcbus_kcall*call,void*priv);
extern int virt_bus_stop_method(ipcbus_kcall*call,void*priv);
extern int virt_bus_reset_method(ipcbus_kcall*call,void*priv);
extern int virt_bus_reclaim_method(ipcbus_kcall*call,void*priv);
extern void virt_bus_cpus_set_epoch(virt_bus_vm*vm,uint64_t epoch);
/* Fence new runs, cancel in-flight ones and wait for their answers. */
extern int virt_bus_cpus_stop(virt_bus_vm*vm,uint64_t timeout_ms);
extern void virt_bus_cpus_destroy(virt_bus_vm*vm);
/* Devices: the bus frontend's methods and the run path's dispatch. */
extern int virt_bus_device_add_method(ipcbus_kcall*call,void*priv);
extern int virt_bus_device_remove_method(ipcbus_kcall*call,void*priv);
extern int virt_bus_device_status_method(ipcbus_kcall*call,void*priv);
extern int virt_bus_device_dispatch(virt_bus_vm*vm,virt_mmio_access*access);
extern int virt_bus_device_irq(virt_device*dev,bool level);
extern void virt_bus_devices_reset(virt_bus_vm*vm);
extern void virt_bus_devices_destroy(virt_bus_vm*vm);
extern bool virt_bus_irq_claimed(virt_bus_vm*vm,unsigned irq);
/* IRQ and ioevent bindings, and the run path's dispatch of a bound write. */
extern int virt_bus_irq_set_method(ipcbus_kcall*call,void*priv);
extern int virt_bus_irq_bind_method(ipcbus_kcall*call,void*priv);
extern int virt_bus_irq_unbind_method(ipcbus_kcall*call,void*priv);
extern int virt_bus_ioevent_bind_method(ipcbus_kcall*call,void*priv);
extern int virt_bus_ioevent_unbind_method(ipcbus_kcall*call,void*priv);
extern int virt_bus_ioevent_dispatch(virt_bus_vm*vm,
	const virt_mmio_access*access);
extern struct file*virt_bus_ioevent_event_ref(virt_bus_vm*vm,
	const virt_mmio_access*access);
extern int virt_bus_test_ioevent_dispatch(const char*path,
	struct virt_mmio_access*access);
extern void virt_bus_bindings_destroy(virt_bus_vm*vm);
extern int virt_bus_queue_work(work_struct*work);
/* Teardown gate: begin_destroy marks the VM dead and uses control as a
 * barrier; control_enter admits a method only while the VM is live. */
extern bool virt_bus_vm_begin_destroy(virt_bus_vm*vm);
extern int virt_bus_vm_control_enter(virt_bus_vm*vm);
extern void virt_bus_test_device_add_gate(void);
/* Self-test support: the published VM at path, or NULL. */
extern virt_bus_vm*virt_bus_test_vm(const char*path);
/* The failure injection the bus self tests arm, read by device paths too. */
extern unsigned virt_bus_test_create_failure;
/* Self-test support: place a worker just before a sequence wrap, or give
 * it a pending access a completion must name. */
extern int virt_bus_test_cpu_last_seq(const char*path,unsigned id,
	uint64_t seq);
extern int virt_bus_test_cpu_pending(const char*path,unsigned id,
	uint64_t epoch,unsigned size);

#endif
