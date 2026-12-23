/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS, the kernel message bus: the system call interface
 *
 * Objects live in one flat namespace keyed by a path and a name, such as
 * "/desktop/session0/shell" and "Open". A channel carries events from its
 * owner to every subscriber, a method takes calls from anyone and answers
 * them, a property holds a value the kernel keeps for its owner, which
 * anyone may read and watch. There is no broker process: the kernel copies
 * a message straight from the sender's memory into the receiver.
 *
 * Every handle is a descriptor and closing it undoes it: the bus (one
 * receive queue), a channel, a subscription, a method, a property and an
 * asynchronous call. A child handle keeps its bus open.
 *
 * For paths without a service reservation, publication requires
 * CAP_SYS_ADMIN or an explicit prefix grant:
 * /kernel/ipcbus Policy delegates prefixes to a user or group, with the
 * longest matching prefix deciding. Reserved paths require a live
 * service lease bound to the publishing bus and service identity.
 * /kernel publication, activation and monitoring are reserved for the kernel.
 * Userspace monitors never receive /kernel messages, including monitors
 * of /. Capabilities and prefix grants do not override this boundary.
 * Other monitors require prefix ownership or CAP_SYS_ADMIN. Every message
 * says the sender's effective user and group.
 *
 * Each channel, method and property has an owning user and group, its
 * maker's effective ones, and permission bits: methods default to 0700,
 * properties and channels to 0444, unless overridden by IPCBUS_REG_MODE
 * or the bus mode. A POSIX access control list may further control access.
 * CAP_IPC_OWNER bypasses read, write and execute mode checks after bus
 * ownership and subject capability checks.
 * CAP_DAC_OVERRIDE permits method execution only while an execute bit is set.
 * Read permission on a channel is to receive its events, on a property to
 * read its value and watch it; write permission on a property is to write
 * it as someone other than its owner; execute permission on a method is
 * to call it. Delayed delivery and queued name acquisition recheck the
 * live creator's credentials and current prefix policy, failing closed
 * when the creator has exited. Receiving monitors and activators also
 * checks the receiver. A receive pool mapping cannot survive fork, and
 * importing it requires its original UID, groups and capabilities.
 * A subscription is checked with the maker's current ids, both
 * when it is made and for each message it would get, so taking a right
 * away stops what it delivers at once. Its owner, or CAP_SYS_ADMIN, changes
 * them with IPCBUS_CTL_SET_PERM through the object's descriptor; userspace
 * cannot change permissions of kernel objects.
 *
 * A property's owner always writes it. Anyone else may too, unless the
 * owner made it IPCBUS_PROP_READONLY; with IPCBUS_PROP_REVIEW their write
 * goes to the owner as a SET to accept or refuse, and otherwise it takes
 * effect at once and the owner is told with a CHANGED. Watchers subscribe
 * with IPCBUS_REG_PROPERTY: UP and the current value first, then a CHANGED
 * for every new one. A property's value carries no descriptors.
 *
 * Received messages land in a receive pool, which the receiver maps read
 * only (mmap of the bus descriptor, MAP_SHARED, PROT_READ). ipcbus_recv
 * hands back where each one is; the receiver returns the space by passing
 * the message's handle to a later ipcbus_recv, which saves a call per batch.
 *
 * Fields are fixed width and pointers travel as uint64_t, so the layout is
 * the same for 32 and 64 bit callers.
 */
#ifndef _SYS_IPCBUS_H
#define _SYS_IPCBUS_H
#include<stdint.h>
#include<fcntl.h>

// both include the terminating NUL
#define IPCBUS_PATH_MAX 256
#define IPCBUS_PATH_DEPTH_MAX 32U
#define IPCBUS_NAME_MAX 64
/* Service groups shared with the initial account database. */
#define IPCBUS_GROUP_POWER 3007U
// descriptors passed with one message, FD and SHM values together
#define IPCBUS_MAX_FDS 16

// receive pool size, a power of two; 0 asks for the default
#define IPCBUS_POOL_MIN     0x10000U
#define IPCBUS_POOL_DEFAULT 0x40000U
#define IPCBUS_POOL_MAX     0x400000U
// a message never takes more than half of the pool, or this
#define IPCBUS_PAYLOAD_MAX  0x100000U
// every message in the pool starts on this boundary
#define IPCBUS_ALIGN 64U
// ipcbus_recv_ent.off of a record that has no data in the pool
#define IPCBUS_OFF_NONE 0xFFFFFFFFU
// a synchronous answer up to this long comes back in the call's own buffer
#define IPCBUS_REPLY_INLINE 512U
#define IPCBUS_LIST_PAGE_MAX 64U
#define IPCBUS_LIST_PAGE_BYTES 32768U
// the largest value a property holds
#define IPCBUS_PROPERTY_MAX 0x10000U
// supplementary groups carried with a sender's send-time credentials
#define IPCBUS_MAX_GROUPS 32U

// descriptor flags for every call that returns one, and for passed fds
#define IPCBUS_CLOEXEC O_CLOEXEC
/* create: each caller process may hold at most a quarter of the receive pool. */
#define IPCBUS_FAIR_CALLS 0x0001U

enum ipcbus_msg_type{
	// a channel event, in the pool
	IPCBUS_MSG_EVENT  = 1,
	// a call to one of our methods, in the pool; answer with ipcbus_reply
	IPCBUS_MSG_CALL   = 2,
	/*
	 * The answer to an asynchronous call. In the pool when the method
	 * answered; with no data (off is IPCBUS_OFF_NONE) when the call failed,
	 * and then arg is the negative errno.
	 */
	IPCBUS_MSG_REPLY  = 3,
	// events this subscription dropped because its queue was full, in arg
	IPCBUS_MSG_LOST   = 4,
	// the channel, method or property this subscription names went away
	IPCBUS_MSG_HANGUP = 5,
	// the channel, method or property this subscription names exists, or came back
	IPCBUS_MSG_UP     = 6,
	/*
	 * A property's value, in the pool: for a watcher the current one and
	 * then each new one, for the owner each one someone else wrote. seq is
	 * its version and the sender is who wrote it.
	 */
	IPCBUS_MSG_CHANGED = 7,
	/*
	 * To the owner of an IPCBUS_PROP_REVIEW property: someone asks to write
	 * the value in the pool. Answer with ipcbus_reply and no data; 0 or
	 * more accepts, the owner having written whatever it accepted, less
	 * than 0 refuses.
	 */
	IPCBUS_MSG_SET    = 8,
	// to a method made with IPCBUS_REG_QUEUE and its kin: the name is its own now, or no longer
	IPCBUS_MSG_NAME_ACQUIRED = 9,
	IPCBUS_MSG_NAME_LOST     = 10,
	// to an activator: start whatever serves the method named in the header
	IPCBUS_MSG_ACTIVATE      = 11,
	// a received call was withdrawn; arg is its call id, cookie the method's
	IPCBUS_MSG_CANCEL        = 12,
};

// what kind of object a name is, as ipcbus_msg_hdr.kind and listings say
enum ipcbus_object{
	IPCBUS_OBJ_CHANNEL  = 1,
	IPCBUS_OBJ_METHOD   = 2,
	IPCBUS_OBJ_PROPERTY = 3,
};

// ipcbus_msg_hdr.flags: the receiver could not take every passed descriptor
#define IPCBUS_MSGF_FDS_TRUNC 0x1
// a monitor's copy of a message that went to someone else
#define IPCBUS_MSGF_MONITOR   0x2
// an answer that is an error, see IPCBUS_REPLY_ERROR
#define IPCBUS_MSGF_ERROR     0x4
// a call nobody waits for an answer to, see IPCBUS_CALL_NOREPLY
#define IPCBUS_MSGF_NOREPLY   0x8
/*
 * To a watcher of properties under a prefix: more changes of the same
 * write of several properties follow, the last of them without this. A
 * change of some other property may come between them.
 */
#define IPCBUS_MSGF_MORE      0x10
/* The payload belongs to a method made with IPCBUS_REG_SECRET. */
#define IPCBUS_MSGF_SECRET    0x20
/*
 * The sender was a full root admin when it sent: real and effective user id 0,
 * every capability and the admin role, the test that every gate of the kernel
 * uses. A service that lets root admins past a check relies on this alone.
 */
#define IPCBUS_MSGF_ADMIN     0x40

/*
 * What the kernel writes at the start of each message in the pool. The
 * passed descriptors, already installed in the receiver, follow at fds_off
 * and the payload at payload_off, both counted from the header.
 */
struct ipcbus_msg_hdr{
	uint16_t type;
	uint16_t flags;
	// bytes the message takes in the pool, header included
	uint32_t size;
	// what the subscription, method or asynchronous call was given
	uint64_t cookie;
	// CALL: what to pass to ipcbus_reply
	uint64_t call_id;
	// EVENT: the channel's sequence number, a gap means events were lost; CHANGED: the version
	uint64_t seq;
	// the sender, stamped by the kernel; zero for the kernel itself
	int32_t pid;
	int32_t tgid;
	int32_t sid;
	// REPLY: what the method answered
	int32_t status;
	uint32_t payload_off;
	uint32_t payload_len;
	uint16_t nfds;
	uint16_t fds_off;
	// what to give back to ipcbus_recv to free the space
	uint32_t handle;
	// immutable identity of the held descriptor, for credential queries
	uint64_t identity;
	// the sender's bus, as IPCBUS_CTL_INFO tells it; 0 for the kernel
	uint64_t bus;
	/*
	 * What the message is about, for one that came through a subscription
	 * to a path prefix, a watch of names or a monitor: "path\0name\0" at
	 * name_off from the header, name_len bytes with both NULs, and the
	 * object's IPCBUS_OBJ_*. All 0 otherwise.
	 */
	uint16_t name_off;
	uint16_t name_len;
	uint16_t kind;
	uint16_t reserved;
	// the sender's effective user and group ids, 0 for the kernel
	uint32_t uid;
	uint32_t gid;
	// the sender's real user id, 0 for the kernel
	uint32_t ruid;
	uint32_t ngroups;
	uint32_t groups[IPCBUS_MAX_GROUPS];
	// the sender's kernel service role, 0 for ordinary callers
	uint8_t role;
	char role_unit[64];
	// the sender's effective capabilities, captured at send time
	uint64_t caps;
};

struct ipcbus_recv_ent{
	uint32_t type;
	// the message header in the pool, or IPCBUS_OFF_NONE
	uint32_t off;
	uint64_t cookie;
	// LOST: how many; REPLY with no data: the negative errno
	int64_t arg;
	// as in the header, 0 for records with no data
	uint32_t handle;
	uint32_t reserved;
};

/*
 * ipcbus_subscribe, what to subscribe to instead of the channel of that
 * name. PROPERTY watches the property of that name: UP and its value, then
 * each new one. METHOD watches the method: UP while someone serves it,
 * HANGUP when nobody does.
 *
 * The others take path as a prefix, which names itself and everything
 * below it ("/" names all), and do not read name; each message they bring
 * says which name it is about (ipcbus_msg_hdr.name_off). PREFIX gets the
 * events of every channel under it, or with PROPERTY the CHANGED of every
 * property. NAMES gets an UP when a channel, method or property under it
 * appears and a HANGUP when it goes, from now on: list what is there
 * already with /bus List. MONITOR gets a copy, without
 * descriptors and flagged IPCBUS_MSGF_MONITOR, of every event, call,
 * answer and property change under it, for debugging.
 */
#define IPCBUS_REG_PROPERTY 0x1U
#define IPCBUS_REG_METHOD   0x2U
#define IPCBUS_REG_PREFIX   0x4U
#define IPCBUS_REG_NAMES    0x8U
#define IPCBUS_REG_MONITOR  0x10U
/*
 * The activator of a prefix, one for each, taking what monitoring takes:
 * a call to a method under it that nobody serves sends it an
 * IPCBUS_MSG_ACTIVATE naming the method, and waits until someone serves
 * it, for the call's timeout or IPCBUS_ACTIVATE_TIMEOUT_MS at most; the
 * longest prefix with an activator decides. One that cannot start what
 * was asked for says so with IPCBUS_CTL_ACTIVATE_FAILED.
 */
#define IPCBUS_REG_ACTIVATOR 0x100U
#define IPCBUS_ACTIVATE_TIMEOUT_MS 25000

/*
 * ipcbus_method, how it shares its name with others wanting it, as D-Bus
 * names do. ALLOW_REPLACE lets someone asking with REPLACE take the name
 * over; QUEUE waits for a name that is taken instead of failing with
 * EEXIST. The method that has the name serves new calls, and one that
 * loses it still answers what it already had. A method made with any of
 * these hears IPCBUS_MSG_NAME_ACQUIRED when the name is its own, at once
 * if it is, and IPCBUS_MSG_NAME_LOST when it is taken over; one taken
 * over that asked to QUEUE goes to the head of the queue.
 */
#define IPCBUS_REG_ALLOW_REPLACE 0x20U
#define IPCBUS_REG_REPLACE       0x40U
#define IPCBUS_REG_QUEUE         0x80U
/*
 * ipcbus_channel, ipcbus_method and ipcbus_property: the object's
 * permission bits are mode, 0777 at most, replacing the kind's default.
 */
#define IPCBUS_REG_MODE          0x200U
/* Method calls and answers are excluded from monitors. */
#define IPCBUS_REG_SECRET        0x400U
// notify the method when a received call is withdrawn
#define IPCBUS_REG_CANCEL        0x800U
/* A method can require one live effective capability in addition to its mode. */
#define IPCBUS_REG_CAP_SHIFT     12U
#define IPCBUS_REG_CAP_MASK      0x3f000U
#define IPCBUS_REG_CAP(cap)      (((uint32_t)(cap)+1U)<<IPCBUS_REG_CAP_SHIFT)

// ipcbus_channel, ipcbus_subscribe, ipcbus_method
struct ipcbus_reg_args{
	uint64_t path;
	uint64_t name;
	// echoed in every message this subscription or method receives
	uint64_t cookie;
	// IPCBUS_CLOEXEC, and IPCBUS_REG_PROPERTY for ipcbus_subscribe
	uint32_t flags;
	// with IPCBUS_REG_MODE, else 0
	uint32_t mode;
};

// only the owner writes it
#define IPCBUS_PROP_READONLY 0x1U
// a write by anyone else is the owner's to accept, as an IPCBUS_MSG_SET
#define IPCBUS_PROP_REVIEW   0x2U
/*
 * The property outlives its owner: once the owner's handle closes, when
 * its process ends say, the property stays with its value, version and
 * watchers, who hear nothing of it, and the kernel owns it. Nobody is
 * told of writes or reviews them any more: a reviewed write fails with
 * ECONNRESET, others are as before. Whoever makes it again takes it over
 * from the kernel, value and all, the value and mode it was made with
 * going unused; prefix ownership is required. To be rid of it, take it
 * over, clear this flag and close it.
 */
#define IPCBUS_PROP_PERSISTENT 0x4U
/* A read-only, nonpersistent property with one process-and-bus reader. */
#define IPCBUS_PROP_SCOPED 0x8U
/* A property Set can require one live effective capability. */
#define IPCBUS_PROP_CAP_SHIFT    12U
#define IPCBUS_PROP_CAP_MASK     0x3f000U
#define IPCBUS_PROP_CAP(cap)     (((uint32_t)(cap)+1U)<<IPCBUS_PROP_CAP_SHIFT)

// ipcbus_property: make one, with its first value
struct ipcbus_property_args{
	uint64_t path;
	uint64_t name;
	// echoed in every CHANGED and SET the owner receives
	uint64_t cookie;
	uint64_t data;
	uint32_t len;
	// IPCBUS_CLOEXEC, IPCBUS_PROP_*, IPCBUS_REG_MODE
	uint32_t flags;
	// with IPCBUS_REG_MODE, else 0
	uint32_t mode;
	uint32_t reserved;
};

// ipcbus_property_get, ipcbus_property_set
struct ipcbus_prop_args{
	// by name: not read when ipcbus_property_set is given the property itself
	uint64_t path;
	uint64_t name;
	// set: the value; get: where it goes
	uint64_t data;
	// set: its length; get: the room at data
	uint32_t len;
	uint32_t flags;
	// set of a reviewed property: how long to wait for the owner, 0 or less for good
	int32_t timeout_ms;
	// get: a handle of this bus's pool given back first, 0 for none
	uint32_t release;
	/*
	 * Written back. get: the value's version, length and writer; a value
	 * longer than len is put in the caller's pool instead, off is then its
	 * CHANGED message, to be released like a received one, else
	 * IPCBUS_OFF_NONE. set: the version written, and for a reviewed
	 * property the owner's answer.
	 */
	uint64_t version;
	uint32_t value_len;
	uint32_t off;
	uint32_t handle;
	int32_t status;
	int32_t pid;
	int32_t tgid;
	int32_t sid;
	uint32_t reserved;
};

struct ipcbus_send_args{
	uint64_t data;
	// int[nfds]
	uint64_t fds;
	uint32_t len;
	uint32_t nfds;
	uint32_t flags;
	uint32_t reserved;
	// a bus id: only that bus's subscriptions get the event; 0 for all
	uint64_t to;
};

/*
 * ipcbus_call: a one way call, which returns once the call is queued and
 * gets no answer. The server sees it with IPCBUS_MSGF_NOREPLY and call_id
 * 0, and has nothing to answer. It takes no room among a bus's calls
 * waiting for answers, only in its pool: ENOBUFS when that is full.
 */
#define IPCBUS_CALL_NOREPLY 0x1U
// a call that fails with ENOENT when nobody serves the method, instead of having it started
#define IPCBUS_CALL_NO_ACTIVATE 0x2U

struct ipcbus_call_args{
	uint64_t path;
	uint64_t name;
	uint64_t data;
	// int[nfds]
	uint64_t fds;
	uint32_t len;
	uint32_t nfds;
	// ipcbus_call_async: echoed in the REPLY
	uint64_t cookie;
	// IPCBUS_CLOEXEC, for the async descriptor and received fds; IPCBUS_CALL_NOREPLY
	uint32_t flags;
	// ipcbus_call: 0 or less waits for as long as it takes
	int32_t timeout_ms;
	// ipcbus_call: where the answer goes
	uint64_t reply;
	uint32_t reply_cap;
	uint32_t reply_fds_cap;
	// int[reply_fds_cap]
	uint64_t reply_fds;
	/*
	 * Written back by ipcbus_call. An answer longer than reply_cap is put
	 * in the caller's pool instead: reply_off is then its header, which
	 * must be released like a received message, else IPCBUS_OFF_NONE.
	 */
	uint32_t reply_len;
	int32_t status;
	uint32_t reply_off;
	uint32_t reply_handle;
	uint32_t reply_nfds;
	/*
	 * In: a handle of this bus's pool given back before the call, such as
	 * the last answer that came in the pool; 0 for none.
	 */
	uint32_t release;
	// written back: IPCBUS_MSGF_ERROR for an error answer
	uint32_t reply_flags;
	uint32_t reserved;
};

/*
 * An error answer: its value is a MAP {"error": STRING, "message": STRING}
 * naming what went wrong, in a dotted name such as
 * "org.example.Error.NotFound", and saying it for people, the message
 * being optional. The caller sees it with IPCBUS_MSGF_ERROR.
 */
#define IPCBUS_REPLY_ERROR 0x1U

struct ipcbus_reply_args{
	uint64_t call_id;
	uint64_t data;
	// int[nfds]
	uint64_t fds;
	uint32_t len;
	uint32_t nfds;
	int32_t status;
	// IPCBUS_REPLY_ERROR
	uint32_t flags;
};

// ipcbus_recv_args.flags: answer args.reply before receiving
#define IPCBUS_RECV_REPLY 0x1U
// handles ipcbus_recv_args carries in itself
#define IPCBUS_RELEASE_INLINE 7
// an ipcbus_recv call releases at most this many queued handles
#define IPCBUS_RELEASE_MAX 4096U

/*
 * A server's loop is one call: answer the last call, give back what it is
 * done with and wait for more, all from this one structure. An answer the
 * caller no longer waits for is dropped silently; any other failure to
 * answer fails the call before anything is received. A handle that is not
 * one to release, never received or released already, fails it with
 * EINVAL once every other handle has gone back, and nothing is received.
 * EACCES for ids that no longer cover the bus's gives the handles back too.
 */
struct ipcbus_recv_args{
	// uint32_t[nrelease] handles of messages done with
	uint64_t release;
	// struct ipcbus_recv_ent[ents_cap]
	uint64_t ents;
	uint32_t nrelease;
	uint32_t ents_cap;
	// 0 does not wait, less than 0 waits for as long as it takes
	int32_t timeout_ms;
	// IPCBUS_CLOEXEC for the descriptors passed with these messages, IPCBUS_RECV_REPLY
	uint32_t flags;
	// more handles done with, without an array to read
	uint32_t nrelease_inline;
	uint32_t release_inline[IPCBUS_RELEASE_INLINE];
	// IPCBUS_RECV_REPLY: the answer
	struct ipcbus_reply_args reply;
};

// ipcbus_property_set_many: one property of the owner's and its new value
struct ipcbus_prop_item{
	uint64_t data;
	uint32_t len;
	// the property's descriptor
	int32_t prop;
};

// at most this many properties in one write
#define IPCBUS_PROP_MANY_MAX 64

/*
 * The owner's write of several properties at once: all of them take their
 * new values or none does, and a reader of /bus Properties never
 * sees some written and not others.
 */
struct ipcbus_prop_many_args{
	// struct ipcbus_prop_item[count]
	uint64_t items;
	uint32_t count;
	uint32_t flags;
};

#define IPCBUS_CTL_INFO 1
// on a property: its IPCBUS_PROP_* flags become *(uint32_t*)arg
#define IPCBUS_CTL_PROPERTY_FLAGS 2
/*
 * On a channel, method or property: what it is, in a value of the owner's
 * choosing with no descriptors, up to IPCBUS_PROPERTY_MAX, which
 * /bus List shows with it; len 0 takes it away.
 */
#define IPCBUS_CTL_DESCRIBE 3
// on a method: 1 when the name is its own, 0 while it waits for it or lost it
#define IPCBUS_CTL_METHOD_OWNER 4
// on an activator: what it was asked to start cannot be, and the callers waiting fail with error
#define IPCBUS_CTL_ACTIVATE_FAILED 5
// on a channel, method or property: who owns it and what they may do, struct ipcbus_perm_args
#define IPCBUS_CTL_GET_PERM 6
/*
 * The same, changed by its owner or CAP_SYS_ADMIN; userspace cannot change
 * kernel objects. Changing its owning user requires CAP_SYS_ADMIN, and its
 * owner may select only a group it is in without that capability. A list sets the
 * permission bits it stands for, its mask the group's, and a new mode
 * given with it then sets them again; a list of only the three base
 * entries is kept as the mode alone.
 */
#define IPCBUS_CTL_SET_PERM 7
#define IPCBUS_CTL_OWNER_BUS 11
#define IPCBUS_CTL_PEER_BUS 12
#define IPCBUS_CTL_PATH_RESERVE 8
#define IPCBUS_CTL_PATH_BIND 9
#define IPCBUS_CTL_PATH_RELEASE 10
#define IPCBUS_CTL_PROPERTY_READER 13

struct ipcbus_property_reader_args{
	uint64_t bus;
	int32_t pidfd;
	int32_t tgid;
};
#define IPCBUS_CTL_CALL_AUTHORIZED 14
#define IPCBUS_CTL_PEER_CGROUP 16

struct ipcbus_peer_cgroup_args{
	uint32_t handle;
	uint32_t kind;
	uint64_t identity;
	uint64_t receiver_bus;
	uint64_t unit;
	uint64_t component;
	uint64_t display;
};

#define IPCBUS_PEER_UNIT       1U
#define IPCBUS_PEER_COMPONENT 2U
#define IPCBUS_PEER_DISPLAY_COMPONENT 3U
#define IPCBUS_CTL_CALL_SUBJECT 15

struct ipcbus_call_subject{
	uint64_t call_id;
	uint64_t effective_caps;
	uint32_t role;
	uint32_t gid;
	uint32_t member;
	char unit[64];
};

#define IPCBUS_CTL_OPCODE_LIST(_op) \
	_op(IPCBUS_CTL_INFO) \
	_op(IPCBUS_CTL_PROPERTY_FLAGS) \
	_op(IPCBUS_CTL_DESCRIBE) \
	_op(IPCBUS_CTL_METHOD_OWNER) \
	_op(IPCBUS_CTL_ACTIVATE_FAILED) \
	_op(IPCBUS_CTL_GET_PERM) \
	_op(IPCBUS_CTL_SET_PERM) \
	_op(IPCBUS_CTL_OWNER_BUS) \
	_op(IPCBUS_CTL_PEER_BUS) \
	_op(IPCBUS_CTL_PATH_RESERVE) \
	_op(IPCBUS_CTL_PATH_BIND) \
	_op(IPCBUS_CTL_PATH_RELEASE) \
	_op(IPCBUS_CTL_PROPERTY_READER) \
	_op(IPCBUS_CTL_CALL_AUTHORIZED) \
	_op(IPCBUS_CTL_CALL_SUBJECT) \
	_op(IPCBUS_CTL_PEER_CGROUP)
#define IPCBUS_CTL_OPCODE_SUM(_op) + (1ULL << (_op))
#define IPCBUS_CTL_OPCODE_OR(_op) | (1ULL << (_op))
_Static_assert(
	(0 IPCBUS_CTL_OPCODE_LIST(IPCBUS_CTL_OPCODE_SUM))==
	(0 IPCBUS_CTL_OPCODE_LIST(IPCBUS_CTL_OPCODE_OR)),
	"IPCBUS_CTL opcodes must be unique"
);
#undef IPCBUS_CTL_OPCODE_OR
#undef IPCBUS_CTL_OPCODE_SUM
#undef IPCBUS_CTL_OPCODE_LIST

struct ipcbus_path_reserve_args{
	uint64_t path;
	uint64_t unit;
	uint64_t generation;
};

struct ipcbus_path_bind_args{
	uint64_t path;
	uint64_t lease_bus;
	uint64_t generation;
	int32_t recipient;
	uint32_t reserved;
};

// ipcbus_perm_args.flags: what IPCBUS_CTL_SET_PERM changes
#define IPCBUS_PERM_OWNER 0x1U
#define IPCBUS_PERM_GROUP 0x2U
#define IPCBUS_PERM_MODE  0x4U
// acl and acl_len, 0 to remove the list
#define IPCBUS_PERM_ACL   0x8U

struct ipcbus_perm_args{
	uint32_t flags;
	uint32_t uid;
	uint32_t gid;
	// permission bits, 0777 at most
	uint32_t mode;
	/*
	 * The access control list as system.posix_acl_access holds it, see
	 * <linux/posix_acl_xattr.h>. Get: acl_len is the room at acl, written
	 * back as the list's length, 0 for none; ERANGE when it does not fit.
	 */
	uint64_t acl;
	uint32_t acl_len;
	uint32_t reserved;
};

struct ipcbus_owner_bus_args{
	uint64_t bus;
};

struct ipcbus_peer_bus_args{
	uint64_t bus;
};

struct ipcbus_activate_failed{
	uint64_t path;
	uint64_t name;
	// a positive errno
	int32_t error;
	uint32_t reserved;
};

struct ipcbus_describe_args{
	uint64_t data;
	uint32_t len;
	uint32_t reserved;
};

struct ipcbus_info{
	uint32_t pool_size;
	uint32_t pool_used;
	uint32_t slots;
	uint32_t slots_used;
	uint32_t queued;
	uint32_t calls;
	// this bus's id, never reused while the system runs, which its messages carry
	uint64_t bus;
	uint64_t lease_bus;
};

#ifdef USER
/*
 * user/libc/ipcbus.c: the system calls themselves, -1 and errno on failure.
 * <ipcbus.h> builds the callback interface on top of these.
 */
extern int ipcbus_sys_create(uint32_t flags,uint32_t pool_size);
extern int ipcbus_sys_channel(int bus,const struct ipcbus_reg_args*args);
extern int ipcbus_sys_subscribe(int bus,const struct ipcbus_reg_args*args);
extern int ipcbus_sys_send(int channel,const struct ipcbus_send_args*args);
extern int ipcbus_sys_method(int bus,const struct ipcbus_reg_args*args);
extern int ipcbus_sys_call(int bus,struct ipcbus_call_args*args);
extern int ipcbus_sys_call_async(int bus,const struct ipcbus_call_args*args);
extern int ipcbus_sys_reply(int bus,const struct ipcbus_reply_args*args);
extern int ipcbus_sys_recv(int bus,const struct ipcbus_recv_args*args);
extern int ipcbus_sys_ctl(int fd,uint32_t op,void*arg);
extern int ipcbus_sys_property(int bus,const struct ipcbus_property_args*args);
extern int ipcbus_sys_property_get(int bus,struct ipcbus_prop_args*args);
/*
 * fd is the property, written as its owner, or a bus, and the property is
 * the one args names. A reviewed write the owner refuses fails with the
 * errno it answered with negated, EPERM for any other refusal.
 */
extern int ipcbus_sys_property_set(int fd,struct ipcbus_prop_args*args);
extern int ipcbus_sys_property_set_many(const struct ipcbus_prop_many_args*args);
#endif
#endif
