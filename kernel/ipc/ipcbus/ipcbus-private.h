/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS internals
 *
 * Objects and who keeps whom alive:
 *
 *   ipcbus_conn     one receive queue and pool: a bus descriptor or a
 *                   kernel connection. Counted; the bus file holds one
 *                   reference and every message on its way in another.
 *   ipcbus_entry    a (kind, path, name) in the namespace. Counted under
 *                   ipcbus_ns_lock by the channel or method that owns it
 *                   and by each subscription, so a subscription can name a
 *                   channel before it exists.
 *   ipcbus_channel  owns a CHANNEL entry; sending goes through its entry
 *                   and never takes the namespace lock.
 *   ipcbus_sub      on an entry's subscriber list; events go to its conn.
 *   ipcbus_method   owns a METHOD entry; calls go to its conn's queue, or
 *                   straight into fn for a kernel method.
 *   ipcbus_pending  one call on its way. A synchronous caller waits on it
 *                   and the answer is written straight to the caller's
 *                   buffer; an asynchronous one gets a descriptor for it.
 *   ipcbus_property owns a PROPERTY entry and its value, an ipcbus_pvalue
 *                   that never changes once made: a reader takes a
 *                   reference and copies it out with no lock held. Counted
 *                   by its descriptor and by writers on their way in.
 *
 * Child descriptors (channel, subscription, method, property, async call)
 * hold a reference on their bus file, so a bus is only shut down once
 * nothing of it is left open.
 *
 * Kernel code uses the same objects through pointers and has no
 * descriptors: a kernel channel, subscription or method has no bus file,
 * and a kernel connection drops descriptors passed to it.
 *
 * Lock order, never the other way round and never two conns at once:
 *
 *   ipcbus_ns_lock -> entry->lock -> conn->lock -> pending->lock
 *
 * entry->wlock, a mutex, comes before all of them: it keeps a property's
 * new values and the CHANGED messages they make in one order, and a new
 * watcher's first value in its place among them.
 *
 * No lock is held across a copy from or to user memory: those take the
 * address space lock and can fault.
 */
#ifndef KERNEL_IPC_IPCBUS_PRIVATE_H
#define KERNEL_IPC_IPCBUS_PRIVATE_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<poll.h>
#include<list.h>
#include<hashmap.h>
#include<avltree.h>
#include<sys/ipcbus.h>
#include<ipcbus-value.h>
#include<kernel/ipc/ipcbus-name.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>
#include<kernel/mm/memory.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/page.h>
#include<kernel/mm/pinned.h>
#include<kernel/mm/user-pages.h>
#include<kernel/task/signal.h>
#include<kernel/task/cgroup.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/task/poll.h>
#include<kernel/task/perm.h>
#include<kernel/ns/capable.h>
#include<kernel/security/commoncap.h>
#include<kernel/security/security.h>
#include<kernel/fs/devfs-acl.h>
#include<kernel/ipc/ipcbus.h>

// queued events a subscription may have before more are dropped as LOST
#define IPCBUS_SUB_QUEUE_MAX 256U
// calls a bus may have waiting for its answer
#define IPCBUS_CALLS_MAX 4096U
// how often a caller waiting for a method to be started looks at whether the activator it asked is still there
#define IPCBUS_ACTIVATE_RECHECK_MS 500U
// names in the namespace, against anyone filling it up
#define IPCBUS_ENTRIES_MAX 16777216U
/*
 * Of those, what one user other than root may hold, and how many such users
 * are counted. A name is counted for itself and for each node of its path,
 * which it keeps in the table for as long as it is held, shared or not;
 * and for each whole IPCBUS_CHARGE_BYTES of the value and description it
 * keeps, up to 64 KiB each, so the kernel memory kept is counted too, what
 * is smaller coming with the name.
 */
#define IPCBUS_ENTRIES_UID_MAX 262144U
#define IPCBUS_CHARGE_BYTES 256U
/*
 * A subscription to a prefix counts as a name at it and this much more:
 * every send, write and monitored message looks at each one there is, so a
 * user has about five hundred of them at most rather than a quarter million.
 */
#define IPCBUS_PREFIX_WEIGHT 512U
#define IPCBUS_ENTRY_USERS 1024U
// names one list of what is under a path has at most: more is E2BIG, for a narrower prefix
#define IPCBUS_LIST_MAX 16384U

// a name counted against its user; zero weight means uncharged
typedef struct ipcbus_charge{
	uint32_t uid;
	uint32_t weight;
	// of weight, what ipcbus_charge_grow added beyond the name, all a shrink may take
	uint32_t grown;
}ipcbus_charge;
// descriptors in flight, across all buses, a bound on the memory they keep
#define IPCBUS_FILES_INFLIGHT_MAX 65536U
// of those waiting in queues, what one unprivileged user may have sent
#define IPCBUS_FILES_UID_MAX 4096U
// bytes of receive pool, pinned, one user other than root may hold across its buses
#define IPCBUS_POOL_UID_MAX 0x4000000U
// records one ipcbus_recv hands back at most
#define IPCBUS_RECV_BATCH 32U
// a synchronous answer this small is staged in the call, past it the pool
#define IPCBUS_INLINE_REPLY IPCBUS_REPLY_INLINE
// at most one pool descriptor per this many bytes, between these bounds
#define IPCBUS_SLOT_BYTES 512U
#define IPCBUS_SLOTS_MIN 128U
#define IPCBUS_SLOTS_MAX 4096U

typedef struct ipcbus_entry ipcbus_entry;
typedef struct ipcbus_pending ipcbus_pending;
typedef struct ipcbus_channel ipcbus_channel;
typedef struct ipcbus_method ipcbus_method;
typedef struct ipcbus_conn ipcbus_conn;
typedef struct ipcbus_sub ipcbus_sub;
typedef struct ipcbus_property ipcbus_property;
typedef struct ipcbus_pvalue ipcbus_pvalue;

// who sent a message is declared by the public kernel API header
struct ipcbus_kpublication{
	unsigned refs;
	bool open;
	char service[64];
	struct mm_struct*mm;
	unsigned count;
	ipcbus_entry*entries[16];
};

extern ipcbus_kpublication*ipcbus_kpublication_get(ipcbus_kpublication*pub);
extern void ipcbus_kpublication_add(ipcbus_kpublication*pub,ipcbus_entry*entry);

// whether who was a full root admin, with cap, when it sent: the one test every gate uses
static inline bool ipcbus_sender_full_admin(const ipcbus_sender*who,unsigned cap){
	task_ptrace_creds cred={.uid=who->ruid,.euid=who->uid,.effective=who->caps,.role=who->role,.valid=true};
	return cred_is_full_admin(&cred,cap);
}
// who owns a channel, method or property and what others may do, under its entry's lock
typedef struct ipcbus_perm{
	uint32_t uid;
	uint32_t gid;
	uint8_t invalid;
	// nonzero: only this bus may use the object, whatever its uid
	uint64_t owner_bus;
	// an explicitly delegated read bus, in addition to owner_bus
	uint64_t peer_bus;
	char service[64];
	ipcbus_kpublication*publication;
	uint32_t role_flags;
	// permission bits; with a list, the group's are its mask
	uint32_t mode;
	uint64_t read_caps;
	uint64_t read_guard;
	perm_acl*acl;
	devfs_acl*device_acl;
	uint32_t device_want;
}ipcbus_perm;

// what an object's permission bits are unless it is made with others
#define IPCBUS_MODE_DEFAULT 0444U
#define IPCBUS_METHOD_MODE_DEFAULT 0700U

// what a node on a conn's receive queue is
enum ipcbus_qkind{
	IPCBUS_Q_DESC,
	IPCBUS_Q_SUB,
	IPCBUS_Q_REPLY,
	// a method's record of getting or losing its name
	IPCBUS_Q_NAME,
	IPCBUS_Q_CANCEL,
};

typedef struct ipcbus_qnode{
	list node;
	uint8_t kind;
	bool queued;
}ipcbus_qnode;

enum ipcbus_desc_state{
	IPCBUS_DESC_FREE,
	// reserved and being written without the conn lock
	IPCBUS_DESC_FILL,
	IPCBUS_DESC_QUEUED,
	// taken by ipcbus_recv, descriptors being installed
	IPCBUS_DESC_RECV,
	// taken from the queue while credential authorization runs unlocked
	IPCBUS_DESC_CHECK,
	// the receiver has it until it releases the handle
	IPCBUS_DESC_HELD,
};

/*
 * Who a queued message is for, or who sent a one way call, as they were
 * when it was queued. Never changed once made, so any number of messages
 * may share one; freed with the last of them.
 */
typedef struct ipcbus_snap{
	unsigned refs;
	// a one way call's caller, 0 for the kernel
	pid_t pid;
	uint64_t start_ns;
	perm_cred cred;
}ipcbus_snap;

// one message's space in a pool, all of it kernel memory
typedef struct ipcbus_desc{
	ipcbus_qnode q;
	uint32_t off;
	uint32_t size;
	uint16_t gen;
	uint8_t state;
	uint8_t type;
	bool secret;
	bool share_charged;
	uint16_t nfiles;
	// where its payload is from off, as filled: kept here, never read back from the pool
	uint32_t payload_off;
	// the user and process whose shares of the pool it counts against
	uint32_t share_uid;
	uint32_t share_pid;
	uint64_t cookie;
	uint64_t identity;
	// EVENT: whose queue limit it counts against
	ipcbus_sub*sub;
	// a queued descriptor keeps its subscription alive until its pool space is freed
	ipcbus_sub*sub_ref;
	// CALL and REPLY: holds a reference while queued
	ipcbus_pending*pending;
	// a one way CALL: the method, which takes it back if it goes before the call is read
	ipcbus_method*method;
	// a queued descriptor keeps its method alive until its pool space is freed
	ipcbus_method*method_ref;
	file**files;
	// who files are charged to while they wait here
	uint64_t files_uid;
	// with sub, the subscriber it was queued for, none for the kernel's; with method, the caller. Held until read or freed
	const ipcbus_snap*snap;
	ipcbus_entry*entry;
	// the sender's cgroup, held until this descriptor is released
	cgroup*cgroup;
}ipcbus_desc;

// every connection has an array of them, used or not: what only a queued one needs goes elsewhere
_Static_assert(sizeof(ipcbus_desc)<=160,"IPCBUS descriptors must stay small");

/*
 * Calls from users other than the pool's own, each user's at
 * most half of a pool's bytes and of its descriptors, which is still the
 * largest message there is: one caller sending more than its server reads
 * leaves room for everyone else. Users so counted at once, in one pool.
 */
#define IPCBUS_POOL_SHARES 64U

typedef struct ipcbus_share{
	struct ipcbus_share*next;
	uint32_t id,bytes,descs;
}ipcbus_share;

/*
 * Message space, one bit per 64 byte unit, taken first fit: the search
 * steps over whole runs of free or taken units, so in the usual case it is
 * a word or two. Space comes back in any order the receiver releases it,
 * so one message held for a long time costs only its own space. The
 * bookkeeping is all here, none of it in the pool, which the receiver can
 * read and which the kernel therefore never reads back.
 */
typedef struct ipcbus_pool{
	mm_pinned_region*region;
	uint8_t*base;
	uint32_t size;
	uint32_t used;
	uint64_t*map;
	uint32_t units;
	ipcbus_desc*desc;
	uint32_t ndesc;
	uint32_t dused;
	// descriptors not in use, as a stack
	uint32_t*free_desc;
	// what other users' calls hold of it, see ipcbus_pool_share_locked
	ipcbus_share*shares[IPCBUS_POOL_SHARES];
	ipcbus_share*processes[IPCBUS_POOL_SHARES];
}ipcbus_pool;

struct ipcbus_conn{
	spinlock lock;
	unsigned refs;
	// never reused while the system runs
	uint64_t id;
	uint64_t lease_bus;
	bool closed;
	bool kernel;
	uint8_t internal_trust;
	/* Mapping authority is a ceiling, never a substitute for live credentials. */
	perm_cred ceiling;
	bool fair_calls;
	mutex recv_lock;
	/* received privileged sensor or uevent data, so a pool remap needs the maker's ids */
	bool sensitive;
	/* A shutdown may have to retry after a receiver leaves user memory. */
	bool shutdown_finishing;
	bool shutdown_deferred;
	bool shutdown_complete;
	wait_queue rq;
	list_queue queue;
	ipcbus_pool pool;
	// the last subscriber a message was queued for, which the next one most often shares, under lock
	const ipcbus_snap*snap;
	/* A manager bound this connection to a service, whose first mapping sets the ceiling. */
	bool ceiling_pending;
	// the user its pool's pinned memory is counted against, 0 for none, and how much
	uint32_t pool_uid;
	// the effective group its pool mapping was made for
	uint32_t pool_gid;
	uint32_t pool_charged;
	uint64_t next_descriptor_identity;
	// calls to this bus's methods not answered yet, by id
	hashmap calls;
	uint64_t next_call;
	unsigned ncalls;
	// kernel code told when it closes, ipcbus_kwatch, under lock
	list_queue watches;
	// shutdown work stolen by ipcbus_conn_shutdown_begin, outside conn->lock
	list_queue shutdown_trash;
	list_queue shutdown_calls;
	list_queue shutdown_watches;
	list_queue anchors;
	list_queue reservations;
	list_queue leases;
	list registry_node;
	bool registered;
	void *lsm_security;
};

typedef struct ipcbus_path_edge{
	ipcbus_conn*ref;
	list node;
}ipcbus_path_edge;

typedef struct ipcbus_path_security{
	char unit[64];
	uint64_t generation;
	uint64_t owner_generation;
	ipcbus_entry*entry;
	ipcbus_conn*manager;
	list manager_node;
	bool revoking;
	bool complete;
	ipcbus_path_edge owner_edge;
	ipcbus_path_edge lease_edge;
}ipcbus_path_security;

static inline bool ipcbus_path_is_bound(const ipcbus_path_security*security){
	return security&&security->complete&&security->owner_edge.ref&&
		security->lease_edge.ref;
}

/*
 * Kernel code waiting for a bus to close, as a compositor holding what a
 * client made: on the bus's list until it closes or is cancelled. Held by
 * whoever made it and, while on the list or being fired, by the list.
 */
struct ipcbus_kwatch{
	list node;
	unsigned refs;
	ipcbus_conn*conn;
	void(*gone)(uint64_t bus,void*priv);
	void*priv;
	// the rest under conn->lock: on conn's list still
	bool listed;
	// gone is not to begin any more
	bool cancelled;
	// whoever is in gone now, which cancel waits out on idle
	task*running;
	wait_queue idle;
};

// as the system call interface numbers them
enum ipcbus_kind{
	IPCBUS_KIND_CHANNEL=IPCBUS_OBJ_CHANNEL,
	IPCBUS_KIND_METHOD=IPCBUS_OBJ_METHOD,
	IPCBUS_KIND_PROPERTY=IPCBUS_OBJ_PROPERTY,
	// a path's node in the table, which what is right under the path hangs off
	IPCBUS_KIND_PATH=0xFF,
};

struct ipcbus_entry{
	list hnode;
	avl_node order;
	uint64_t hash;
	// under ipcbus_ns_lock
	unsigned refs;
	uint8_t kind;
	spinlock lock;
	// a property's writes, one at a time
	mutex wlock;
	// under lock
	ipcbus_channel*ch;
	ipcbus_method*m;
	ipcbus_property*prop;
	// methods waiting for m's name, the next to have it first
	list_queue waiting;
	/*
	 * A method being started by an activator: callers wait on appear for
	 * it, and an activator that cannot start it leaves why in
	 * activate_error. Under lock.
	 */
	bool activating;
	// callers waiting for it, the last of whom to give up lets the next ask again
	unsigned activate_waiters;
	int activate_error;
	// counts failures, so a caller knows one came while it waited
	uint32_t activate_gen;
	// which activators there were when the one asked was, and that one's serial, under lock
	uint32_t asked_activators;
	uint64_t asked_serial;
	wait_queue appear;
	list_queue subs;
	// a channel's last event, a property's last version
	uint64_t seq;
	/*
	 * Under ipcbus_ns_lock: the node of the path it is right under, or for
	 * a path's node the one of the path above, NULL for "/"; and for a
	 * path's node what hangs off it, whose number is its refs.
	 */
	ipcbus_entry*dir;
	list inode;
	list_queue below;
	ipcbus_path_security*security;
	const char*name;
	size_t keylen;
	void *lsm_security;
	// "path\0name\0", a path's node having no name
	char key[];
};

struct ipcbus_channel{
	ipcbus_entry*entry;
	spinlock send_lock;
	wait_queue send_wait;
	unsigned senders;
	bool revoked;
	// NULL for a kernel channel
	file*bus;
	// who made it, 0 for the kernel, and what it says it is, under entry->lock
	ipcbus_sender owner;
	ipcbus_pvalue*desc;
	// read: to receive its events
	ipcbus_perm perm;
	// the user its name is counted against, and as how much
	ipcbus_charge charged;
};

// ipcbus_method.nbits: what a method's record of its name has to report
#define IPCBUS_NAME_ACQUIRED 0x1
#define IPCBUS_NAME_LOST     0x2

// ipcbus_subctl.bits: what a subscription's control record has to report
#define IPCBUS_SUBCTL_LOST   0x1
#define IPCBUS_SUBCTL_HANGUP 0x2
#define IPCBUS_SUBCTL_UP     0x4

// a record in a subscriber's queue of what changed, under conn->lock
typedef struct ipcbus_subctl{
	ipcbus_qnode q;
	ipcbus_sub*sub;
	// the subscriber credentials that authorized this queued record
	perm_cred cred;
	uint8_t bits;
	// HANGUP and UP both pending: which came last
	bool up_last;
	// the subscription's sent when it last took a change
	uint64_t mark;
	// events lost since the messages before this record, which it reports
	uint64_t lost;
}ipcbus_subctl;

// what a subscription is to
enum ipcbus_sub_mode{
	// one name, on its entry's list
	IPCBUS_SUB_NAME,
	// on a prefix list: the events or changes of every object of kind under prefix
	IPCBUS_SUB_PREFIX,
	// every channel, method and property under prefix coming and going
	IPCBUS_SUB_NAMES,
	// a copy of everything under prefix
	IPCBUS_SUB_MONITOR,
	// asked to start methods under prefix nobody serves
	IPCBUS_SUB_ACTIVATOR,
};

typedef struct ipcbus_principal{
	pid_t pid;
	uint64_t start_ns;
}ipcbus_principal;

struct ipcbus_sub{
	unsigned refs;
	// never reused while the system runs, as its address may be
	uint64_t serial;
	// a subscription to one name: its entry, else NULL
	ipcbus_entry*entry;
	ipcbus_conn*conn;
	file*bus;
	// the task that made this subscription; its credentials are refreshed locally
	task*maker;
	uint64_t cookie;
	uint8_t mode;
	// IPCBUS_SUB_PREFIX: what of
	uint8_t kind;
	// kernel subscriptions carry their caller identity here
	perm_cred cred;
	uint64_t read_guard;
	ipcbus_principal principal;
	/* Trusted kernel connections may supply a synthetic reader identity. */
	perm_cred kernel_cred;
	// the caller a per-reader property value is made for
	ipcbus_kread read_ctx;
	// under ipcbus_prefix_lock, for one to a prefix
	list pnode;
	bool plinked;
	size_t prefix_len;
	char*prefix;
	// under entry->lock
	list enode;
	bool linked;
	// under conn->lock
	bool dead;
	unsigned queued;
	// messages ever queued for it, which tells what a record is behind
	uint64_t sent;
	/*
	 * Two records, so that a change reported once messages have been
	 * queued behind the first goes behind them too; last is the one queued
	 * most recently. A third change with messages behind both moves the
	 * later one to the end, which keeps every change after the messages
	 * sent before it.
	 */
	ipcbus_subctl ctl[2];
	uint8_t last;
	// the user its name is counted against, and as how much
	ipcbus_charge charged;
};

struct ipcbus_method{
	unsigned refs;
	list revoke_node;
	int last_error;
	ipcbus_entry*entry;
	// the bus that serves it, NULL for a kernel method
	ipcbus_conn*conn;
	file*bus;
	// the task that made it, kept alive while name records remain queued
	task*maker;
	uint64_t cookie;
	// what its calls arrive as: CALL, or SET for a property's review
	uint16_t call_type;
	// who made it, 0 for the kernel, and what it says it is, under entry->lock
	ipcbus_sender owner;
	/* Captured for queued calls; principal refreshes policy ownership live. */
	perm_cred cred;
	ipcbus_principal principal;
	ipcbus_pvalue*desc;
	// execute: to call it, while it has the name
	ipcbus_perm perm;
	// IPCBUS_REG_ALLOW_REPLACE, REPLACE and QUEUE; under entry->lock, on its waiting list
	uint32_t flags;
	uint32_t required_cap;
	list wnode;
	bool waiting;
	// under conn->lock: getting and losing its name, to tell its bus
	ipcbus_qnode nctl;
	// the maker credentials that authorized the queued name record
	perm_cred ncred;
	uint8_t nbits;
	bool acquired_last;
	// a user method: set under conn->lock once no new call may queue
	bool dead;
	// a kernel method
	ipcbus_kmethod_fn fn;
	void*priv;
	spinlock klock;
	unsigned active;
	bool kdead;
	wait_queue idle;
	// the user its name is counted against, and as how much
	ipcbus_charge charged;
};

enum ipcbus_pending_state{
	IPCBUS_PEND_WAITING,
	// the answer is being written, the caller may no longer walk away
	IPCBUS_PEND_CLAIMED,
	IPCBUS_PEND_DONE,
	// the caller gave up; nothing may touch its buffers any more
	IPCBUS_PEND_ABANDONED,
};

enum ipcbus_dst_kind{
	IPCBUS_DST_INLINE,
	IPCBUS_DST_KERNEL,
};

struct ipcbus_pending{
	unsigned refs;
	perm_cred cred;
	// from ipcbus_pending_cache rather than the general heap
	bool cached;
	spinlock lock;
	wait_queue wq;
	uint8_t state;
	bool async;
	bool secret;
	uint64_t id;
	ipcbus_conn*server;
	ipcbus_method*method;
	ipcbus_conn*caller;
	// an asynchronous call: its bus and what to echo
	file*bus;
	uint64_t cookie;
	// under server->lock
	list snode;
	bool in_server;
	bool received;
	pid_t caller_pid;
	uint64_t caller_start_ns;
	ipcbus_qnode cancel_ctl;
	ipcbus_desc*call_desc;
	// under caller->lock, asynchronous calls only
	ipcbus_qnode ctl;
	ipcbus_desc*reply_desc;
	bool cancelled;
	// the outcome, written by whoever claimed the call
	int error;
	int32_t status;
	uint32_t reply_len;
	// IPCBUS_MSGF_ERROR for an error answer
	uint32_t reply_flags;
	/*
	 * Where a synchronous answer goes: staged here, or a kernel caller's
	 * buffer, up to reply_cap; anything longer to the caller's pool.
	 */
	uint8_t dst;
	uint32_t reply_cap;
	uint8_t*kbuf;
	ipcbus_desc*spill;
	file*files[IPCBUS_MAX_FDS];
	uint16_t nfiles;
	// a value is checked where it lands, which takes 8 byte alignment
	uint64_t inline_buf[IPCBUS_INLINE_REPLY/8];
};

// one value of a property, checked, never changed once made
struct ipcbus_pvalue{
	unsigned refs;
	uint32_t len;
	uint64_t version;
	// who wrote it
	ipcbus_sender who;
	uint64_t data[];
};

struct ipcbus_property{
	unsigned refs;
	list revoke_node;
	mutex read_lock;
	spinlock read_state;
	work_struct read_work;
	completion read_done;
	wait_queue read_idle;
	ipcbus_pvalue*read_value;
	unsigned read_waiters;
	bool reading;
	int read_result;
	int read_error;
	void(*test_read_wait)(int error,void*data);
	uint64_t test_read_timeout_ms;
	void*test_read_data;
	ipcbus_kproperty_read_fn read;
	// who the running getter is for, kept with read_value until its last waiter leaves
	ipcbus_kread*read_ctx;
	// the getter uses read_ctx, so only that caller may reuse its value
	bool per_caller;
	// which worker result read_waiters are waiting on
	uint64_t read_gen;
	void*read_priv;
	ipcbus_entry*entry;
	// the owner's bus, NULL for a kernel property
	ipcbus_conn*conn;
	file*bus;
	uint64_t cookie;
	// under entry->lock: IPCBUS_PROP_*, and the value
	uint32_t flags;
	uint32_t required_cap;
	ipcbus_pvalue*value;
	task*reader_task;
	uint64_t reader_bus;
	uid_t reader_uid;
	gid_t reader_gid;
	bool scoped;
	bool value_ready;
	/*
	 * Under entry->lock: a persistent property whose owner went, with no
	 * owner_sub, review or conn, kept by its own reference until taken over.
	 */
	bool orphaned;
	// where the owner hears of writes by others; on no subscriber list
	ipcbus_sub*owner_sub;
	/*
	 * What a reviewed write is a call to: the owner's bus, or a kernel
	 * owner's review handler. In no namespace, so only a write reaches it.
	 */
	ipcbus_method*review;
	ipcbus_kproperty_review_fn fn;
	void*priv;
	// who made it, 0 for the kernel, and what it says it is, under entry->lock
	ipcbus_sender owner;
	ipcbus_pvalue*desc;
	// read: to read and watch it; write: to write it as anyone but its owner
	ipcbus_perm perm;
	// the user its name is counted against, and as how much: its owner's, left behind or not
	ipcbus_charge charged;
};

/*
 * How many of each object exist, for /kernel/ipcbus Stats: once every
 * process using the bus is gone, they all come back to where they were.
 */
typedef struct ipcbus_stats{
	uint32_t entries;
	uint32_t conns;
	uint32_t calls;
	uint32_t subs;
	uint32_t files;
	uint32_t windows;
	uint32_t properties;
	uint32_t values;
}ipcbus_stats;

extern unsigned ipcbus_alive_conns;
extern unsigned ipcbus_alive_calls;
extern unsigned ipcbus_alive_subs;
extern unsigned ipcbus_alive_windows;
extern unsigned ipcbus_alive_properties;
extern unsigned ipcbus_alive_values;
#ifdef CONFIG_FULL_SELFTEST
extern unsigned int ipcbus_value_releases;
#endif
extern void ipcbus_stats_get(ipcbus_stats*stats);
extern size_t ipcbus_files_inflight(void);

// where a payload comes from: kernel memory, or a user address in mm
typedef struct ipcbus_src{
	const void*kptr;
	mm_struct*mm;
	uintn_t uaddr;
	size_t len;
}ipcbus_src;

// a message on its way into a pool
typedef struct ipcbus_msg{
	uint16_t type;
	// IPCBUS_MSGF_* for its header
	uint16_t flags;
	// the name it is about, written into it, or NULL
	const ipcbus_entry*about;
	uint64_t cookie;
	uint64_t call_id;
	uint64_t seq;
	int32_t status;
	ipcbus_sender who;
	ipcbus_src data;
	// each queued copy takes its own in-flight references
	file*const*files;
	uint16_t nfiles;
	// an event for one bus's subscriptions only, by its id; 0 for all
	uint64_t to;
	int(*access_check)(const ipcbus_kread*read);
	bool supplied_seq;
}ipcbus_msg;

/*
 * Who owns a staged answer: the stage itself until one of the two ends
 * takes it. A commit installs the descriptor numbers and hands them to the
 * caller; a discard gives them back. Neither runs twice.
 */
typedef enum ipcbus_reply_stage{
	IPCBUS_REPLY_NONE,
	IPCBUS_REPLY_STAGED,
	IPCBUS_REPLY_COMMITTED,
}ipcbus_reply_stage;

// a kernel method's view of one call
struct ipcbus_kcall{
	bool kernel_origin;
	uint8_t internal_trust;
	// the request, checked and in kernel memory
	const uint8_t*req;
	size_t req_len;
	// the descriptors its FD and SHM values name, held until the handler returns
	file*const*files;
	uint16_t nfiles;
	ipcbus_sender who;
	// the caller's buffer: kernel memory, or a user address in mm
	void*kreply;
	mm_struct*mm;
	uintn_t ureply;
	uintn_t ufds;
	size_t cap;
	// a user caller's bus, where an answer longer than cap goes
	ipcbus_conn*caller;
	ipcbus_desc*spill;
	// an asynchronous call: every answer goes to the pool, as a REPLY
	bool to_pool;
	uint64_t cookie;
	size_t reply_len;
	bool replied;
	/* A secret request and answer stay out of monitors and traces. */
	bool secret;
	// IPCBUS_MSGF_ERROR for an error answer
	uint32_t reply_flags;
	// why the answer could not go into the caller's pool, which the caller is told
	int reply_error;
	// what a synchronous answer passes back, prepared, for the call to place in the caller
	file*reply_files[IPCBUS_MAX_FDS];
	uint16_t reply_nfiles;
	/* A staged synchronous answer: its bytes are in the caller (or in
	 * kreply), its descriptors prepared and its numbers taken, so the
	 * commit that installs them cannot fail. One owner at a time: the
	 * stage holds the slots and files until the commit hands them to the
	 * caller or the discard puts them back. */
	ipcbus_reply_stage stage;
	uint8_t*staged;
	size_t staged_len;
	uint16_t staged_nfiles;
	int32_t slots[IPCBUS_MAX_FDS];
	size_t nslots;
	/* How many committed numbers the caller's table now holds. */
	uint32_t installed_nfds;
	uint32_t fds_cap;
	uint32_t fd_flags;
	// a one way call: an answer goes nowhere
	bool noreply;
	// a kernel property's review: the value being written, the request's own bytes
	ipcbus_pvalue*value;
	// the live method entry, used by monitor delivery when answering
	ipcbus_entry*about;
	// the caller's ids, NULL for the kernel, which may see everything
	const perm_cred*cred;
	// the caller a caller-sensitive property value is made for
	const ipcbus_kread*read;
};

/*
 * A spinlock, since every call looks its method up under it. Nothing is
 * allocated while it is held: a new entry or a bigger table is made first
 * and the lookup done again.
 */
extern spinlock ipcbus_ns_lock;
extern const file_operations ipcbus_bus_ops;
extern const file_operations ipcbus_channel_ops;
extern const file_operations ipcbus_sub_ops;
extern const file_operations ipcbus_method_ops;
extern const file_operations ipcbus_async_ops;
extern const file_operations ipcbus_property_ops;

// pool.c
extern int ipcbus_pool_init(ipcbus_pool*pool,uint32_t size);
extern void ipcbus_pool_fini(ipcbus_pool*pool);
extern ipcbus_desc*ipcbus_pool_alloc_locked(ipcbus_pool*pool,uint32_t size);
extern void ipcbus_pool_free_locked(ipcbus_pool*pool,ipcbus_desc*d);
// d counted in uid's share of pool until it is freed: 0, or ENOBUFS past half of its bytes or descriptors
extern int ipcbus_pool_share_locked(ipcbus_pool*pool,ipcbus_desc*d,uint32_t uid);
extern int ipcbus_pool_process_locked(ipcbus_pool*pool,ipcbus_desc*d,uint32_t pid);
extern ipcbus_desc*ipcbus_pool_find_locked(ipcbus_pool*pool,uint32_t handle);
extern uint32_t ipcbus_pool_handle(const ipcbus_pool*pool,const ipcbus_desc*d);
// one reference to a copy of cred, NULL with no memory; alloc_flags 0 under a spinlock
extern ipcbus_snap*ipcbus_snap_new(const perm_cred*cred,uint32_t alloc_flags);
extern const ipcbus_snap*ipcbus_snap_get(const ipcbus_snap*snap);
// never waits, so it may be called with a conn's lock held
extern void ipcbus_snap_put(const ipcbus_snap*snap);
#ifdef CONFIG_FULL_SELFTEST
// the task ipcbus_snap_new has no memory for
extern const task*ipcbus_snap_test_fail;
#endif
// the pool space a message takes: header, descriptors, the name it is about, payload
extern uint32_t ipcbus_msg_size(size_t len,uint16_t nfiles,size_t namelen);

// conn.c
extern ipcbus_conn*ipcbus_conn_new(uint32_t pool_size,bool kernel,int*error);
extern ipcbus_conn*ipcbus_conn_get(ipcbus_conn*conn);
extern void ipcbus_kwatch_put(ipcbus_kwatch*w);
extern void ipcbus_conn_put(ipcbus_conn*conn);
extern bool ipcbus_conn_shutdown_begin(ipcbus_conn*conn);
extern void ipcbus_conn_shutdown_finish(ipcbus_conn*conn);
extern void ipcbus_conn_shutdown(ipcbus_conn*conn);
#ifdef CONFIG_FULL_SELFTEST
extern void(*ipcbus_conn_recv_test_hook)(ipcbus_conn*conn,unsigned phase);
#endif
extern ipcbus_conn*ipcbus_conn_from_file(file*fo);
extern int ipcbus_conn_reserve_locked(ipcbus_conn*conn,const ipcbus_msg*msg,ipcbus_desc**out);
extern int ipcbus_conn_fill(ipcbus_conn*conn,ipcbus_desc*d,const ipcbus_msg*msg,const void*copy);
extern uint8_t*ipcbus_conn_payload(ipcbus_conn*conn,ipcbus_desc*d);
extern int ipcbus_conn_attach(ipcbus_conn*conn,ipcbus_desc*d,file*const*files,uint16_t nfiles);
extern void ipcbus_conn_queue_locked(ipcbus_conn*conn,ipcbus_qnode*q);
// a reference to cred as a snapshot, the conn's last one if it still says the same; NULL with no memory
extern const ipcbus_snap*ipcbus_conn_snap_locked(ipcbus_conn*conn,const perm_cred*cred);
/*
 * Take a message or a REPLY record off the queue onto trash, and finish
 * with it in ipcbus_conn_flush once the lock is dropped: what it holds may
 * not be released under a spinlock.
 */
extern void ipcbus_conn_discard_locked(ipcbus_conn*conn,ipcbus_desc*d,list_queue*trash);
extern void ipcbus_conn_discard_ctl_locked(ipcbus_conn*conn,ipcbus_qnode*q,list_queue*trash);
extern void ipcbus_conn_flush(ipcbus_conn*conn,list_queue*trash);
extern int ipcbus_conn_commit(ipcbus_conn*conn,ipcbus_desc*d,int error);
/*
 * A message put straight in conn's pool for one that has not received it,
 * an answer or a property's value: reserved and written, but still the
 * kernel's (FILL), so the receiver cannot release it by handle until
 * ipcbus_conn_give hands it over and says its handle. Until then
 * ipcbus_conn_drop undoes it, and nothing else may.
 */
extern int ipcbus_conn_spill(ipcbus_conn*conn,const ipcbus_msg*msg,const void*copy,ipcbus_desc**out);
extern uint32_t ipcbus_conn_give(ipcbus_conn*conn,ipcbus_desc*d);
extern void ipcbus_conn_drop(ipcbus_conn*conn,ipcbus_desc*d);
typedef struct ipcbus_recv_batch{
	ipcbus_conn*conn;
	ipcbus_desc*items[IPCBUS_RECV_BATCH];
	uint16_t nfds[IPCBUS_RECV_BATCH];
	size_t count;
	uint32_t flags;
	bool locked;
	bool conn_ref;
}ipcbus_recv_batch;
extern int ipcbus_conn_recv(ipcbus_conn*conn,const uint32_t*release,size_t nrelease,struct ipcbus_recv_ent*ents,size_t cap,int timeout_ms,uint32_t flags,size_t*count,ipcbus_recv_batch*batch);
extern int ipcbus_conn_recv_as(ipcbus_conn*conn,const uint32_t*release,size_t nrelease,struct ipcbus_recv_ent*ents,size_t cap,int timeout_ms,uint32_t flags,const perm_cred*caller,size_t*count,ipcbus_recv_batch*batch);
extern void ipcbus_conn_recv_finish(ipcbus_recv_batch*batch,bool delivered);
extern int ipcbus_conn_info(ipcbus_conn*conn,struct ipcbus_info*info);

// namespace.c
extern int ipcbus_copy_names(mm_struct*mm,uintn_t upath,uintn_t uname,char*path,char*name);
extern int ipcbus_copy_path(mm_struct*mm,uintn_t upath,char*path);
// IPCBUS_REG_* of a subscription as its IPCBUS_SUB_* mode and object kind
extern int ipcbus_sub_flags(uint32_t flags,uint8_t*mode,uint8_t*kind);
extern int ipcbus_entry_get(uint8_t kind,const char*path,const char*name,bool create,ipcbus_entry**out);
extern ipcbus_entry*ipcbus_entry_ref(ipcbus_entry*e);
extern void ipcbus_entry_put(ipcbus_entry*e);
/*
 * One more name at path held by the current task's user, as a channel,
 * method, subscription or property it makes through a bus of its own,
 * user: 0 with *charge what to give back, nobody's for root and the
 * kernel, or EDQUOT, or ENOSPC with too many users.
 */
extern int ipcbus_name_charge(bool user,const char*path,ipcbus_charge*charge);
// given back, and *charge then nobody's, so giving it back twice does nothing
extern void ipcbus_name_uncharge(ipcbus_charge*charge);
/*
 * A value or description of weight more kept by the holder of charge, on
 * the same user: 0, or EDQUOT. Nobody's charge, root's or the kernel's,
 * always has room.
 */
extern int ipcbus_charge_grow(ipcbus_charge*charge,uint32_t weight);
// one of weight let go of; never more than the charge holds
extern void ipcbus_charge_shrink(ipcbus_charge*charge,uint32_t weight);
// what keeping v weighs, 0 for none
static inline uint32_t ipcbus_value_weight(const ipcbus_pvalue*v){
	return v?v->len/IPCBUS_CHARGE_BYTES:0;
}
// how many names exist, which the self test expects back at 0
extern size_t ipcbus_entry_count(void);
extern size_t ipcbus_entry_count_prefix(const char*prefix);
extern int ipcbus_namespace_prepare(const char*prefix);
extern int ipcbus_namespace_list(const char*prefix,ipcbus_writer*w);
extern bool ipcbus_entry_listening(ipcbus_entry*entry);
// false only when nobody can be; takes no lock, for an interrupt handler
extern bool ipcbus_entry_maybe_listening(ipcbus_entry*entry);
extern size_t ipcbus_entry_page(const char*prefix,const char*path,const char*name,uint8_t kind,ipcbus_entry**out,size_t cap,bool*more);
extern size_t ipcbus_entry_page_visible(const char*prefix,const char*path,const char*name,uint8_t kind,ipcbus_entry**out,size_t cap,bool*more,const ipcbus_kread*read,const perm_cred*cred);
extern bool ipcbus_entry_visible(const ipcbus_entry*entry,const ipcbus_kread*read);
extern size_t ipcbus_entry_collect_visible(const char*prefix,bool deep,ipcbus_entry**out,size_t cap,size_t*total,const ipcbus_kread*read,const perm_cred*cred);
extern bool ipcbus_listed_write(ipcbus_writer*w,ipcbus_entry*entry,ipcbus_kcall*call,unsigned nested);
// whether a checked value is an error answer's, {"error": STRING, "message": STRING}
extern int ipcbus_error_check(const void*data,size_t len);
// whether e's path is prefix, of len bytes, or below it
extern bool ipcbus_path_under(const ipcbus_entry*e,const char*prefix,size_t len);
/*
 * References to the entries under prefix, or with deep false right at it,
 * at most cap of them, in no particular order; *total says how many there
 * are. Only what is under prefix is looked at, whatever else there is.
 */
extern size_t ipcbus_entry_collect(const char*prefix,bool deep,ipcbus_entry**out,size_t cap,size_t*total);
// SipHash-2-4 of len bytes of data under key, for tables a user can fill with names of their choosing
extern uint64_t ipcbus_siphash(const uint64_t key[2],const void*data,size_t len);
/*
 * A new description of an object of e, which takes value, NULL to take it
 * away, counted on charge, NULL for the kernel's: 0, or EDQUOT.
 */
extern int ipcbus_describe(ipcbus_entry*e,ipcbus_pvalue**slot,ipcbus_pvalue*value,ipcbus_charge*charge);
// the current task, sending from bus, which may be NULL
extern void ipcbus_sender_current(ipcbus_sender*who,const ipcbus_conn*bus);
extern void ipcbus_sender_put(ipcbus_sender*who);
extern void ipcbus_sender_copy(ipcbus_sender*to,const ipcbus_sender*from);
extern void ipcbus_cred_bound(const perm_cred*current,const perm_cred*ceiling,perm_cred*out);
extern void ipcbus_cred_invalid(perm_cred*out);
extern bool ipcbus_conn_cred_bound(ipcbus_conn*conn,const perm_cred*current,perm_cred*out);
// the same with conn->lock held
extern bool ipcbus_conn_cred_bound_locked(const ipcbus_conn*conn,const perm_cred*current,perm_cred*out);
extern bool ipcbus_conn_cred_live(ipcbus_conn*conn,const perm_cred*current);
extern int ipcbus_src_read(const ipcbus_src*src,size_t off,void*dst,size_t len);

extern bool cgroup_matches_unit(cgroup*cg,const char*unit);
extern bool cgroup_matches_component(cgroup*cg,const char*unit,const char*component);
extern bool cgroup_matches_display_component(cgroup*cg,const char*unit,const char*display,const char*component);
extern bool cgroup_matches_display_app(cgroup*cg,const char*unit,const char*display);

// perm.c
// an object's permissions, made by who, NULL for the kernel, with the permission bits of mode
extern void ipcbus_perm_init(ipcbus_perm*perm,const ipcbus_sender*who,uint32_t mode);
extern void ipcbus_perm_fini(ipcbus_perm*perm);
// whether cred, NULL for the kernel, may do want (PERM_*) to an object with perm, its entry's lock held
extern bool ipcbus_perm_allows_locked(const ipcbus_perm*perm,const perm_cred*cred,uint32_t want);
// whether a listing shows the name of an object with perm to a caller on bus, its entry's lock held
extern bool ipcbus_perm_listed_locked(const ipcbus_perm*perm,uint64_t bus,const perm_cred*cred);
extern void ipcbus_principal_current(ipcbus_principal*principal);
extern bool ipcbus_cred_live(const ipcbus_conn*conn,const ipcbus_principal*principal,perm_cred*cred);
extern bool ipcbus_read_live(const ipcbus_sub*sub,ipcbus_kread*read);
extern bool ipcbus_sub_may_see(const ipcbus_sub*sub,const char*path);
// the same with the lock of the subscription's bus held
extern bool ipcbus_sub_may_see_locked(const ipcbus_sub*sub,const char*path);
// the same, taking the lock of e, the entry of the object
extern bool ipcbus_perm_allows(ipcbus_entry*e,const ipcbus_perm*perm,const perm_cred*cred,uint32_t want);
// the permissions of the object e names, e->lock held, NULL while there is none
extern const ipcbus_perm*ipcbus_entry_perm_locked(const ipcbus_entry*e);
// a copy, its list referenced, to be let go with ipcbus_perm_fini
extern void ipcbus_perm_copy(ipcbus_entry*e,const ipcbus_perm*perm,ipcbus_perm*out);
/*
 * IPCBUS_CTL_SET_PERM by cred, NULL for the kernel, which may change
 * anything: IPCBUS_PERM_* flags say what, data and len the list.
 */
extern int ipcbus_perm_change(ipcbus_entry*e,ipcbus_perm*perm,const perm_cred*cred,uint32_t flags,uint32_t uid,uint32_t gid,uint32_t mode,const void*data,size_t len);

// channel.c
extern int ipcbus_channel_create(file*bus,const char*path,const char*name,uint32_t mode,ipcbus_channel**out);
extern int ipcbus_channel_create_bus(file*bus,const char*path,const char*name,uint32_t mode,uint64_t owner_bus,ipcbus_channel**out);
extern int ipcbus_channel_create_cap(const char*path,const char*name,uint32_t mode,unsigned cap,ipcbus_channel**out);
extern void ipcbus_channel_destroy(ipcbus_channel*ch);
extern void ipcbus_channel_revoke(ipcbus_channel*ch);
extern int ipcbus_channel_send(ipcbus_channel*ch,const ipcbus_msg*msg);
/*
 * kind is IPCBUS_KIND_CHANNEL, or the property or method to watch: EACCES
 * when the channel or property is there and its maker may not read it.
 */
extern int ipcbus_sub_create(ipcbus_conn*conn,file*bus,uint8_t kind,const char*path,const char*name,uint64_t cookie,ipcbus_sub**out);
// one to a prefix, of an IPCBUS_SUB_* mode other than NAME
extern int ipcbus_sub_create_prefix(ipcbus_conn*conn,file*bus,uint8_t mode,uint8_t kind,const char*prefix,uint64_t cookie,ipcbus_sub**out);
/*
 * An object of e came or went, e->lock held: its subscribers and the
 * watchers of names above it are told, in that order behind what they had.
 */
extern void ipcbus_entry_changed_locked(ipcbus_entry*e,bool up);
extern void ipcbus_entry_changed_perm_locked(ipcbus_entry*e,bool up,const ipcbus_perm*perm);
// a copy of a call or answer about e, whose payload is in kernel memory, for every monitor of it
extern void ipcbus_monitor(ipcbus_entry*e,const ipcbus_msg*msg,const void*payload);
/*
 * Have a method nobody serves started by the activator over it, and wait
 * for it up to timeout_ms: the method, referenced, or ENOENT when there is
 * no activator, ETIMEDOUT, EINTR, or what the activator said went wrong.
 */
extern int ipcbus_activate(const char*path,const char*name,int timeout_ms,ipcbus_method**out);
// the activator sub could not start path's name: the callers waiting for it fail with error
extern int ipcbus_activation_failed(ipcbus_sub*sub,const char*path,const char*name,int error);
// a method came, entry->lock held: callers waiting for it to be started go on
extern void ipcbus_entry_appeared_locked(ipcbus_entry*e);
// a subscription of conn to e on no list, which only ipcbus_entry_send's extra reaches
extern ipcbus_sub*ipcbus_sub_new(ipcbus_conn*conn,ipcbus_entry*e,uint64_t cookie,int*error);
extern void ipcbus_sub_destroy(ipcbus_sub*sub);
extern ipcbus_sub*ipcbus_sub_get(ipcbus_sub*sub);
extern void ipcbus_sub_put(ipcbus_sub*sub);
// bind the object with perm at e to bus, telling those who lose sight of it that it went
extern void ipcbus_entry_bind(ipcbus_entry*e,ipcbus_perm*perm,uint64_t bus);
// the same for the other bus it is shown to
extern void ipcbus_entry_bind_peer(ipcbus_entry*e,ipcbus_perm*perm,uint64_t bus);
#define IPCBUS_SEND_SUBS  0x1U
// the message takes the entry's next sequence number
#define IPCBUS_SEND_STAMP 0x2U
/*
 * Send a message to the entry's subscribers as of now, with SEND_SUBS,
 * and to extra if given. Never waits for a receiver.
 */
extern int ipcbus_entry_send(ipcbus_entry*e,const ipcbus_msg*msg,uint32_t how,ipcbus_sub*extra);
/*
 * The messages of one write to their entries' subscribers, entries[i]'s
 * made by msg_of, IPCBUS_MSGF_MORE on each but the last a subscriber gets.
 */
extern void ipcbus_entry_send_batch(ipcbus_entry*const*entries,size_t n,void(*msg_of)(ipcbus_entry*e,ipcbus_msg*msg));

// property.c
extern ipcbus_pvalue*ipcbus_pvalue_get(ipcbus_pvalue*v);
extern void ipcbus_pvalue_put(ipcbus_pvalue*v);
// a value read from src, checked, written by who
extern int ipcbus_pvalue_new(const ipcbus_src*src,const ipcbus_sender*who,ipcbus_pvalue**out);
// the CHANGED message that carries a value
extern void ipcbus_pvalue_msg(const ipcbus_pvalue*v,ipcbus_msg*msg);
// taking over an orphan takes being its owning user, or root, else EACCES
extern int ipcbus_property_create(ipcbus_conn*conn,file*bus,const char*path,const char*name,uint64_t cookie,uint32_t flags,uint32_t mode,ipcbus_pvalue*value,ipcbus_kproperty_review_fn fn,void*priv,ipcbus_property**out);
extern int ipcbus_property_create_reader(const char*path,const char*name,uint32_t flags,uint32_t mode,uint64_t owner_bus,ipcbus_pvalue*value,ipcbus_kproperty_review_fn fn,ipcbus_kproperty_read_fn read,void*priv,bool per_caller,ipcbus_property**out);
extern int ipcbus_property_refresh(ipcbus_property*prop,ipcbus_pvalue**value,const ipcbus_kread*read);
extern void ipcbus_property_destroy(ipcbus_property*prop);
// the owner's handle closed: a persistent property is orphaned, any other destroyed
extern void ipcbus_property_release(ipcbus_property*prop);
// whether a bus is the property's owner, as opposed to anyone else
extern bool ipcbus_property_owned_by(ipcbus_property*prop,ipcbus_conn*conn);
extern ipcbus_property*ipcbus_property_get(ipcbus_property*prop);
extern void ipcbus_property_put(ipcbus_property*prop);
extern int ipcbus_property_set_flags(ipcbus_property*prop,uint32_t flags);
extern int ipcbus_property_set_flags_cred(ipcbus_property*prop,uint32_t flags,
	const perm_cred*cred);
extern int ipcbus_property_set_reader(ipcbus_property*prop,task*reader,uint64_t bus);
/*
 * The property of that name and its current value, both referenced, if
 * cred, NULL for the kernel, may do want to it, else EACCES.
 */
extern int ipcbus_property_lookup(const char*path,const char*name,const perm_cred*cred,uint32_t want,ipcbus_property**prop,ipcbus_pvalue**value);
extern int ipcbus_property_lookup_read(const char*path,const char*name,const perm_cred*cred,uint32_t want,const ipcbus_kread*read,ipcbus_property**prop,ipcbus_pvalue**value);
/*
 * Write a value: by the owner, or by someone else, cred, NULL for the
 * kernel, which the owner may have forbidden (EACCES) or kept to review:
 * then caller, the writer's bus or NULL, waits for the owner's answer in
 * *status. Takes value either way.
 */
extern int ipcbus_property_write(ipcbus_property*prop,ipcbus_pvalue*value,bool owner,const perm_cred*cred,ipcbus_conn*caller,int timeout_ms,int32_t*status,uint64_t*version);
/*
 * The owner's write of n properties at once, which takes values: all of
 * them, or none when one is gone. Reading every property at a path takes
 * the same locks, so it sees all of such a write or none, written to w as
 * a MAP's keys and values, with how many in *count, leaving out those cred
 * may not read.
 */
extern int ipcbus_property_write_many(ipcbus_property**props,ipcbus_pvalue**values,
	size_t n,bool owner,const perm_cred*cred);
extern int ipcbus_property_read_path(const char*path,const perm_cred*cred,const ipcbus_kread*read,ipcbus_writer*w,int*count);
extern bool ipcbus_property_allows(const ipcbus_property*prop,const perm_cred*cred,uint32_t want);
/*
 * A value too long for the reader's buffer, put in its pool as a CHANGED
 * message it releases like a received one.
 */
extern int ipcbus_pvalue_spill(ipcbus_conn*conn,const ipcbus_pvalue*value,ipcbus_desc**out);

// method.c
// flags are IPCBUS_REG_ALLOW_REPLACE, REPLACE and QUEUE, for a bus's method
extern int ipcbus_method_create(ipcbus_conn*conn,file*bus,const char*path,const char*name,uint64_t cookie,uint32_t flags,uint32_t mode,uint64_t owner_bus,ipcbus_kmethod_fn fn,void*priv,ipcbus_method**out);
extern int ipcbus_method_create_group(ipcbus_conn*conn,file*bus,const char*path,const char*name,
	uint64_t cookie,uint32_t flags,uint32_t mode,gid_t gid,uint64_t owner_bus,
	ipcbus_kmethod_fn fn,void*priv,ipcbus_method**out);
// whether a method has its name, rather than waiting for it or having lost it
extern bool ipcbus_method_owns(ipcbus_method*m);
// one in no namespace, for e, which only whoever holds it can call
extern ipcbus_method*ipcbus_method_new(ipcbus_conn*conn,ipcbus_entry*e,uint64_t cookie,ipcbus_kmethod_fn fn,void*priv);
extern void ipcbus_method_destroy(ipcbus_method*m);
extern ipcbus_pending*ipcbus_pending_get(ipcbus_pending*p);
extern void ipcbus_pending_put(ipcbus_pending*p);
extern bool ipcbus_pending_forget_locked(ipcbus_pending*p);
extern bool ipcbus_pending_target_authorized(const ipcbus_pending*p);
extern void ipcbus_pending_fail(ipcbus_pending*p,int error);
extern int ipcbus_kmethod_invoke(ipcbus_method*m,ipcbus_kcall*kc,int32_t*status);
// the method of that name, referenced, if cred, NULL for the kernel, may call it, else EACCES
extern int ipcbus_call_lookup(const char*path,const char*name,const perm_cred*cred,ipcbus_method**out);
extern ipcbus_method*ipcbus_method_get(ipcbus_method*m);
extern void ipcbus_method_put(ipcbus_method*m);
/*
 * A call to a method served by a bus: make it, say where the answer goes
 * (dst and its fields), then start it, and either wait for it or hand it
 * to an async descriptor. On failure to start, the call is abandoned.
 */
extern ipcbus_pending*ipcbus_pending_new(ipcbus_conn*caller,ipcbus_method*m,bool async);
// called once at task init: calls come from a cache of their own after that
extern void ipcbus_pending_cache_init(void);
extern int ipcbus_call_start(ipcbus_pending*p,const ipcbus_msg*msg);
// a call to a bus's method that nobody waits for an answer to
extern int ipcbus_call_oneway(ipcbus_method*m,const ipcbus_msg*msg,
	const perm_cred*cred);
extern int ipcbus_call_wait(ipcbus_pending*p,int timeout_ms);
extern void ipcbus_call_abandon(ipcbus_pending*p);
extern void ipcbus_call_finish(ipcbus_pending*p,int error,int32_t status);
extern int ipcbus_reply(ipcbus_conn*server,uint64_t call_id,int32_t status,const ipcbus_msg*msg);
extern int ipcbus_call_authorized(ipcbus_conn*server,uint64_t call_id,struct ipcbus_call_subject*subject);
extern int ipcbus_method_create_service(const char*path,const char*name,const char*service,ipcbus_kmethod_fn fn,void*priv,ipcbus_method**out);

// policy.c: whether the current task may make names under path, or monitor a prefix
extern bool ipcbus_policy_allows(const char*path);
extern bool ipcbus_policy_may_activate(const char*path);
extern bool ipcbus_entry_sensitive(const ipcbus_entry*entry);
// kernel-owned names cannot be taken, replaced or given away by user policy
// the current caller's authority for a property value read on its behalf
extern void ipcbus_read_current(ipcbus_kread*read,const ipcbus_conn*bus);
extern void ipcbus_read_bound(ipcbus_kread*read,const ipcbus_conn*bus,const perm_cred*cred);
extern int ipcbus_path_reserve(ipcbus_conn*manager,const char*path,const char*unit,uint64_t*generation);
extern int ipcbus_path_release(ipcbus_conn*manager,const char*path,const char*unit,uint64_t generation);
extern int ipcbus_path_bind(ipcbus_conn*manager,ipcbus_conn*recipient,const char*path,uint64_t lease_bus,uint64_t generation);
extern int ipcbus_path_claim(ipcbus_conn*connection,const char*path);
extern bool ipcbus_path_allows_pool(ipcbus_conn*connection);
extern mutex ipcbus_publication_lock;
#ifdef CONFIG_FULL_SELFTEST
extern void(*ipcbus_path_revoke_test_hook)(void);
extern void(*ipcbus_path_disconnect_test_hook)(ipcbus_conn*);
extern int(*ipcbus_path_bind_test_hook)(ipcbus_conn*);
extern void(*ipcbus_conn_reserve_test_hook)(ipcbus_conn*,unsigned phase);
extern void(*ipcbus_property_read_path_test_hook)(ipcbus_entry*,ipcbus_property*);
extern void(*ipcbus_review_cred_test_hook)(const perm_cred*);
#endif
extern void ipcbus_method_evict_locked(ipcbus_entry*entry,list_queue*retired);
extern void ipcbus_method_revoke(ipcbus_method*method);
extern int ipcbus_path_observe(ipcbus_conn*connection,const char*path,bool activate);
extern void ipcbus_path_disconnect(ipcbus_conn*connection);
extern void ipcbus_path_register(ipcbus_conn*connection);
extern void ipcbus_path_unregister(ipcbus_conn*connection);
extern bool ipcbus_policy_path_allowed(const char*path,bool kernel);
extern bool ipcbus_policy_may_monitor(const char*prefix);
// whether the current task may keep what outlives it under path: root, or whom the rule over it lets in
extern bool ipcbus_policy_owns(const char*path);
// whether a monitor made with cred is shown what goes on at e: what the rule over e's path lets in
extern bool ipcbus_policy_may_see(const ipcbus_entry*e,const perm_cred*cred);
extern bool ipcbus_policy_may_see_path(const char*path,const perm_cred*cred);
// whether one with cred may have e's name now, as ipcbus_policy_allows says of the current task
extern bool ipcbus_policy_may_hold(const ipcbus_entry*e,const perm_cred*cred);
extern bool ipcbus_policy_has_grant(const char *path, const perm_cred *cred);
// a rule that only uid, and members of gid unless it is -1, may make names under prefix
extern int ipcbus_policy_set(const char*prefix,uint32_t uid,int64_t gid);
extern int ipcbus_policy_remove(const char*prefix);
// every rule as an ARRAY, how many, or less than 0 for an errno
extern int ipcbus_policy_write(ipcbus_writer*w);

// shm.c
extern const file_operations ipcbus_shm_ops;
extern int ipcbus_shm_resolve(file*fo,uint64_t offset,uint64_t size,bool writable,file**backing,uint64_t*start);
extern int ipcbus_shm_window(file*fo,uint64_t offset,uint64_t size,bool writable,file**out,uint64_t*inner);

// fdpass.c
extern int ipcbus_prepare(uint8_t*data,size_t len,file*const*files,uint16_t nfiles,file**out);
extern int ipcbus_files_get(mm_struct*mm,uintn_t ufds,uint32_t nfds,file**files);
extern void ipcbus_files_put(file*const*files,size_t n);
extern int ipcbus_files_dup(file*const*files,size_t n,file***out);
// descriptors waiting in a queue, charged to the user who sent them: 0 or ETOOMANYREFS
extern int ipcbus_files_charge(uint64_t uid, size_t n);
extern void ipcbus_files_uncharge(uint64_t uid, size_t n);
// the current sender's UID, or UINT64_MAX for uncharged senders
extern uint64_t ipcbus_files_sender(void);
extern size_t ipcbus_files_install(file**files,size_t n,uint32_t flags,int32_t*fds);
/*
 * In two steps, for numbers that go out before anything is behind them: up
 * to n numbers set aside, how many; then the first nfds of files put at
 * them, every in-flight reference of the n dropped either way. Numbers set
 * aside and not used are given back with ipcbus_files_unreserve.
 */
extern size_t ipcbus_files_reserve(size_t n,int32_t*fds);
extern void ipcbus_files_unreserve(const int32_t*fds,size_t n);
extern void ipcbus_files_place(file**files,size_t n,const int32_t*fds,size_t nfds,uint32_t flags);

#endif
