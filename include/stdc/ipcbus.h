/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS with callbacks, on top of <sys/ipcbus.h>
 *
 *   int bus=ipcbus_create();
 *   int ch=ipcbus_create_channel(bus,"/kernel/device/test_folder","TestChannel");
 *   int sub=ipcbus_subscribe(bus,"/kernel/device/test_folder","TestChannel",on_event,NULL);
 *   ipcbus_send_channel(ch,event);
 *   int m=ipcbus_create_method(bus,"/desktop/session0/shell","Open",on_open,NULL);
 *   ipcbus_call_method(bus,"/desktop/session0/shell","Open",args,&result);
 *   int call=ipcbus_call_method_async(bus,"/desktop/session0/shell","Open",args,0,on_done,NULL);
 *   int prop=ipcbus_create_property(bus,"/desktop/session0","Theme",IPCBUS_PROP_READONLY,value,NULL,NULL);
 *   ipcbus_property_set(prop,value);
 *   ipcbus_read_property(bus,"/desktop/session0","Theme",&result);
 *   ipcbus_watch_property(bus,"/desktop/session0","Theme",on_theme,NULL);
 *   while(ipcbus_poll(bus,-1)>=0);
 *
 * Everything sent is a value (see <ipcbus-value.h>): a tree, or what a
 * writer wrote, for the _writer forms. What arrives is read in place
 * through a view, and stays valid only while the callback runs: copy what
 * has to live longer, with ipcbus_value_from_view for instance.
 *
 * Descriptors that arrive, in FD and SHM values, belong to the message and
 * are closed once the callback returns, unless it takes them over with
 * ipcbus_view_take_fd or ipcbus_view_take_shm. A mapping of shared memory
 * outlives the descriptor it was made from.
 *
 * Every handle is a descriptor; ipcbus_close undoes one, ipcbus_destroy
 * the whole bus. One bus belongs to one thread at a time; threads each
 * with a bus of their own may use them at once. A process forked keeps the
 * descriptors but not the buses: to it they are EBADF, and it makes its
 * own. What it needs of a message it was forked during, it copies first.
 *
 * A call kept with ipcbus_defer is answered on the bus it came on, or not
 * at all: answering one whose bus is gone is EBADF, and lets it go.
 */
#ifndef _IPCBUS_H
#define _IPCBUS_H
#ifdef USER
#include<stdint.h>
#include<stddef.h>
#include<sys/types.h>
#include<sys/ipcbus.h>
#include<ipcbus-value.h>

#ifndef IPCBUS_UID_USBD
#define IPCBUS_UID_USBD 3006U
#endif

#ifndef IPCBUS_GROUP_USBD
#define IPCBUS_GROUP_USBD 3006U
#endif

// how long a call waits for its answer unless told otherwise
#define IPCBUS_DEFAULT_TIMEOUT_MS 25000

// what a callback is handed
typedef struct ipcbus_message{
	// IPCBUS_MSG_*
	uint32_t type;
	// EVENT, CALL, REPLY: the value sent; NULL for one with no payload
	ipcbus_view value;
	// the sender, 0 for the kernel
	pid_t pid;
	pid_t tgid;
	pid_t sid;
	// EVENT: the channel's sequence number; CHANGED: the property's version
	uint64_t seq;
	// REPLY: what the method answered
	int32_t status;
	// REPLY: 0, or why the call failed (ETIMEDOUT, ECONNRESET, EBADMSG, ...)
	int error;
	// LOST: events dropped since the last LOST
	uint64_t lost;
	// the sender's bus, 0 for the kernel
	uint64_t bus;
	// the sender's effective ids, 0 for the kernel
	uid_t uid;
	gid_t gid;
	// the sender's real user id, 0 for the kernel
	uid_t ruid;
	uint32_t ngroups;
	gid_t groups[IPCBUS_MAX_GROUPS];
	// the sender's kernel service role, 0 for ordinary callers
	uint8_t role;
	// the unit of a sender holding the service role, valid as long as the callback runs; NULL for any other role
	const char*role_unit;
	// the sender's effective capabilities, captured at send time
	uint64_t caps;
	// the held pool descriptor; valid while this callback is running
	uint32_t handle;
	// immutable descriptor identity, paired with handle for kernel queries
	uint64_t identity;
	uint64_t receiver_bus;
	// IPCBUS_MSGF_*
	uint32_t flags;
	// CALL and REPLY: the call's id on the bus that serves it, by which a monitor pairs the two
	uint64_t call_id;
	/*
	 * What it is about, for one from a subscription to a prefix, a watch
	 * of names or a monitor: the name, and its IPCBUS_OBJ_*. NULL and 0
	 * for others.
	 */
	const char*path;
	const char*name;
	uint16_t kind;
}ipcbus_message;

/*
 * A synchronous call's answer. value stays readable, and its descriptors
 * open, until ipcbus_result_release; the result must not move meanwhile.
 */
typedef struct ipcbus_result{
	ipcbus_view value;
	int32_t status;
	// ipcbus_read_property: the value's version and who wrote it, 0 for the kernel
	uint64_t version;
	pid_t pid;
	// IPCBUS_MSGF_ERROR for an error answer, see ipcbus_error_name
	uint32_t flags;
	// in: 0 waits IPCBUS_DEFAULT_TIMEOUT_MS, less than 0 waits forever
	int timeout_ms;
	// where the answer and its descriptors are kept
	uint32_t handle;
	int32_t fd_numbers[IPCBUS_MAX_FDS];
	ipcbus_fdset fds;
	uint64_t space[IPCBUS_REPLY_INLINE/8];
}ipcbus_result;

// an incoming call, valid during the method callback unless deferred
typedef struct ipcbus_call ipcbus_call;

/*
 * A subscription callback sees EVENT, and LOST, UP and HANGUP about the
 * channel; watching a property, CHANGED instead of EVENT. A method
 * callback answers with ipcbus_reply, or returns a status that is sent
 * with a NULL answer, or defers the call to answer later. An async
 * callback gets the REPLY; its handle is closed after.
 *
 * A property callback is its owner's: with call NULL, a CHANGED someone
 * else already wrote, or a LOST; with call set, a SET to review. For that
 * 0 takes the value as it is, more than 0 accepts having set the property
 * itself, less than 0 refuses with that status, and the writer fails with
 * it negated as errno. It may also answer the call, or defer it.
 */
typedef void(*ipcbus_event_cb)(int bus,int sub,const ipcbus_message*msg,void*userdata);
typedef int32_t(*ipcbus_method_cb)(int bus,ipcbus_call*call,const ipcbus_message*msg,void*userdata);
typedef void(*ipcbus_done_cb)(int bus,int async,const ipcbus_message*msg,void*userdata);
typedef int32_t(*ipcbus_property_cb)(int bus,int prop,ipcbus_call*call,const ipcbus_message*msg,void*userdata);

extern int ipcbus_create(void);
extern int ipcbus_create_ex(uint32_t flags,uint32_t pool_size);
extern int ipcbus_import(int fd);
extern int ipcbus_import_service(void);
/*
 * Asynchronous calls not answered yet end with ECANCELED, their callbacks
 * run, before it returns; EBUSY from inside any callback of the bus.
 */
extern int ipcbus_destroy(int bus);
// dispatch what has arrived, and fail asynchronous calls out of time; the number of callbacks run, or -1
extern int ipcbus_poll(int bus,int timeout_ms);
/* At most 32 messages/callbacks per poll; a full batch needs another poll. */
/* EACCES once our ids no longer cover the bus's; asynchronous calls waiting then fail with it. */
/*
 * Milliseconds until the next asynchronous call runs out of time, 0 for
 * one that has, -1 for none: waiting on the bus's descriptor with epoll
 * or poll, wait no longer, then ipcbus_poll(bus,0) fails it.
 */
extern int ipcbus_timeout(int bus);
extern int ipcbus_close(int handle);
/* One cleanup when a published lifetime member loses its owner. */
typedef void(*ipcbus_death_cb)(void*userdata);
/*
 * Link to the {path,member} owned by ownerEpoch, a nonzero bus id. The
 * subscription is made before the owner is read, so an owner lost in
 * between is not missed; cleanup runs exactly once, on HANGUP/LOST of that
 * owner or when a later UP names a different owner. ipcbus_unlink_to_death
 * closes the link without running cleanup. A failed owner lookup returns
 * EAGAIN without reporting death; this synchronous form waits at most 100ms.
 */
extern int ipcbus_link_to_death(int bus,const char*path,const char*member,
	uint64_t owner_epoch,ipcbus_death_cb cleanup,void*userdata);
extern void ipcbus_unlink_to_death(int link);
/* Nonblocking registration; dispatch completes its bounded owner lookup. */
extern int ipcbus_link_to_death_async(int bus,const char*path,const char*member,
	uint64_t owner_epoch,ipcbus_death_cb cleanup,void*userdata);
/* 0 alive, ESRCH dead, EAGAIN unknown, EINPROGRESS querying. No waiting. */
extern int ipcbus_death_status(int link);
extern int ipcbus_death_refresh(int link);

// this bus's id, which its messages carry and ipcbus_send_channel_to takes
extern uint64_t ipcbus_bus_id(int bus);
/*
 * What a channel, method or property of ours is, shown by listings; NULL
 * takes it away. A listing of everything under prefix ("/" for all)
 * answers as /bus List does, released as a call's answer is.
 */
extern int ipcbus_describe(int handle,const ipcbus_value*description);
extern int ipcbus_describe_writer(int handle,ipcbus_writer*w);
/* Single-message compatibility call; use pages for an unbounded namespace. */
extern int ipcbus_list(int bus,const char*prefix,ipcbus_result*result);
typedef struct ipcbus_list_cursor{
	char path[IPCBUS_PATH_MAX],name[IPCBUS_NAME_MAX];
	unsigned kind;
	bool done;
}ipcbus_list_cursor;
/* Start with a zero cursor; release each page before asking for the next.
 * result.value is an array, cursor.done marks the end. Concurrent inserts
 * behind the cursor may be missed; returned keys never repeat. */
extern int ipcbus_list_page(int bus,const char*prefix,ipcbus_list_cursor*cursor,ipcbus_result*result);
/* unavailable lists failed namespace providers, valid until result release. */
extern int ipcbus_list_page_ex(int bus,const char*prefix,ipcbus_list_cursor*cursor,ipcbus_result*result,ipcbus_view*unavailable);
/*
 * CAP_SYS_ADMIN delegates publication under prefix to uid and members of
 * gid unless it is -1. Removing a rule restores strict prefix ownership.
 * Returns 0, else -1 and errno; EPERM without CAP_SYS_ADMIN.
 */
extern int ipcbus_set_policy(int bus,const char*prefix,uid_t uid,int64_t gid);
/*
 * The same, unless the rule already over prefix gives it to that uid and gid:
 * a service whose unit declares the prefix then needs no CAP_SYS_ADMIN.
 */
extern int ipcbus_ensure_policy(int bus,const char*prefix,uid_t uid,int64_t gid);
/* Recheck a received call against current method permissions and saved credentials. */
extern int ipcbus_call_authorized(ipcbus_call*call);
extern int ipcbus_call_subject_get(ipcbus_call*call,struct ipcbus_call_subject*subject);
extern int ipcbus_call_subject_group(ipcbus_call*call,gid_t gid,struct ipcbus_call_subject*subject);
extern int ipcbus_remove_policy(int bus,const char*prefix);
extern int ipcbus_reserve_path(int bus,const char*path,const char*unit,uint64_t*generation);
extern int ipcbus_release_path(int bus,const char*path,const char*unit,uint64_t generation);
extern int ipcbus_bind_path(int bus,const char*path,int recipient,uint64_t lease_bus,uint64_t generation);
/*
 * The permission bits, 0777 at most, of the channels, methods and
 * properties made on bus from now on, -1 for the kernel's kind-specific
 * default (0444 for channels and properties, 0700 for methods).
 */
extern int ipcbus_set_mode(int bus,int mode);
/*
 * Who owns a channel, method or property of ours and what others may do,
 * as chmod, chown (-1 keeps an id) and setfacl change a file's: see
 * IPCBUS_CTL_SET_PERM. An access control list is in the form
 * system.posix_acl_access has, <linux/posix_acl_xattr.h>, len 0 removing
 * it. ipcbus_get_perm writes the list to acl, *len bytes at most, and says
 * how long it is in *len, 0 for none: ERANGE when it does not fit.
 */
extern int ipcbus_chmod(int handle,mode_t mode);
extern int ipcbus_chown(int handle,uid_t uid,gid_t gid);
extern int ipcbus_set_acl(int handle,const void*acl,size_t len);
extern int ipcbus_set_owner_bus(int handle,uint64_t bus);
extern int ipcbus_set_peer_bus(int handle,uint64_t bus);
extern int ipcbus_get_perm(int handle,uid_t*uid,gid_t*gid,mode_t*mode,void*acl,size_t*len);

extern int ipcbus_create_channel(int bus,const char*path,const char*name);
// a NULL value sends NULL
extern int ipcbus_send_channel(int channel,const ipcbus_value*event);
extern int ipcbus_send_channel_writer(int channel,ipcbus_writer*w);
// to the subscriptions of the bus of that id only
extern int ipcbus_send_channel_to(int channel,uint64_t bus,const ipcbus_value*event);
extern int ipcbus_send_channel_to_writer(int channel,uint64_t bus,ipcbus_writer*w);
extern int ipcbus_subscribe(int bus,const char*path,const char*name,ipcbus_event_cb cb,void*userdata);
/*
 * Subscriptions by flags (see IPCBUS_REG_*), whose callback is a
 * subscription's: UP and HANGUP of a method; the events of every channel,
 * or the changes of every property, under a prefix; names coming and
 * going under one; or a monitor's copies of everything under one. Those
 * on a prefix say in each message what it is about.
 */
extern int ipcbus_watch_method(int bus,const char*path,const char*name,ipcbus_event_cb cb,void*userdata);
extern int ipcbus_subscribe_prefix(int bus,const char*prefix,ipcbus_event_cb cb,void*userdata);
extern int ipcbus_watch_properties(int bus,const char*prefix,ipcbus_event_cb cb,void*userdata);
extern int ipcbus_watch_names(int bus,const char*prefix,ipcbus_event_cb cb,void*userdata);
extern int ipcbus_monitor(int bus,const char*prefix,ipcbus_event_cb cb,void*userdata);
/*
 * The activator of a prefix: its callback hears IPCBUS_MSG_ACTIVATE with
 * the path and name of a method someone called and nobody serves, which
 * it starts; callers wait for it. One it cannot start it reports, and the
 * callers fail with error.
 */
extern int ipcbus_activator(int bus,const char*prefix,ipcbus_event_cb cb,void*userdata);
extern int ipcbus_activation_failed(int activator,const char*path,const char*name,int error);

extern int ipcbus_create_method(int bus,const char*path,const char*name,ipcbus_method_cb cb,void*userdata);
/*
 * With IPCBUS_REG_ALLOW_REPLACE, REPLACE and QUEUE, a method that shares
 * its name as D-Bus names are shared. Its callback then also hears
 * IPCBUS_MSG_NAME_ACQUIRED and NAME_LOST, with call NULL. A method
 * waiting in the queue gets no calls until the name is its own;
 * ipcbus_method_owns says whether it is: 1, 0, or -1 and errno.
 */
extern int ipcbus_create_method_ex(int bus,const char*path,const char*name,uint32_t flags,ipcbus_method_cb cb,void*userdata);
extern int ipcbus_create_method_mode(int bus,const char*path,const char*name,uint32_t mode,ipcbus_method_cb cb,void*userdata);
extern int ipcbus_create_method_ex_mode(int bus,const char*path,const char*name,uint32_t flags,uint32_t mode,ipcbus_method_cb cb,void*userdata);
extern int ipcbus_method_owns(int method);
/* With IPCBUS_REG_CANCEL: CANCEL carries the withdrawn call_id. */
extern int ipcbus_method_on_cancel(int method,ipcbus_event_cb callback);
extern int ipcbus_reply(ipcbus_call*call,int32_t status,const ipcbus_value*answer);
extern int ipcbus_reply_writer(ipcbus_call*call,int32_t status,ipcbus_writer*w);
/*
 * An error answer: a dotted name for what went wrong, such as
 * "org.example.Error.NotFound", and a message for people, which may be
 * NULL. The status is still the caller's to read, a negative errno say.
 */
extern int ipcbus_reply_error(ipcbus_call*call,int32_t status,const char*name,const char*message);
/*
 * The error name an answer carries, given the flags it came with (a
 * result's or a message's), and its message if asked; NULL for an answer
 * that is not an error.
 */
extern const char*ipcbus_error_name(ipcbus_view value,uint32_t flags,const char**message);
// keep a call past its callback; the pointer returned is what to answer
extern ipcbus_call*ipcbus_defer(ipcbus_call*call);
// the id of a call, which ipcbus_sys_reply also takes
extern uint64_t ipcbus_call_id(const ipcbus_call*call);

extern int ipcbus_call_method(int bus,const char*path,const char*name,const ipcbus_value*args,ipcbus_result*result);
extern int ipcbus_call_method_writer(int bus,const char*path,const char*name,ipcbus_writer*w,ipcbus_result*result);
// closes the answer's descriptors not taken over, and gives its space back
extern void ipcbus_result_release(int bus,ipcbus_result*result);
/*
 * A one way call: returns once it is on its way and gets no answer. Its
 * method sees it as any call, and whatever it answers goes nowhere.
 */
extern int ipcbus_call_method_oneway(int bus,const char*path,const char*name,const ipcbus_value*args);
extern int ipcbus_call_method_oneway_writer(int bus,const char*path,const char*name,ipcbus_writer*w);
/* Zero uses the bus default; negative has no timer; positive is milliseconds. */
extern int ipcbus_call_method_async(int bus,const char*path,const char*name,
	const ipcbus_value*args,int timeout_ms,ipcbus_done_cb cb,void*userdata);
extern int ipcbus_call_method_async_writer(int bus,const char*path,const char*name,
	ipcbus_writer*w,int timeout_ms,ipcbus_done_cb cb,void*userdata);
// for later asynchronous calls on this bus, as ipcbus_result.timeout_ms
extern void ipcbus_set_timeout(int bus,int timeout_ms);

// True when the message's send-time effective capability includes cap.
extern int ipcbus_peer_capable(const ipcbus_message*message,uint32_t cap);
/* Whether the authenticated sender is root or belongs to group. */
extern bool ipcbus_peer_in_group(const ipcbus_message*message,gid_t group);
/* Root with the admin role and CAP_SYS_ADMIN, or a listed service unit. */
extern bool ipcbus_peer_admin_or_unit(const ipcbus_message*message,const char*env);
// True when the message's send-time cgroup is /system/<unit>.
extern int ipcbus_peer_in_unit(int bus,const ipcbus_message*message,const char*unit);
// True when the message is in a unit component below its display subtree.
extern int ipcbus_peer_component(int bus,const ipcbus_message*message,
	const char*unit,const char*component);
extern int ipcbus_peer_display_component(int bus,const ipcbus_message*message,
	const char*unit,const char*display,const char*component);

/*
 * A property owned by this bus, holding value to begin with (NULL for a
 * NULL value), with IPCBUS_PROP_* flags. cb may be NULL: a reviewed write
 * is then taken as it is. Values carry no FD or SHM.
 */
extern int ipcbus_create_property(int bus,const char*path,const char*name,uint32_t flags,const ipcbus_value*value,ipcbus_property_cb cb,void*userdata);
extern int ipcbus_create_property_writer(int bus,const char*path,const char*name,uint32_t flags,ipcbus_writer*w,ipcbus_property_cb cb,void*userdata);
// the owner's writes, whatever the flags say, and its flags
extern int ipcbus_property_set(int prop,const ipcbus_value*value);
extern int ipcbus_property_set_writer(int prop,ipcbus_writer*w);
extern int ipcbus_property_set_view(int prop,ipcbus_view value);
extern int ipcbus_property_set_flags(int prop,uint32_t flags);
/* Reader of a scoped property; bus 0 revokes. The pidfd must name tgid. */
extern int ipcbus_property_set_reader(int prop,uint64_t bus,int pidfd,pid_t tgid);
/*
 * Several of the owner's properties at once, n of them up to
 * IPCBUS_PROP_MANY_MAX: all take their values or none does.
 */
extern int ipcbus_property_set_many(const int*props,const ipcbus_value*const*values,size_t n);
/*
 * Anyone's: the value, read as a call's answer is and released with
 * ipcbus_result_release; a write, EACCES when the property is read only,
 * waiting for the owner's review for as long as the bus's timeout; and a
 * subscription that sees UP and the current value, then each new one.
 */
extern int ipcbus_read_property(int bus,const char*path,const char*name,ipcbus_result*result);
/* Copies directly into the caller's buffer; required for large scoped values. */
extern int ipcbus_read_property_into(int bus,const char*path,const char*name,void*data,size_t capacity,ipcbus_view*value);
// every property right at path, a MAP of names and values, never part of a write of several
extern int ipcbus_read_properties(int bus,const char*path,ipcbus_result*result);
extern int ipcbus_write_property(int bus,const char*path,const char*name,const ipcbus_value*value);
extern int ipcbus_write_property_writer(int bus,const char*path,const char*name,ipcbus_writer*w);
extern int ipcbus_watch_property(int bus,const char*path,const char*name,ipcbus_event_cb cb,void*userdata);

/*
 * Shared memory to send in SHM values: a memfd of size bytes, mapped
 * read and write at *addr, sealed at that size. Close fd and unmap when
 * done; what was sent stays valid for its receivers. A memfd made any
 * other way is sent only once sealed with F_SEAL_SHRINK, or it is EPERM.
 */
extern int ipcbus_shm_create(const char*name,size_t size,void**addr);
// map what an SHM value shares, at *addr, read only unless writable
extern int ipcbus_shm_map(const ipcbus_shm_ref*ref,bool writable,void**addr);
extern int ipcbus_shm_unmap(const ipcbus_shm_ref*ref,void*addr);
#endif
#endif
