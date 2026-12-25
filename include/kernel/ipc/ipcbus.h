/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS from inside the kernel
 *
 * A driver can publish under the same names user programs use: a channel
 * it sends events on, a method whose handler runs in the caller's own
 * context, with no queue and no thread switch in between, or a property
 * whose value it sets and anyone reads. A kernel connection receives
 * events and calls methods the way a bus descriptor does, which is what
 * the self test drives.
 *
 * Everything sent is a value (see <ipcbus-value.h>), built with an
 * ipcbus_writer over an 8 byte aligned buffer and passed as data and
 * length; what arrives is read in place through an ipcbus_view. Kernel
 * code passes descriptors as files next to the value, through the _files
 * calls, and a kernel method is handed those its caller passes, through
 * ipcbus_kcall_file and ipcbus_kcall_shm.
 *
 * All of these sleep and must be called from a task, never from an
 * interrupt. Messages sent from here carry pid, tgid and sid 0.
 */
#ifndef _KERNEL_IPC_IPCBUS_H
#define _KERNEL_IPC_IPCBUS_H
#include<kernel/task/ptrace.h>
#include<stdint.h>
#include<stddef.h>
#include<sys/types.h>
#include<sys/ipcbus.h>
#include<ipcbus-value.h>

/* Service groups shared with the initial account database. */
#define IPCBUS_GROUP_VIDEO 44U
#define IPCBUS_GROUP_NETADMIN 3005U
#define IPCBUS_UID_USBD 3006U
#define IPCBUS_GROUP_USBD 3006U

/* Kernel publication flag, independent of DAC and immutable after creation. */
#define IPCBUS_SYSTEM_ONLY (1U<<31)
#define IPCBUS_ADMIN_ONLY  (1U<<30)
#define IPCBUS_THERMAL_ONLY (1U<<29)
#define IPCBUS_ROLE_FLAGS  (IPCBUS_SYSTEM_ONLY|IPCBUS_ADMIN_ONLY|IPCBUS_THERMAL_ONLY)

typedef struct ipcbus_namespace{
	const char*prefix;
	int(*prepare)(void);
	/* Snapshot progress without waiting for prepare. */
	void(*status)(ipcbus_writer*w);
	int last_error;
	/* A service whose absence is not an error: preparing one of its
	 * ancestors leaves it out instead of failing the whole prefix. */
	bool optional;
	struct ipcbus_namespace*next;
}ipcbus_namespace;

/* Preparation must bound its waits, return errno and not query its namespace. */
#define REGISTER_IPCBUS_NAMESPACE_STATUS(_name,_prefix,_prepare,_status) \
	static ipcbus_namespace ipcbus_namespace_##_name={.prefix=(_prefix),.prepare=(_prepare),.status=(_status)}; \
	INITDATA(ipcbus_namespace_##_name,INITDATA_IPCBUS_NAMESPACE,&ipcbus_namespace_##_name)
#define REGISTER_IPCBUS_NAMESPACE(_name,_prefix,_prepare) \
	REGISTER_IPCBUS_NAMESPACE_STATUS(_name,_prefix,_prepare,NULL)
/*
 * A namespace for a feature the platform may not have, such as hardware
 * virtualisation: preparing "/" or "/kernel" omits it, and only a request
 * for this prefix itself reports why it is missing, as an error to its
 * caller and not as a warning in the log.
 */
#define REGISTER_IPCBUS_NAMESPACE_OPTIONAL(_name,_prefix,_prepare) \
	static ipcbus_namespace ipcbus_namespace_##_name={ \
		.prefix=(_prefix),.prepare=(_prepare),.optional=true}; \
	INITDATA(ipcbus_namespace_##_name,INITDATA_IPCBUS_NAMESPACE, \
		&ipcbus_namespace_##_name)

struct file;
struct devfs_acl;
extern bool ipcbus_file_is_bus(struct file*fo);
typedef struct ipcbus_channel ipcbus_kchannel;
typedef struct ipcbus_method ipcbus_kmethod;
typedef struct ipcbus_conn ipcbus_kconn;
typedef struct ipcbus_sub ipcbus_ksub;
typedef struct ipcbus_kcall ipcbus_kcall;
typedef struct ipcbus_property ipcbus_kproperty;
typedef struct ipcbus_kwatch ipcbus_kwatch;
typedef struct ipcbus_kpublication ipcbus_kpublication;
struct mm_struct;
struct cgroup;

/* Group names behind one visibility point; service may be NULL. */
extern ipcbus_kpublication*ipcbus_kpublication_new(const char*service,struct mm_struct*mm);
extern void ipcbus_kpublication_put(ipcbus_kpublication*pub);
extern void ipcbus_kpublication_open(ipcbus_kpublication*pub);
extern int ipcbus_kpublication_reply(ipcbus_kpublication*pub,ipcbus_kcall*call);
typedef struct ipcbus_sender ipcbus_sender;

struct ipcbus_sender{
	uint8_t role;
	char role_unit[64];
	int32_t pid;
	int32_t tgid;
	int32_t sid;
	uint64_t start_ns;
	uint32_t ngroups;
	uint32_t groups[IPCBUS_MAX_GROUPS];
	uint32_t ruid;
	uint32_t uid;
	uint32_t gid;
	uint32_t rgid;
	uint8_t invalid;
	uint64_t caps;
	uint64_t permitted;
	uint64_t service_grants;
	bool initial_user_namespace;
	struct cgroup*cgroup;
	uint64_t bus;
};

/*
 * A kernel method's handler. Its return value is the status the caller
 * sees; an answer, if any, goes through ipcbus_kcall_reply first.
 */
typedef int(*ipcbus_kmethod_fn)(ipcbus_kcall*call,void*priv);

/*
 * A kernel property's review of someone else's write, in the writer's
 * context: 0 takes the value as it is, more than 0 accepts having set
 * whatever the property should hold instead, less than 0 refuses.
 */
typedef int(*ipcbus_kproperty_review_fn)(
	ipcbus_kproperty*prop,ipcbus_view value,const ipcbus_sender*sender,void*priv
);
/* The caller whose read or watch this value is for, never the worker's. */
typedef struct ipcbus_kread{
	uid_t uid;
	gid_t gid;
	pid_t pid,tgid;
	uint32_t ngroups;
	gid_t groups[32];
	uint64_t bus;
	bool kernel;
	task_ptrace_creds ptrace;
}ipcbus_kread;
typedef int(*ipcbus_kproperty_read_fn)(ipcbus_writer*w,const ipcbus_kread*read,void*priv);
extern int ipcbus_kpublication_method(ipcbus_kpublication*pub,const char*path,const char*name,
	uint64_t bus,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out);
extern int ipcbus_kpublication_property(ipcbus_kpublication*pub,const char*path,const char*name,
	uint64_t bus,ipcbus_kproperty_read_fn fn,void*priv,ipcbus_kproperty**out);
extern int ipcbus_kpublication_channel(ipcbus_kpublication*pub,const char*path,const char*name,
	uint64_t bus,ipcbus_kchannel**out);

// kernel/ipc/ipcbus/kapi.c: 0 or a positive errno, EEXIST when taken
extern int ipcbus_kchannel_create(const char*path,const char*name,ipcbus_kchannel**out);
extern int ipcbus_kchannel_create_mode(const char*path,const char*name,uint32_t mode,ipcbus_kchannel**out);
// created bound to owner_bus before the name appears
extern int ipcbus_kchannel_create_mode_bus(const char*path,const char*name,uint32_t mode,uint64_t owner_bus,ipcbus_kchannel**out);
extern int ipcbus_kchannel_create_cap(const char*path,const char*name,uint32_t mode,unsigned cap,ipcbus_kchannel**out);
extern bool ipcbus_kchannel_listening(ipcbus_kchannel*ch);
extern bool ipcbus_kproperty_listening(ipcbus_kproperty*prop);
// false only when nobody can be; takes no lock, for an interrupt handler
extern bool ipcbus_kproperty_maybe_listening(ipcbus_kproperty*prop);
#ifdef CONFIG_SELFTEST
// runs fn as an interrupt arriving while the property's entry is locked would
extern void ipcbus_test_kproperty_locked(ipcbus_kproperty*prop,void(*fn)(void));
#endif
extern int ipcbus_kmethod_create_ex(const char*path,const char*name,uint32_t flags,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out);
extern int ipcbus_kmethod_create_mode(const char*path,const char*name,uint32_t flags,uint32_t mode,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out);
// created bound to owner_bus before the name appears
extern int ipcbus_kmethod_create_mode_bus(const char*path,const char*name,uint32_t flags,uint32_t mode,uint64_t owner_bus,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out);
extern int ipcbus_kmethod_create_group_bus(const char*path,const char*name,uint32_t flags,
	gid_t gid,uint32_t mode,uint64_t owner_bus,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out);
extern int ipcbus_kmethod_create_group(const char*path,const char*name,uint32_t flags,
	gid_t gid,uint32_t mode,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out);
// never blocks on a subscriber; one whose queue is full gets a LOST
extern int ipcbus_kchannel_send(ipcbus_kchannel*ch,const void*data,size_t len);
extern int ipcbus_kchannel_send_checked(ipcbus_kchannel*ch,const void*data,size_t len,
	int(*check)(const ipcbus_kread*read));
extern int ipcbus_kchannel_send_checked_seq(ipcbus_kchannel*ch,const void*data,
	size_t len,uint64_t seq,int(*check)(const ipcbus_kread*read));
// to the subscriptions of the bus of that id only
extern int ipcbus_kchannel_send_to(ipcbus_kchannel*ch,uint64_t bus,const void*data,size_t len);
/*
 * Descriptors with a value, from kernel code: files[i] is descriptor i of
 * it, as an ipcbus_writer numbers FD and SHM values in the order they are
 * written, so writing ipcbus_write_fd(w, i) for files[i] in order matches.
 * Each receiver gets references of its own and the caller keeps its own.
 * An SHM value needs a memfd sealed against shrinking (shmem_allow_sealing
 * and shmem_add_seals with SHMEM_SEAL_SHRINK), a window, or a file a driver
 * exports as shared backing, and a writable one a file open to write; the
 * receiver gets a window, as from a process.
 * bus 0 sends to every subscription.
 */
extern int ipcbus_kchannel_send_files(ipcbus_kchannel*ch,uint64_t bus,const void*data,size_t len,struct file*const*files,size_t nfiles);
extern void ipcbus_kchannel_destroy(ipcbus_kchannel*ch);
extern void ipcbus_kchannel_revoke(ipcbus_kchannel*ch);

extern int ipcbus_kmethod_create(const char*path,const char*name,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out);
// returns once no handler is running any more
extern void ipcbus_kmethod_destroy(ipcbus_kmethod*m);

/*
 * A property this kernel code owns, holding data[0..len) to begin with.
 * IPCBUS_PROP_REVIEW needs review, which may be NULL otherwise.
 */
extern int ipcbus_kproperty_create(const char*path,const char*name,uint32_t flags,const void*data,size_t len,ipcbus_kproperty_review_fn review,void*priv,ipcbus_kproperty**out);
extern int ipcbus_kproperty_create_mode(const char*path,const char*name,uint32_t flags,uint32_t mode,const void*data,size_t len,ipcbus_kproperty_review_fn review,void*priv,ipcbus_kproperty**out);
// created bound to owner_bus before the name appears
extern int ipcbus_kproperty_create_mode_bus(const char*path,const char*name,uint32_t flags,uint32_t mode,uint64_t owner_bus,const void*data,size_t len,ipcbus_kproperty_review_fn review,void*priv,ipcbus_kproperty**out);
extern int ipcbus_kproperty_create_bus(const char*path,const char*name,uint64_t owner_bus,const void*data,size_t len,ipcbus_kproperty**out);
/* Publish the reader without fetching or announcing an initial value. */
extern int ipcbus_kproperty_create_lazy(const char*path,const char*name,uint32_t flags,uint32_t mode,ipcbus_kproperty_review_fn review,ipcbus_kproperty_read_fn read,void*priv,ipcbus_kproperty**out);
extern int ipcbus_kproperty_create_lazy_per_caller(const char*path,const char*name,uint32_t flags,uint32_t mode,ipcbus_kproperty_review_fn review,ipcbus_kproperty_read_fn read,void*priv,ipcbus_kproperty**out);
// created bound to owner_bus before the name appears
extern int ipcbus_kproperty_create_lazy_bus(const char*path,const char*name,uint32_t flags,uint32_t mode,uint64_t owner_bus,ipcbus_kproperty_review_fn review,ipcbus_kproperty_read_fn read,void*priv,ipcbus_kproperty**out);
// publish a lazy reader whose value is never shared between caller identities
// a value made from the caller context, which no other caller may reuse
extern void ipcbus_kproperty_set_per_caller(
	ipcbus_kproperty*prop,bool per_caller);
extern int ipcbus_kproperty_read(ipcbus_kproperty*prop,ipcbus_writer*w);
extern int ipcbus_kproperty_set(ipcbus_kproperty*prop,const void*data,size_t len);
// whether data and len are already the property's current committed value
extern bool ipcbus_kproperty_same(ipcbus_kproperty*prop,const void*data,size_t len);
extern int ipcbus_kproperty_set_flags(ipcbus_kproperty*prop,uint32_t flags);
/* Readers run on a bus worker. Calls wait interruptibly for at most 1 s;
 * destroy drains the worker before the owner's storage may be freed. */
extern int ipcbus_kproperty_set_reader(ipcbus_kproperty*prop,ipcbus_kproperty_read_fn read,void*priv);
// n properties at once, all or none, see struct ipcbus_prop_many_args
extern int ipcbus_kproperty_set_many(ipcbus_kproperty*const*props,const void*const*data,const size_t*len,size_t n);
// returns once no review is running any more
extern void ipcbus_kproperty_destroy(ipcbus_kproperty*prop);
/* Bind an object to the one bus that may use it; 0 releases the binding. */
extern int ipcbus_kchannel_set_owner_bus(ipcbus_kchannel*ch,uint64_t bus);
extern int ipcbus_kmethod_set_owner_bus(ipcbus_kmethod*m,uint64_t bus);
extern int ipcbus_kproperty_set_owner_bus(ipcbus_kproperty*prop,uint64_t bus);
extern int ipcbus_kproperty_set_peer_bus(ipcbus_kproperty*prop,uint64_t bus);
/*
 * Anyone's property, from kernel code. get copies the value into buf,
 * 8 byte aligned; EMSGSIZE when it does not fit cap, *len is then its
 * size. write is someone else's write, *status the owner's answer to a
 * reviewed one.
 */
extern int ipcbus_kproperty_get(const char*path,const char*name,void*buf,size_t cap,size_t*len,uint64_t*version);
extern int ipcbus_kproperty_write(const char*path,const char*name,const void*data,size_t len,int timeout_ms,int32_t*status);

/*
 * What an object is, in a value of the owner's choosing that
 * /bus List shows with it; len 0 takes it away.
 */
extern int ipcbus_kchannel_describe(ipcbus_kchannel*ch,const void*data,size_t len);
extern int ipcbus_kmethod_describe(ipcbus_kmethod*m,const void*data,size_t len);
extern int ipcbus_kproperty_describe(ipcbus_kproperty*prop,const void*data,size_t len);

/*
 * Who owns an object and what others may do with it, as IPCBUS_CTL_SET_PERM
 * sets them: owner, group and permission bits, or an access control list
 * in its extended attribute form, acl_len bytes, which sets the bits itself;
 * acl_len 0 for none. Kernel helpers default methods to 0700, channels to
 * 0444 and properties to 0644 (0444 when read-only). Userspace registration
 * defaults properties to 0444, unless REG_MODE or a bus mode overrides it.
 * Kernel callers pass every check.
 */
extern int ipcbus_kchannel_set_perm(ipcbus_kchannel*ch,uid_t uid,gid_t gid,uint32_t mode,const void*acl,size_t acl_len);
extern int ipcbus_kmethod_set_perm(ipcbus_kmethod*m,uid_t uid,gid_t gid,uint32_t mode,const void*acl,size_t acl_len);
extern int ipcbus_kproperty_set_perm(ipcbus_kproperty*prop,uid_t uid,gid_t gid,uint32_t mode,const void*acl,size_t acl_len);
extern int ipcbus_kmethod_bind_devfs_acl(ipcbus_kmethod*m,struct devfs_acl*acl,uint32_t want);
extern int ipcbus_kproperty_bind_devfs_acl(ipcbus_kproperty*prop,struct devfs_acl*acl);
extern int ipcbus_kchannel_bind_devfs_acl(ipcbus_kchannel*ch,struct devfs_acl*acl);
// for a handler: the request, checked, the caller, and the answer
extern ipcbus_view ipcbus_kcall_request(const ipcbus_kcall*call);
extern int ipcbus_kcall_reply(ipcbus_kcall*call,const void*data,size_t len);
// with descriptors, as for ipcbus_kchannel_send_files; a kernel caller gets none
extern int ipcbus_kcall_reply_files(ipcbus_kcall*call,const void*data,size_t len,struct file*const*files,size_t nfiles);
/* Select descriptor flags for a staged reply, such as IPCBUS_CLOEXEC. */
extern void ipcbus_kcall_set_reply_fd_flags(ipcbus_kcall*call,uint32_t flags);
/*
 * A synchronous answer in two steps, for a caller that must not be told of
 * an object before it exists: stage does every step that can fail, copying
 * the bytes into the caller (or the kernel answer), preparing the
 * descriptors and taking their numbers. It answers EMSGSIZE instead of
 * dropping descriptors when the caller has room for fewer than nfiles.
 * The commit that publishes the answer and installs the files into the
 * numbers taken cannot fail, so it returns nothing to check. A stage that
 * fails leaves nothing, and an answer that is never committed is
 * discarded when the method returns.
 */
extern int ipcbus_kcall_reply_stage(ipcbus_kcall*call,const void*data,size_t len,struct file*const*files,size_t nfiles);
extern void ipcbus_kcall_reply_commit(ipcbus_kcall*call);
/* Give back a staged answer that will not be committed: its descriptor
 * numbers, files and bytes, exactly once. A committed one is the caller's. */
extern void ipcbus_kcall_reply_discard(ipcbus_kcall*call);
// an error answer, see IPCBUS_REPLY_ERROR; message may be NULL
extern int ipcbus_kcall_reply_error(ipcbus_kcall*call,const char*name,const char*message);
extern void ipcbus_kcall_sender(const ipcbus_kcall*call,pid_t*pid,pid_t*tgid,pid_t*sid);
extern uint8_t ipcbus_kcall_role(const ipcbus_kcall*call);
extern const char*ipcbus_kcall_role_unit(const ipcbus_kcall*call);
/* Full root (see cred_is_full_admin) holding cap, for role-restricted methods. */
extern bool ipcbus_kcall_full_admin(const ipcbus_kcall*call,unsigned cap);
/* Restrict a kernel method to the manager-declared service, regardless of uid. */
extern int ipcbus_kmethod_create_service(const char*path,const char*name,const char*unit,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out);
extern bool ipcbus_kcall_is_kernel(const ipcbus_kcall *call);
extern bool ipcbus_kcall_is_window_internal(const ipcbus_kcall *call);
extern bool ipcbus_kcall_peer_in_unit(const ipcbus_kcall *call, const char *unit);
extern bool ipcbus_kcall_peer_display_component(
	const ipcbus_kcall*call,const char*unit,const char*display,const char*component
);
extern bool ipcbus_kcall_peer_display_app(
	const ipcbus_kcall*call,const char*unit,const char*display
);
/*
 * The descriptor an FD value of the request names, a reference of the
 * handler's own to drop with file_unref, or NULL for any other value.
 */
extern struct file*ipcbus_kcall_file(ipcbus_kcall*call,ipcbus_view v);
/* The request's own descriptors, for a method that hands them to a model. */
extern struct file*const*ipcbus_kcall_files(const ipcbus_kcall*call);
extern size_t ipcbus_kcall_nfiles(const ipcbus_kcall*call);

// what an SHM value of the request shares
typedef struct ipcbus_kshm{
	/*
	 * The memfd itself, whatever window the caller passed, a reference of
	 * the handler's own to drop with file_unref. Sealed against shrinking:
	 * its pages stay as long as this reference does.
	 */
	struct file*file;
	// where the part shared starts in file, not page aligned, and its length
	uint64_t offset;
	uint64_t size;
	// whether the caller lets it be written, which only kernel code honours
	bool writable;
}ipcbus_kshm;

/*
 * 0 with *out; EINVAL for a value not SHM, EPERM for a memfd not sealed
 * against shrinking, EACCES for a writable one the caller could only read.
 */
extern int ipcbus_kcall_shm(ipcbus_kcall*call,ipcbus_view v,ipcbus_kshm*out);
// the caller's bounded effective ids, 0 for the kernel
extern void ipcbus_kcall_creds(const ipcbus_kcall*call,uid_t*uid,gid_t*gid);
extern bool ipcbus_kcall_capable(const ipcbus_kcall*call,uint32_t cap);
extern void ipcbus_kcall_read(const ipcbus_kcall*call,ipcbus_kread*out);
// the caller's address space, NULL for kernel code
struct mm_struct;
extern struct mm_struct*ipcbus_kcall_mm(const ipcbus_kcall*call);
/*
 * The caller's bus, as ipcbus_kchannel_send_to takes it and its messages
 * carry: 0 for kernel code calling with no ipcbus_kconn.
 */
extern uint64_t ipcbus_kcall_bus(const ipcbus_kcall*call);
/* A long handler must stop when the caller dies or closes its last bus fd. */
extern bool ipcbus_kcall_cancelled(const ipcbus_kcall*call);
struct wait_queue;
/* ready runs under sched_lock; wake completion when its condition changes.
 * Connection loss and fatal signals also wake this handoff-capable wait. */
extern int ipcbus_kcall_wait(ipcbus_kcall*call,struct wait_queue*completion,bool(*ready)(void*),void*priv);
/*
 * gone(bus, priv) once the caller's bus closes, as its process ends or it
 * lets the bus go: called at most once, from where the bus closes, with no
 * IPCBUS lock held, so it may take its own locks and free what the caller
 * had made. 0 with *out, to cancel; ECONNRESET for a bus closed already,
 * EINVAL for kernel code calling with no ipcbus_kconn, which has no bus.
 */
extern int ipcbus_kcall_watch_bus(ipcbus_kcall*call,void(*gone)(uint64_t bus,void*priv),void*priv,ipcbus_kwatch**out);
/*
 * Not to be told any more, and the watch freed: once this returns gone is
 * not running and does not begin, so what priv points at may go. From
 * within gone itself it does not wait. NULL does nothing.
 */
extern void ipcbus_kwatch_cancel(ipcbus_kwatch*w);

// a receive queue and pool for kernel code; pool_size as for ipcbus_create
extern int ipcbus_kconn_create(size_t pool_size,ipcbus_kconn**out);
/* Close and wake current receivers without releasing the connection object. */
extern void ipcbus_kconn_shutdown(ipcbus_kconn*conn);
/* A connection for the window subsystem's trusted internal broker calls. */
extern int ipcbus_kconn_create_window(size_t pool_size, ipcbus_kconn **out);
extern uint64_t ipcbus_kconn_id(ipcbus_kconn*conn);
extern void ipcbus_kconn_destroy(ipcbus_kconn*conn);
extern int ipcbus_kconn_subscribe(ipcbus_kconn*conn,const char*path,const char*name,uint64_t cookie,ipcbus_ksub**out);
// UP and the property's value first if it exists, then every new one
extern int ipcbus_kconn_watch(ipcbus_kconn*conn,const char*path,const char*name,uint64_t cookie,ipcbus_ksub**out);
// any subscription, with IPCBUS_REG_* flags as ipcbus_subscribe takes them
extern int ipcbus_kconn_subscribe_ex(ipcbus_kconn*conn,const char*path,const char*name,uint32_t flags,uint64_t cookie,ipcbus_ksub**out);
// what a message from a prefix subscription is about, NULL for others
extern const char*ipcbus_kconn_msg_name(const struct ipcbus_msg_hdr*hdr,const char**name);
extern void ipcbus_ksub_destroy(ipcbus_ksub*sub);
/*
 * As ipcbus_recv: release what is done with, then take up to cap records,
 * waiting up to timeout_ms (0 does not wait, less than 0 waits forever).
 */
extern int ipcbus_kconn_recv(ipcbus_kconn*conn,const uint32_t*release,size_t nrelease,struct ipcbus_recv_ent*ents,size_t cap,int timeout_ms,size_t*count);
// the message a record points at, valid until its handle is released
extern const struct ipcbus_msg_hdr*ipcbus_kconn_msg(ipcbus_kconn*conn,uint32_t off);
// the value a record carries, an invalid view for one with no message
extern ipcbus_view ipcbus_kconn_value(ipcbus_kconn*conn,const struct ipcbus_recv_ent*ent);
/*
 * A received message's descriptors, held with it until its handle is
 * released, as ipcbus_kcall_file and ipcbus_kcall_shm give a call's: v is
 * a value of that message.
 */
extern struct file*ipcbus_kconn_file(ipcbus_kconn*conn,const struct ipcbus_recv_ent*ent,ipcbus_view v);
extern int ipcbus_kconn_shm(ipcbus_kconn*conn,const struct ipcbus_recv_ent*ent,ipcbus_view v,ipcbus_kshm*out);
/*
 * The answer lands in reply, which must be 8 byte aligned, and reads with
 * ipcbus_view_root(reply,*reply_len,NULL). EMSGSIZE when it does not fit
 * cap; *reply_len is then its size.
 */
extern int ipcbus_kconn_call(ipcbus_kconn*conn,const char*path,const char*name,const void*data,size_t len,void*reply,size_t cap,size_t*reply_len,int*status,int timeout_ms);
/*
 * A request with descriptors, as for ipcbus_kchannel_send_files; a kernel
 * method is handed the very files. An answer's descriptors are dropped:
 * kernel code has no table to take them into.
 */
extern int ipcbus_kconn_call_files(ipcbus_kconn*conn,const char*path,const char*name,const void*data,size_t len,struct file*const*files,size_t nfiles,void*reply,size_t cap,size_t*reply_len,int*status,int timeout_ms);
/*
 * One descriptor of an answer, as a client's table would hold it: an FD
 * value's file, or for an SHM value the window onto what it shares, where
 * offset and size say which part and writable whether it may be written.
 */
typedef struct ipcbus_khandle{
	struct file*file;
	uint64_t offset;
	uint64_t size;
	bool writable;
	bool shared;
}ipcbus_khandle;
/*
 * As ipcbus_kconn_call_files, and the answer's descriptors come out in
 * the order it named them, so kernel code can check what a client would
 * receive. *out_count says how many; the caller drops each file with
 * file_unref. More descriptors than fit is EMSGSIZE with none returned.
 */
extern int ipcbus_kconn_call_handles(ipcbus_kconn*conn,const char*path,const char*name,const void*data,size_t len,struct file*const*files,size_t nfiles,void*reply,size_t cap,size_t*reply_len,int*status,int timeout_ms,ipcbus_khandle*out,size_t out_cap,size_t*out_count);

#endif
