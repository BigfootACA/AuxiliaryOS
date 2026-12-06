/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Registered namespace types and their common object header.
 *
 * Every type lives in its own file and registers one namespace_type.  The
 * core never switches on a type: it resolves the descriptor by index and
 * calls the type's operations.
 */
#ifndef _KERNEL_NS_NAMESPACE_H
#define _KERNEL_NS_NAMESPACE_H
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct namespace_type namespace_type;
typedef struct ns_common ns_common;
typedef struct ns_ops ns_ops;
typedef struct task task;

/* Linux CLONE_NEW* order, also the nsproxy descriptor order. */
enum ns_index{
	NS_MNT,
	NS_UTS,
	NS_IPC,
	NS_PID,
	NS_USER,
	NS_CGROUP,
	NS_TIME,
	NS_NET,
	NS_INDEX_MAX,
};
#define HAVE_ns_index

#define CLONE_NEWNS      0x00020000U
#define CLONE_NEWCGROUP  0x02000000U
#define CLONE_NEWUTS     0x04000000U
#define CLONE_NEWIPC     0x08000000U
#define CLONE_NEWUSER    0x10000000U
#define CLONE_NEWPID     0x20000000U
#define CLONE_NEWNET     0x40000000U
#define CLONE_NEWTIME    0x00000080U
/* Not a namespace flag, but shares the filesystem context transaction. */
#define CLONE_FS         0x00000200U
#define CLONE_VM         0x00000100U
#define CLONE_THREAD     0x00010000U

#define NS_TYPE_FLAG(_index) ((uint64_t)1U<<(20+(_index)))

enum ns_state{
	NS_NEW,
	NS_LIVE,
	NS_DYING,
};

struct ns_ops{
	/* Create a child object from parent, or the type's initial one. */
	int(*create)(ns_common*parent,ns_common**out);
	/* Publish an object a task is about to enter, after all checks. */
	int(*install)(task*tsk,ns_common*ns);
	/* Free type state; called once the last reference is gone. */
	void(*release)(ns_common*ns);
	/* Parent object for NS_GET_PARENT, NULL when not hierarchical. */
	ns_common*(*parent)(ns_common*ns);
};

struct namespace_type{
	const char*name;
	uint32_t clone_flag;
	uint8_t index;
	bool enabled;
	ns_common*initial;
	const ns_ops*ops;
};

struct ns_common{
	const namespace_type*type;
	int refs;
	uint32_t inum;
	uint64_t instance;
	uint64_t generation;
	enum ns_state state;
	/* Owning user namespace; initial non-user objects use the initial user ns. */
	ns_common*owner;
	ns_common*parent;
	/* Links the object into the boot-wide inode registry. */
	list registry;
	spinlock lock;
};

/* One initdata record per supported type. */
#define REGISTER_NAMESPACE(_id) \
	INITDATA(namespace_type_##_id,INITDATA_NAMESPACE,&namespace_type_##_id)

extern void ns_core_init(void);
extern namespace_type*ns_type_by_index(uint8_t index);
extern namespace_type*ns_type_by_name(const char*name);
extern namespace_type*ns_type_by_flag(uint32_t flag);
extern ns_common*ns_initial(uint8_t index);

/* All lookups return a reference the caller must drop. */
extern ns_common*ns_lookup_inum(uint32_t inum);
extern ns_common*ns_get(ns_common*ns);
/* Take a reference only while one is already held; NULL once refs reached 0. */
extern ns_common*ns_tryget(ns_common*ns);
extern void ns_put(ns_common*ns);
extern int ns_publish(ns_common*ns,ns_common*parent);
extern int ns_create(
	uint8_t index,ns_common*parent,ns_common*owner,ns_common**out
);
extern uint32_t ns_inum(const ns_common*ns);
extern uint64_t ns_instance(const ns_common*ns);

extern const char*ns_state_name(enum ns_state state);
#ifdef __cplusplus
}
#endif
#endif
